/* SPDX-License-Identifier: MIT */
/* tinydaw: parent side of crash-protected plugins.  A protected CLAP instance is a child process
 * running --plugin-host; audio and events cross a small shared-memory double ring and control
 * crosses a socketpair.  The audio callback only copies the previous completed block: it never
 * waits for the child. */
#include "plugin_impl.h"
#include "protected.h"
#include "compat.h"
#include "daw.h"

#ifndef _WIN32
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

typedef struct {
    int fd;                     /* parent's end of the control socketpair */
    pid_t pid;
    char shm_name[80];
    PhShm *shm;
    size_t shm_size;
    unsigned seq;
    unsigned long long hb_seen;
    double hb_time;
    int crashed, fade, underruns;
    int gui_was;
    long tail;
    unsigned char *state;       /* the last good state, for save while crashed and restart */
    size_t nstate;
    char error[200];
} Prot;

#define PROT_BLOCK 256           /* fx.c's block: one block of extra latency, reported to PDC */
#define PROT_TIMEOUT_MS 10000.0
#define PROT_HB_MS 2000.0

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

static int send_all(int fd, const void *p, size_t n)
{
    const unsigned char *b = p;
    while (n) {
        ssize_t k = send(fd, b, n, MSG_NOSIGNAL);
        if (k <= 0) return -1;
        b += k; n -= (size_t)k;
    }
    return 0;
}

static int recv_all(int fd, void *p, size_t n, double limit_ms)
{
    unsigned char *b = p;
    double end = now_ms() + limit_ms;
    while (n) {
        struct pollfd pf = {fd, POLLIN, 0};
        int left = (int)(end - now_ms());
        if (left <= 0 || poll(&pf, 1, left) <= 0) return -1;
        ssize_t k = read(fd, b, n);
        if (k <= 0) return -1;
        b += k; n -= (size_t)k;
    }
    return 0;
}

static int send_msg(int fd, uint32_t type, const void *p, uint32_t n)
{
    PhMsg m = {type, n};
    return send_all(fd, &m, sizeof m) == 0 && (!n || send_all(fd, p, n) == 0) ? 0 : -1;
}

/* control replies are small except state; caller frees *body */
static int recv_msg(int fd, uint32_t want, void **body, uint32_t *n, double limit_ms)
{
    PhMsg m;
    *body = NULL; *n = 0;
    if (recv_all(fd, &m, sizeof m, limit_ms) != 0 || m.type != want || m.len > (uint32_t)PLUG_STATE_MAX) return -1;
    if (m.len) {
        *body = malloc(m.len);
        if (!*body) return -1;
        if (recv_all(fd, *body, m.len, limit_ms) != 0) { free(*body); *body = NULL; return -1; }
    }
    *n = m.len;
    return 0;
}

static void prot_crash(Prot *p, const char *why)
{
    if (!p || p->crashed) return;
    p->crashed = 1;
    p->fade = 0;
    snprintf(p->error, sizeof p->error, "%s", why ? why : "plugin host stopped");
    if (p->pid > 0) {
        kill(p->pid, SIGKILL);
        waitpid(p->pid, NULL, 0);
        p->pid = -1;
    }
}

static void prot_cleanup(Prot *p)
{
    if (!p) return;
    if (p->pid > 0) { kill(p->pid, SIGKILL); waitpid(p->pid, NULL, 0); p->pid = -1; }
    if (p->fd >= 0) close(p->fd);
    p->fd = -1;
    if (p->shm && p->shm != MAP_FAILED) munmap(p->shm, p->shm_size);
    p->shm = NULL;
    p->shm_name[0] = 0;
    free(p->state);
    p->state = NULL;
    p->nstate = 0;
}

