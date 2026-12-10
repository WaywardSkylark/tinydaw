/* SPDX-License-Identifier: MIT */
/* tinydaw: child side of the crash-protected plugin bridge (Linux).  One process per protected
 * plugin instance; the parent starts this program as
 * `tinydaw --plugin-host SHM CTRL_FD WAKE_FD PARENT_PID`.
 *
 * Protocol (see protected.h):
 *   - audio crosses a shared PhShm.  The parent writes block N into in[N % PH_BUFS], fills frames,
 *     transport and ev[N % PH_BUFS], then publishes seq_in = N with release ordering.  This process
 *     processes the block, writes out[N % PH_BUFS], and publishes seq_out = N.  It owns seq_out and
 *     heartbeat (CLOCK_MONOTONIC milliseconds); the parent owns seq_in, frames and the transport.
 *   - control crosses ctrl_fd as an 8-byte PhMsg header followed by len bytes.  OPEN carries a
 *     PhOpen, the id, the file path and the state (each length-prefixed).  OPEN_REPLY is a
 *     PhOpenReply followed by nparams PhParamWire records.  STATE_GET/STATE_SET use a PhStateReply
 *     header; STATE_REPLY is that header followed by its n state bytes.  GUI_REPLY is a PhGuiReply
 *     (status != 0 means the window opened).  PING is answered with PONG.  CLOSE closes the plugin,
 *     marks the shm closed and exits 0.
 *   - PH_EV_NOTE has key, vel, on and frame.  PH_EV_PARAM carries the plugin parameter index in
 *     param and the value in val.  Parameter changes the plugin makes itself are fed back with param
 *     set to the plugin's own parameter id, which is what protected.c maps back to its index.
 *
 * The first argument is normally a POSIX shared-memory name.  A parent that cannot rely on a shared
 * /dev/shm may instead pass a decimal inherited fd (protected.c's memfd path); both are accepted.
 *
 * Everything in the audio path is preallocated or on the stack.  Control replies are queued and sent
 * with MSG_DONTWAIT, so a parent that stops reading can never block audio processing.  Control input
 * is read incrementally without waiting for a partial message.  Errors go to stderr; this file never
 * writes to stdout and never touches SDL. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "protected.h"

#ifdef _WIN32

int plug_host_run(const char *shm_name, int ctrl_fd, int wake_fd, pid_t parent_pid)
{
    (void)shm_name;
    (void)ctrl_fd;
    (void)wake_fd;
    (void)parent_pid;
    return -1;
}

#else

#include "plugin_impl.h"
#include "compat.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define PH_STATE_LIMIT (64u * 1024u * 1024u)       /* a plugin state above this is refused */
#define PH_ID_LIMIT 128                            /* the id is shorter than this, including its NUL */
#define PH_MSG_LIMIT (sizeof(PhOpen) + PH_ID_LIMIT + PH_PATH_LIMIT + PH_STATE_LIMIT)
#define PH_MAX_PARAMS 4096                         /* protected.c keeps at most this many */
#define PH_OUT_LIMIT (128u * 1024u * 1024u)        /* unsent control replies (the parent reads them) */

/* Return values from the control path. */
enum { CTRL_CONTINUE = 0, CTRL_CLOSE = 1, CTRL_OPEN_FAILED = 2, CTRL_FATAL = -1, CTRL_EOF = -2 };

static void host_error(const char *what)
{
    fprintf(stderr, "tinydaw plugin host: %s: %s\n", what, strerror(errno));
}

static unsigned long long host_now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (unsigned long long)t.tv_sec * 1000ull + (unsigned long long)t.tv_nsec / 1000000ull;
}

static void host_beat(PhShm *s)
{
    atomic_store_explicit(&s->heartbeat, host_now_ms(), memory_order_relaxed);
}

/* ---- outgoing control messages: a small queue that never blocks the caller ---- */

typedef struct OutMsg {
    struct OutMsg *next;
    size_t len, off;
    unsigned char *buf;
} OutMsg;

typedef struct {
    OutMsg *head, *tail;
    size_t bytes;
} OutQ;

static void outq_free(OutQ *q)
{
    while (q->head) {
        OutMsg *m = q->head;
        q->head = m->next;
        free(m);
    }
    q->tail = NULL;
    q->bytes = 0;
}

