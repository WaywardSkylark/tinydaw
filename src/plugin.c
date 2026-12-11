/* SPDX-License-Identifier: MIT */
/* tinydaw: plugins, the part both formats share: finding them, the parameter cache, queued notes and
 * parameter changes, audio in pieces, timers and file descriptors, and windows. See plugin.h. */
#include "plugin_impl.h"
#include "daw.h"
#include "compat.h"
#include "recovery.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#define LIST_SEP ';'
static DWORD main_thread;
int plug_on_main(void) { return GetCurrentThreadId() == main_thread; }
static void note_main(void) { if (!main_thread) main_thread = GetCurrentThreadId(); }
void *plug_lib_open(const char *path) { return LoadLibraryA(path); }
void *plug_lib_sym(void *lib, const char *name) { return (void *)GetProcAddress((HMODULE)lib, name); }
static double now_ms(void) { return (double)GetTickCount64(); }
#else
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <pthread.h>
#include <sys/stat.h>
#include <time.h>
#define LIST_SEP ':'
static pthread_t main_thread;
static int main_known;
int plug_on_main(void) { return main_known && pthread_equal(pthread_self(), main_thread); }
static void note_main(void)
{
    if (!main_known) main_thread = pthread_self(), main_known = 1;
}
void *plug_lib_open(const char *path) { return dlopen(path, RTLD_NOW | RTLD_LOCAL); }
void *plug_lib_sym(void *lib, const char *name) { return dlsym(lib, name); }
static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000.0 + t.tv_nsec / 1e6;
}
#endif

const char *const PLUG_FORMAT_NAMES[PLUG_FORMATS] = {"CLAP", "VST3"};

static _Thread_local int tls_audio;
void plug_audio_enter(void) { tls_audio++; }
void plug_audio_leave(void) { tls_audio--; }
int plug_in_audio(void) { return tls_audio > 0; }

#ifdef PLUG_TRACE
/* ---- the contract checker (make TRACE=1): a lock-free log of every call, written out at exit */
#include <stdatomic.h>
#ifndef _WIN32
#include <sys/syscall.h>
#endif
typedef struct { uint64_t ns; const char *fn; const void *pi; uint32_t tid; unsigned char role, into, bad; } TraceRec;
#define TRACE_N (1u << 20)
static TraceRec trace_ring[TRACE_N];
static atomic_uint_fast64_t trace_n;
static atomic_uint_fast64_t trace_bad;
static uint32_t os_tid(void)
{
#ifdef _WIN32
    return (uint32_t)GetCurrentThreadId();
#else
    return (uint32_t)syscall(SYS_gettid);
#endif
}

static void trace_dump(void)
{
    uint64_t n = atomic_load(&trace_n), bad = atomic_load(&trace_bad);
    const char *path = getenv("TINYDAW_TRACE");
    FILE *f = path ? fopen(path, "w") : NULL;
    /* the violations, grouped: by tinydaw (calls into a plugin) and by plugins (calls into tinydaw) */
    struct { const char *fn; int into, role; long count; } groups[256];
    int ng = 0;
    uint64_t first = n > TRACE_N ? n - TRACE_N : 0;
    for (uint64_t i = first; i < n; i++) {
        const TraceRec *r = &trace_ring[i % TRACE_N];
        if (f) fprintf(f, "%llu %s %u %s%s %s%s\n", (unsigned long long)r->ns, r->into ? "plugin->tinydaw" : "tinydaw->plugin",
                       r->tid, r->role & 1 ? "main" : "", r->role & 2 ? "+audio" : r->role ? "" : "other", r->fn, r->bad ? "  VIOLATION" : "");
        if (!r->bad) continue;
        int g = 0;
        while (g < ng && !(groups[g].fn == r->fn && groups[g].into == r->into && groups[g].role == r->role)) g++;
        if (g == ng && ng < 256) groups[ng++] = (typeof(groups[0])){r->fn, r->into, r->role, 0};
        if (g < ng) groups[g].count++;
    }
    if (f) fclose(f);
    fprintf(stderr, "plugin trace: %llu calls, %llu outside the contract\n", (unsigned long long)n, (unsigned long long)bad);
    for (int g = 0; g < ng; g++)
        fprintf(stderr, "  %-8s %-48s on %-11s x%ld\n", groups[g].into ? "plugin:" : "tinydaw:", groups[g].fn,
                groups[g].role == 1 ? "main" : groups[g].role == 2 ? "audio" : groups[g].role == 3 ? "main+audio" : "another",
                groups[g].count);
}