static int read_state(PlugInst *pi, Prot *p)
{
    (void)pi;
    if (send_msg(p->fd, PHM_STATE_GET, NULL, 0) != 0) return -1;
    void *b = NULL; uint32_t n = 0;
    if (recv_msg(p->fd, PHM_STATE_REPLY, &b, &n, PROT_TIMEOUT_MS) != 0 || n < sizeof(PhStateReply)) {
        free(b); return -1;
    }
    PhStateReply *r = b;
    if (r->status != 0 || r->n > PLUG_STATE_MAX || n != sizeof *r + r->n) { free(b); return -1; }
    unsigned char *copy = r->n ? malloc(r->n) : NULL;
    if (r->n && !copy) { free(b); return -1; }
    if (r->n) memcpy(copy, (unsigned char *)b + sizeof *r, r->n);
    free(p->state);
    p->state = copy;
    p->nstate = r->n;
    free(b);
    return 0;
}

static int spawn_host(PlugInst *pi, const PlugInfo *info, const void *state, size_t n, char *err, size_t errlen)
{
    Prot *p = pi->impl;
    if (!p) {
        p = calloc(1, sizeof *p); p->fd = -1;
        pi->impl = p;
    }
    /* a fresh shared block */
    p->shm_size = sizeof(PhShm);
    int fd = memfd_create("tinydaw-plugin-ph", MFD_CLOEXEC);   /* fds, not a path: portable inside the sandbox */
    if (fd < 0 || ftruncate(fd, (off_t)p->shm_size) != 0) {
        if (fd >= 0) close(fd);
        snprintf(err, errlen, "can't make the protected plugin's shared memory");
        return -1;
    }
    p->shm = mmap(NULL, p->shm_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p->shm == MAP_FAILED) {
        p->shm = NULL; close(fd);
        snprintf(err, errlen, "can't map the protected plugin's shared memory");
        return -1;
    }
    memset(p->shm, 0, p->shm_size);
    atomic_store(&p->shm->magic, PH_MAGIC);
    atomic_store(&p->shm->version, PH_VERSION);
    atomic_store(&p->shm->heartbeat, 0);

    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        snprintf(err, errlen, "can't make the protected plugin's control socket");
        return -1;
    }
    char exe[1100] = "";
    ssize_t k = readlink("/proc/self/exe", exe, sizeof exe - 1);
    exe[k > 0 ? k : 0] = 0;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fd, 4);
    posix_spawn_file_actions_adddup2(&fa, sv[1], 3);
    char *argv[] = {exe, "--plugin-host", "4", "3", NULL};
    pid_t pid = -1;
    int rc = posix_spawn(&pid, exe, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(sv[1]);
    close(fd);
    if (rc != 0) {
        close(sv[0]);
        snprintf(err, errlen, "can't start the protected plugin host");
        return -1;
    }
    p->fd = sv[0];
    p->pid = pid;
    p->seq = 0;
    p->hb_seen = 0;
    p->hb_time = now_ms();
    p->crashed = 0;

    size_t il = strlen(info->id);
    if (il > 127 || n > PLUG_STATE_MAX) {
        snprintf(err, errlen, "the plugin's identity or state is too large");
        return -1;
    }
    PhOpen o = {PH_MAGIC, pi->rate, (uint32_t)pi->offline, (uint32_t)il, (uint32_t)n};
    unsigned char *body = malloc(sizeof o + il + n);
    if (!body) { snprintf(err, errlen, "out of memory"); return -1; }
    memcpy(body, &o, sizeof o);
    memcpy(body + sizeof o, info->id, il);
    if (n) memcpy(body + sizeof o + il, state, n);
    int bad = send_msg(p->fd, PHM_OPEN, body, (uint32_t)(sizeof o + il + n));
    free(body);
    if (bad) { snprintf(err, errlen, "can't send the protected plugin's open message"); return -1; }

    void *rb = NULL; uint32_t rn = 0;
    if (recv_msg(p->fd, PHM_OPEN_REPLY, &rb, &rn, 30000.0) != 0 || rn < sizeof(PhOpenReply)) {
        free(rb);
        snprintf(err, errlen, "the protected plugin host didn't answer");
        return -1;
    }
    PhOpenReply *r = rb;
    if (r->magic != PH_MAGIC || r->status != 0) {
        snprintf(err, errlen, "%s", r->error[0] ? r->error : "the protected plugin wouldn't start");
        free(rb);
        return -1;
    }
    if (rn < sizeof *r + r->nparams * sizeof(PhParamWire) || r->nparams > 4096) {
        snprintf(err, errlen, "the protected plugin sent bad parameter data");
        free(rb);
        return -1;
    }
    if (plug_params_alloc(pi, (int)r->nparams) != 0) {
        snprintf(err, errlen, "out of memory");
        free(rb);
        return -1;
    }
    PhParamWire *pw = (PhParamWire *)((unsigned char *)rb + sizeof *r);
    for (uint32_t i = 0; i < r->nparams; i++) {
        snprintf(pi->pinfo[i].name, sizeof pi->pinfo[i].name, "%s", pw[i].name);
        pi->pinfo[i].min = pw[i].min; pi->pinfo[i].max = pw[i].max; pi->pinfo[i].def = pw[i].def;
        pi->pinfo[i].id = pw[i].id; pi->pinfo[i].stepped = (int)pw[i].stepped; pi->pinfo[i].hidden = (int)pw[i].hidden;
        pi->val[i] = pi->aval[i] = pw[i].current;
    }
    pi->in_ch = (int)r->in_ch; pi->out_ch = (int)r->out_ch; pi->instrument = (int)r->instrument;
    pi->latency = (int)r->latency + (pi->offline ? 0 : PROT_BLOCK);
    p->tail = (long)r->tail + (pi->offline ? 0 : PROT_BLOCK);
    pi->active = 1;
    if (p->shm) {
        atomic_store(&p->shm->latency, (int)r->latency);
        atomic_store(&p->shm->in_ch, pi->in_ch);
        atomic_store(&p->shm->out_ch, pi->out_ch);
        atomic_store(&p->shm->instrument, pi->instrument);
        atomic_store(&p->shm->has_gui, (int)r->has_gui);
    }
    free(rb);
    if (read_state(pi, p) != 0) {
        snprintf(err, errlen, "the protected plugin couldn't save its state");
        return -1;
    }
    return 0;
}
#endif /* !_WIN32 */