static int outq_push(OutQ *q, uint32_t type, const void *body, size_t len)
{
    if (len > UINT32_MAX || len + sizeof(PhMsg) > PH_OUT_LIMIT ||
        q->bytes > PH_OUT_LIMIT - len - sizeof(PhMsg)) return -1;
    size_t total = sizeof(PhMsg) + len;
    OutMsg *m = malloc(sizeof *m + total);
    if (!m) return -1;
    m->next = NULL;
    m->len = total;
    m->off = 0;
    m->buf = (unsigned char *)(m + 1);
    PhMsg h = {type, (uint32_t)len};
    memcpy(m->buf, &h, sizeof h);
    if (len) memcpy(m->buf + sizeof h, body, len);
    if (q->tail) q->tail->next = m;
    else q->head = m;
    q->tail = m;
    q->bytes += total;
    return 0;
}

static ssize_t outq_write(int fd, const void *p, size_t n)
{
#ifdef MSG_NOSIGNAL
    ssize_t k = send(fd, p, n, MSG_DONTWAIT | MSG_NOSIGNAL);
#else
    ssize_t k = send(fd, p, n, MSG_DONTWAIT);
#endif
    if (k < 0 && (errno == ENOTSOCK || errno == EOPNOTSUPP)) k = write(fd, p, n);
    return k;
}

/* 1 = everything went out, 0 = the socket is full (try later), -1 = the parent is gone */
static int outq_flush(int fd, OutQ *q)
{
    while (q->head) {
        OutMsg *m = q->head;
        ssize_t k = outq_write(fd, m->buf + m->off, m->len - m->off);
        if (k < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            return -1;
        }
        if (k == 0) return 0;
        m->off += (size_t)k;
        if (m->off < m->len) return 0;
        q->head = m->next;
        if (!q->head) q->tail = NULL;
        q->bytes -= m->len;
        free(m);
    }
    return 1;
}

/* Best effort for the few replies that must leave before the process exits (open failures, close). */
static void outq_flush_wait(int fd, OutQ *q, PhShm *s, int ms)
{
    for (int spent = 0; q->head && spent < ms; spent += 10) {
        if (outq_flush(fd, q) != 0) break;
        struct pollfd pf = {fd, POLLOUT, 0};
        poll(&pf, 1, 10);
        host_beat(s);
    }
}

/* ---- incoming control messages ---- */

typedef struct {
    PhMsg hdr;
    size_t hdr_got;
    int have_hdr;
    unsigned char *body;
    size_t body_len, body_got;
} CtrlIn;

static void ctrl_in_clear(CtrlIn *in)
{
    free(in->body);
    in->body = NULL;
    in->body_len = in->body_got = 0;
    in->have_hdr = 0;
    in->hdr_got = 0;
}

static int queue_open_reply(OutQ *out, PlugInst *pi, const char *error, PhOpenReply *meta)
{
    PhOpenReply r;
    memset(&r, 0, sizeof r);
    r.magic = PH_MAGIC;
    int np = 0;
    if (pi) {
        np = plug_nparams(pi);
        if (np < 0) np = 0;
        if (np > PH_MAX_PARAMS || sizeof r + (size_t)np * sizeof(PhParamWire) > PH_STATE_LIMIT) {
            snprintf(r.error, sizeof r.error, "this plugin has too many parameters");
            r.status = 1;
            np = 0;
        } else {
            r.status = 0;
            r.nparams = (uint32_t)np;
            r.latency = (uint32_t)plug_latency(pi);
            long tail = plug_tail(pi);
            r.tail = tail < 0 ? 0 : (uint32_t)tail;
            r.in_ch = (uint32_t)(pi->in_ch < 0 ? 0 : pi->in_ch);
            r.out_ch = (uint32_t)(pi->out_ch < 0 ? 0 : pi->out_ch);
            r.instrument = plug_is_instrument(pi) ? 1u : 0u;
            r.has_gui = plug_has_gui(pi) ? 1u : 0u;
        }
    } else {
        r.status = 1;
        snprintf(r.error, sizeof r.error, "%s", error && error[0] ? error : "the plugin wouldn't start");
    }
    if (meta) *meta = r;

    size_t len = sizeof r + (size_t)np * sizeof(PhParamWire);
    unsigned char *body = malloc(len);
    if (!body) return -1;
    memcpy(body, &r, sizeof r);
    size_t off = sizeof r;
    for (int i = 0; i < np; i++) {
        PhParamWire w;
        memset(&w, 0, sizeof w);
        const PlugParam *p = plug_param(pi, i);
        if (p) {
            snprintf(w.name, sizeof w.name, "%.63s", p->name);
            w.min = p->min;
            w.max = p->max;
            w.def = p->def;
            w.current = plug_get(pi, i);
            w.id = p->id;
            w.stepped = p->stepped ? 1u : 0u;
            w.hidden = p->hidden ? 1u : 0u;
        }
        memcpy(body + off, &w, sizeof w);
        off += sizeof w;
    }
    int bad = outq_push(out, PHM_OPEN_REPLY, body, len);
    free(body);
    return bad;
}

