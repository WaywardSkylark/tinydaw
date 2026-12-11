/* SPDX-License-Identifier: MIT */
#include "prot_platform.h"

#ifdef _WIN32

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#include <windows.h>

struct pp_proc {
    HANDLE process;
    HANDLE job;                 /* KILL_ON_JOB_CLOSE: a dead parent's job handle closes with it */
    DWORD pid;
};

#define PP_PIPE_BUFS (1024u * 1024u)

static int pp_errno_from_win32(DWORD e)
{
    switch (e) {
    case ERROR_NO_DATA:
    case ERROR_PIPE_LISTENING:
        errno = EAGAIN; return -1;
    case ERROR_BROKEN_PIPE:
    case ERROR_PIPE_NOT_CONNECTED:
        errno = EPIPE; return -1;
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY:
        errno = ENOMEM; return -1;
    case ERROR_ACCESS_DENIED:
        errno = EACCES; return -1;
    default:
        errno = EIO; return -1;
    }
}

double pp_now_ms(void) { return (double)GetTickCount64(); }

void pp_sleep_us(int us)
{
    if (us <= 0) return;
    DWORD ms = (DWORD)((us + 999) / 1000);
    Sleep(ms ? ms : 1);
}

int pp_getpid(void) { return (int)GetCurrentProcessId(); }

int pp_executable_path(char *buf, size_t cap)
{
    if (!buf || cap == 0 || cap > 0xffffffffu) { errno = EINVAL; return -1; }
    wchar_t wide[32768];
    DWORD n = GetModuleFileNameW(NULL, wide, (DWORD)(sizeof wide / sizeof wide[0]));
    if (!n) { pp_errno_from_win32(GetLastError()); return -1; }
    int need = WideCharToMultiByte(CP_UTF8, 0, wide, (int)n, NULL, 0, NULL, NULL);
    if (need <= 0 || (size_t)need >= cap) { errno = ERANGE; return -1; }
    WideCharToMultiByte(CP_UTF8, 0, wide, (int)n, buf, need, NULL, NULL);
    buf[need] = 0;
    return 0;
}

typedef struct {
    pp_thread_fn fn;
    void *arg;
} pp_thread_boot;

static DWORD WINAPI pp_thread_trampoline(LPVOID vp)
{
    pp_thread_boot b = *(pp_thread_boot *)vp;
    free(vp);
    b.fn(b.arg);
    return 0;
}

int pp_thread_create(pp_thread *t, pp_thread_fn fn, void *arg)
{
    if (!t || !fn) { errno = EINVAL; return -1; }
    pp_thread_boot *b = malloc(sizeof *b);
    if (!b) { errno = ENOMEM; return -1; }
    b->fn = fn;
    b->arg = arg;
    HANDLE h = CreateThread(NULL, 0, pp_thread_trampoline, b, 0, NULL);
    if (!h) {
        free(b);
        return pp_errno_from_win32(GetLastError());
    }
    *t = (pp_thread)(intptr_t)h;
    return 0;
}

int pp_thread_join(pp_thread t)
{
    if (!t) return 0;
    HANDLE h = (HANDLE)(intptr_t)t;
    DWORD w = WaitForSingleObject(h, INFINITE);
    CloseHandle(h);
    return w == WAIT_OBJECT_0 ? 0 : -1;
}

int pp_shm_create(size_t bytes, void **map, intptr_t *handle)
{
    HANDLE h = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE,
                                  (DWORD)((unsigned long long)bytes >> 32),
                                  (DWORD)((unsigned long long)bytes & 0xffffffffu), NULL);
    if (!h) { pp_errno_from_win32(GetLastError()); return -1; }
    void *m = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, bytes);
    if (!m) {
        pp_errno_from_win32(GetLastError());
        CloseHandle(h);
        return -1;
    }
    /* the child inherits this exact handle value; the mapping is not named */
    SetHandleInformation(h, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    *map = m;
    *handle = (intptr_t)h;
    return 0;
}