void plug_trace(PlugInst *pi, const char *fn, int into, int threads, int states)
{
    static atomic_int once;
    if (!atomic_exchange(&once, 1)) atexit(trace_dump);
    int role = (plug_on_main() ? 1 : 0) | (plug_in_audio() ? 2 : 0);
    int ok = 1;
    if (threads == T_FLUSH) ok = pi && pi->active ? (role & 2) != 0 : (role & 1) != 0;
    else if (threads == T_NOT_AUDIO) ok = (role & 2) == 0;
    else ok = (role & threads) != 0;
    if (pi && states) {
        if ((states & S_ACTIVE) && !pi->active) ok = 0;
        if ((states & S_INACTIVE) && pi->active) ok = 0;
        if ((states & S_PROC) && !pi->processing) ok = 0;
        if ((states & S_NOT_PROC) && pi->processing) ok = 0;
        if ((states & S_SETUP) && !pi->setup_done) ok = 0;
    }
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    uint64_t i = atomic_fetch_add(&trace_n, 1);
    trace_ring[i % TRACE_N] = (TraceRec){(uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec, fn, pi, os_tid(),
                                         (unsigned char)role, (unsigned char)into, (unsigned char)!ok};
    if (!ok) atomic_fetch_add(&trace_bad, 1);
}
#endif
static const PlugOps *const OPS[PLUG_FORMATS] = {&PLUG_CLAP_OPS, &PLUG_VST3_OPS};

/* ---- finding plugins */

#define MAX_FOUND 1024
static PlugInfo found[MAX_FOUND];
static int nfound, scanned;

void plug_found(const PlugInfo *info)
{
    if (nfound < MAX_FOUND && plug_find(info->id) < 0) found[nfound++] = *info;
}

static int ends_with(const char *s, const char *end)
{
    size_t n = strlen(s), k = strlen(end);
    return n > k && !strcasecmp(s + n - k, end);
}

/* ---- scanning out of process, with a cache */

#define SCAN_TIMEOUT_MS 10000
#define MAX_CACHE 2048
static char scanner_exe[1100], cache_path[1100];
typedef struct { char path[1100]; long long mtime, size; int blocked, first, count; } CacheFile;
static CacheFile cfiles[MAX_CACHE];
static PlugInfo cplugs[MAX_FOUND];
static int ncfiles, ncplugs, cache_loaded, cache_dirty;
static char blocked[64][1100];
static int nblocked;

static void block_add(const char *path)          /* a file that crashed or hung: once, however often it's seen */
{
    for (int i = 0; i < nblocked; i++)
        if (!strcmp(blocked[i], path)) return;
    if (nblocked < 64) snprintf(blocked[nblocked++], sizeof blocked[0], "%s", path);
}

void plug_set_scanner(const char *exe, const char *cache)
{
    snprintf(scanner_exe, sizeof scanner_exe, "%s", exe ? exe : "");
    snprintf(cache_path, sizeof cache_path, "%s", cache ? cache : "");
}

int plug_blocked_count(void) { return nblocked; }
const char *plug_blocked(int i) { return i >= 0 && i < nblocked ? blocked[i] : ""; }

static void clean_field(char *s)                 /* no tabs or line ends inside a cache field */
{
    for (; *s; s++)
        if (*s == '\t' || *s == '\n' || *s == '\r') *s = ' ';
}

static void cache_load(void)
{
    cache_loaded = 1;
    FILE *f = cache_path[0] ? fopen(cache_path, "r") : NULL;
    char line[4096];
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *fl[8] = {0};
        int nf = 0;
        for (char *s = line; s && nf < 8; nf++) {
            fl[nf] = s;
            s = strchr(s, '\t');
            if (s) *s++ = 0;
        }
        if (!strcmp(fl[0], "F") && nf == 5 && ncfiles < MAX_CACHE) {
            CacheFile *c = &cfiles[ncfiles++];
            c->mtime = atoll(fl[1]), c->size = atoll(fl[2]), c->blocked = atoi(fl[3]);
            snprintf(c->path, sizeof c->path, "%s", fl[4]);
            c->first = ncplugs, c->count = 0;
        } else if (!strcmp(fl[0], "P") && nf == 8 && ncfiles && ncplugs < MAX_FOUND) {
            PlugInfo *p = &cplugs[ncplugs++];
            memset(p, 0, sizeof *p);
            p->format = atoi(fl[1]), p->index = atoi(fl[2]), p->instrument = atoi(fl[3]), p->effect = atoi(fl[4]);
            snprintf(p->id, sizeof p->id, "%s", fl[5]);
            snprintf(p->name, sizeof p->name, "%s", fl[6]);
            snprintf(p->vendor, sizeof p->vendor, "%s", fl[7]);
            snprintf(p->path, sizeof p->path, "%s", cfiles[ncfiles - 1].path);
            cfiles[ncfiles - 1].count++;
        }
    }
    if (f) fclose(f);
}

static void cache_save(void)
{
    if (!cache_dirty || !cache_path[0]) return;
    FILE *f = fopen(cache_path, "w");
    if (!f) return;
    for (int i = 0; i < ncfiles; i++) {
        const CacheFile *c = &cfiles[i];
        fprintf(f, "F\t%lld\t%lld\t%d\t%s\n", c->mtime, c->size, c->blocked, c->path);
        for (int k = c->first; k < c->first + c->count; k++) {
            const PlugInfo *p = &cplugs[k];
            fprintf(f, "P\t%d\t%d\t%d\t%d\t%s\t%s\t%s\n", p->format, p->index, p->instrument, p->effect, p->id, p->name, p->vendor);
        }
    }
    fclose(f);
    cache_dirty = 0;
}

/* The file's identity for the cache: a VST3 bundle by the module inside it. */
static void file_stamp(const char *path, long long *mtime, long long *size)
{
    char bin[1400];
    const char *base = path_base(path);
    size_t blen = strlen(base) >= 5 ? strlen(base) - 5 : 0;
#ifdef _WIN32
    snprintf(bin, sizeof bin, "%s\\Contents\\x86_64-win\\%.*s.vst3", path, (int)blen, base);
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExA(bin, GetFileExInfoStandard, &a) && !GetFileAttributesExA(path, GetFileExInfoStandard, &a)) {
        *mtime = *size = -1;
        return;
    }
    *mtime = (long long)a.ftLastWriteTime.dwHighDateTime << 32 | a.ftLastWriteTime.dwLowDateTime;
    *size = (long long)a.nFileSizeHigh << 32 | a.nFileSizeLow;
#else
    snprintf(bin, sizeof bin, "%s/Contents/x86_64-linux/%.*s.so", path, (int)blen, base);
    struct stat st;
    if (stat(bin, &st) != 0 && stat(path, &st) != 0) {
        *mtime = *size = -1;
        return;
    }
    *mtime = (long long)st.st_mtime, *size = (long long)st.st_size;