static int handle_open(PhShm *s, PlugInst **pip, OutQ *out, const unsigned char *body, size_t len)
{
    PhOpen o;
    memset(&o, 0, sizeof o);
    if (len < sizeof o) {
        queue_open_reply(out, NULL, "the open message is too short", NULL);
        return CTRL_OPEN_FAILED;
    }
    memcpy(&o, body, sizeof o);
    if (o.magic != PH_MAGIC) {
        queue_open_reply(out, NULL, "bad open message magic", NULL);
        return CTRL_OPEN_FAILED;
    }
    if (o.id_len == 0 || o.id_len >= PH_ID_LIMIT) {
        queue_open_reply(out, NULL, "bad plugin id length", NULL);
        return CTRL_OPEN_FAILED;
    }
    if (o.state_len > PH_STATE_LIMIT) {
        queue_open_reply(out, NULL, "the plugin state is too large", NULL);
        return CTRL_OPEN_FAILED;
    }
    if (o.path_len >= PH_PATH_LIMIT) {
        queue_open_reply(out, NULL, "bad plugin path length", NULL);
        return CTRL_OPEN_FAILED;
    }
    size_t need = sizeof o + (size_t)o.id_len + (size_t)o.path_len + (size_t)o.state_len;
    if (need != len) {
        queue_open_reply(out, NULL, "bad open message length", NULL);
        return CTRL_OPEN_FAILED;
    }
    if (!(o.rate > 0.0) || o.rate > 10000000.0) {
        queue_open_reply(out, NULL, "the sample rate is out of range", NULL);
        return CTRL_OPEN_FAILED;
    }
    if (*pip) {
        queue_open_reply(out, NULL, "a plugin is already open", NULL);
        return CTRL_CONTINUE;
    }

    char id[PH_ID_LIMIT], path[PH_PATH_LIMIT];
    memcpy(id, body + sizeof o, o.id_len);
    id[o.id_len] = 0;
    memcpy(path, body + sizeof o + o.id_len, o.path_len);
    path[o.path_len] = 0;
    const void *state = o.state_len ? body + sizeof o + o.id_len + o.path_len : NULL;

    host_beat(s);
    char err[200] = "";
    PlugInst *pi = plug_open_at(path, (int)o.format, (int)o.index, id, o.rate, state, o.state_len,
                                o.offline != 0, err, sizeof err);
    host_beat(s);
    if (!pi) {
        queue_open_reply(out, NULL, err, NULL);
        return CTRL_OPEN_FAILED;
    }

    /* build the reply first: the parent reads its metadata from these same values */
    PhOpenReply meta;
    memset(&meta, 0, sizeof meta);
    if (queue_open_reply(out, pi, NULL, &meta) != 0) {
        plug_close(pi);
        return CTRL_OPEN_FAILED;
    }
    atomic_store_explicit(&s->latency, (int)meta.latency, memory_order_relaxed);
    atomic_store_explicit(&s->in_ch, (int)meta.in_ch, memory_order_relaxed);
    atomic_store_explicit(&s->out_ch, (int)meta.out_ch, memory_order_relaxed);
    atomic_store_explicit(&s->instrument, (int)meta.instrument, memory_order_relaxed);
    atomic_store_explicit(&s->has_gui, (int)meta.has_gui, memory_order_relaxed);
    host_beat(s);
    if (meta.status != 0) {
        plug_close(pi);
        return CTRL_OPEN_FAILED;
    }
    *pip = pi;
    return CTRL_CONTINUE;
}