int pp_shm_attach(intptr_t handle, size_t bytes, void **map)
{
    void *m = MapViewOfFile((HANDLE)handle, FILE_MAP_ALL_ACCESS, 0, 0, bytes);
    if (!m) { pp_errno_from_win32(GetLastError()); return -1; }
    *map = m;
    return 0;
}

void pp_shm_unmap(void *map, size_t bytes) { (void)bytes; if (map) UnmapViewOfFile(map); }
void pp_shm_drop(intptr_t handle) { if (handle != -1) CloseHandle((HANDLE)handle); }

/* Set both ends of the pipe non-blocking.  PIPE_NOWAIT makes ReadFile/WriteFile return at once;
 * pp_ctrl_read also peeks first, so a zero-byte read never waits. */
static int pp_pipe_nowait(HANDLE h)
{
    DWORD mode = PIPE_READMODE_BYTE | PIPE_NOWAIT;
    return SetNamedPipeHandleState(h, &mode, NULL, NULL) ? 0 : -1;
}

int pp_ctrl_pair(pp_fd *parent_end, intptr_t *child_end)
{
    static LONG serial;
    char name[128];
    HANDLE server = INVALID_HANDLE_VALUE, client = INVALID_HANDLE_VALUE;
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};

    for (int attempt = 0; attempt < 16; attempt++) {
        unsigned long n = (unsigned long)InterlockedIncrement(&serial);
        snprintf(name, sizeof name, "\\\\.\\pipe\\tinydaw-ph-%lu-%lu",
                 (unsigned long)GetCurrentProcessId(), n);
        server = CreateNamedPipeA(name,
                                  PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                  PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
                                  1, PP_PIPE_BUFS, PP_PIPE_BUFS, 0, &sa);
        if (server != INVALID_HANDLE_VALUE) break;
        if (GetLastError() != ERROR_ACCESS_DENIED && GetLastError() != ERROR_PIPE_BUSY)
            { pp_errno_from_win32(GetLastError()); return -1; }
    }
    if (server == INVALID_HANDLE_VALUE) { pp_errno_from_win32(GetLastError()); return -1; }

    client = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, &sa, OPEN_EXISTING, 0, NULL);
    if (client == INVALID_HANDLE_VALUE) {
        pp_errno_from_win32(GetLastError());
        CloseHandle(server);
        return -1;
    }
    /* the client connects at CreateFile; a server-side ConnectNamedPipe then reports that it was
     * already connected, which is success for us */
    if (!ConnectNamedPipe(server, NULL) && GetLastError() != ERROR_PIPE_CONNECTED) {
        pp_errno_from_win32(GetLastError());
        CloseHandle(client);
        CloseHandle(server);
        return -1;
    }

    /* only the child's end crosses the process boundary: an inherited server end would keep the
     * pipe alive and hide the parent's death from the child's reads */
    SetHandleInformation(server, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(client, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    (void)pp_pipe_nowait(server);
    (void)pp_pipe_nowait(client);
    *parent_end = (pp_fd)(intptr_t)server;
    *child_end = (intptr_t)client;
    return 0;
}

int pp_wake_pair(pp_fd *parent_end, intptr_t *child_end)
{
    /* auto-reset: SetEvent wakes one wait and clears the signal, so there is no counter to drain */
    HANDLE parent = CreateEventA(NULL, FALSE, FALSE, NULL);
    if (!parent) { pp_errno_from_win32(GetLastError()); return -1; }
    HANDLE child = NULL;
    if (!DuplicateHandle(GetCurrentProcess(), parent, GetCurrentProcess(), &child, 0, TRUE,
                         DUPLICATE_SAME_ACCESS)) {
        pp_errno_from_win32(GetLastError());
        CloseHandle(parent);
        return -1;
    }
    SetHandleInformation(parent, HANDLE_FLAG_INHERIT, 0);
    *parent_end = (pp_fd)(intptr_t)parent;
    *child_end = (intptr_t)child;
    return 0;
}

/* UTF-8 to a wide string; NULL on failure. */
static wchar_t *pp_utf8_to_wide(const char *s)
{
    int need = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (need <= 0) return NULL;
    wchar_t *w = malloc((size_t)need * sizeof *w);
    if (!w) return NULL;
    if (MultiByteToWideChar(CP_UTF8, 0, s, -1, w, need) <= 0) { free(w); return NULL; }
    return w;
}

/* Quote one wide argv element the way CreateProcess's parser expects. */
static int win_quote_w(wchar_t *out, size_t cap, size_t *at, const wchar_t *s)
{
    size_t len = *at;
    if (len + 2 >= cap) return -1;
    out[len++] = L'"';
    for (const wchar_t *p = s;; p++) {
        size_t backslashes = 0;
        while (*p == L'\\') { p++; backslashes++; }
        if (!*p) {
            for (size_t i = 0; i < backslashes * 2; i++)
                { if (len + 1 >= cap) return -1; out[len++] = L'\\'; }
            break;
        }
        if (*p == L'"') {
            for (size_t i = 0; i < backslashes * 2 + 1; i++)
                { if (len + 1 >= cap) return -1; out[len++] = L'\\'; }
            if (len + 1 >= cap) return -1;
            out[len++] = L'"';
        } else {
            for (size_t i = 0; i < backslashes; i++)
                { if (len + 1 >= cap) return -1; out[len++] = L'\\'; }
            if (len + 1 >= cap) return -1;
            out[len++] = *p;
        }
    }
    if (len + 1 >= cap) return -1;
    out[len++] = L'"';
    *at = len;
    return 0;
}

static wchar_t *win_command_line_w(char *const argv[])
{
    size_t cap = 256, len = 0;
    for (int i = 0; argv[i]; i++) {
        int n = MultiByteToWideChar(CP_UTF8, 0, argv[i], -1, NULL, 0);
        if (n <= 0) return NULL;
        cap += (size_t)n * 2 + 4;
    }
    wchar_t *s = malloc(cap * sizeof *s);
    if (!s) return NULL;
    for (int i = 0; argv[i]; i++) {
        wchar_t *arg = pp_utf8_to_wide(argv[i]);
        if (!arg || (i && len + 1 < cap && (s[len++] = L' ')) || win_quote_w(s, cap, &len, arg) != 0) {
            free(arg); free(s); return NULL;
        }
        free(arg);
    }
    s[len] = 0;
    return s;
}

int pp_spawn(const char *exe, char *const argv[], intptr_t shm_child, intptr_t ctrl_child,
             intptr_t wake_child, pp_process *pid)
{
    if (!exe || !argv || !pid) return -1;
    int nargs = 0;
    while (argv[nargs]) nargs++;
    if (nargs < 6) { errno = EINVAL; return -1; }

    char shmarg[32], ctrlarg[32], wakearg[32], pidarg[32];
    snprintf(shmarg, sizeof shmarg, "%llu", (unsigned long long)(uintptr_t)shm_child);
    snprintf(ctrlarg, sizeof ctrlarg, "%llu", (unsigned long long)(uintptr_t)ctrl_child);
    snprintf(wakearg, sizeof wakearg, "%llu", (unsigned long long)(uintptr_t)wake_child);
    snprintf(pidarg, sizeof pidarg, "%lu", (unsigned long)GetCurrentProcessId());
    char *child_argv[8];
    int ncopy = nargs < 7 ? nargs : 7;
    for (int i = 0; i < ncopy; i++) child_argv[i] = argv[i];
    child_argv[2] = shmarg;
    child_argv[3] = ctrlarg;
    child_argv[4] = wakearg;
    child_argv[5] = pidarg;
    child_argv[ncopy] = NULL;

    wchar_t *cmdline = win_command_line_w(child_argv);
    wchar_t *wexe = pp_utf8_to_wide(exe);
    if (!cmdline || !wexe) { free(cmdline); free(wexe); errno = ENOMEM; return -1; }

    if (ctrl_child != -1) SetHandleInformation((HANDLE)ctrl_child, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    if (wake_child != -1) SetHandleInformation((HANDLE)wake_child, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    if (shm_child != -1) SetHandleInformation((HANDLE)shm_child, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);

    /* only these three handles are inherited, not every inheritable HANDLE the editor owns */
    HANDLE inherit[3];
    int ninherit = 0;
    if (shm_child != -1) inherit[ninherit++] = (HANDLE)shm_child;
    if (ctrl_child != -1) inherit[ninherit++] = (HANDLE)ctrl_child;
    if (wake_child != -1) inherit[ninherit++] = (HANDLE)wake_child;

    HANDLE job = CreateJobObjectA(NULL, NULL);
    if (!job) { pp_errno_from_win32(GetLastError()); free(cmdline); free(wexe); return -1; }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
    memset(&li, 0, sizeof li);
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li)) {
        pp_errno_from_win32(GetLastError());
        CloseHandle(job);
        free(cmdline); free(wexe);
        return -1;
    }

    STARTUPINFOEXW si;
    memset(&si, 0, sizeof si);
    si.StartupInfo.cb = sizeof si;
    SIZE_T attr_size = 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &attr_size);
    LPPROC_THREAD_ATTRIBUTE_LIST attrs = (LPPROC_THREAD_ATTRIBUTE_LIST)malloc(attr_size);
    if (attrs && InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size)) {
        if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                       inherit, (SIZE_T)ninherit * sizeof inherit[0], NULL, NULL)) {
            DeleteProcThreadAttributeList(attrs);
            free(attrs);
            attrs = NULL;
        } else {
            si.lpAttributeList = attrs;
        }
    } else if (attrs) {
        free(attrs);
        attrs = NULL;
    }

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof pi);
    DWORD flags = CREATE_SUSPENDED | CREATE_NO_WINDOW;
    if (attrs) {
        flags |= EXTENDED_STARTUPINFO_PRESENT;
    } else {
        /* no attribute list: a plain STARTUPINFO, not the larger STARTUPINFOEX */
        si.StartupInfo.cb = sizeof(STARTUPINFOW);
    }
    BOOL ok = CreateProcessW(wexe, cmdline, NULL, NULL, TRUE, flags, NULL, NULL, &si.StartupInfo, &pi);
    if (!ok) {
        pp_errno_from_win32(GetLastError());
        if (attrs) { DeleteProcThreadAttributeList(attrs); free(attrs); }
        CloseHandle(job);
        free(cmdline); free(wexe);
        return -1;
    }
    if (attrs) { DeleteProcThreadAttributeList(attrs); free(attrs); }
    free(cmdline); free(wexe);

    if (!AssignProcessToJobObject(job, pi.hProcess)) {
        pp_errno_from_win32(GetLastError());
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(job);
        return -1;
    }
    if (ResumeThread(pi.hThread) == (DWORD)-1) {
        pp_errno_from_win32(GetLastError());
        TerminateJobObject(job, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(job);
        return -1;
    }
    CloseHandle(pi.hThread);

    struct pp_proc *proc = calloc(1, sizeof *proc);
    if (!proc) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hProcess);
        CloseHandle(job);
        errno = ENOMEM;
        return -1;
    }
    proc->process = pi.hProcess;
    proc->job = job;
    proc->pid = pi.dwProcessId;
    *pid = proc;
    return 0;
}

