/* tinydaw: hosting CLAP plugins. See plugin.h. The CLAP headers are in third_party/clap (MIT). */
#include "plugin.h"
#include "compat.h"

#include <clap/clap.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#define LIST_SEP ';'
static DWORD main_thread;
static int on_main(void) { return GetCurrentThreadId() == main_thread; }
static void note_main(void) { if (!main_thread) main_thread = GetCurrentThreadId(); }
static void *lib_open(const char *path) { return LoadLibraryA(path); }
static void *lib_sym(void *lib, const char *name) { return (void *)GetProcAddress((HMODULE)lib, name); }
#else
#include <dirent.h>
#include <dlfcn.h>
#include <pthread.h>
#include <sys/stat.h>
#define LIST_SEP ':'
static pthread_t main_thread;
static int main_known;
static int on_main(void) { return main_known && pthread_equal(pthread_self(), main_thread); }
static void note_main(void)
{
    if (!main_known) main_thread = pthread_self(), main_known = 1;
}
static void *lib_open(const char *path) { return dlopen(path, RTLD_NOW | RTLD_LOCAL); }
static void *lib_sym(void *lib, const char *name) { return dlsym(lib, name); }
#endif

#define MAX_FOUND 512
#define MAX_LIBS 256
#define MAX_FRAMES 4096         /* the most a process call gets; longer blocks go in pieces */
#define MAX_PEND 256            /* parameter changes waiting for the next process call */

/* ---- libraries: each .clap file is loaded and its entry initialised once, and kept for good */

typedef struct { char path[1100]; void *lib; const clap_plugin_entry_t *entry; } Lib;
static Lib libs[MAX_LIBS];
static int nlibs;

static const clap_plugin_entry_t *lib_entry(const char *path)
{
    for (int i = 0; i < nlibs; i++)
        if (!strcmp(libs[i].path, path)) return libs[i].entry;
    if (nlibs >= MAX_LIBS) return NULL;
    void *lib = lib_open(path);
    const clap_plugin_entry_t *e = lib ? lib_sym(lib, "clap_entry") : NULL;
    if (e && (!clap_version_is_compatible(e->clap_version) || !e->init(path))) e = NULL;
    Lib *l = &libs[nlibs++];          /* remembered even when it failed, so it isn't tried again */
    snprintf(l->path, sizeof l->path, "%s", path);
    l->lib = lib;
    l->entry = e;
    return e;
}

/* ---- finding plugins */

static PlugInfo found[MAX_FOUND];
static int nfound, scanned;

static int has_feature(const clap_plugin_descriptor_t *d, const char *f)
{
    for (const char *const *p = d->features; p && *p; p++)
        if (!strcmp(*p, f)) return 1;
    return 0;
}

static void scan_file(const char *path)
{
    const clap_plugin_entry_t *e = lib_entry(path);
    const clap_plugin_factory_t *f = e ? e->get_factory(CLAP_PLUGIN_FACTORY_ID) : NULL;
    if (!f) return;
    uint32_t n = f->get_plugin_count(f);
    for (uint32_t i = 0; i < n && nfound < MAX_FOUND; i++) {
        const clap_plugin_descriptor_t *d = f->get_plugin_descriptor(f, i);
        if (!d || !d->id || !clap_version_is_compatible(d->clap_version) || plug_find(d->id) >= 0) continue;
        PlugInfo *p = &found[nfound++];
        memset(p, 0, sizeof *p);
        snprintf(p->id, sizeof p->id, "%s", d->id);
        snprintf(p->name, sizeof p->name, "%s", d->name ? d->name : d->id);
        snprintf(p->vendor, sizeof p->vendor, "%s", d->vendor ? d->vendor : "");
        snprintf(p->path, sizeof p->path, "%s", path);
        p->index = (int)i;
        p->instrument = has_feature(d, CLAP_PLUGIN_FEATURE_INSTRUMENT);
        p->effect = has_feature(d, CLAP_PLUGIN_FEATURE_AUDIO_EFFECT) || has_feature(d, CLAP_PLUGIN_FEATURE_ANALYZER) ||
                    !p->instrument;
    }
}