static int handle_state_get(PhShm *s, PlugInst *pi, OutQ *out)
{
    (void)s;
    unsigned char *state = NULL;
    size_t n = 0;
    uint32_t status = 0;
    if (!pi) {
        status = 1;
    } else {
        state = plug_save(pi, &n, NULL);
        /* NULL with n == 0 is "this plugin keeps no state"; it is not an open failure for the parent. */
        if (!state) {
            status = n ? 1 : 0;
            n = 0;
        }
        if (n > PH_STATE_LIMIT) {
            status = 2;
            n = 0;
        }
    }
    PhStateReply r = {status, (uint32_t)n};
    size_t len = sizeof r + n;
    unsigned char *body = malloc(len);
    if (!body) {
        free(state);
        return CTRL_FATAL;
    }
    memcpy(body, &r, sizeof r);
    if (n) memcpy(body + sizeof r, state, n);
    free(state);
    int bad = outq_push(out, PHM_STATE_REPLY, body, len);
    free(body);
    return bad == 0 ? CTRL_CONTINUE : CTRL_FATAL;
}

static int handle_state_set(PlugInst *pi, OutQ *out, const unsigned char *body, size_t len)
{
    uint32_t status = 0;
    PhStateReply h;
    memset(&h, 0, sizeof h);
    if (!pi) {
        status = 1;
    } else if (len < sizeof h) {
        status = 1;
    } else {
        memcpy(&h, body, sizeof h);
        if (h.n > PH_STATE_LIMIT || (size_t)h.n != len - sizeof h) {
            status = 1;
        } else if (!pi->ops->set_state) {
            status = 3;
        } else {
            char err[200] = "";
            if (pi->ops->set_state(pi, h.n ? body + sizeof h : NULL, h.n, err, sizeof err) != 0) {
                status = 1;
                if (err[0]) fprintf(stderr, "tinydaw plugin host: %s\n", err);
            }
        }
    }
    PhStateReply r = {status, 0};
    int bad = outq_push(out, PHM_STATE_REPLY, &r, sizeof r);
    return bad == 0 ? CTRL_CONTINUE : CTRL_FATAL;
}

static int handle_gui_open(PlugInst *pi, OutQ *out)
{
    PhGuiReply r;
    memset(&r, 0, sizeof r);
    if (pi && plug_has_gui(pi)) {
        int w = 0, h = 0;
        if (plug_gui_open(pi, 0, &w, &h)) {
            r.status = 1;                    /* protected.c treats nonzero as success */
            r.w = (uint32_t)(w < 0 ? 0 : w);
            r.h = (uint32_t)(h < 0 ? 0 : h);
        }
    }
    int bad = outq_push(out, PHM_GUI_REPLY, &r, sizeof r);
    return bad == 0 ? CTRL_CONTINUE : CTRL_FATAL;
}

static int handle_control(PhShm *s, PlugInst **pip, OutQ *out, uint32_t type, const unsigned char *body, size_t len)
{
    switch (type) {
    case PHM_OPEN:
        return handle_open(s, pip, out, body, len);
    case PHM_CLOSE:
        if (*pip) {
            plug_close(*pip);
            *pip = NULL;
        }
        atomic_store_explicit(&s->closed, 1, memory_order_release);
        outq_push(out, PHM_CLOSE, NULL, 0);
        return CTRL_CLOSE;
    case PHM_STATE_GET:
        return handle_state_get(s, *pip, out);
    case PHM_STATE_SET:
        return handle_state_set(*pip, out, body, len);
    case PHM_GUI_OPEN:
        return handle_gui_open(*pip, out);
    case PHM_GUI_CLOSE:
        if (*pip) plug_gui_close(*pip);
        return CTRL_CONTINUE;
    case PHM_PING:
        return outq_push(out, PHM_PONG, NULL, 0) == 0 ? CTRL_CONTINUE : CTRL_FATAL;
    case PHM_PONG:
        return CTRL_CONTINUE;
    case PHM_OPEN_REPLY:
    case PHM_STATE_REPLY:
    case PHM_GUI_REPLY:
        return CTRL_CONTINUE;                /* reply types are ours to send, not to receive */
    default:
        return CTRL_CONTINUE;
    }
}

/* Read control messages without ever waiting on a partial one.  A message body may be up to 64 MiB,
 * so it can be completed over several calls while audio blocks are processed in between. */