#ifndef _WIN32
static int prot_open(PlugInst *pi, const PlugInfo *info, const void *state, size_t n, char *err, size_t errlen)
{
    Prot *p = calloc(1, sizeof *p);
    p->fd = -1;
    pi->impl = p;
    if (spawn_host(pi, info, state, n, err, errlen) != 0) {
        prot_cleanup(p);
        free(p);
        pi->impl = NULL;
        return -1;
    }
    return 0;
}

static void prot_close(PlugInst *pi)
{
    Prot *p = pi->impl;
    if (!p) return;
    if (p->fd >= 0) send_msg(p->fd, PHM_CLOSE, NULL, 0);
    if (p->pid > 0) {
        for (int i = 0; i < 50; i++) {
            if (waitpid(p->pid, NULL, WNOHANG) == p->pid) { p->pid = -1; break; }
            struct timespec t = {0, 1000000}; nanosleep(&t, NULL);
        }
        if (p->pid > 0) { kill(p->pid, SIGKILL); waitpid(p->pid, NULL, 0); p->pid = -1; }
    }
    prot_cleanup(p);
    free(p);
    pi->impl = NULL;
}

static void prot_run(PlugInst *pi, int k, int n0, int n1, int first)
{
    Prot *p = pi->impl;
    if (!p || !p->shm) {
        for (int c = 0; c < 2; c++) for (int i = 0; i < k; i++) pi->out[c][i] = 0;
        return;
    }
    if (p->crashed) {
        float g = p->fade < 256 ? 1.0f - p->fade / 256.0f : 0.0f;
        for (int c = 0; c < 2; c++) for (int i = 0; i < k; i++) pi->out[c][i] *= g;
        p->fade += k;
        return;
    }
    unsigned N = ++p->seq, b = N % PH_BUFS;
    PhShm *s = p->shm;
    uint32_t ec = 0;
    for (int i = n0; i < n1 && ec < PH_MAX_EVENTS; i++) {
        PhEvent *e = &s->ev[b][ec++];
        e->frame = (uint32_t)(pi->notes[i].frame < 0 ? 0 : pi->notes[i].frame >= k ? k - 1 : pi->notes[i].frame);
        e->kind = PH_EV_NOTE; e->key = (uint16_t)pi->notes[i].key; e->on = (uint16_t)(pi->notes[i].on != 0);
        e->vel = pi->notes[i].vel; e->param = 0; e->val = 0;
    }
    if (first)
        for (int i = 0; i < pi->npend && ec < PH_MAX_EVENTS; i++) {
            PhEvent *e = &s->ev[b][ec++];
            e->frame = (uint32_t)(pi->pend[i].frame < 0 ? 0 : pi->pend[i].frame >= k ? k - 1 : pi->pend[i].frame);
            e->kind = PH_EV_PARAM; e->param = (uint32_t)pi->pend[i].param; e->val = pi->pend[i].v;
        }
    s->ev_n[b] = ec;
    for (int c = 0; c < 2; c++) {
        int src = c;
        if (pi->in_ch == 1 && c == 1) src = 0;
        for (int i = 0; i < k; i++) s->in[b][c][i] = pi->in[src][i];
    }
    s->frames = (uint32_t)k;
    s->bpm = pi->bpm;
    s->beats = pi->beats;
    s->song_frame = pi->song_frame;
    s->playing = pi->playing;
    atomic_store_explicit(&s->seq_in, N, memory_order_release);
    if (pi->offline) {
        double end = now_ms() + 30000.0;
        while (atomic_load_explicit(&s->seq_out, memory_order_acquire) < N) {
            if (p->pid > 0 && waitpid(p->pid, NULL, WNOHANG) == p->pid) {
                p->pid = -1; prot_crash(p, "plugin host crashed"); break;
            }
            unsigned long long hb = atomic_load_explicit(&s->heartbeat, memory_order_acquire);
            if (hb != p->hb_seen) { p->hb_seen = hb; p->hb_time = now_ms(); }
            if (now_ms() - p->hb_time > PROT_HB_MS) { prot_crash(p, "plugin host stopped responding"); break; }
            if (now_ms() > end) { prot_crash(p, "the plugin host didn't finish an offline block"); break; }
            struct timespec t = {0, 100000}; nanosleep(&t, NULL);
        }
        if (p->crashed) {
            for (int c = 0; c < 2; c++) for (int i = 0; i < k; i++) pi->out[c][i] = 0;
            return;
        }
        for (int c = 0; c < 2; c++) for (int i = 0; i < k; i++) pi->out[c][i] = s->out[b][c][i];
    } else {
        unsigned prev = (N - 1) % PH_BUFS;
        if (N > 1 && atomic_load_explicit(&s->seq_out, memory_order_acquire) >= N - 1) {
            for (int c = 0; c < 2; c++) for (int i = 0; i < k; i++) pi->out[c][i] = s->out[prev][c][i];
        } else {
            p->underruns++;
            for (int c = 0; c < 2; c++) for (int i = 0; i < k; i++) pi->out[c][i] = 0;
        }
    }
}