int pp_set_nonblock(pp_fd fd)
{
    if (fd == -1) return 0;
    if (pp_pipe_nowait((HANDLE)fd) == 0) return 0;
    /* an event has no blocking mode; the control path is the only thing that needs this */
    if (GetLastError() == ERROR_INVALID_HANDLE) return 0;
    return pp_errno_from_win32(GetLastError());
}

int pp_wait(pp_process pid, int milliseconds, int *status)
{
    if (!pid) { if (status) *status = 0; return -1; }
    DWORD w = WaitForSingleObject(pid->process, milliseconds < 0 ? INFINITE : (DWORD)milliseconds);
    if (w == WAIT_TIMEOUT) return 0;
    if (w != WAIT_OBJECT_0) { pp_errno_from_win32(GetLastError()); return -1; }
    DWORD code = 0;
    if (!GetExitCodeProcess(pid->process, &code)) { pp_errno_from_win32(GetLastError()); return -1; }
    if (status) *status = (int)code;
    return 1;
}

int pp_kill(pp_process pid)
{
    if (!pid) return -1;
    if (pid->job) TerminateJobObject(pid->job, 1);
    if (!TerminateProcess(pid->process, 1)) {
        DWORD e = GetLastError();
        if (e != ERROR_ACCESS_DENIED) return pp_errno_from_win32(e);   /* already exited is fine */
    }
    return 0;
}