static int ctrl_service(int fd, CtrlIn *in, PhShm *s, PlugInst **pip, OutQ *out, int *closed, int timeout_ms)
{
    if (timeout_ms > 0) {
        struct pollfd pf = {fd, POLLIN, 0};
        int pr;
        do pr = poll(&pf, 1, timeout_ms);
        while (pr < 0 && errno == EINTR);
        if (pr == 0) return CTRL_CONTINUE;
        if (pr < 0) return CTRL_FATAL;
    }

    for (;;) {
        if (!in->have_hdr) {
            ssize_t k = read(fd, (unsigned char *)&in->hdr + in->hdr_got, sizeof in->hdr - in->hdr_got);
            if (k < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) return CTRL_CONTINUE;
                host_error("reading the control socket");
                return CTRL_FATAL;
            }
            if (k == 0) return CTRL_EOF;
            in->hdr_got += (size_t)k;
            if (in->hdr_got < sizeof in->hdr) continue;
            if (in->hdr.len > PH_MSG_LIMIT) {
                fprintf(stderr, "tinydaw plugin host: a control message is too large (%u bytes)\n", in->hdr.len);
                return CTRL_FATAL;
            }
            in->have_hdr = 1;
            in->body_len = in->hdr.len;
            in->body_got = 0;
            if (in->body_len) {
                in->body = malloc(in->body_len);
                if (!in->body) {
                    fprintf(stderr, "tinydaw plugin host: out of memory for a control message\n");
                    return CTRL_FATAL;
                }
            }
        }

        if (in->body_got < in->body_len) {
            ssize_t k = read(fd, in->body + in->body_got, in->body_len - in->body_got);
            if (k < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) return CTRL_CONTINUE;
                host_error("reading the control socket");
                return CTRL_FATAL;
            }
            if (k == 0) return CTRL_EOF;
            in->body_got += (size_t)k;
            if (in->body_got < in->body_len) continue;
        }

        int rc = handle_control(s, pip, out, in->hdr.type, in->body, in->body_len);
        ctrl_in_clear(in);
        if (rc != CTRL_CONTINUE) {
            if (rc == CTRL_CLOSE) *closed = 1;
            return rc;
        }
    }
}

/* ---- the audio path ---- */

static int q_pop_ui(PlugInst *pi, PlugMsg *m)
{
    PlugQueue *q = pi->to_ui;
    unsigned t = atomic_load_explicit(&q->tail, memory_order_relaxed);
    unsigned h = atomic_load_explicit(&q->head, memory_order_acquire);
    if (t == h) return 0;
    *m = q->m[t % PLUG_QUEUE];
    atomic_store_explicit(&q->tail, t + 1, memory_order_release);
    return 1;
}

static void fb_push(PhShm *s, const PhEvent *e)
{
    unsigned h = atomic_load_explicit(&s->fb_head, memory_order_relaxed);
    unsigned t = atomic_load_explicit(&s->fb_tail, memory_order_acquire);
    if (h - t >= PH_MAX_FEEDBACK) return;   /* the parent is behind: the next report catches up */
    s->fb[h % PH_MAX_FEEDBACK] = *e;
    atomic_store_explicit(&s->fb_head, h + 1, memory_order_release);
}

/* Parameter changes the plugin made while processing, and its restart request, for the parent. */
static void publish_feedback(PhShm *s, PlugInst *pi, int *restart_sent)
{
    PlugMsg m;
    while (q_pop_ui(pi, &m)) {
        if (m.kind != PM_PARAM || m.i < 0 || m.i >= pi->np) continue;
        pi->val[m.i] = m.v;                 /* (what plug_idle would have done) */
        PhEvent e;
        memset(&e, 0, sizeof e);
        e.kind = PH_EV_PARAM;
        e.param = pi->pinfo[m.i].id;        /* the parent maps the plugin's own id back to its index */
        e.val = m.v;
        fb_push(s, &e);
    }
    int want = plug_wants_restart(pi);
    if (want && !*restart_sent) {
        PhEvent e;
        memset(&e, 0, sizeof e);
        e.kind = PH_EV_RESTART;
        fb_push(s, &e);
        *restart_sent = 1;
    } else if (!want) {
        *restart_sent = 0;
    }
}

static int event_param_index(PlugInst *pi, uint32_t p)
{
    if (p < (uint32_t)pi->np) return (int)p;
    return plug_param_index(pi, p);
}