static unsigned char *prot_save(PlugInst *pi, size_t *n)
{
    *n = 0;
    Prot *p = pi->impl;
    if (!p) return NULL;
    if (!p->crashed && read_state(pi, p) != 0) prot_crash(p, "the plugin host stopped while saving");
    if (!p->state) return NULL;
    unsigned char *copy = malloc(p->nstate ? p->nstate : 1);
    if (copy && p->nstate) memcpy(copy, p->state, p->nstate);
    *n = p->nstate;
    return copy;
}

static int prot_set_state(PlugInst *pi, const void *data, size_t n, char *err, size_t errlen)
{
    Prot *p = pi->impl;
    if (!p || p->crashed) { snprintf(err, errlen, "the plugin is offline"); return -1; }
    if (n > PLUG_STATE_MAX) { snprintf(err, errlen, "state is too large"); return -1; }
    uint32_t len = (uint32_t)(sizeof(PhStateReply) + n);
    PhStateReply h = {0, (uint32_t)n};
    unsigned char *body = malloc(len);
    if (!body) { snprintf(err, errlen, "out of memory"); return -1; }
    memcpy(body, &h, sizeof h); if (n) memcpy(body + sizeof h, data, n);
    int bad = send_msg(p->fd, PHM_STATE_SET, body, len);
    free(body);
    if (bad) { snprintf(err, errlen, "the plugin host stopped"); return -1; }
    void *rb = NULL; uint32_t rn = 0;
    if (recv_msg(p->fd, PHM_STATE_REPLY, &rb, &rn, PROT_TIMEOUT_MS) != 0 || rn < sizeof(PhStateReply)) {
        free(rb); prot_crash(p, "plugin host stopped while loading state");
        snprintf(err, errlen, "the plugin host didn't answer"); return -1;
    }
    PhStateReply *r = rb;
    int ok = r->status == 0;
    if (!ok) snprintf(err, errlen, "the plugin rejected its state");
    free(rb);
    if (ok && read_state(pi, p) == 0) { /* remember the good state */ }
    return ok ? 0 : -1;
}