#endif
}

/* Runs `exe --scan-plugin path`, collecting what it prints. 0 = it exited cleanly; -1 crashed; -2 hung. */
static int run_scanner(const char *path, char *out, size_t outlen)
{
    size_t got = 0;
    out[0] = 0;
#ifdef _WIN32
    SECURITY_ATTRIBUTES sa = {sizeof sa, NULL, TRUE};
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    char cmd[2600];
    snprintf(cmd, sizeof cmd, "\"%s\" --scan-plugin \"%s\"", scanner_exe, path);
    STARTUPINFOA si = {.cb = sizeof si, .dwFlags = STARTF_USESTDHANDLES, .hStdOutput = wr, .hStdError = NULL, .hStdInput = NULL};
    PROCESS_INFORMATION pr;
    if (!CreateProcessA(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pr)) {
        CloseHandle(rd), CloseHandle(wr);
        return -1;
    }
    CloseHandle(wr);
    ULONGLONG start = GetTickCount64(), limit = getenv("TINYDAW_SCAN_TIMEOUT_MS") ? (ULONGLONG)atof(getenv("TINYDAW_SCAN_TIMEOUT_MS")) : SCAN_TIMEOUT_MS;
    int status = -2;
    for (;;) {
        DWORD avail = 0, n = 0;
        if (PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) && avail && got + 1 < outlen &&
            ReadFile(rd, out + got, (DWORD)(avail < outlen - got - 1 ? avail : outlen - got - 1), &n, NULL))
            got += n;
        DWORD w = WaitForSingleObject(pr.hProcess, 20);
        if (w == WAIT_OBJECT_0) {
            while (PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) && avail && got + 1 < outlen &&
                   ReadFile(rd, out + got, (DWORD)(avail < outlen - got - 1 ? avail : outlen - got - 1), &n, NULL) && n)
                got += n;
            DWORD code = 1;
            GetExitCodeProcess(pr.hProcess, &code);
            status = code == 0 ? 0 : -1;
            break;
        }
        if (GetTickCount64() - start > limit) {
            TerminateProcess(pr.hProcess, 1);
            WaitForSingleObject(pr.hProcess, 1000);
            break;
        }
    }
    CloseHandle(pr.hProcess), CloseHandle(pr.hThread), CloseHandle(rd);
    out[got] = 0;
    return status;
#else
    int fd[2];
    if (pipe(fd) != 0) return -1;
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fd[1], 1);
    posix_spawn_file_actions_addclose(&fa, fd[0]);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    char *argv[] = {scanner_exe, "--scan-plugin", (char *)path, NULL};
    extern char **environ;
    pid_t pid;
    int rc = posix_spawn(&pid, scanner_exe, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fd[1]);
    if (rc != 0) {
        close(fd[0]);
        return -1;
    }
    double start = now_ms(), limit = getenv("TINYDAW_SCAN_TIMEOUT_MS") ? atof(getenv("TINYDAW_SCAN_TIMEOUT_MS")) : SCAN_TIMEOUT_MS;
    int status = -2, ws = 0;
    for (;;) {
        struct pollfd pf = {fd[0], POLLIN, 0};
        if (poll(&pf, 1, 20) > 0) {
            ssize_t n = got + 1 < outlen ? read(fd[0], out + got, outlen - got - 1) : 0;
            if (n > 0) got += (size_t)n;
        }
        pid_t w = waitpid(pid, &ws, WNOHANG);
        if (w == pid) {
            ssize_t n;
            while (got + 1 < outlen && (n = read(fd[0], out + got, outlen - got - 1)) > 0) got += (size_t)n;
            status = WIFEXITED(ws) && WEXITSTATUS(ws) == 0 ? 0 : -1;
            break;
        }
        if (now_ms() - start > limit) {    /* (a test can shorten it: TINYDAW_SCAN_TIMEOUT_MS) */
            kill(pid, SIGKILL);
            waitpid(pid, &ws, 0);
            break;
        }
    }
    close(fd[0]);
    out[got] = 0;
    return status;
#endif
}

int plug_scan_child(const char *path)
{
    note_main();
    if (ends_with(path, ".clap")) PLUG_CLAP_OPS.scan_file(path);
    else PLUG_VST3_OPS.scan_file(path);
    for (int i = 0; i < nfound; i++) {
        PlugInfo p = found[i];
        clean_field(p.id), clean_field(p.name), clean_field(p.vendor);
        printf("P\t%d\t%d\t%d\t%d\t%s\t%s\t%s\n", p.format, p.index, p.instrument, p.effect, p.id, p.name, p.vendor);
    }
    fflush(stdout);
    return 0;
}