static void process_block(PhShm *s, PlugInst *pi, uint32_t seq, int *restart_sent)
{
    unsigned b = seq % PH_BUFS;
    uint32_t frames = atomic_load_explicit(&s->frames, memory_order_relaxed);
    if (frames > PH_MAX_FRAMES) frames = PH_MAX_FRAMES;
    int n = (int)frames;

    /* The transport is written by the parent before seq_in; read it after the acquire in the caller. */
    double bpm = s->bpm, beats = s->beats;
    int64_t song_frame = s->song_frame;
    int playing = s->playing;

    float mix[PH_MAX_FRAMES * 2];
    for (int i = 0; i < n; i++) {
        mix[2 * i] = s->in[b][0][i];
        mix[2 * i + 1] = s->in[b][1][i];
    }

    uint32_t nev = s->ev_n[b];
    if (nev > PH_MAX_EVENTS) nev = PH_MAX_EVENTS;
    for (uint32_t k = 0; k < nev; k++) {
        const PhEvent *e = &s->ev[b][k];
        int frame = e->frame < (uint32_t)n ? (int)e->frame : (n > 0 ? n - 1 : 0);
        if (e->kind == PH_EV_NOTE) {
            plug_note_audio(pi, frame, e->key, e->vel, e->on != 0);
        } else if (e->kind == PH_EV_PARAM) {
            int i = event_param_index(pi, e->param);
            if (i >= 0) plug_set_audio_at(pi, i, e->val, frame);
        }
    }

    plug_audio_enter();
    plug_process(pi, mix, n, (long)song_frame, beats, bpm, playing);
    plug_audio_leave();

    for (int i = 0; i < n; i++) {
        s->out[b][0][i] = mix[2 * i];
        s->out[b][1][i] = mix[2 * i + 1];
    }
    atomic_store_explicit(&s->seq_out, seq, memory_order_release);
    host_beat(s);
    publish_feedback(s, pi, restart_sent);
}

/* The parent normally names a POSIX shared-memory object.  A parent that cannot rely on a shared
 * /dev/shm (some sandboxes) may instead pass the decimal number of an inherited, already-sized fd
 * (protected.c's memfd path); a numeric string is never a valid shm name, so both forms are safe. */
static int host_open_shm(const char *name)
{
    char *end = NULL;
    errno = 0;
    long v = strtol(name, &end, 10);
    if (end && end != name && *end == 0 && errno == 0 && v >= 0 && v <= 0x7fffffff) return (int)v;
    return shm_open(name, O_RDWR, 0600);
}

/* Close every inherited descriptor above the three the parent passes (3/4/5, plus stdio).  A plugin
 * host must not keep the parent's files, sockets or eventfds open after the parent dies. */
static void host_close_inherited(void)
{
#if defined(SYS_close_range)
    if (syscall(SYS_close_range, 6U, ~0U, 0U) == 0) return;
#endif
    long max = sysconf(_SC_OPEN_MAX);
    if (max < 0 || max > 65536) max = 65536;
    for (int fd = 6; fd < max; fd++) close(fd);
}