static int prot_value_text(const PlugInst *pi, int i, double v, char *buf, size_t n)
{
    (void)pi; (void)i;
    snprintf(buf, n, "%.2f", v);
    return 1;
}

static void prot_idle(PlugInst *pi)
{
    Prot *p = pi->impl;
    if (!p) return;
    if (p->pid > 0) {
        int st;
        pid_t w = waitpid(p->pid, &st, WNOHANG);
        if (w == p->pid) {
            p->pid = -1;
            prot_crash(p, WIFSIGNALED(st) ? "plugin host crashed" : "plugin host exited");
        }
    }
    if (!p->crashed && p->shm) {
        unsigned long long hb = atomic_load_explicit(&p->shm->heartbeat, memory_order_acquire);
        if (hb != p->hb_seen) { p->hb_seen = hb; p->hb_time = now_ms(); }
        if (now_ms() - p->hb_time > PROT_HB_MS) prot_crash(p, "plugin host stopped responding");
        unsigned head = atomic_load_explicit(&p->shm->fb_head, memory_order_acquire);
        unsigned tail = atomic_load_explicit(&p->shm->fb_tail, memory_order_acquire);
        while (tail != head) {
            PhEvent *e = &p->shm->fb[tail % PH_MAX_FEEDBACK];
            if (e->kind == PH_EV_PARAM) {
                int k = plug_param_index(pi, e->param);
                if (k >= 0) pi->val[k] = e->val;   /* the interface's copy; the audio thread has its own */
            } else if (e->kind == PH_EV_RESTART) atomic_store(&pi->want_restart, 1);
            tail++;
        }
        atomic_store_explicit(&p->shm->fb_tail, tail, memory_order_release);
    }
}

static void prot_stop(PlugInst *pi) { (void)pi; }

static int prot_gui_open(PlugInst *pi, uintptr_t parent, int *w, int *h);
static int prot_restart(PlugInst *pi)
{
    Prot *p = pi->impl;
    if (!p) return 0;
    int np = pi->np;
    double *vals = calloc((size_t)(np > 0 ? np : 1), sizeof *vals);
    if (vals) for (int i = 0; i < np; i++) vals[i] = pi->val[i];
    if (p->pid > 0) { kill(p->pid, SIGKILL); waitpid(p->pid, NULL, 0); p->pid = -1; }
    if (p->fd >= 0) { close(p->fd); p->fd = -1; }
    if (p->shm && p->shm != MAP_FAILED) { munmap(p->shm, p->shm_size); p->shm = NULL; }
    p->shm_name[0] = 0;
    p->crashed = 0; p->fade = 0; p->seq = 0;
    PlugInfo info;
    memset(&info, 0, sizeof info);
    snprintf(info.id, sizeof info.id, "%s", pi->id);
    int idx = plug_find(pi->id);
    if (idx >= 0) info = *plug_info(idx);
    char err[200] = "";
    if (spawn_host(pi, &info, p->state, p->nstate, err, sizeof err) != 0) {
        prot_crash(p, err);
        free(vals);
        return 0;
    }
    for (int i = 0; i < np && i < pi->np; i++) pi->val[i] = pi->aval[i] = vals ? vals[i] : pi->val[i];
    pi->npend = 0;
    for (int i = 0; i < pi->np && pi->npend < PLUG_MAX_PEND; i++)
        pi->pend[pi->npend++] = (PlugPend){i, pi->val[i], 0};
    free(vals);
    if (p->gui_was) {
        int w = 0, h = 0;
        prot_gui_open(pi, 0, &w, &h);
    }
    return 1;
}

