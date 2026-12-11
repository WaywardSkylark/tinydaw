/* SPDX-License-Identifier: MIT */
/* tinydaw: child side of the crash-protected plugin bridge (POSIX and Windows).  One process per protected
 * plugin instance; the parent starts this program as
 * `tinydaw --plugin-host SHM CTRL_FD WAKE_FD PARENT_PID`.
 *
 * Protocol (see protected.h):
 *   - audio crosses a shared PhShm.  The parent writes block N into in[N % PH_BUFS], fills frames,
 *     transport and ev[N % PH_BUFS], then publishes seq_in = N with release ordering and wakes the
 *     audio thread through wake_fd.  The audio thread processes the block, writes out[N % PH_BUFS],
 *     and publishes seq_out = N.  It owns seq_out and audio_beat (CLOCK_MONOTONIC milliseconds);
 *     main owns main_beat (and the old heartbeat field); the parent owns seq_in, frames, transport
 *     and the "closed" flag's meaning.
 *   - control crosses ctrl_fd as an 8-byte PhMsg header followed by len bytes.  OPEN carries a
 *     PhOpen, the id, the file path and the state (each length-prefixed).  OPEN_REPLY is a
 *     PhOpenReply followed by nparams PhParamWire records.  STATE_GET/STATE_SET use a PhStateReply
 *     header; STATE_REPLY is that header followed by its n state bytes.  GUI_REPLY is a PhGuiReply
 *     (status != 0 means the window opened).  GUI_CLOSED is unsolicited: the user closed the child's
 *     own window from its title bar, so the parent must not treat it as an ordered reply.  PING is
 *     answered with PONG.  CLOSE closes the plugin, marks the shm closed and exits 0.
 *   - PH_EV_NOTE has key, vel, on and frame.  PH_EV_PARAM carries the plugin parameter index in
 *     param and the value in val.  Parameter changes the plugin makes itself are fed back with param
 *     set to the plugin's own parameter id, which is what protected.c maps back to its index.
 *
 * After a successful OPEN the child has two OS threads.  The main/control thread owns control
 * messages, plug_idle's callbacks/timers/fds, GUI, state and open metadata.  The audio thread owns
 * process_block and feedback, and is the only thread that calls stop_processing.  It starts after
 * OPEN (never before) and waits on wake_fd, so no side is a 500 Hz poller.  CLOSE/EOF stops and
 * joins it before main deactivates and destroys the plugin.
 *
 * The first argument is normally a POSIX shared-memory name.  A parent that cannot rely on a shared
 * /dev/shm may instead pass a decimal inherited fd (protected.c's memfd path); both are accepted.
 * On Windows it is always the decimal value of the inherited file-mapping HANDLE, and ctrl_fd and
 * wake_fd are the inherited named-pipe and event HANDLEs.
 *
 * Everything in the audio path is preallocated or on the stack.  Control replies are queued and sent
 * with MSG_DONTWAIT, so a parent that stops reading can never block audio processing.  Control input
 * is read incrementally without waiting for a partial message.  Errors go to stderr; this file never
 * writes to stdout and never touches SDL.
 *
 * PhShm, protocol and every handler below are shared.  The per-OS blocks near the top supply only
 * the process lifetime rules, shared-memory attachment, audio-thread setup and the few genuinely
 * OS-specific I/O operations; prot_platform supplies the rest of the OS layer. */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif

#include "protected.h"
#include "prot_platform.h"
#include "plugin_impl.h"
#include "compat.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL.h>

#ifdef _WIN32
#include <windows.h>
#include <wchar.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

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

/* Both OS layers report the same monotonic millisecond clock. */
static unsigned long long host_now_ms(void)
{
    return (unsigned long long)pp_now_ms();
}

/* ---- the per-OS pieces: lifetime, shm attachment, GUI capability, thread setup, write wait ---- */

#ifdef _WIN32

static HANDLE host_parent;