int plug_host_run(const char *shm_name, int ctrl_fd, int wake_fd, pid_t parent_pid)
{
    /* Die with the parent, even if a plugin call is stuck and never looks at the control socket.
     * If it cannot be armed, fail the host rather than risk outliving the parent. */
    if (prctl(PR_SET_PDEATHSIG, SIGKILL) != 0) {
        host_error("arming the parent-death signal");
        _exit(1);
    }
    /* The parent may already have died before the signal was armed: the signal would not arrive. */
    if (parent_pid <= 0 || getppid() != parent_pid) _exit(1);
    host_close_inherited();

    /* A crashing plugin must not leave a core dump behind.  This is best-effort: a sandbox may not
     * allow lowering the limit, which is harmless here. */
    (void)setrlimit(RLIMIT_CORE, &(struct rlimit){0, 0});

    if (!shm_name || !shm_name[0] || ctrl_fd < 0) return -1;

    int shmfd = host_open_shm(shm_name);
    if (shmfd < 0) {
        host_error("opening the shared memory");
        return -1;
    }
    struct stat st;
    if (fstat(shmfd, &st) != 0 || st.st_size < (off_t)sizeof(PhShm)) {
        fprintf(stderr, "tinydaw plugin host: the shared memory is too small\n");
        close(shmfd);
        return -1;
    }
    PhShm *s = mmap(NULL, sizeof(PhShm), PROT_READ | PROT_WRITE, MAP_SHARED, shmfd, 0);
    close(shmfd);
    if (s == MAP_FAILED) {
        host_error("mapping the shared memory");
        return -1;
    }
    if (atomic_load_explicit(&s->magic, memory_order_acquire) != PH_MAGIC ||
        atomic_load_explicit(&s->version, memory_order_acquire) != PH_VERSION) {
        fprintf(stderr, "tinydaw plugin host: bad shared memory magic or version\n");
        munmap(s, sizeof(PhShm));
        return -1;
    }

    int fl = fcntl(ctrl_fd, F_GETFL, 0);
    if (fl < 0 || fcntl(ctrl_fd, F_SETFL, fl | O_NONBLOCK) < 0) {
        host_error("making the control socket non-blocking");
        munmap(s, sizeof(PhShm));
        return -1;
    }

    CtrlIn in;
    memset(&in, 0, sizeof in);
    OutQ out;
    memset(&out, 0, sizeof out);
    PlugInst *pi = NULL;
    uint32_t last_in = atomic_load_explicit(&s->seq_in, memory_order_acquire);
    int restart_sent = 0;
    int closed = 0;
    int rc = 0;

    host_beat(s);

    for (;;) {
        host_beat(s);

        int cr = ctrl_service(ctrl_fd, &in, s, &pi, &out, &closed, 0);
        if (cr == CTRL_FATAL || cr == CTRL_OPEN_FAILED) {
            outq_flush_wait(ctrl_fd, &out, s, 1000);
            rc = -1;
            break;
        }
        if (cr == CTRL_CLOSE || closed) {
            outq_flush(ctrl_fd, &out);
            rc = 0;
            break;
        }
        if (cr == CTRL_EOF) {
            rc = 0;
            break;
        }

        if (!pi) {
            /* no audio before OPEN: keep the sequence marker current */
            last_in = atomic_load_explicit(&s->seq_in, memory_order_acquire);
        } else {
            uint32_t cur = atomic_load_explicit(&s->seq_in, memory_order_acquire);
            while (last_in != cur) {
                uint32_t n = last_in + 1;
                /* If the parent ran far ahead, the oldest ring slots were overwritten.  Catch up at the
                 * newest slot that is still useful instead of replaying stale blocks forever. */
                if ((uint32_t)(cur - n) > (uint32_t)(PH_BUFS - 2)) n = cur - (PH_BUFS - 2);
                process_block(s, pi, n, &restart_sent);
                last_in = n;
            }
            /* callbacks, timers and plugin file descriptors, then anything they reported */
            plug_idle();
            publish_feedback(s, pi, &restart_sent);
        }

        if (atomic_load_explicit(&s->closed, memory_order_acquire)) {
            rc = 0;
            break;
        }
        if (outq_flush(ctrl_fd, &out) < 0) {
            rc = 0;                           /* the parent went away */
            break;
        }

        /* Wait briefly for control, keeping the heartbeat fresh.  This is also where the child
         * sleeps; replies are queued above, so no control write can block audio processing. */
        cr = ctrl_service(ctrl_fd, &in, s, &pi, &out, &closed, 0);
        if (cr == CTRL_FATAL || cr == CTRL_OPEN_FAILED) {
            outq_flush_wait(ctrl_fd, &out, s, 1000);
            rc = -1;
            break;
        }
        if (cr == CTRL_CLOSE || closed) {
            outq_flush(ctrl_fd, &out);
            rc = 0;
            break;
        }
        if (cr == CTRL_EOF) {
            rc = 0;
            break;
        }
        /* Sleep until an audio block or a control message; no 500 Hz idle polling. */
        struct pollfd pfd[2] = {{wake_fd, POLLIN, 0}, {ctrl_fd, POLLIN, 0}};
        if (poll(pfd, 2, 1000) > 0 && (pfd[0].revents & POLLIN)) {
            uint64_t n = 0;
            while (read(wake_fd, &n, sizeof n) > 0) {}
        }
        host_beat(s);
    }

    if (pi) plug_close(pi);
    atomic_store_explicit(&s->closed, 1, memory_order_release);
    ctrl_in_clear(&in);
    outq_free(&out);
    munmap(s, sizeof(PhShm));
    close(ctrl_fd);
    return rc;
}

#endif /* !_WIN32 */