static void prot_flush(PlugInst *pi) { (void)pi; }

static long prot_tail(PlugInst *pi)
{
    Prot *p = pi->impl;
    if (!p || !p->shm) return 0;
    return p->tail;
}

static int prot_gui_open(PlugInst *pi, uintptr_t parent, int *w, int *h)
{
    (void)parent;
    Prot *p = pi->impl;
    *w = *h = 0;
    if (!p || p->crashed) return 0;
    if (send_msg(p->fd, PHM_GUI_OPEN, NULL, 0) != 0) { prot_crash(p, "plugin host stopped"); return 0; }
    void *rb = NULL; uint32_t rn = 0;
    if (recv_msg(p->fd, PHM_GUI_REPLY, &rb, &rn, 3000.0) != 0 || rn < sizeof(PhGuiReply)) {
        free(rb); prot_crash(p, "plugin window didn't open"); return 0;
    }
    PhGuiReply *r = rb;
    int ok = r->status != 0;
    if (ok) { *w = (int)r->w; *h = (int)r->h; p->gui_was = 1; }
    free(rb);
    if (!ok) prot_crash(p, "plugin window didn't open");
    return ok;
}

static void prot_gui_close(PlugInst *pi)
{
    Prot *p = pi->impl;
    if (!p) return;
    p->gui_was = 0;
    if (!p->crashed && p->fd >= 0) send_msg(p->fd, PHM_GUI_CLOSE, NULL, 0);
}
static int prot_gui_resizable(PlugInst *pi) { (void)pi; return 0; }
static void prot_gui_set_size(PlugInst *pi, int *w, int *h) { (void)pi; (void)w; (void)h; }
static int prot_has_gui(PlugInst *pi)
{
    Prot *p = pi->impl;
    if (!p || !p->shm || p->crashed) return 0;
    return atomic_load(&p->shm->has_gui) ? 2 : 0;   /* 2: a window of its own, in the child */
}

const PlugOps PLUG_PROTECTED_OPS = {.open = prot_open, .close = prot_close, .run = prot_run, .save = prot_save,
                                    .set_state = prot_set_state, .value_text = prot_value_text, .idle = prot_idle,
                                    .stop = prot_stop, .restart = prot_restart, .flush = prot_flush, .tail = prot_tail,
                                    .gui_open = prot_gui_open, .gui_close = prot_gui_close, .gui_resizable = prot_gui_resizable,
                                    .gui_set_size = prot_gui_set_size, .has_gui = prot_has_gui};
#endif /* !_WIN32 */

#ifdef _WIN32
const PlugOps PLUG_PROTECTED_OPS;
#endif

int plug_protected_supported(void)
{
#ifdef _WIN32
    return 0;
#else
    return 1;
#endif
}

int plug_is_protected(const PlugInst *pi)
{
    return pi && pi->ops == &PLUG_PROTECTED_OPS;
}

int plug_crashed(const PlugInst *pi)
{
#ifndef _WIN32
    Prot *p = pi ? pi->impl : NULL;
    return p && p->crashed;
#else
    (void)pi; return 0;
#endif
}

int plug_underruns(const PlugInst *pi)
{
#ifndef _WIN32
    Prot *p = pi ? pi->impl : NULL;
    return p ? p->underruns : 0;
#else
    (void)pi; return 0;
#endif
}

const char *plug_crash_text(const PlugInst *pi)
{
#ifndef _WIN32
    Prot *p = pi ? pi->impl : NULL;
    return p && p->crashed ? p->error : "";
#else
    (void)pi; return "";
#endif
}

void plug_request_restart(PlugInst *pi)
{
    if (pi) atomic_store(&pi->want_restart, 1);
}