/* One plugin file: from the cache if it hasn't changed, else looked at by a scanner process. */
static void scan_candidate(const char *path, int format)
{
    if (!scanner_exe[0]) {                      /* (a tool without a scanner: in-process) */
        (format == PLUG_CLAP ? PLUG_CLAP_OPS : PLUG_VST3_OPS).scan_file(path);
        return;
    }
    if (!cache_loaded) cache_load();
    long long mtime, size;
    file_stamp(path, &mtime, &size);
    for (int i = 0; i < ncfiles; i++)
        if (!strcmp(cfiles[i].path, path) && cfiles[i].mtime == mtime && cfiles[i].size == size) {
            if (cfiles[i].blocked) {
                block_add(path);
                return;
            }
            for (int k = cfiles[i].first; k < cfiles[i].first + cfiles[i].count; k++) plug_found(&cplugs[k]);
            return;
        }
    static char out[1 << 18];
    int st = run_scanner(path, out, sizeof out);
    for (int i = 0; i < ncfiles; i++)           /* (an old entry for it: replaced) */
        if (!strcmp(cfiles[i].path, path)) cfiles[i].path[0] = 0;
    if (ncfiles >= MAX_CACHE) return;
    CacheFile *c = &cfiles[ncfiles++];
    snprintf(c->path, sizeof c->path, "%s", path);
    c->mtime = mtime, c->size = size, c->blocked = st != 0, c->first = ncplugs, c->count = 0;
    cache_dirty = 1;
    if (st != 0) {
        fprintf(stderr, "tinydaw: %s %s while being scanned: left out\n", path, st == -2 ? "hung" : "crashed");
        block_add(path);
        return;
    }
    for (char *line = strtok(out, "\n"); line; line = strtok(NULL, "\n")) {
        char *fl[8] = {0};
        int nf = 0;
        for (char *s = line; s && nf < 8; nf++) {
            fl[nf] = s;
            s = strchr(s, '\t');
            if (s) *s++ = 0;
        }
        if (nf != 8 || strcmp(fl[0], "P") || ncplugs >= MAX_FOUND) continue;
        PlugInfo *p = &cplugs[ncplugs++];
        memset(p, 0, sizeof *p);
        p->format = atoi(fl[1]), p->index = atoi(fl[2]), p->instrument = atoi(fl[3]), p->effect = atoi(fl[4]);
        snprintf(p->id, sizeof p->id, "%s", fl[5]);
        snprintf(p->name, sizeof p->name, "%s", fl[6]);
        snprintf(p->vendor, sizeof p->vendor, "%s", fl[7]);
        snprintf(p->path, sizeof p->path, "%s", path);
        c->count++;
        plug_found(p);
    }
}

static void scan_dir(const char *dir, int depth)
{
    if (depth > 5) return;
#ifdef _WIN32
    char pat[1100];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.') continue;
        char path[1100];
        size_t dl = strlen(dir);
        if (snprintf(path, sizeof path, "%.*s\\%s", (int)(dl && strchr("/\\", dir[dl - 1]) ? dl - 1 : dl), dir, fd.cFileName) >= (int)sizeof path) continue;
        int is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char path[1100];
        size_t dl = strlen(dir);              /* (no doubled slash: one file, one spelling, one scan) */
        if (snprintf(path, sizeof path, "%.*s/%s", (int)(dl && dir[dl - 1] == '/' ? dl - 1 : dl), dir, e->d_name) >= (int)sizeof path) continue;
        struct stat st;
        if (stat(path, &st) != 0) continue;
        int is_dir = S_ISDIR(st.st_mode);
#endif
        if (ends_with(path, ".clap") && !is_dir) scan_candidate(path, PLUG_CLAP);
        else if (ends_with(path, ".vst3")) scan_candidate(path, PLUG_VST3);   /* a bundle folder, or one file */
        else if (is_dir) scan_dir(path, depth + 1);
#ifdef _WIN32
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    }
    closedir(d);
#endif
}

static void scan_list(const char *list)
{
    char buf[4096];
    snprintf(buf, sizeof buf, "%s", list ? list : "");
    for (char *s = buf, *next; s && *s; s = next) {
        next = strchr(s, LIST_SEP);
        if (next) *next++ = 0;
        if (*s) scan_dir(s, 0);
    }
}

int plug_scan(const char *extra)
{
    note_main();
    if (scanned && !extra) return nfound;
    recovery_pause("scanning plugins");
    scanned = 1;
    if (extra) scan_list(extra);
    scan_list(getenv("CLAP_PATH"));
    scan_list(getenv("VST3_PATH"));
    char dir[1100];
#ifdef _WIN32
    const char *cpf = getenv("COMMONPROGRAMFILES"), *lad = getenv("LOCALAPPDATA");
    static const char *const SUB[] = {"CLAP", "VST3"};
    for (int k = 0; k < 2; k++) {
        if (cpf) snprintf(dir, sizeof dir, "%s\\%s", cpf, SUB[k]), scan_dir(dir, 0);
        if (lad) snprintf(dir, sizeof dir, "%s\\Programs\\Common\\%s", lad, SUB[k]), scan_dir(dir, 0);
    }
#else
    const char *home = getenv("HOME");
    if (home) snprintf(dir, sizeof dir, "%s/.clap", home), scan_dir(dir, 0);
    if (home) snprintf(dir, sizeof dir, "%s/.vst3", home), scan_dir(dir, 0);
    static const char *const SYS[] = {"/usr/lib/clap", "/usr/local/lib/clap", "/usr/lib/vst3", "/usr/local/lib/vst3"};
    for (int k = 0; k < 4; k++) scan_dir(SYS[k], 0);
#endif
    cache_save();
    recovery_resume();
    return nfound;
}

int plug_scan_again(void)
{
    note_main();
    nfound = 0;
    scanned = 0;
    nblocked = 0;
    return plug_scan(NULL);
}

int plug_count(void) { return nfound; }
const PlugInfo *plug_info(int i) { return i >= 0 && i < nfound ? &found[i] : NULL; }

int plug_find(const char *id)
{
    for (int i = 0; i < nfound; i++)
        if (!strcmp(found[i].id, id)) return i;
    return -1;
}

/* ---- running plugins */

static PlugInst *open_insts[512];
static int nopen;