static int is_clap(const char *name)
{
    size_t n = strlen(name);
    return n > 5 && !strcmp(name + n - 5, ".clap");
}

static void scan_dir(const char *dir, int depth)
{
    if (depth > 4) return;
#ifdef _WIN32
    char pat[1100];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.cFileName[0] == '.') continue;
        char path[1100];
        snprintf(path, sizeof path, "%s\\%s", dir, fd.cFileName);
        if (is_clap(fd.cFileName) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) scan_file(path);
        else if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) scan_dir(path, depth + 1);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char path[1100];
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) scan_dir(path, depth + 1);
        else if (is_clap(e->d_name)) scan_file(path);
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
    char dir[1100];
#ifdef _WIN32
    const char *cpf = getenv("COMMONPROGRAMFILES"), *lad = getenv("LOCALAPPDATA");
    if (cpf) snprintf(dir, sizeof dir, "%s\\CLAP", cpf), scan_dir(dir, 0);
    if (lad) snprintf(dir, sizeof dir, "%s\\Programs\\Common\\CLAP", lad), scan_dir(dir, 0);
#else
    const char *home = getenv("HOME");
    if (home) snprintf(dir, sizeof dir, "%s/.clap", home), scan_dir(dir, 0);
    scan_dir("/usr/lib/clap", 0);
    scan_dir("/usr/local/lib/clap", 0);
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

/* ---- a running plugin */

typedef struct { int param; double v; } Pend;

struct PlugInst {
    clap_host_t host;
    const clap_plugin_t *plugin;
    const clap_plugin_params_t *params;
    const clap_plugin_state_t *state;
    char id[128];
    int active, processing, in_ch, out_ch;
    int want_callback;
    int64_t steady;
    float *in[2], *out[2], *mono;
    int np;
    PlugParam *pinfo;
    clap_id *pid;
    double *val;
    Pend pend[MAX_PEND];
    int npend;
    clap_event_param_value_t ev[MAX_PEND];      /* the pending changes, as the process call hands them over */
    clap_event_transport_t tr;
    int nev;
};

static PlugInst *open_insts[256];
static int nopen;

static const void *CLAP_ABI host_ext(const clap_host_t *h, const char *id);
static void CLAP_ABI host_restart(const clap_host_t *h) { (void)h; }
static void CLAP_ABI host_process(const clap_host_t *h) { (void)h; }
static void CLAP_ABI host_callback(const clap_host_t *h) { ((PlugInst *)h->host_data)->want_callback = 1; }

static void CLAP_ABI log_msg(const clap_host_t *h, clap_log_severity s, const char *msg)
{
    (void)h;
    if (s >= CLAP_LOG_ERROR) fprintf(stderr, "plugin: %s\n", msg);
}
static bool CLAP_ABI is_main(const clap_host_t *h) { (void)h; return on_main(); }
static bool CLAP_ABI is_audio(const clap_host_t *h) { (void)h; return !on_main(); }
static void CLAP_ABI params_rescan(const clap_host_t *h, clap_param_rescan_flags f) { (void)h, (void)f; }
static void CLAP_ABI params_clear(const clap_host_t *h, clap_id id, clap_param_clear_flags f) { (void)h, (void)id, (void)f; }
static void CLAP_ABI params_flush(const clap_host_t *h) { (void)h; }
static void CLAP_ABI state_dirty(const clap_host_t *h) { (void)h; }

static const clap_host_log_t HOST_LOG = {log_msg};
static const clap_host_thread_check_t HOST_THREADS = {is_main, is_audio};
static const clap_host_params_t HOST_PARAMS = {params_rescan, params_clear, params_flush};
static const clap_host_state_t HOST_STATE = {state_dirty};