void pp_close_fd(pp_fd fd) { if (fd != -1) CloseHandle((HANDLE)fd); }

long pp_ctrl_read(pp_fd fd, void *buf, size_t n)
{
    if (fd == -1) { errno = EBADF; return -1; }
    HANDLE h = (HANDLE)fd;
    DWORD avail = 0;
    if (!PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL)) {
        DWORD e = GetLastError();
        if (e == ERROR_BROKEN_PIPE || e == ERROR_PIPE_NOT_CONNECTED) return 0;
        return pp_errno_from_win32(e);
    }
    if (avail == 0) { errno = EAGAIN; return -1; }
    DWORD take = (DWORD)(n < avail ? n : avail);
    DWORD got = 0;
    if (!ReadFile(h, buf, take, &got, NULL)) {
        DWORD e = GetLastError();
        if (e == ERROR_MORE_DATA && got) return (long)got;
        if (e == ERROR_BROKEN_PIPE || e == ERROR_PIPE_NOT_CONNECTED) return 0;
        return pp_errno_from_win32(e);
    }
    return (long)got;
}

long pp_ctrl_write(pp_fd fd, const void *buf, size_t n)
{
    if (fd == -1) { errno = EBADF; return -1; }
    if (n > 0xffffffffu) n = 0xffffffffu;
    DWORD wrote = 0;
    if (!WriteFile((HANDLE)fd, buf, (DWORD)n, &wrote, NULL)) {
        DWORD e = GetLastError();
        if (wrote) return (long)wrote;
        if (e == ERROR_BROKEN_PIPE || e == ERROR_PIPE_NOT_CONNECTED) { errno = EPIPE; return -1; }
        return pp_errno_from_win32(e);
    }
    if (wrote == 0) { errno = EAGAIN; return -1; }
    return (long)wrote;
}