extern const PlugOps PLUG_PROTECTED_OPS;
static PlugInst *plug_open_info(const PlugInfo *info, const char *id, double rate, const void *state, size_t n,
                                int offline, int protected, char *err, size_t errlen)
{
    PlugInst *pi = calloc(1, sizeof *pi);
    if (!pi) {
        snprintf(err, errlen, "out of memory");
        return NULL;
    }
    pi->ops = protected && plug_protected_supported() ? &PLUG_PROTECTED_OPS : OPS[info->format];
    pi->rate = rate;
    pi->offline = offline;
    pi->in_ch = pi->out_ch = 2;
    snprintf(pi->id, sizeof pi->id, "%s", id);
    atomic_flag_clear(&pi->producing);
    for (int c = 0; c < 2; c++) {
        pi->in[c] = calloc(PLUG_MAX_FRAMES, sizeof(float));
        pi->out[c] = calloc(PLUG_MAX_FRAMES, sizeof(float));
    }
    pi->to_audio = calloc(1, sizeof *pi->to_audio);
    pi->to_ui = calloc(1, sizeof *pi->to_ui);
    if (!pi->in[0] || !pi->in[1] || !pi->out[0] || !pi->out[1] || !pi->to_audio || !pi->to_ui ||
        pi->ops->open(pi, info, state, n, err, errlen) != 0) {
        for (int c = 0; c < 2; c++) free(pi->in[c]), free(pi->out[c]);
        free(pi->pinfo);
        free(pi->val);
        free(pi->aval);
        free(pi->to_audio);
        free(pi->to_ui);
        free(pi);
        return NULL;
    }
    pi->active = 1;
    memcpy(pi->aval, pi->val, sizeof(double) * (size_t)(pi->np > 0 ? pi->np : 1));
    if (nopen < (int)(sizeof open_insts / sizeof open_insts[0])) open_insts[nopen++] = pi;
    return pi;
}

PlugInst *plug_open_ex(const char *id, double rate, const void *state, size_t n, int offline, int protected,
                       char *err, size_t errlen)
{
    note_main();
    plug_scan(NULL);
    const PlugInfo *info = plug_info(plug_find(id));
    if (!info) {
        snprintf(err, errlen, "%s isn't installed", id);
        return NULL;
    }
    return plug_open_info(info, id, rate, state, n, offline, protected, err, errlen);
}

/* Used by --plugin-host: open exactly the file the parent named, without scanning every plugin again. */
PlugInst *plug_open_at(const char *path, int format, int index, const char *id, double rate, const void *state,
                       size_t n, int offline, char *err, size_t errlen)
{
    note_main();
    if (!path || !path[0] || !id || !id[0] || format < 0 || format >= PLUG_FORMATS) {
        snprintf(err, errlen, "bad plugin identity");
        return NULL;
    }
    PlugInfo info;
    memset(&info, 0, sizeof info);
    info.format = format;
    info.index = index;
    snprintf(info.id, sizeof info.id, "%s", id);
    snprintf(info.name, sizeof info.name, "%s", id);
    snprintf(info.path, sizeof info.path, "%s", path);
    return plug_open_info(&info, id, rate, state, n, offline, 0, err, errlen);
}
PlugInst *plug_open(const char *id, double rate, const void *state, size_t n, int offline, char *err, size_t errlen)
{
    return plug_open_ex(id, rate, state, n, offline, 0, err, errlen);
}

/* Stops its processing, the spec's way: on the audio role. Callers make sure no other thread can be
 * processing it (it's out of every mixer, or the one rendering is this thread), so this thread may take
 * the role for the moment (CLAP: "any OS thread, including the main-thread ... as long as only one ... at
 * a time"). */
static void stop_exclusive(PlugInst *pi)
{
    if (!pi->processing) return;
    plug_audio_enter();
    pi->ops->stop(pi);
    plug_audio_leave();
}

void plug_close(PlugInst *pi)
{
    if (!pi) return;
    for (int i = 0; i < nopen; i++)
        if (open_insts[i] == pi) open_insts[i] = open_insts[--nopen];
    if (pi->gui_open) plug_gui_close(pi);
    stop_exclusive(pi);
    pi->ops->close(pi);
    for (int c = 0; c < 2; c++) free(pi->in[c]), free(pi->out[c]);
    free(pi->pinfo);
    free(pi->val);
    free(pi->aval);
    free(pi->to_audio);
    free(pi->to_ui);
    free(pi);
}

long plug_tail(PlugInst *pi) { return pi && pi->ops->tail ? pi->ops->tail(pi) : 0; }

int plug_wants_restart(const PlugInst *pi) { return pi && atomic_load(&((PlugInst *)pi)->want_restart); }

int plug_restart(PlugInst *pi)
{
    if (!pi) return 0;
    atomic_store(&pi->want_restart, 0);
    stop_exclusive(pi);
    memset(pi->held, 0, sizeof pi->held);       /* (a restarted plugin has no notes on) */
    return pi->ops->restart(pi);
}

const char *plug_id(const PlugInst *pi) { return pi ? pi->id : ""; }
int plug_is_instrument(const PlugInst *pi) { return pi && pi->instrument; }
int plug_latency(const PlugInst *pi) { return pi ? pi->latency : 0; }

int plug_params_alloc(PlugInst *pi, int np)
{
    free(pi->pinfo);
    free(pi->val);
    free(pi->aval);
    pi->np = 0;
    pi->pinfo = calloc((size_t)(np > 0 ? np : 1), sizeof *pi->pinfo);
    pi->val = calloc((size_t)(np > 0 ? np : 1), sizeof *pi->val);
    pi->aval = calloc((size_t)(np > 0 ? np : 1), sizeof *pi->aval);
    if (!pi->pinfo || !pi->val || !pi->aval) return -1;
    pi->np = np;
    return 0;
}