static const void *CLAP_ABI host_ext(const clap_host_t *h, const char *id)
{
    (void)h;
    if (!strcmp(id, CLAP_EXT_LOG)) return &HOST_LOG;
    if (!strcmp(id, CLAP_EXT_THREAD_CHECK)) return &HOST_THREADS;
    if (!strcmp(id, CLAP_EXT_PARAMS)) return &HOST_PARAMS;
    if (!strcmp(id, CLAP_EXT_STATE)) return &HOST_STATE;
    return NULL;
}

/* state streams: written into a growing buffer, read back from one */
typedef struct { unsigned char *buf; size_t n, cap, pos; } Stream;

static int64_t CLAP_ABI os_write(const clap_ostream_t *s, const void *data, uint64_t size)
{
    Stream *b = s->ctx;
    if (b->n + size > b->cap) {
        size_t cap = (b->n + size) * 2 + 256;
        unsigned char *nb = realloc(b->buf, cap);
        if (!nb) return -1;
        b->buf = nb, b->cap = cap;
    }
    memcpy(b->buf + b->n, data, size);
    b->n += size;
    return (int64_t)size;
}

static int64_t CLAP_ABI is_read(const clap_istream_t *s, void *data, uint64_t size)
{
    Stream *b = s->ctx;
    size_t k = b->n - b->pos < size ? b->n - b->pos : size;
    memcpy(data, b->buf + b->pos, k);
    b->pos += k;
    return (int64_t)k;
}

static int main_channels(const clap_plugin_t *p, int input)
{
    const clap_plugin_audio_ports_t *ap = p->get_extension(p, CLAP_EXT_AUDIO_PORTS);
    if (!ap) return input ? 2 : 2;
    if (!ap->count(p, input)) return 0;
    clap_audio_port_info_t info;
    if (!ap->get(p, 0, input, &info)) return 2;
    return info.channel_count >= 2 ? 2 : (int)info.channel_count;
}

static void read_params(PlugInst *pi)
{
    pi->np = pi->params ? (int)pi->params->count(pi->plugin) : 0;
    pi->pinfo = calloc((size_t)(pi->np ? pi->np : 1), sizeof *pi->pinfo);
    pi->pid = calloc((size_t)(pi->np ? pi->np : 1), sizeof *pi->pid);
    pi->val = calloc((size_t)(pi->np ? pi->np : 1), sizeof *pi->val);
    if (!pi->pinfo || !pi->pid || !pi->val) {
        pi->np = 0;
        return;
    }
    for (int i = 0; i < pi->np; i++) {
        clap_param_info_t info;
        memset(&info, 0, sizeof info);
        if (!pi->params->get_info(pi->plugin, (uint32_t)i, &info)) continue;
        PlugParam *q = &pi->pinfo[i];
        snprintf(q->name, sizeof q->name, "%.63s", info.name);
        if (!q->name[0]) snprintf(q->name, sizeof q->name, "Setting %d", i + 1);   /* (some plugins leave it blank) */
        q->min = info.min_value, q->max = info.max_value, q->def = info.default_value;
        q->stepped = (info.flags & CLAP_PARAM_IS_STEPPED) != 0;
        q->hidden = (info.flags & (CLAP_PARAM_IS_HIDDEN | CLAP_PARAM_IS_READONLY)) != 0;
        pi->pid[i] = info.id;
        if (!pi->params->get_value(pi->plugin, info.id, &pi->val[i])) pi->val[i] = info.default_value;
    }
}