/* The control pipe is non-blocking, so a full pipe is retried until the timeout rather than
 * sleeping inside WriteFile.  A partial write is kept. */
int pp_ctrl_send_all(pp_fd fd, const void *buf, size_t n, int timeout_ms)
{
    const unsigned char *b = buf;
    double start = pp_now_ms();
    while (n) {
        long k = pp_ctrl_write(fd, b, n);
        if (k > 0) { b += k; n -= (size_t)k; continue; }
        if (k < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
            if (timeout_ms >= 0 && pp_now_ms() - start >= timeout_ms) return -1;
            pp_sleep_us(1000);
            continue;
        }
        return -1;
    }
    return 0;
}

int pp_ctrl_wait(pp_fd fd, int milliseconds)
{
    if (fd == -1) return -1;
    DWORD start = GetTickCount();
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe((HANDLE)fd, NULL, 0, NULL, &avail, NULL)) {
            DWORD e = GetLastError();
            if (e == ERROR_BROKEN_PIPE || e == ERROR_PIPE_NOT_CONNECTED) return -1;
            return pp_errno_from_win32(e);
        }
        if (avail) return 1;
        if (milliseconds <= 0) return 0;
        DWORD spent = GetTickCount() - start;
        if (spent >= (DWORD)milliseconds) return 0;
        Sleep(spent + 1 < (DWORD)milliseconds ? 1 : (DWORD)milliseconds - spent);
    }
}

int pp_wake_signal(pp_fd fd) { return fd != -1 && SetEvent((HANDLE)fd) ? 0 : -1; }

