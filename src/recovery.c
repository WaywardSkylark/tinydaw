/* SPDX-License-Identifier: MIT */
/* tinydaw: a main/audio heartbeat, a watchdog and a crash emergency save.
 *
 * The main thread serializes the song into memory (files.c/project_serialize).  This file keeps a
 * stable copy for the watchdog and the signal handler, and a writer thread puts queued snapshots
 * on disk.  The signal handler only calls async-signal-safe POSIX calls and writes a pre-derived
 * path: no malloc, no stdio, no locks. */
#include "recovery.h"
#include "ui.h"
#include "compat.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#define REC_HUNG_MS 10000u
#define REC_START_MS 3000u

static char autosave_path[1100], emergency_path[1100], emergency_part[1200], hung_path[1100];
static int paths_ready;

static void paths_init(void)
{
    if (paths_ready) return;
    char dir[900];
    user_dir("data", dir, sizeof dir);
    ensure_dir(dir);
    snprintf(autosave_path, sizeof autosave_path, "%s/autosave.tdaw", dir);
    snprintf(emergency_path, sizeof emergency_path, "%s/emergency.tdaw", dir);
    snprintf(emergency_part, sizeof emergency_part, "%s.part", emergency_path);
    snprintf(hung_path, sizeof hung_path, "%s/hung.marker", dir);
    paths_ready = 1;
}

const char *recovery_autosave_file(void) { paths_init(); return autosave_path; }
const char *recovery_emergency_file(void) { paths_init(); return emergency_path; }

void recovery_use_paths(const char *autosave, const char *emergency, const char *hung)
{
    if (autosave) snprintf(autosave_path, sizeof autosave_path, "%s", autosave);
    if (emergency) snprintf(emergency_path, sizeof emergency_path, "%s", emergency);
    if (hung) snprintf(hung_path, sizeof hung_path, "%s", hung);
    snprintf(emergency_part, sizeof emergency_part, "%s.part", emergency_path);
    paths_ready = 1;
}

/* ---- atomic writes: .part, fsync, rename; never a half autosave ---- */
static SDL_mutex *write_mu;