static int host_platform_start(pid_t parent_pid)
{
    /* A plugin crash must not pop up a Windows error dialog or wait for a debugger; die at once and
     * let the Job object/parent notice. */
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);

    /* The job object is the real parent-death guarantee; this handle is a second check for the
     * ordinary loop, so the host also leaves promptly when the editor exits cleanly. */
    host_parent = OpenProcess(SYNCHRONIZE, FALSE, (DWORD)parent_pid);
    return 0;
}

static int host_parent_gone(void)
{
    return host_parent && WaitForSingleObject(host_parent, 0) == WAIT_OBJECT_0;
}

static void host_platform_stop(void)
{
    if (host_parent) CloseHandle(host_parent);
    host_parent = NULL;
}

static int host_attach_shm(const char *shm_name, PhShm **sp)
{
    char *end = NULL;
    errno = 0;
    unsigned long long hv = strtoull(shm_name, &end, 10);
    if (end == shm_name || *end != 0 || errno != 0 || hv == 0 || hv == (unsigned long long)(intptr_t)-1)
        return -1;
    intptr_t shm_handle = (intptr_t)hv;

    if (pp_shm_attach(shm_handle, sizeof(PhShm), (void **)sp) != 0) {
        host_error("mapping the shared memory");
        pp_shm_drop(shm_handle);
        return -1;
    }
    pp_shm_drop(shm_handle);             /* the mapping keeps the object alive */
    return 0;
}

static int host_has_gui(PlugInst *pi)
{
    /* This child owns a top-level Win32 window and pumps its messages on the control thread, so it
     * can host the plugin's own editor exactly like the POSIX child hosts a floating X11 one. */
    return plug_has_gui(pi);
}

static void host_audio_thread_setup(void)
{
    (void)SDL_SetThreadPriority(SDL_THREAD_PRIORITY_TIME_CRITICAL);
}

static int host_ctrl_wait_write(pp_fd fd, int ms)
{
    /* A non-blocking named pipe has no writability wait; the retry loop paces itself. */
    return pp_ctrl_wait(fd, ms);
}

#else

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

/* Die with the parent, even if a plugin call is stuck and never looks at the control socket.  The
 * parent may already have died before the signal was armed, so check getppid() immediately too. */
static int host_platform_start(pid_t parent_pid)
{
    if (prctl(PR_SET_PDEATHSIG, SIGKILL) != 0) {
        host_error("arming the parent-death signal");
        _exit(1);
    }
    if (parent_pid <= 0 || getppid() != parent_pid) _exit(1);

    host_close_inherited();

    /* A crashing plugin must not leave a core dump behind.  This is best-effort: a sandbox may not
     * allow lowering the limit, which is harmless here. */
    (void)setrlimit(RLIMIT_CORE, &(struct rlimit){0, 0});
    return 0;
}

static int host_parent_gone(void) { return 0; }

static void host_platform_stop(void) {}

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

static int host_attach_shm(const char *shm_name, PhShm **sp)
{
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
    if (pp_shm_attach(shmfd, sizeof(PhShm), (void **)sp) != 0) {
        host_error("mapping the shared memory");
        close(shmfd);
        return -1;
    }
    close(shmfd);
    return 0;
}

static int host_has_gui(PlugInst *pi) { return plug_has_gui(pi); }

static void host_audio_thread_setup(void)
{
    /* SDL gives tinydaw's own SDL audio callback a high priority.  Ask for the same for this thread;
     * both calls are best effort and a refusal is harmless.  The fallback matches the nice -15 that
     * SDL's audio thread gets here when the scheduler route is unavailable. */
    (void)pthread_setname_np(pthread_self(), "tinydaw-plugin");
    if (SDL_SetThreadPriority(SDL_THREAD_PRIORITY_TIME_CRITICAL) != 0)
        (void)setpriority(PRIO_PROCESS, 0, -15);
}