int pp_wake_wait(pp_fd fd, int milliseconds)
{
    if (fd == -1) return -1;
    DWORD w = WaitForSingleObject((HANDLE)fd, milliseconds < 0 ? INFINITE : (DWORD)milliseconds);
    if (w == WAIT_OBJECT_0) return 1;
    if (w == WAIT_TIMEOUT) return 0;
    pp_errno_from_win32(GetLastError());
    return -1;
}

int pp_process_id(pp_process pid) { return pid ? (int)pid->pid : 0; }
int pp_status_crashed(int status) { return status != 0; }

void pp_close_process(pp_process pid)
{
    if (!pid) return;
    if (pid->job) CloseHandle(pid->job);    /* KILL_ON_JOB_CLOSE: anything still in it goes too */
    if (pid->process) CloseHandle(pid->process);
    free(pid);
}

#else

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/eventfd.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

double pp_now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}

void pp_sleep_us(int us)
{
    if (us <= 0) return;
    struct timespec t = {us / 1000000, (long)(us % 1000000) * 1000};
    nanosleep(&t, NULL);
}

int pp_getpid(void) { return (int)getpid(); }

int pp_executable_path(char *buf, size_t cap)
{
    if (!buf || cap == 0) { errno = EINVAL; return -1; }
    ssize_t k = readlink("/proc/self/exe", buf, cap - 1);
    if (k < 0) return -1;
    buf[k] = 0;
    return 0;
}

typedef struct {
    pp_thread_fn fn;
    void *arg;
} pp_thread_boot;

static void *pp_thread_trampoline(void *vp)
{
    pp_thread_boot b = *(pp_thread_boot *)vp;
    free(vp);
    b.fn(b.arg);
    return NULL;
}

int pp_thread_create(pp_thread *t, pp_thread_fn fn, void *arg)
{
    if (!t || !fn) { errno = EINVAL; return -1; }
    pp_thread_boot *b = malloc(sizeof *b);
    if (!b) { errno = ENOMEM; return -1; }
    b->fn = fn;
    b->arg = arg;
    int rc = pthread_create(t, NULL, pp_thread_trampoline, b);
    if (rc != 0) {
        free(b);
        errno = rc;
        return -1;
    }
    return 0;
}

int pp_thread_join(pp_thread t) { return pthread_join(t, NULL) == 0 ? 0 : -1; }

int pp_shm_create(size_t bytes, void **map, intptr_t *handle)
{
    int fd = memfd_create("tinydaw-plugin-ph", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)bytes) != 0) {
        if (fd >= 0) close(fd);
        return -1;
    }
    void *m = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED) { close(fd); return -1; }
    *map = m;
    *handle = fd;
    return 0;
}

int pp_shm_attach(intptr_t handle, size_t bytes, void **map)
{
    void *m = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, (int)handle, 0);
    if (m == MAP_FAILED) return -1;
    *map = m;
    return 0;
}

void pp_shm_unmap(void *map, size_t bytes) { if (map) munmap(map, bytes); }
void pp_shm_drop(intptr_t handle) { if (handle >= 0) close((int)handle); }

int pp_ctrl_pair(pp_fd *parent_end, intptr_t *child_end)
{
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) != 0) return -1;
    *parent_end = sv[0];
    *child_end = sv[1];
    return 0;
}

int pp_wake_pair(pp_fd *parent_end, intptr_t *child_end)
{
    int e = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (e < 0) return -1;
    *parent_end = e;
    int w = fcntl(e, F_DUPFD_CLOEXEC, 100);
    if (w < 0) { close(e); return -1; }
    *child_end = w;
    return 0;
}