PlugInst *plug_open(const char *id, double rate, const void *state, size_t n, char *err, size_t errlen)
{
    note_main();
    plug_scan(NULL);
    const PlugInfo *info = plug_info(plug_find(id));
    if (!info) {
        snprintf(err, errlen, "%s isn't installed", id);
        return NULL;
    }
    const clap_plugin_entry_t *e = lib_entry(info->path);
    const clap_plugin_factory_t *f = e ? e->get_factory(CLAP_PLUGIN_FACTORY_ID) : NULL;
    PlugInst *pi = calloc(1, sizeof *pi);
    if (!f || !pi) {
        free(pi);
        snprintf(err, errlen, "%s won't load", info->name);
        return NULL;
    }
    pi->host = (clap_host_t){CLAP_VERSION_INIT, pi, "tinydaw", "tinydaw", "", "1", host_ext, host_restart, host_process,
                             host_callback};
    snprintf(pi->id, sizeof pi->id, "%s", id);
    pi->plugin = f->create_plugin(f, &pi->host, id);
    if (!pi->plugin || !pi->plugin->init(pi->plugin)) {
        if (pi->plugin) pi->plugin->destroy(pi->plugin);
        free(pi);
        snprintf(err, errlen, "%s wouldn't start", info->name);
        return NULL;
    }
    const clap_plugin_t *p = pi->plugin;
    pi->params = p->get_extension(p, CLAP_EXT_PARAMS);
    pi->state = p->get_extension(p, CLAP_EXT_STATE);
    pi->in_ch = main_channels(p, 1);
    pi->out_ch = main_channels(p, 0);
    for (int c = 0; c < 2; c++) {
        pi->in[c] = calloc(MAX_FRAMES, sizeof(float));
        pi->out[c] = calloc(MAX_FRAMES, sizeof(float));
    }
    if (state && n && pi->state) {
        Stream b = {(unsigned char *)state, n, n, 0};
        clap_istream_t is = {&b, is_read};
        pi->state->load(p, &is);
    }
    if (!pi->in[0] || !pi->in[1] || !pi->out[0] || !pi->out[1] || pi->out_ch < 1 ||
        !p->activate(p, rate, 1, MAX_FRAMES)) {
        snprintf(err, errlen, "%s wouldn't start at %.0f Hz", info->name, rate);
        plug_close(pi);
        return NULL;
    }
    pi->active = 1;
    read_params(pi);
    if (nopen < (int)(sizeof open_insts / sizeof open_insts[0])) open_insts[nopen++] = pi;
    return pi;
}

void plug_close(PlugInst *pi)
{
    if (!pi) return;
    for (int i = 0; i < nopen; i++)
        if (open_insts[i] == pi) open_insts[i] = open_insts[--nopen];
    const clap_plugin_t *p = pi->plugin;
    if (pi->processing && p->stop_processing) p->stop_processing(p);   /* (the audio thread isn't running it now) */
    if (pi->active) p->deactivate(p);
    p->destroy(p);
    for (int c = 0; c < 2; c++) {
        free(pi->in[c]);
        free(pi->out[c]);
    }
    free(pi->pinfo);
    free(pi->pid);
    free(pi->val);
    free(pi);
}

/* events handed to the plugin: the transport first, then the waiting parameter changes */
static uint32_t CLAP_ABI in_size(const clap_input_events_t *l) { return (uint32_t)((PlugInst *)l->ctx)->nev; }
static const clap_event_header_t *CLAP_ABI in_get(const clap_input_events_t *l, uint32_t i)
{
    PlugInst *pi = l->ctx;
    return i < (uint32_t)pi->nev ? &pi->ev[i].header : NULL;
}
static bool CLAP_ABI out_push(const clap_output_events_t *l, const clap_event_header_t *h)
{
    PlugInst *pi = l->ctx;              /* the plugin moved a parameter itself: keep our copy right */
    if (h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_VALUE) {
        const clap_event_param_value_t *e = (const void *)h;
        for (int i = 0; i < pi->np; i++)
            if (pi->pid[i] == e->param_id) pi->val[i] = e->value;
    }
    return true;
}

static void take_pending(PlugInst *pi)
{
    pi->nev = 0;
    for (int k = 0; k < pi->npend; k++) {
        int i = pi->pend[k].param;
        if (i < 0 || i >= pi->np) continue;
        pi->ev[pi->nev++] = (clap_event_param_value_t){
            {sizeof(clap_event_param_value_t), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0},
            pi->pid[i], NULL, -1, -1, -1, -1, pi->pend[k].v};
    }
    pi->npend = 0;
}