static int host_ctrl_wait_write(pp_fd fd, int ms)
{
    struct pollfd pf = {fd, POLLOUT, 0};
    int pr;
    do pr = poll(&pf, 1, ms);
    while (pr < 0 && errno == EINTR);
    return pr > 0 ? 1 : (pr == 0 ? 0 : -1);
}

#endif /* _WIN32 */

/* The control/GUI/timer thread beats even while no audio arrives.  heartbeat is the pre-split field,
 * kept fresh for a parent that still watches it; main_beat is the field the parent uses for this role. */
static void host_beat_main(PhShm *s)
{
    unsigned long long now = host_now_ms();
    atomic_store_explicit(&s->main_beat, now, memory_order_relaxed);
    atomic_store_explicit(&s->heartbeat, now, memory_order_relaxed);
}

/* The audio thread's beat: one store per block, and one whenever its wake wait times out. */
static void host_beat_audio(PhShm *s)
{
    atomic_store_explicit(&s->audio_beat, host_now_ms(), memory_order_relaxed);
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

/* 1 = everything went out, 0 = the pipe is full (try later), -1 = the parent is gone */
static int outq_flush(pp_fd fd, OutQ *q)
{
    while (q->head) {
        OutMsg *m = q->head;
        long k = pp_ctrl_write(fd, m->buf + m->off, m->len - m->off);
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
static void outq_flush_wait(pp_fd fd, OutQ *q, PhShm *s, int ms)
{
    for (int spent = 0; q->head && spent < ms; spent += 10) {
        if (outq_flush(fd, q) != 0) break;
        (void)host_ctrl_wait_write(fd, 10);
        host_beat_main(s);
    }
}

/* ---- the plugin's window on Windows: a top-level window this child owns and pumps ---- */

#ifdef _WIN32

#define HOST_GUI_CLASS L"tinydaw-plugin-host-gui"

/* One host process has one plugin, so one window.  out is the control queue the title-bar close
 * announces itself on; it lives in plug_host_run for as long as the window can. */
typedef struct {
    HWND hwnd;
    PlugInst *pi;
    OutQ *out;
    int destroying;
    int sizing;                 /* inside our own SetWindowPos: do not re-enter the plugin's size path */
} HostGui;

static HostGui host_gui;
static PhShm *host_gui_shm;        /* for the heartbeat timer below */
static int host_gui_class_registered;

static LRESULT CALLBACK host_gui_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);

static int host_gui_register_class(void)
{
    if (host_gui_class_registered) return 1;
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = host_gui_wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = HOST_GUI_CLASS;
    ATOM a = RegisterClassExW(&wc);
    if (!a && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return 0;
    host_gui_class_registered = 1;
    return 1;
}

/* Destroy the plugin's view first (it may still use the HWND), then the window.  A title-bar close
 * queues an unsolicited GUI_CLOSED so the parent clears gui_was and does not reopen it on restart;
 * a close the parent asked for must not send one back. */
static void host_gui_destroy(int notify)
{
    if (host_gui.destroying) return;
    HWND hwnd = host_gui.hwnd;
    PlugInst *pi = host_gui.pi;
    OutQ *out = host_gui.out;
    if (!hwnd) {
        if (pi && plug_gui_is_open(pi)) plug_gui_close(pi);
        return;
    }
    host_gui.destroying = 1;
    host_gui.hwnd = NULL;
    host_gui.pi = NULL;
    host_gui.out = NULL;
    if (pi) plug_gui_close(pi);
    DestroyWindow(hwnd);
    host_gui.destroying = 0;
    if (notify && out) (void)outq_push(out, PHM_GUI_CLOSED, NULL, 0);
}

/* Make the client area w x h: the plugin draws in the client, the frame is ours. */
static void host_gui_resize_client(int w, int h)
{
    if (!host_gui.hwnd || w <= 0 || h <= 0) return;
    RECT r = {0, 0, w, h};
    DWORD style = (DWORD)GetWindowLongPtrW(host_gui.hwnd, GWL_STYLE);
    DWORD ex = (DWORD)GetWindowLongPtrW(host_gui.hwnd, GWL_EXSTYLE);
    AdjustWindowRectEx(&r, style, FALSE, ex);
    SetWindowPos(host_gui.hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static LRESULT CALLBACK host_gui_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_TIMER:
        /* Dragging or sizing the window runs a modal loop inside DefWindowProc, so the host loop
         * stops; timers still arrive there.  Keep the heartbeat going or the parent calls it a hang. */
        if (host_gui_shm) host_beat_main(host_gui_shm);
        return 0;
    case WM_CLOSE:
        host_gui_destroy(1);        /* the title bar (or the plugin asking us to close) */
        return 0;
    case WM_SIZE:
        /* The user resized our frame: let the plugin fit its editor to the new client area. */
        if (wp != SIZE_MINIMIZED && !host_gui.sizing && host_gui.pi) {
            int w = LOWORD(lp), h = HIWORD(lp), w0 = w, h0 = h;
            host_gui.sizing = 1;
            plug_gui_set_size(host_gui.pi, &w, &h);
            if (w > 0 && h > 0 && (w != w0 || h != h0)) host_gui_resize_client(w, h);
            host_gui.sizing = 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

static int host_gui_show(PlugInst *pi, OutQ *out, int *w, int *h)
{
    *w = *h = 0;
    if (!pi) return 0;
    if (host_gui.hwnd) {
        /* An open request for the already-open window: answer with its size instead of making a
         * second window or tearing the first one down. */
        if (host_gui.pi != pi) return 0;
        RECT r;
        if (!GetClientRect(host_gui.hwnd, &r)) return 0;
        *w = r.right;
        *h = r.bottom;
        return 1;
    }
    if (!host_gui_register_class()) return 0;

    DWORD style = WS_OVERLAPPEDWINDOW;
    RECT frame = {0, 0, 400, 300};
    AdjustWindowRectEx(&frame, style, FALSE, 0);

    /* The manifest makes the ANSI APIs UTF-8, but the title still goes through the wide API so a
     * non-ASCII plugin id never depends on the code page. */
    wchar_t title[192];
    if (!MultiByteToWideChar(CP_UTF8, 0, pi->id, -1, title, (int)(sizeof title / sizeof title[0])) || !title[0])
        wcscpy(title, L"tinydaw plugin");

    HWND hwnd = CreateWindowExW(0, HOST_GUI_CLASS, title, style, CW_USEDEFAULT, CW_USEDEFAULT,
                                frame.right - frame.left, frame.bottom - frame.top,
                                NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (!hwnd) return 0;

    host_gui.hwnd = hwnd;
    host_gui.pi = pi;
    host_gui.out = out;
    host_gui.destroying = 0;

    if (!plug_gui_open(pi, (uintptr_t)hwnd, w, h)) {
        host_gui.hwnd = NULL;
        host_gui.pi = NULL;
        host_gui.out = NULL;
        DestroyWindow(hwnd);
        return 0;
    }

    /* Only give the frame a sizing border when the plugin can follow a resize. */
    DWORD style2 = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE);
    if (!plug_gui_resizable(pi)) style2 &= ~(DWORD)(WS_THICKFRAME | WS_MAXIMIZEBOX);
    SetWindowLongPtrW(hwnd, GWL_STYLE, (LONG_PTR)style2);

    RECT client = {0, 0, *w > 0 ? *w : 400, *h > 0 ? *h : 300};
    DWORD ex = (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    AdjustWindowRectEx(&client, style2, FALSE, ex);
    SetWindowPos(hwnd, NULL, 0, 0, client.right - client.left, client.bottom - client.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    SetTimer(hwnd, 1, 200, NULL);       /* destroyed with the window */
    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);
    if (*w <= 0) *w = 400;
    if (*h <= 0) *h = 300;
    return 1;
}

static void host_gui_hide(PlugInst *pi, int notify, OutQ *out)
{
    (void)out;                      /* the open window already remembers its control queue */
    if (host_gui.hwnd) host_gui_destroy(notify);
    else if (pi && plug_gui_is_open(pi)) plug_gui_close(pi);
}

/* Never blocks: one PeekMessage pass for every window this child's control thread owns.  Called from
 * the host loop only, never from the audio thread. */
static void host_gui_pump(void)
{
    if (!host_gui.hwnd) return;
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

/* The control wait must stay short enough that an open window still feels live; with no window the
 * old 50 ms idle cadence is enough. */
static int host_gui_wait_ms(void) { return host_gui.hwnd ? 10 : 50; }

/* A plugin asked for a new editor size (e.g. a scale change): apply it and let WM_SIZE tell it. */
static void host_gui_apply_resize(PlugInst *pi)
{
    int w = 0, h = 0;
    if (host_gui.hwnd && pi && plug_gui_take_resize(pi, &w, &h)) host_gui_resize_client(w, h);
}

#else

static int host_gui_show(PlugInst *pi, OutQ *out, int *w, int *h)
{
    (void)out;
    return plug_gui_open(pi, 0, w, h);
}

static void host_gui_hide(PlugInst *pi, int notify, OutQ *out)
{
    (void)notify;
    (void)out;
    plug_gui_close(pi);
}

static void host_gui_pump(void) {}
static int host_gui_wait_ms(void) { return 50; }
static void host_gui_apply_resize(PlugInst *pi) { (void)pi; }

#endif /* _WIN32 */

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
            r.has_gui = host_has_gui(pi) ? 1u : 0u;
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

static int handle_open(PhShm *s, PlugInst **pip, OutQ *out, const unsigned char *body, size_t len,
                       uint32_t *open_seq)
{
    PhOpen o;
    *open_seq = 0;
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

    host_beat_main(s);
    char err[200] = "";
    PlugInst *pi = plug_open_at(path, (int)o.format, (int)o.index, id, o.rate, state, o.state_len,
                                o.offline != 0, err, sizeof err);
    host_beat_main(s);
    if (!pi) {
        queue_open_reply(out, NULL, err, NULL);
        return CTRL_OPEN_FAILED;
    }

    /* Blocks the parent publishes after it gets OPEN_REPLY have seq_in above this.  Anything already
     * published while the open was in flight cannot expect processing (no reply existed yet), so the
     * audio thread starts from here rather than replaying stale slots. */
    *open_seq = atomic_load_explicit(&s->seq_in, memory_order_acquire);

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
    host_beat_main(s);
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
    if (pi && host_has_gui(pi)) {
        int w = 0, h = 0;
        if (host_gui_show(pi, out, &w, &h)) {
            r.status = 1;                    /* protected.c treats nonzero as success */
            r.w = (uint32_t)(w < 0 ? 0 : w);
            r.h = (uint32_t)(h < 0 ? 0 : h);
        }
    }
    int bad = outq_push(out, PHM_GUI_REPLY, &r, sizeof r);
    return bad == 0 ? CTRL_CONTINUE : CTRL_FATAL;
}

static int handle_control(PhShm *s, PlugInst **pip, OutQ *out, uint32_t type, const unsigned char *body,
                          size_t len, uint32_t *open_seq)
{
    switch (type) {
    case PHM_OPEN: {
        /* Main only, and the one call that can take as long as the plugin likes to load. */
        atomic_store_explicit(&s->main_busy, 1, memory_order_release);
        int r = handle_open(s, pip, out, body, len, open_seq);
        atomic_store_explicit(&s->main_busy, 0, memory_order_release);
        return r;
    }
    case PHM_CLOSE:
        /* The audio thread may be in process_block: mark the close and let the main loop stop and join
         * it before plug_close (which would otherwise deactivate under the audio thread's feet). */
        atomic_store_explicit(&s->closed, 1, memory_order_release);
        outq_push(out, PHM_CLOSE, NULL, 0);
        return CTRL_CLOSE;
    case PHM_STATE_GET: {
        atomic_store_explicit(&s->main_busy, 1, memory_order_release);
        int r = handle_state_get(s, *pip, out);
        atomic_store_explicit(&s->main_busy, 0, memory_order_release);
        return r;
    }
    case PHM_STATE_SET: {
        atomic_store_explicit(&s->main_busy, 1, memory_order_release);
        int r = handle_state_set(*pip, out, body, len);
        atomic_store_explicit(&s->main_busy, 0, memory_order_release);
        return r;
    }
    case PHM_GUI_OPEN: {
        atomic_store_explicit(&s->main_busy, 1, memory_order_release);
        int r = handle_gui_open(*pip, out);
        atomic_store_explicit(&s->main_busy, 0, memory_order_release);
        return r;
    }
    case PHM_GUI_CLOSE:
        /* The parent asked: tear down the same window, but do not answer with GUI_CLOSED. */
        if (*pip) host_gui_hide(*pip, 0, out);
        return CTRL_CONTINUE;
    case PHM_PING:
        return outq_push(out, PHM_PONG, NULL, 0) == 0 ? CTRL_CONTINUE : CTRL_FATAL;
    case PHM_PONG:
        return CTRL_CONTINUE;
    case PHM_OPEN_REPLY:
    case PHM_STATE_REPLY:
    case PHM_GUI_REPLY:
    case PHM_GUI_CLOSED:
        return CTRL_CONTINUE;                /* reply types are ours to send, not to receive */
    default:
        return CTRL_CONTINUE;
    }
}

/* Read control messages without ever waiting on a partial one.  A message body may be up to 64 MiB,
 * so it can be completed over several calls while audio blocks are processed in between. */
static int ctrl_service(pp_fd fd, CtrlIn *in, PhShm *s, PlugInst **pip, OutQ *out, int *closed, int timeout_ms,
                        uint32_t *open_seq)
{
    if (timeout_ms > 0) {
        int pr = pp_ctrl_wait(fd, timeout_ms);
        if (pr == 0) return CTRL_CONTINUE;
        if (pr < 0) return CTRL_FATAL;
    }

    for (;;) {
        if (!in->have_hdr) {
            long k = pp_ctrl_read(fd, (unsigned char *)&in->hdr + in->hdr_got, sizeof in->hdr - in->hdr_got);
            if (k < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) return CTRL_CONTINUE;
                host_error("reading the control channel");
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
            long k = pp_ctrl_read(fd, in->body + in->body_got, in->body_len - in->body_got);
            if (k < 0) {
                if (errno == EINTR) continue;
                if (errno == EAGAIN || errno == EWOULDBLOCK) return CTRL_CONTINUE;
                host_error("reading the control channel");
                return CTRL_FATAL;
            }
            if (k == 0) return CTRL_EOF;
            in->body_got += (size_t)k;
            if (in->body_got < in->body_len) continue;
        }

        int rc = handle_control(s, pip, out, in->hdr.type, in->body, in->body_len, open_seq);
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
    host_beat_audio(s);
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
    host_beat_audio(s);
    publish_feedback(s, pi, restart_sent);
}

/* plug_idle() also drains the single-consumer to_ui queue.  That queue's consumer is the audio thread
 * now: publish_feedback is the only place that turns a plugin's own parameter reports into PH_EV_PARAM.
 * Two consumers would drop reports and corrupt head/tail, so main runs only the per-instance idle work
 * (on_main_thread callback, timers and plugin file descriptors) through plug_idle_main. */

/* ---- the audio thread: pp_thread_create/join and pp_wake_wait are the OS layer ---- */

typedef struct {
    PhShm *s;
    PlugInst *pi;
    pp_fd wake_fd;
    pp_thread thread;
    atomic_int stop;            /* main asks it to finish */
    atomic_int failed;          /* it couldn't wait for blocks: main tears the host down */
    uint32_t start_seq;         /* seq_in when OPEN succeeded; later blocks are ours */
    int restart_sent;
} Audio;

static void audio_main(void *arg)
{
    Audio *a = arg;
    PhShm *s = a->s;
    PlugInst *pi = a->pi;
    uint32_t last_in = a->start_seq;

    host_audio_thread_setup();

    host_beat_audio(s);
    for (;;) {
        if (atomic_load_explicit(&a->stop, memory_order_acquire)) break;

        /* A block wakes us; the timeout keeps audio_beat fresh while the timeline is stopped and makes
         * the stop flag visible without a second fd. */
        int w = pp_wake_wait(a->wake_fd, 100);
        if (w < 0) {
            atomic_store_explicit(&a->failed, 1, memory_order_release);
            break;
        }
        host_beat_audio(s);
        if (atomic_load_explicit(&a->stop, memory_order_acquire)) break;

        uint32_t cur = atomic_load_explicit(&s->seq_in, memory_order_acquire);
        while (last_in != cur) {
            uint32_t n = last_in + 1;
            /* If the parent ran far ahead, the oldest ring slots were overwritten.  Catch up at the
             * newest slot that is still useful instead of replaying stale blocks forever. */
            if ((uint32_t)(cur - n) > (uint32_t)(PH_BUFS - 2)) n = cur - (PH_BUFS - 2);
            process_block(s, pi, n, &a->restart_sent);
            last_in = n;
            host_beat_audio(s);
            if (atomic_load_explicit(&a->stop, memory_order_acquire)) break;
            cur = atomic_load_explicit(&s->seq_in, memory_order_acquire);
        }
    }

    /* CLAP's stop_processing belongs to the audio thread.  Release what is sounding, stop here, and
     * leave pi->processing == 0; main's plug_close then only deactivates and destroys. */
    plug_notes_release(pi);
    if (pi->processing) {
        plug_audio_enter();
        pi->ops->stop(pi);
        plug_audio_leave();
    }
}

static int audio_start(Audio *a, PlugInst *pi, uint32_t start_seq)
{
    a->pi = pi;
    a->start_seq = start_seq;
    a->restart_sent = 0;
    atomic_store_explicit(&a->stop, 0, memory_order_release);
    atomic_store_explicit(&a->failed, 0, memory_order_release);
    return pp_thread_create(&a->thread, audio_main, a);
}

/* Main only.  Signal, wake the wait above, and wait for process_block (if any) to finish. */
static void audio_stop(Audio *a, int *live)
{
    if (!*live) return;
    atomic_store_explicit(&a->stop, 1, memory_order_release);
    if (a->wake_fd != -1) (void)pp_wake_signal(a->wake_fd);
    (void)pp_thread_join(a->thread);
    *live = 0;
}

/* Host the plugin until CLOSE/EOF/the parent dies.  Only the per-OS helpers above know how to arm the
 * parent-death rule, map the shared memory and set the audio thread's OS priority. */
int plug_host_run(const char *shm_name, intptr_t ctrl_fd, intptr_t wake_fd, pid_t parent_pid)
{
    pp_fd cfd = (pp_fd)ctrl_fd;
    pp_fd wfd = (pp_fd)wake_fd;

    if (host_platform_start(parent_pid) != 0) return -1;
    if (!shm_name || !shm_name[0] || ctrl_fd < 0) {
        host_platform_stop();
        return -1;
    }

    PhShm *s = NULL;
    if (host_attach_shm(shm_name, &s) != 0) {
        host_platform_stop();
        return -1;
    }
    if (atomic_load_explicit(&s->magic, memory_order_acquire) != PH_MAGIC ||
        atomic_load_explicit(&s->version, memory_order_acquire) != PH_VERSION) {
        fprintf(stderr, "tinydaw plugin host: bad shared memory magic or version\n");
        pp_shm_unmap(s, sizeof(PhShm));
        host_platform_stop();
        return -1;
    }

    if (pp_set_nonblock(cfd) != 0) {
        host_error("making the control channel non-blocking");
        pp_shm_unmap(s, sizeof(PhShm));
        pp_close_fd(cfd);
        host_platform_stop();
        return -1;
    }
    if (wfd != -1 && pp_set_nonblock(wfd) != 0) {
        host_error("making the audio wakeup non-blocking");
        pp_shm_unmap(s, sizeof(PhShm));
        pp_close_fd(cfd);
        host_platform_stop();
        return -1;
    }

    CtrlIn in;
    memset(&in, 0, sizeof in);
    OutQ out;
    memset(&out, 0, sizeof out);
    PlugInst *pi = NULL;
    int closed = 0;
    int fatal = 0;
    int rc = 0;

    Audio audio;
    memset(&audio, 0, sizeof audio);
    atomic_init(&audio.stop, 0);
    atomic_init(&audio.failed, 0);
    audio.s = s;
    audio.wake_fd = wfd;
    int audio_live = 0;

#ifdef _WIN32
    host_gui_shm = s;
#endif
    host_beat_main(s);

    for (;;) {
        host_beat_main(s);
        if (host_parent_gone()) { rc = 0; break; }

        /* Dispatch anything the plugin's window posted (including a title-bar close).  The wait
         * below is shorter while one is open so the window stays responsive; with no window the old
         * 50 ms idle cadence is enough (there is no 500 Hz poll anywhere). */
        host_gui_pump();
        host_gui_apply_resize(pi);
        uint32_t open_seq = 0;
        int cr = ctrl_service(cfd, &in, s, &pi, &out, &closed, host_gui_wait_ms(), &open_seq);
        if (cr == CTRL_FATAL || cr == CTRL_OPEN_FAILED) { fatal = 1; rc = -1; break; }
        if (cr == CTRL_CLOSE || closed) { rc = 0; break; }
        if (cr == CTRL_EOF) { rc = 0; break; }

        if (pi && !audio_live) {
            if (audio_start(&audio, pi, open_seq) != 0) {
                fprintf(stderr, "tinydaw plugin host: could not start the audio thread\n");
                /* Replace the success reply that is still queued with a clean open failure. */
                outq_free(&out);
                queue_open_reply(&out, NULL, "the plugin host could not start its audio thread", NULL);
                host_gui_hide(pi, 0, &out);
                plug_close(pi);
                pi = NULL;
                fatal = 1;
                rc = -1;
                break;
            }
            audio_live = 1;
        }

        /* A GUI_OPEN handled above may have just created the window; pump its first paint, and pick
         * up a close that happened while control was being read, before sending replies. */
        host_gui_pump();
        host_gui_apply_resize(pi);

        /* Send what control asked for (an OPEN_REPLY, a state reply, ...) before idling. */
        if (outq_flush(cfd, &out) < 0) {
            rc = 0;                           /* the parent went away */
            break;
        }

        /* Main's idle work: on_main_thread callbacks, timers and plugin fds.  Never process audio. */
        if (pi) plug_idle_main(pi);

        if (audio_live && atomic_load_explicit(&audio.failed, memory_order_acquire)) {
            fatal = 1;
            rc = -1;
            break;
        }
        if (atomic_load_explicit(&s->closed, memory_order_acquire)) { rc = 0; break; }
    }

    /* Always stop the audio thread before plug_close: it stops processing from its own thread and
     * pi->processing becomes 0, so main's close only deactivates and destroys. */
    audio_stop(&audio, &audio_live);
    host_gui_hide(pi, 0, &out);          /* no GUI_CLOSED: this is our own shutdown, not the user */
    if (fatal) outq_flush_wait(cfd, &out, s, 1000);
    else outq_flush(cfd, &out);
    if (pi) plug_close(pi);
    atomic_store_explicit(&s->closed, 1, memory_order_release);
    ctrl_in_clear(&in);
    outq_free(&out);
    pp_shm_unmap(s, sizeof(PhShm));
    pp_close_fd(cfd);
    if (wfd != -1) pp_close_fd(wfd);
    host_platform_stop();
    return rc;
}