/* ---- the queues: one producer, one consumer, no locks (the consumer never waits) */

static int q_push(PlugQueue *q, PlugMsg m)
{
    unsigned h = atomic_load_explicit(&q->head, memory_order_relaxed), t = atomic_load_explicit(&q->tail, memory_order_acquire);
    if (h - t >= PLUG_QUEUE) return 0;          /* full: dropped (the next move of that parameter catches up) */
    q->m[h % PLUG_QUEUE] = m;
    atomic_store_explicit(&q->head, h + 1, memory_order_release);
    return 1;
}

static int q_pop(PlugQueue *q, PlugMsg *m)
{
    unsigned t = atomic_load_explicit(&q->tail, memory_order_relaxed), h = atomic_load_explicit(&q->head, memory_order_acquire);
    if (t == h) return 0;
    *m = q->m[t % PLUG_QUEUE];
    atomic_store_explicit(&q->tail, t + 1, memory_order_release);
    return 1;
}

/* the interface's side (and the MIDI thread's): producers take turns, the audio thread never waits */
void plug_send(PlugInst *pi, PlugMsg m)
{
    while (atomic_flag_test_and_set_explicit(&pi->producing, memory_order_acquire)) {}
    if (q_push(pi->to_audio, m)) atomic_fetch_add_explicit(&pi->sent, 1, memory_order_release);
    atomic_flag_clear_explicit(&pi->producing, memory_order_release);
}

void plug_set_ui(PlugInst *pi, int i, double v)
{
    if (!pi || i < 0 || i >= pi->np) return;
    pi->val[i] = v;
    if (pi->ops->ui_param) pi->ops->ui_param(pi, i, v);
    plug_send(pi, (PlugMsg){PM_PARAM, 0, i, v});
}

void plug_note_ui(PlugInst *pi, int key, float vel, int on)
{
    if (pi && key >= 0 && key <= 127) plug_send(pi, (PlugMsg){(short)(on ? PM_NOTE_ON : PM_NOTE_OFF), (short)key, 0, vel});
}

/* the audio thread's side */
void plug_set_audio_at(PlugInst *pi, int i, double v, int frame)
{
    if (!pi || plug_starting(pi) || i < 0 || i >= pi->np) return;
    pi->aval[i] = v;
    frame = frame < 0 ? 0 : frame;
    for (int k = 0; k < pi->npend; k++)
        if (pi->pend[k].param == i && pi->pend[k].frame == frame) {
            pi->pend[k].v = v;
            return;
        }
    if (pi->npend >= PLUG_MAX_PEND) return;
    int k = pi->npend++;                        /* kept in frame order (formats hand them over in time order) */
    while (k > 0 && pi->pend[k - 1].frame > frame) {
        pi->pend[k] = pi->pend[k - 1];
        k--;
    }
    pi->pend[k] = (PlugPend){i, v, frame};
}

void plug_set_audio(PlugInst *pi, int i, double v) { plug_set_audio_at(pi, i, v, 0); }

double plug_get_audio(const PlugInst *pi, int i) { return pi && i >= 0 && i < pi->np ? pi->aval[i] : 0; }

void plug_note_audio(PlugInst *pi, int frame, int key, float vel, int on)
{
    if (!pi || pi->nnotes >= PLUG_MAX_NOTES || key < 0 || key > 127) return;
    if (on) pi->held[key]++;
    else if (pi->held[key]) pi->held[key]--;
    else return;                                /* (an off for a key that isn't on: a jump already let it go) */
    pi->notes[pi->nnotes++] = (PlugNote){frame < 0 ? 0 : frame, (short)key, (short)(on != 0), vel};
}

void plug_notes_release(PlugInst *pi)
{
    for (int key = 0; pi && key < 128; key++)
        if (pi->held[key]) {
            pi->held[key] = 1;                  /* (one off for the key, however many ons it had) */
            plug_note_audio(pi, 0, key, 0, 0);
            pi->held[key] = 0;
        }
}

/* what the interface sent, into this call's changes and notes (the audio role) */
static unsigned take_sent(PlugInst *pi)
{
    PlugMsg m;
    unsigned got = 0;
    while (q_pop(pi->to_audio, &m)) {
        if (m.kind == PM_PARAM) plug_set_audio(pi, m.i, m.v);
        else if (m.kind == PM_SYNC) {
            if (m.i >= 0 && m.i < pi->np) pi->aval[m.i] = m.v;
        } else plug_note_audio(pi, 0, m.key, (float)m.v, m.kind == PM_NOTE_ON);
        got++;
    }
    return got;
}

void plug_values_reread(PlugInst *pi)
{
    for (int i = 0; i < pi->np; i++) plug_send(pi, (PlugMsg){PM_SYNC, 0, i, pi->val[i]});
}

void plug_param_reported(PlugInst *pi, uint32_t id, double v)   /* the plugin moved one itself (the audio role) */
{
    int i = plug_param_index(pi, id);
    if (i < 0) return;
    pi->aval[i] = v;
    q_push(pi->to_ui, (PlugMsg){PM_PARAM, 0, i, v});
}