void plug_process(PlugInst *pi, float *b, int n, double beats, double bpm, int playing)
{
    if (!pi || !pi->active) return;
    const clap_plugin_t *p = pi->plugin;
    if (!pi->processing) {
        if (p->start_processing && !p->start_processing(p)) return;
        pi->processing = 1;
    }
    for (int done = 0; done < n;) {
        int k = n - done < MAX_FRAMES ? n - done : MAX_FRAMES;
        float *s = b + 2 * done;
        for (int i = 0; i < k; i++) {
            pi->in[0][i] = s[2 * i];
            pi->in[1][i] = s[2 * i + 1];
        }
        if (pi->in_ch == 1)
            for (int i = 0; i < k; i++) pi->in[0][i] = 0.5f * (pi->in[0][i] + pi->in[1][i]);
        take_pending(pi);
        pi->tr = (clap_event_transport_t){
            {sizeof(clap_event_transport_t), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0},
            CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE | (playing ? CLAP_TRANSPORT_IS_PLAYING : 0),
            (clap_beattime)(beats * CLAP_BEATTIME_FACTOR), 0, bpm, 0, 0, 0, 0, 0, 0, 0, 4, 4};
        clap_audio_buffer_t in = {pi->in, NULL, (uint32_t)pi->in_ch, 0, 0}, out = {pi->out, NULL, (uint32_t)pi->out_ch, 0, 0};
        clap_input_events_t ie = {pi, in_size, in_get};
        clap_output_events_t oe = {pi, out_push};
        clap_process_t pr = {pi->steady, (uint32_t)k, &pi->tr, &in, &out, pi->in_ch ? 1 : 0, 1, &ie, &oe};
        if (p->process(p, &pr) != CLAP_PROCESS_ERROR)
            for (int i = 0; i < k; i++) {
                s[2 * i] = pi->out[0][i];
                s[2 * i + 1] = pi->out[pi->out_ch > 1][i];
            }
        pi->steady += k;
        done += k;
    }
}

unsigned char *plug_save(PlugInst *pi, size_t *n)
{
    *n = 0;
    if (!pi || !pi->state) return NULL;
    if (pi->npend && pi->params && pi->params->flush) {   /* changes the audio hasn't carried yet (it's locked) */
        take_pending(pi);
        clap_input_events_t ie = {pi, in_size, in_get};
        clap_output_events_t oe = {pi, out_push};
        pi->params->flush(pi->plugin, &ie, &oe);
        pi->nev = 0;
    }
    Stream b = {0};
    clap_ostream_t os = {&b, os_write};
    if (!pi->state->save(pi->plugin, &os)) {
        free(b.buf);
        return NULL;
    }
    *n = b.n;
    return b.buf ? b.buf : malloc(1);
}

int plug_nparams(const PlugInst *pi) { return pi ? pi->np : 0; }
const PlugParam *plug_param(const PlugInst *pi, int i) { return pi && i >= 0 && i < pi->np ? &pi->pinfo[i] : NULL; }
double plug_get(const PlugInst *pi, int i) { return pi && i >= 0 && i < pi->np ? pi->val[i] : 0; }
const char *plug_id(const PlugInst *pi) { return pi ? pi->id : ""; }

void plug_set(PlugInst *pi, int i, double v)
{
    if (!pi || i < 0 || i >= pi->np) return;
    pi->val[i] = v;
    for (int k = 0; k < pi->npend; k++)
        if (pi->pend[k].param == i) {
            pi->pend[k].v = v;
            return;
        }
    if (pi->npend < MAX_PEND) pi->pend[pi->npend++] = (Pend){i, v};
}

void plug_value_text(const PlugInst *pi, int i, double v, char *buf, size_t n)
{
    if (pi && pi->params && pi->params->value_to_text && i >= 0 && i < pi->np &&
        pi->params->value_to_text(pi->plugin, pi->pid[i], v, buf, (uint32_t)n))
        return;
    snprintf(buf, n, "%.2f", v);
}

void plug_idle(void)
{
    for (int i = 0; i < nopen; i++)
        if (open_insts[i]->want_callback) {
            open_insts[i]->want_callback = 0;
            if (open_insts[i]->plugin->on_main_thread) open_insts[i]->plugin->on_main_thread(open_insts[i]->plugin);
        }
}