int pp_spawn(const char *exe, char *const argv[], intptr_t shm_child, intptr_t ctrl_child,
             intptr_t wake_child, pp_process *pid)
{
    int shm_src = fcntl((int)shm_child, F_DUPFD_CLOEXEC, 100);
    int ctrl_src = fcntl((int)ctrl_child, F_DUPFD_CLOEXEC, 101);
    int wake_src = fcntl((int)wake_child, F_DUPFD_CLOEXEC, 102);
    if (shm_src < 0 || ctrl_src < 0 || wake_src < 0) {
        if (shm_src >= 0) close(shm_src);
        if (ctrl_src >= 0) close(ctrl_src);
        if (wake_src >= 0) close(wake_src);
        return -1;
    }
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, shm_src, 4);
    posix_spawn_file_actions_adddup2(&fa, ctrl_src, 3);
    posix_spawn_file_actions_adddup2(&fa, wake_src, 5);
    pid_t child = -1;
    int rc = posix_spawn(&child, exe, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(shm_src); close(ctrl_src); close(wake_src);
    if (rc != 0) return -1;
    *pid = child;
    return 0;
}

int pp_set_nonblock(pp_fd fd)
{
    int fl = fcntl(fd, F_GETFL, 0);
    return fl < 0 ? -1 : fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

int pp_wait(pp_process pid, int milliseconds, int *status)
{
    int st = 0;
    pid_t w = waitpid(pid, &st, milliseconds ? 0 : WNOHANG);
    if (w == 0) return 0;
    if (w != pid) return -1;
    if (status) *status = st;
    return 1;
}

int pp_kill(pp_process pid) { return kill(pid, SIGKILL); }
void pp_close_fd(pp_fd fd) { if (fd >= 0) close(fd); }

long pp_ctrl_read(pp_fd fd, void *buf, size_t n)
{
    for (;;) {
        ssize_t k = recv(fd, buf, n, MSG_DONTWAIT);
        if (k < 0 && errno == EINTR) continue;
        return (long)k;
    }
}

long pp_ctrl_write(pp_fd fd, const void *buf, size_t n)
{
    for (;;) {
#ifdef MSG_NOSIGNAL
        ssize_t k = send(fd, buf, n, MSG_DONTWAIT | MSG_NOSIGNAL);
#else
        ssize_t k = send(fd, buf, n, MSG_DONTWAIT);
#endif
        if (k < 0 && errno == EINTR) continue;
        return (long)k;
    }
}

/* The POSIX control socket send is blocking, exactly as the parent has always sent control
 * messages; timeout_ms is a Windows-pipe concern and is not used here. */
int pp_ctrl_send_all(pp_fd fd, const void *buf, size_t n, int timeout_ms)
{
    (void)timeout_ms;
    const unsigned char *b = buf;
    while (n) {
#ifdef MSG_NOSIGNAL
        ssize_t k = send(fd, b, n, MSG_NOSIGNAL);
#else
        ssize_t k = send(fd, b, n, 0);
#endif
        if (k <= 0) return -1;
        b += k;
        n -= (size_t)k;
    }
    return 0;
}

int pp_ctrl_wait(pp_fd fd, int milliseconds)
{
    struct pollfd pf = {fd, POLLIN, 0};
    int pr;
    do pr = poll(&pf, 1, milliseconds);
    while (pr < 0 && errno == EINTR);
    if (pr > 0) return 1;
    if (pr == 0) return 0;
    return -1;
}

int pp_wake_signal(pp_fd fd)
{
    uint64_t one = 1;
    ssize_t k;
    do k = write(fd, &one, sizeof one);
    while (k < 0 && errno == EINTR);
    return k == (ssize_t)sizeof one ? 0 : -1;
}

int pp_wake_wait(pp_fd fd, int milliseconds)
{
    struct pollfd pf = {fd, POLLIN, 0};
    int pr;
    do pr = poll(&pf, 1, milliseconds);
    while (pr < 0 && errno == EINTR);
    if (pr == 0) return 0;
    if (pr < 0) return -1;
    uint64_t v;
    for (;;) {
        ssize_t k = read(fd, &v, sizeof v);
        if (k > 0) return 1;
        if (k < 0 && errno == EINTR) continue;
        if (k < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return 0;
        return -1;
    }
}

int pp_process_id(pp_process pid) { return pid > 0 ? (int)pid : 0; }
int pp_status_crashed(int status) { return WIFSIGNALED(status); }
void pp_close_process(pp_process pid) { (void)pid; }

#endif