void plug_process(PlugInst *pi, float *b, int n, long frame, double beats, double bpm, int playing)
{
    if (!pi) return;
    if (!pi->active || plug_starting(pi)) {
        pi->nnotes = 0;
        return;
    }
    unsigned got = take_sent(pi);
    for (int i = 1; i < pi->nnotes; i++) {      /* in time order (stable: an off and an on at one frame keep theirs) */
        PlugNote x = pi->notes[i];
        int j = i;
        for (; j > 0 && pi->notes[j - 1].frame > x.frame; j--) pi->notes[j] = pi->notes[j - 1];
        pi->notes[j] = x;
    }
    pi->bpm = bpm > 0 ? bpm : 120;
    pi->playing = playing;
    int ni = 0;
    for (int done = 0; done < n;) {
        int k = n - done < PLUG_MAX_FRAMES ? n - done : PLUG_MAX_FRAMES;
        float *s = b + 2 * done;
        for (int i = 0; i < k; i++) {
            pi->in[0][i] = s[2 * i];
            pi->in[1][i] = s[2 * i + 1];
        }
        if (pi->in_ch == 1)
            for (int i = 0; i < k; i++) pi->in[0][i] = 0.5f * (pi->in[0][i] + pi->in[1][i]);
        int n0 = ni;
        while (ni < pi->nnotes && (pi->notes[ni].frame < done + k || done + k >= n)) {
            pi->notes[ni].frame -= done;
            if (pi->notes[ni].frame >= k) pi->notes[ni].frame = k - 1;
            ni++;
        }
        pi->beats = beats + done * pi->bpm / 60.0 / pi->rate;
        pi->song_frame = playing ? frame + done : pi->rolling ? frame : pi->song_frame;   /* stopped: the time holds still */
        pi->rolling = playing;
        pi->ops->run(pi, k, n0, ni, done == 0);
        for (int i = 0; i < k; i++) {
            s[2 * i] = pi->out[0][i];
            s[2 * i + 1] = pi->out[pi->out_ch > 1][i];
        }
        pi->steady += k;
        done += k;
    }
    pi->nnotes = 0;
    if (got) atomic_fetch_add_explicit(&pi->applied, got, memory_order_release);   /* (plug_save waits for these) */
}

static void nap_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec t = {0, ms * 1000000L};
    nanosleep(&t, NULL);
#endif
}

unsigned char *plug_save(PlugInst *pi, size_t *n, void (*lock)(int on))
{
    *n = 0;
    if (!pi) return NULL;
    /* Changes the interface sent should be in the saved state. The audio thread carries them in its next
     * call, so wait for that (without any lock: processing goes on). If no thread is processing this plugin
     * (it's switched off), hand them over here: with the audio thread held off, this thread may take the
     * audio role for the moment, and a flush is how CLAP takes changes outside processing. */
    unsigned want = atomic_load_explicit(&pi->sent, memory_order_acquire);
    for (int w = 0; w < 100 && atomic_load_explicit(&pi->applied, memory_order_acquire) < want; w++) nap_ms(1);
    if (atomic_load_explicit(&pi->applied, memory_order_acquire) < want) {
        if (lock) lock(1);
        plug_audio_enter();
        unsigned got = take_sent(pi);
        if (pi->npend && pi->ops->flush) pi->ops->flush(pi);
        atomic_fetch_add_explicit(&pi->applied, got, memory_order_release);
        plug_audio_leave();
        if (lock) lock(0);
    }
    return pi->ops->save(pi, n);
}

unsigned char *plug_save_wait(PlugInst *pi, size_t *n, void (*lock)(int on), int ms)
{
    if (!pi) { *n = 0; return NULL; }
    if (pi->ops == &PLUG_PROTECTED_OPS) {
        /* plug_save's sent-change handoff still applies; then the protected wait asks for fresh state. */
        unsigned char *old = plug_save(pi, n, lock);
        free(old);
        return plug_protected_save_wait(pi, n, ms);
    }
    return plug_save(pi, n, lock);
}

static char ref_error[MAX_PLUGS][200];
static char child_crash_id[128];
static long child_crash_frame;
static atomic_int child_crashed;
void plug_child_crash_clear(void)
{
    atomic_store_explicit(&child_crashed, 0, memory_order_release);
    child_crash_id[0] = 0;
    child_crash_frame = 0;
}
void plug_child_crash_note(const char *id, long frame)
{
    if (atomic_load_explicit(&child_crashed, memory_order_acquire)) return;
    snprintf(child_crash_id, sizeof child_crash_id, "%s", id ? id : "");
    child_crash_frame = frame > 0 ? frame : 0;
    atomic_store_explicit(&child_crashed, 1, memory_order_release);
}
int plug_child_crash_take(char *id, size_t n, long *frame)
{
    if (!atomic_load_explicit(&child_crashed, memory_order_acquire)) return 0;
    snprintf(id, n, "%s", child_crash_id);
    if (frame) *frame = child_crash_frame;
    return 1;
}

void plug_ref_set_error(int ref, const char *err)
{
    if (ref >= 0 && ref < MAX_PLUGS) snprintf(ref_error[ref], sizeof ref_error[ref], "%s", err ? err : "");
}
const char *plug_ref_error(int ref) { return ref >= 0 && ref < MAX_PLUGS ? ref_error[ref] : ""; }

/* One value, not a walk over open_insts: the audio thread sets it while other threads open and close
 * plugins (an export, mixer_plugins_sync), so the instance list isn't safe to touch from here. */
static atomic_int live_cb_frames;
void plug_set_callback_frames_all(int frames) { atomic_store_explicit(&live_cb_frames, frames, memory_order_relaxed); }
int plug_live_callback_frames(void) { return atomic_load_explicit(&live_cb_frames, memory_order_relaxed); }

int plug_state_set(PlugInst *pi, const void *data, size_t n, char *err, size_t errlen)
{
    if (!pi) { snprintf(err, errlen, "no plugin"); return -1; }
    if (n > PLUG_STATE_MAX) { snprintf(err, errlen, "state is too large"); return -1; }
    if (pi->ops->set_state) return pi->ops->set_state(pi, data, n, err, errlen);
    if (pi->ops == &PLUG_PROTECTED_OPS) return -1;   /* protected reports its own error */
    snprintf(err, errlen, "this plugin can't load state while it runs");
    return -1;
}