int recovery_atomic_write(const char *path, const unsigned char *data, size_t len)
{
    char part[1300];
    snprintf(part, sizeof part, "%s.part", path);
    if (!write_mu) write_mu = SDL_CreateMutex();
    if (write_mu) SDL_LockMutex(write_mu);
#ifdef _WIN32
    HANDLE h = CreateFileA(part, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    int ok = h != INVALID_HANDLE_VALUE;
    if (ok) {
        DWORD wrote = 0;
        ok = WriteFile(h, data, (DWORD)(len > 0x7fffffffu ? 0x7fffffffu : len), &wrote, NULL) && wrote == len;
        if (ok) FlushFileBuffers(h);
        CloseHandle(h);
    }
    if (ok && !MoveFileExA(part, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) ok = 0;
#else
    int fd = open(part, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    int ok = fd >= 0;
    if (ok) {
        size_t off = 0;
        while (off < len) {
            ssize_t n = write(fd, data + off, len - off);
            if (n <= 0) { ok = 0; break; }
            off += (size_t)n;
        }
        if (ok && fsync(fd) != 0) ok = 0;
        if (close(fd) != 0) ok = 0;
    }
    if (ok && rename(part, path) != 0) ok = 0;
    if (!ok) remove(part);
#endif
    if (write_mu) SDL_UnlockMutex(write_mu);
    return ok ? 0 : -1;
}

/* ---- the stable emergency copy for the signal handler ---- */
typedef struct { unsigned char *data; size_t len; } Emergency;
static Emergency emer[2];
static _Atomic int emer_active = -1;

void recovery_set_latest(const unsigned char *buf, size_t len)
{
    if (!buf || len == 0) return;
    paths_init();
    int inactive = atomic_load_explicit(&emer_active, memory_order_acquire) == 0 ? 1 : 0;
    unsigned char *nb = realloc(emer[inactive].data, len);
    if (!nb) return;
    memcpy(nb, buf, len);
    emer[inactive].data = nb;
    emer[inactive].len = len;
    atomic_store_explicit(&emer_active, inactive, memory_order_release);
}

#ifndef _WIN32
static void emergency_write(void)
{
    int idx = atomic_load_explicit(&emer_active, memory_order_acquire);
    if (idx < 0) return;
    Emergency *s = &emer[idx];
    if (!s->data || s->len == 0) return;
    int fd = open(emergency_part, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return;
    size_t off = 0;
    while (off < s->len) {
        ssize_t n = write(fd, s->data + off, s->len - off);
        if (n <= 0) break;
        off += (size_t)n;
    }
    fsync(fd);
    close(fd);
    if (off == s->len) rename(emergency_part, emergency_path);
}

static char alt_stack[65536];
static void crash_handler(int sig)
{
    emergency_write();
    signal(sig, SIG_DFL);
    raise(sig);
}
#endif

#ifdef _WIN32
static LONG WINAPI crash_filter(EXCEPTION_POINTERS *ep)
{
    (void)ep;
    int idx = atomic_load_explicit(&emer_active, memory_order_acquire);
    if (idx >= 0 && emer[idx].data && emer[idx].len) {
        HANDLE h = CreateFileA(emergency_part, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (h != INVALID_HANDLE_VALUE) {
            DWORD wrote = 0;
            WriteFile(h, emer[idx].data, (DWORD)(emer[idx].len > 0x7fffffffu ? 0x7fffffffu : emer[idx].len), &wrote, NULL);
            FlushFileBuffers(h);
            CloseHandle(h);
            MoveFileExA(emergency_part, emergency_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

void recovery_install_crash_handler(void)
{
    paths_init();
#ifndef _WIN32
    stack_t ss;
    memset(&ss, 0, sizeof ss);
    ss.ss_size = sizeof alt_stack;
    ss.ss_sp = alt_stack;
    sigaltstack(&ss, NULL);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = crash_handler;
    sa.sa_flags = SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGABRT, &sa, NULL);
#else
    SetUnhandledExceptionFilter(crash_filter);
#endif
}

void recovery_test_crash(void)
{
#ifndef _WIN32
    raise(SIGSEGV);
#else
    RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, NULL);
#endif
}

/* ---- heartbeat, activity and watchdog ---- */
static _Atomic uint32_t main_hb, audio_hb;
static _Atomic int pause_count;
static _Atomic int running;
static _Atomic int auto_error;
static _Atomic unsigned disk_gen;
static uint32_t started;
static SDL_Thread *watchdog_thread, *writer_thread;
static SDL_mutex *job_mu;
static SDL_cond *job_cv;
static unsigned char *job_buf;
static size_t job_len;
static unsigned job_gen;
static unsigned char *latest_buf;
static size_t latest_len;
static unsigned latest_gen;
static char activity[160] = "starting";
static SDL_mutex *act_mu;
static int hung_written;

void recovery_main_heartbeat(void) { atomic_store_explicit(&main_hb, SDL_GetTicks(), memory_order_relaxed); }
void recovery_audio_heartbeat(void) { atomic_store_explicit(&audio_hb, SDL_GetTicks(), memory_order_relaxed); }

void recovery_set_activity(const char *what)
{
    if (!what || !act_mu) return;
    SDL_LockMutex(act_mu);
    snprintf(activity, sizeof activity, "%s", what);
    SDL_UnlockMutex(act_mu);
}

void recovery_pause(const char *what)
{
    atomic_fetch_add_explicit(&pause_count, 1, memory_order_relaxed);
    if (what) recovery_set_activity(what);
}
void recovery_resume(void)
{
    int n = atomic_load_explicit(&pause_count, memory_order_relaxed);
    if (n > 0) atomic_fetch_sub_explicit(&pause_count, 1, memory_order_relaxed);
}

void recovery_submit_autosave(unsigned char *buf, size_t len, unsigned gen)
{
    if (!buf) return;
    paths_init();
    recovery_set_latest(buf, len);
    if (!job_mu) { free(buf); return; }
    SDL_LockMutex(job_mu);
    if (latest_buf) free(latest_buf);
    latest_buf = malloc(len);
    if (latest_buf) {
        memcpy(latest_buf, buf, len);
        latest_len = len;
        latest_gen = gen;
    }
    if (job_buf) free(job_buf);
    job_buf = buf;
    job_len = len;
    job_gen = gen;
    SDL_CondSignal(job_cv);
    SDL_UnlockMutex(job_mu);
}

int recovery_take_autosave_error(void)
{
    return atomic_exchange_explicit(&auto_error, 0, memory_order_acquire);
}

static int writer_main(void *unused)
{
    (void)unused;
    while (atomic_load_explicit(&running, memory_order_acquire)) {
        SDL_LockMutex(job_mu);
        while (!job_buf && atomic_load_explicit(&running, memory_order_acquire)) SDL_CondWait(job_cv, job_mu);
        unsigned char *b = job_buf;
        size_t n = job_len;
        unsigned g = job_gen;
        job_buf = NULL;
        SDL_UnlockMutex(job_mu);
        if (!b) continue;
        int ok = recovery_atomic_write(autosave_path, b, n);
        free(b);
        if (ok == 0) atomic_store_explicit(&disk_gen, g, memory_order_release);
        else atomic_store_explicit(&auto_error, 1, memory_order_release);
    }
    return 0;
}

int recovery_test_watchdog(uint32_t now, uint32_t main_hb_v, int paused, uint32_t since)
{
    if (paused) return 0;
    if ((uint32_t)(now - since) < REC_START_MS) return 0;
    return (uint32_t)(now - main_hb_v) >= REC_HUNG_MS;
}

static void write_hung(void)
{
    char text[220];
    if (act_mu) SDL_LockMutex(act_mu);
    snprintf(text, sizeof text, "tinydaw was unresponsive while %s\n", activity);
    if (act_mu) SDL_UnlockMutex(act_mu);
    FILE *f = fopen(hung_path, "w");
    if (f) { fputs(text, f); fclose(f); }
    hung_written = 1;
}

static void clear_hung(void)
{
    if (hung_written || file_exists(hung_path)) remove(hung_path);
    hung_written = 0;
}

static void watchdog_save(void)
{
    unsigned char *b = NULL;
    size_t n = 0;
    unsigned g = 0;
    if (!job_mu) return;
    SDL_LockMutex(job_mu);
    if (latest_buf && latest_gen > atomic_load_explicit(&disk_gen, memory_order_acquire)) {
        b = malloc(latest_len);
        if (b) { memcpy(b, latest_buf, latest_len); n = latest_len; g = latest_gen; }
    }
    SDL_UnlockMutex(job_mu);
    if (!b) return;
    if (recovery_atomic_write(autosave_path, b, n) == 0)
        atomic_store_explicit(&disk_gen, g, memory_order_release);
    free(b);
}

static int watchdog_main(void *unused)
{
    (void)unused;
    uint32_t next = 0;
    while (atomic_load_explicit(&running, memory_order_acquire)) {
        SDL_Delay(250);
        uint32_t now = SDL_GetTicks();
        if (atomic_load_explicit(&pause_count, memory_order_relaxed) > 0) continue;
        if (SDL_AtomicGet(&fd_state) != 0) continue;
        if (recovery_test_watchdog(now, atomic_load_explicit(&main_hb, memory_order_relaxed), 0, started)) {
            if (!hung_written) write_hung();
            if (now >= next) { watchdog_save(); next = now + 5000; }
        } else if (hung_written) {
            clear_hung();
        }
    }
    return 0;
}

int recovery_startup(void)
{
    paths_init();
    int hung = file_exists(hung_path);
    if (file_exists(emergency_path)) {
        struct stat es, as;
        int have_e = stat(emergency_path, &es) == 0;
        int have_a = stat(autosave_path, &as) == 0;
        if (have_e && (!have_a || es.st_mtime > as.st_mtime)) {
            if (replace_file(emergency_path, autosave_path) != 0) { /* keep it for the next try */ }
        } else {
            remove(emergency_path);
        }
    }
    return hung;
}

void recovery_init(void)
{
    paths_init();
    recovery_install_crash_handler();
    if (atomic_exchange_explicit(&running, 1, memory_order_acq_rel)) return;
    started = SDL_GetTicks();
    recovery_main_heartbeat();
    act_mu = SDL_CreateMutex();
    job_mu = SDL_CreateMutex();
    job_cv = SDL_CreateCond();
    if (!write_mu) write_mu = SDL_CreateMutex();
    if (!job_mu || !job_cv) return;
    watchdog_thread = SDL_CreateThread(watchdog_main, "tinydaw-watchdog", NULL);
    writer_thread = SDL_CreateThread(writer_main, "tinydaw-autosave", NULL);
}

void recovery_shutdown(void)
{
    if (!atomic_exchange_explicit(&running, 0, memory_order_acq_rel)) return;
    if (job_mu) SDL_CondBroadcast(job_cv);
    if (watchdog_thread) { SDL_WaitThread(watchdog_thread, NULL); watchdog_thread = NULL; }
    if (writer_thread) { SDL_WaitThread(writer_thread, NULL); writer_thread = NULL; }
    clear_hung();
    remove(emergency_path);
    if (job_buf) { free(job_buf); job_buf = NULL; }
    if (latest_buf) { free(latest_buf); latest_buf = NULL; }
}
