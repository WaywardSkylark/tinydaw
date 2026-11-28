/* tinydaw: plugins, the part both formats share: finding them, the parameter cache, queued notes and
 * parameter changes, audio in pieces, timers and file descriptors, and windows. See plugin.h. */
#include "plugin_impl.h"
#include "compat.h"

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
#include <poll.h>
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
        if (snprintf(path, sizeof path, "%s\\%s", dir, fd.cFileName) >= (int)sizeof path) continue;
        int is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char path[1100];
        if (snprintf(path, sizeof path, "%s/%s", dir, e->d_name) >= (int)sizeof path) continue;
        struct stat st;
        if (stat(path, &st) != 0) continue;
        int is_dir = S_ISDIR(st.st_mode);
#endif
        if (ends_with(path, ".clap") && !is_dir) PLUG_CLAP_OPS.scan_file(path);
        else if (ends_with(path, ".vst3")) PLUG_VST3_OPS.scan_file(path);   /* a bundle folder, or one file */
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
    return nfound;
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

PlugInst *plug_open(const char *id, double rate, const void *state, size_t n, char *err, size_t errlen)
{
    note_main();
    plug_scan(NULL);
    const PlugInfo *info = plug_info(plug_find(id));
    if (!info) {
        snprintf(err, errlen, "%s isn't installed", id);
        return NULL;
    }
    PlugInst *pi = calloc(1, sizeof *pi);
    if (!pi) {
        snprintf(err, errlen, "out of memory");
        return NULL;
    }
    pi->ops = OPS[info->format];
    pi->rate = rate;
    pi->in_ch = pi->out_ch = 2;
    snprintf(pi->id, sizeof pi->id, "%s", id);
    for (int c = 0; c < 2; c++) {
        pi->in[c] = calloc(PLUG_MAX_FRAMES, sizeof(float));
        pi->out[c] = calloc(PLUG_MAX_FRAMES, sizeof(float));
    }
    if (!pi->in[0] || !pi->in[1] || !pi->out[0] || !pi->out[1] || pi->ops->open(pi, info, state, n, err, errlen) != 0) {
        for (int c = 0; c < 2; c++) free(pi->in[c]), free(pi->out[c]);
        free(pi->pinfo);
        free(pi->val);
        free(pi);
        return NULL;
    }
    pi->active = 1;
    if (nopen < (int)(sizeof open_insts / sizeof open_insts[0])) open_insts[nopen++] = pi;
    return pi;
}

void plug_close(PlugInst *pi)
{
    if (!pi) return;
    for (int i = 0; i < nopen; i++)
        if (open_insts[i] == pi) open_insts[i] = open_insts[--nopen];
    if (pi->gui_open) plug_gui_close(pi);
    pi->ops->close(pi);
    for (int c = 0; c < 2; c++) free(pi->in[c]), free(pi->out[c]);
    free(pi->pinfo);
    free(pi->val);
    free(pi);
}

const char *plug_id(const PlugInst *pi) { return pi ? pi->id : ""; }
int plug_is_instrument(const PlugInst *pi) { return pi && pi->instrument; }
int plug_latency(const PlugInst *pi) { return pi ? pi->latency : 0; }

int plug_params_alloc(PlugInst *pi, int np)
{
    free(pi->pinfo);
    free(pi->val);
    pi->np = 0;
    pi->pinfo = calloc((size_t)(np > 0 ? np : 1), sizeof *pi->pinfo);
    pi->val = calloc((size_t)(np > 0 ? np : 1), sizeof *pi->val);
    if (!pi->pinfo || !pi->val) return -1;
    pi->np = np;
    return 0;
}

void plug_param_reported(PlugInst *pi, uint32_t id, double v)
{
    int i = plug_param_index(pi, id);
    if (i >= 0) pi->val[i] = v;
}

void plug_note(PlugInst *pi, int frame, int key, float vel, int on)
{
    if (!pi || pi->nnotes >= PLUG_MAX_NOTES || key < 0 || key > 127) return;
    pi->notes[pi->nnotes++] = (PlugNote){frame < 0 ? 0 : frame, (short)key, (short)(on != 0), vel};
}

void plug_process(PlugInst *pi, float *b, int n, double beats, double bpm, int playing)
{
    if (!pi) return;
    if (!pi->active) {
        pi->nnotes = 0;
        return;
    }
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
        pi->ops->run(pi, k, n0, ni, done == 0);
        for (int i = 0; i < k; i++) {
            s[2 * i] = pi->out[0][i];
            s[2 * i + 1] = pi->out[pi->out_ch > 1][i];
        }
        pi->steady += k;
        done += k;
    }
    pi->nnotes = 0;
}

unsigned char *plug_save(PlugInst *pi, size_t *n)
{
    *n = 0;
    return pi ? pi->ops->save(pi, n) : NULL;
}

int plug_nparams(const PlugInst *pi) { return pi ? pi->np : 0; }
const PlugParam *plug_param(const PlugInst *pi, int i) { return pi && i >= 0 && i < pi->np ? &pi->pinfo[i] : NULL; }
double plug_get(const PlugInst *pi, int i) { return pi && i >= 0 && i < pi->np ? pi->val[i] : 0; }

int plug_param_index(const PlugInst *pi, uint32_t id)
{
    for (int i = 0; pi && i < pi->np; i++)
        if (pi->pinfo[i].id == id) return i;
    return -1;
}

void plug_set(PlugInst *pi, int i, double v)
{
    if (!pi || i < 0 || i >= pi->np) return;
    pi->val[i] = v;
    for (int k = 0; k < pi->npend; k++)
        if (pi->pend[k].param == i) {
            pi->pend[k].v = v;
            return;
        }
    if (pi->npend < PLUG_MAX_PEND) pi->pend[pi->npend++] = (PlugPend){i, v};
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

void plug_idle(void (*lock)(int on))
{
    double t = now_ms();
    for (int i = 0; i < nopen; i++) {
        PlugInst *pi = open_insts[i];
        pi->ops->idle(pi, lock);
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
}