int plug_nparams(const PlugInst *pi) { return pi ? pi->np : 0; }
const PlugParam *plug_param(const PlugInst *pi, int i) { return pi && i >= 0 && i < pi->np ? &pi->pinfo[i] : NULL; }
double plug_get(const PlugInst *pi, int i) { return pi && i >= 0 && i < pi->np ? pi->val[i] : 0; }   /* the interface's copy */

int plug_param_index(const PlugInst *pi, uint32_t id)
{
    for (int i = 0; pi && i < pi->np; i++)
        if (pi->pinfo[i].id == id) return i;
    return -1;
}

void plug_value_text(const PlugInst *pi, int i, double v, char *buf, size_t n)
{
    if (pi && i >= 0 && i < pi->np && pi->ops->value_text(pi, i, v, buf, n)) return;
    snprintf(buf, n, "%.2f", v);
}

/* ---- windows */

int plug_has_gui(PlugInst *pi) { return pi && pi->ops->has_gui(pi); }
int plug_gui_is_open(const PlugInst *pi) { return pi && pi->gui_open; }
int plug_gui_resizable(PlugInst *pi) { return pi && pi->gui_open && pi->ops->gui_resizable(pi); }

int plug_gui_open(PlugInst *pi, uintptr_t parent, int *w, int *h)
{
    if (!pi || pi->gui_open) return 0;
    pi->gui_resize = pi->gui_closed = 0;
    pi->gui_open = pi->ops->gui_open(pi, parent, w, h);
    return pi->gui_open;
}

void plug_gui_close(PlugInst *pi)
{
    if (!pi || !pi->gui_open) return;
    pi->ops->gui_close(pi);
    pi->gui_open = 0;
}

void plug_gui_set_size(PlugInst *pi, int *w, int *h)
{
    if (pi && pi->gui_open) pi->ops->gui_set_size(pi, w, h);
}

int plug_gui_take_resize(PlugInst *pi, int *w, int *h)
{
    if (!pi || !pi->gui_resize) return 0;
    pi->gui_resize = 0;
    *w = pi->gui_resize_w, *h = pi->gui_resize_h;
    return 1;
}

int plug_gui_take_closed(PlugInst *pi)
{
    if (!pi || !pi->gui_closed) return 0;
    pi->gui_closed = 0;
    return 1;
}

/* ---- timers and file descriptors (what plugins' windows run on, on Linux) */

int plug_timer_add(PlugInst *pi, int period_ms, PlugTimerFn fn, void *ctx)
{
    if (pi->ntimers >= PLUG_MAX_TIMERS) return -1;
    int id = ++pi->next_timer;
    pi->timers[pi->ntimers++] = (typeof(pi->timers[0])){id, period_ms < 1 ? 1 : period_ms, now_ms() + period_ms, fn, ctx};
    return id;
}

void plug_timer_remove(PlugInst *pi, int id)
{
    for (int i = 0; i < pi->ntimers; i++)
        if (pi->timers[i].id == id) pi->timers[i--] = pi->timers[--pi->ntimers];
}

int plug_fd_add(PlugInst *pi, int fd, int flags, PlugFdFn fn, void *ctx)
{
    if (pi->nfds >= PLUG_MAX_FDS) return 0;
    pi->fds[pi->nfds++] = (typeof(pi->fds[0])){fd, flags, fn, ctx};
    return 1;
}

void plug_fd_modify(PlugInst *pi, int fd, int flags)
{
    for (int i = 0; i < pi->nfds; i++)
        if (pi->fds[i].fd == fd) pi->fds[i].flags = flags;
}

void plug_fd_remove(PlugInst *pi, int fd)
{
    for (int i = 0; i < pi->nfds; i++)
        if (pi->fds[i].fd == fd) pi->fds[i--] = pi->fds[--pi->nfds];
}

/* One instance's main-thread idle work: its on_main_thread callback, timers and file descriptors.
 * It never drains to_ui: whichever thread consumes that queue does so itself. */
void plug_idle_main(PlugInst *pi)
{
    double t = now_ms();
    pi->ops->idle(pi);
    for (int k = 0; k < pi->ntimers; k++)
        if (t >= pi->timers[k].next) {
            pi->timers[k].next = t + pi->timers[k].period_ms;
            pi->timers[k].fn(pi, pi->timers[k].ctx, pi->timers[k].id);
        }
#ifndef _WIN32
    for (int k = 0; k < pi->nfds; k++) {
        struct pollfd p = {pi->fds[k].fd, (short)(((pi->fds[k].flags & 1) ? POLLIN : 0) | ((pi->fds[k].flags & 2) ? POLLOUT : 0)), 0};
        if (poll(&p, 1, 0) > 0 && p.revents) {
            int fl = ((p.revents & POLLIN) ? 1 : 0) | ((p.revents & POLLOUT) ? 2 : 0) | ((p.revents & (POLLERR | POLLHUP)) ? 4 : 0);
            pi->fds[k].fn(pi, pi->fds[k].ctx, pi->fds[k].fd, fl);
        }
    }
#endif
}

void plug_idle(void)
{
    for (int i = 0; i < nopen; i++) {
        PlugInst *pi = open_insts[i];
        PlugMsg m;
        while (q_pop(pi->to_ui, &m))            /* what it reported while processing: the interface's copy */
            if (m.kind == PM_PARAM && m.i >= 0 && m.i < pi->np) pi->val[m.i] = m.v;
        plug_idle_main(pi);
    }
}
