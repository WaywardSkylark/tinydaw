/* SPDX-License-Identifier: MIT */
/* tinydaw: CLAP plugins (the headers are in third_party/clap, MIT). See plugin_impl.h for the interface. */
#include "plugin_impl.h"

#include <clap/clap.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define GUI_API CLAP_WINDOW_API_WIN32
#else
#define GUI_API CLAP_WINDOW_API_X11
#endif

/* ---- libraries: each .clap file is loaded and its entry initialised once, and kept for good */

#define MAX_LIBS 256
typedef struct { char path[1100]; const clap_plugin_entry_t *entry; } Lib;
static Lib libs[MAX_LIBS];
static int nlibs;

static const clap_plugin_entry_t *lib_entry(const char *path)
{
    for (int i = 0; i < nlibs; i++)
        if (!strcmp(libs[i].path, path)) return libs[i].entry;
    if (nlibs >= MAX_LIBS) return NULL;
    void *lib = plug_lib_open(path);
    const clap_plugin_entry_t *e = lib ? plug_lib_sym(lib, "clap_entry") : NULL;
    TR(NULL, "clap_plugin_entry.init", T_MAIN, 0);
    if (e && (!clap_version_is_compatible(e->clap_version) || !e->init(path))) e = NULL;
    Lib *l = &libs[nlibs++];          /* remembered even when it failed, so it isn't tried again */
    snprintf(l->path, sizeof l->path, "%s", path);
    l->entry = e;
    return e;
}

static int has_feature(const clap_plugin_descriptor_t *d, const char *f)
{
    for (const char *const *p = d->features; p && *p; p++)
        if (!strcmp(*p, f)) return 1;
    return 0;
}

static void scan_file(const char *path)
{
    const clap_plugin_entry_t *e = lib_entry(path);
    TR(NULL, "clap_plugin_entry.get_factory", T_ANY, 0);
    const clap_plugin_factory_t *f = e ? e->get_factory(CLAP_PLUGIN_FACTORY_ID) : NULL;
    if (!f) return;
    TR(NULL, "clap_plugin_factory.get_plugin_count", T_ANY, 0);
    uint32_t n = f->get_plugin_count(f);
    for (uint32_t i = 0; i < n; i++) {
        TR(NULL, "clap_plugin_factory.get_plugin_descriptor", T_ANY, 0);
        const clap_plugin_descriptor_t *d = f->get_plugin_descriptor(f, i);
        if (!d || !d->id || !clap_version_is_compatible(d->clap_version)) continue;
        PlugInfo p;
        memset(&p, 0, sizeof p);
        snprintf(p.id, sizeof p.id, "%s", d->id);
        snprintf(p.name, sizeof p.name, "%s", d->name ? d->name : d->id);
        snprintf(p.vendor, sizeof p.vendor, "%s", d->vendor ? d->vendor : "");
        snprintf(p.path, sizeof p.path, "%s", path);
        p.format = PLUG_CLAP;
        p.index = (int)i;
        p.instrument = has_feature(d, CLAP_PLUGIN_FEATURE_INSTRUMENT);
        p.effect = has_feature(d, CLAP_PLUGIN_FEATURE_AUDIO_EFFECT) || has_feature(d, CLAP_PLUGIN_FEATURE_ANALYZER) ||
                   !p.instrument;
        plug_found(&p);
    }
}

/* ---- a running plugin */

typedef union {
    clap_event_header_t h;
    clap_event_param_value_t p;
    clap_event_note_t n;
    clap_event_midi_t m;
    clap_event_transport_t t;
} Ev;

typedef struct {
    clap_host_t host;
    PlugInst *pi;
    const clap_plugin_t *plugin;
    const clap_plugin_params_t *params;
    const clap_plugin_state_t *state;
    const clap_plugin_gui_t *gui;
    const clap_plugin_timer_support_t *timer;
    const clap_plugin_posix_fd_support_t *fdsup;
    const clap_plugin_latency_t *lat;
    const clap_plugin_tail_t *tail;
    int midi_notes;             /* its note input only takes MIDI */
    atomic_int want_callback;
    int gui_created;
    Ev ev[PLUG_MAX_PEND + PLUG_MAX_NOTES + 1];
    const clap_event_header_t *evp[PLUG_MAX_PEND + PLUG_MAX_NOTES + 1];
    int nev;
} Clap;

#define CL(pi) ((Clap *)(pi)->impl)
#define HOST_CL(h) ((Clap *)(h)->host_data)

static const void *CLAP_ABI host_ext(const clap_host_t *h, const char *id);
static void CLAP_ABI host_restart(const clap_host_t *h)
{
    TR_IN(HOST_CL(h)->pi, "clap_host.request_restart", T_ANY);
    atomic_store(&HOST_CL(h)->pi->want_restart, 1);   /* the main thread does it (mixer_plugins_sync) */
}
static void CLAP_ABI host_process(const clap_host_t *h) { TR_IN(HOST_CL(h)->pi, "clap_host.request_process", T_ANY); }
static void CLAP_ABI host_callback(const clap_host_t *h)
{
    TR_IN(HOST_CL(h)->pi, "clap_host.request_callback", T_ANY);
    atomic_store(&HOST_CL(h)->want_callback, 1);
}

static void CLAP_ABI log_msg(const clap_host_t *h, clap_log_severity s, const char *msg)
{
    (void)h;
    if (s >= CLAP_LOG_ERROR) fprintf(stderr, "plugin: %s\n", msg);
}
static bool CLAP_ABI is_main(const clap_host_t *h) { (void)h; return plug_on_main(); }
static bool CLAP_ABI is_audio(const clap_host_t *h) { (void)h; return plug_in_audio(); }   /* the role, not the OS thread */
static void CLAP_ABI params_rescan(const clap_host_t *h, clap_param_rescan_flags f)
{
    TR_IN(HOST_CL(h)->pi, "clap_host_params.rescan", T_MAIN);
    if (f & (CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_ALL)) atomic_store(&HOST_CL(h)->pi->want_rescan, 1);   /* (read at idle) */
}
static void CLAP_ABI params_clear(const clap_host_t *h, clap_id id, clap_param_clear_flags f) { (void)id, (void)f; TR_IN(HOST_CL(h)->pi, "clap_host_params.clear", T_MAIN); }
static void CLAP_ABI params_flush(const clap_host_t *h) { TR_IN(HOST_CL(h)->pi, "clap_host_params.request_flush", T_NOT_AUDIO); }
static void CLAP_ABI state_dirty(const clap_host_t *h) { TR_IN(HOST_CL(h)->pi, "clap_host_state.mark_dirty", T_MAIN); }
static void CLAP_ABI lat_changed(const clap_host_t *h)
{
    TR_IN(HOST_CL(h)->pi, "clap_host_latency.changed", T_MAIN);
    atomic_store(&HOST_CL(h)->pi->want_restart, 1);
}
static uint32_t CLAP_ABI np_dialects(const clap_host_t *h)
{
    TR_IN(HOST_CL(h)->pi, "clap_host_note_ports.supported_dialects", T_MAIN);
    return CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI;
}
static void CLAP_ABI np_rescan(const clap_host_t *h, uint32_t f) { (void)f; TR_IN(HOST_CL(h)->pi, "clap_host_note_ports.rescan", T_MAIN); }

static void CLAP_ABI gui_hints(const clap_host_t *h) { TR_IN(HOST_CL(h)->pi, "clap_host_gui.resize_hints_changed", T_ANY); }
static bool CLAP_ABI gui_resize(const clap_host_t *h, uint32_t w, uint32_t hh)
{
    PlugInst *pi = HOST_CL(h)->pi;
    TR_IN(pi, "clap_host_gui.request_resize", T_ANY);
    pi->gui_resize_w = (int)w, pi->gui_resize_h = (int)hh, pi->gui_resize = 1;
    return true;
}
static bool CLAP_ABI gui_show(const clap_host_t *h) { (void)h; return true; }
static bool CLAP_ABI gui_hide(const clap_host_t *h) { (void)h; return true; }
static void CLAP_ABI gui_closed(const clap_host_t *h, bool destroyed)
{
    (void)destroyed;
    TR_IN(HOST_CL(h)->pi, "clap_host_gui.closed", T_MAIN);
    HOST_CL(h)->pi->gui_closed = 1;
}

static void on_timer(PlugInst *pi, void *ctx, int id)
{
    (void)ctx;
    TR(pi, "clap_plugin_timer_support.on_timer", T_MAIN, 0);
    if (CL(pi)->timer) CL(pi)->timer->on_timer(CL(pi)->plugin, (clap_id)id);
}
static bool CLAP_ABI timer_add(const clap_host_t *h, uint32_t ms, clap_id *id)
{
    TR_IN(HOST_CL(h)->pi, "clap_host_timer_support.register_timer", T_MAIN);
    int k = plug_timer_add(HOST_CL(h)->pi, (int)ms, on_timer, NULL);
    if (k < 0) return false;
    *id = (clap_id)k;
    return true;
}
static bool CLAP_ABI timer_remove(const clap_host_t *h, clap_id id)
{
    TR_IN(HOST_CL(h)->pi, "clap_host_timer_support.unregister_timer", T_MAIN);
    plug_timer_remove(HOST_CL(h)->pi, (int)id);
    return true;
}

#ifndef _WIN32
static void on_fd(PlugInst *pi, void *ctx, int fd, int flags)
{
    (void)ctx;
    TR(pi, "clap_plugin_posix_fd_support.on_fd", T_MAIN, 0);
    if (CL(pi)->fdsup) CL(pi)->fdsup->on_fd(CL(pi)->plugin, fd, (clap_posix_fd_flags_t)flags);
}
static bool CLAP_ABI fd_add(const clap_host_t *h, int fd, clap_posix_fd_flags_t f)
{
    TR_IN(HOST_CL(h)->pi, "clap_host_posix_fd_support.register_fd", T_MAIN);
    return plug_fd_add(HOST_CL(h)->pi, fd, (int)f, on_fd, NULL);
}
static bool CLAP_ABI fd_mod(const clap_host_t *h, int fd, clap_posix_fd_flags_t f)
{
    TR_IN(HOST_CL(h)->pi, "clap_host_posix_fd_support.modify_fd", T_MAIN);
    plug_fd_modify(HOST_CL(h)->pi, fd, (int)f);
    return true;
}
static bool CLAP_ABI fd_remove(const clap_host_t *h, int fd)
{
    TR_IN(HOST_CL(h)->pi, "clap_host_posix_fd_support.unregister_fd", T_MAIN);
    plug_fd_remove(HOST_CL(h)->pi, fd);
    return true;
}
#endif

static const clap_host_log_t HOST_LOG = {log_msg};
static const clap_host_thread_check_t HOST_THREADS = {is_main, is_audio};
static const clap_host_params_t HOST_PARAMS = {params_rescan, params_clear, params_flush};
static const clap_host_state_t HOST_STATE = {state_dirty};
static const clap_host_latency_t HOST_LATENCY = {lat_changed};
static const clap_host_note_ports_t HOST_NOTE_PORTS = {np_dialects, np_rescan};
static const clap_host_gui_t HOST_GUI = {gui_hints, gui_resize, gui_show, gui_hide, gui_closed};
static const clap_host_timer_support_t HOST_TIMER = {timer_add, timer_remove};
#ifndef _WIN32
static const clap_host_posix_fd_support_t HOST_FD = {fd_add, fd_mod, fd_remove};
#endif

static const void *CLAP_ABI host_ext(const clap_host_t *h, const char *id)
{
    TR_IN(HOST_CL(h)->pi, "clap_host.get_extension", T_ANY);
    if (!strcmp(id, CLAP_EXT_LOG)) return &HOST_LOG;
    if (!strcmp(id, CLAP_EXT_THREAD_CHECK)) return &HOST_THREADS;
    if (!strcmp(id, CLAP_EXT_PARAMS)) return &HOST_PARAMS;
    if (!strcmp(id, CLAP_EXT_STATE)) return &HOST_STATE;
    if (!strcmp(id, CLAP_EXT_LATENCY)) return &HOST_LATENCY;
    if (!strcmp(id, CLAP_EXT_NOTE_PORTS)) return &HOST_NOTE_PORTS;
    if (!strcmp(id, CLAP_EXT_GUI)) return &HOST_GUI;
    if (!strcmp(id, CLAP_EXT_TIMER_SUPPORT)) return &HOST_TIMER;
#ifndef _WIN32
    if (!strcmp(id, CLAP_EXT_POSIX_FD_SUPPORT)) return &HOST_FD;
#endif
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

static int main_channels(PlugInst *pi, const clap_plugin_t *p, int input)
{
    (void)pi;
    const clap_plugin_audio_ports_t *ap = p->get_extension(p, CLAP_EXT_AUDIO_PORTS);
    if (!ap) return 2;
    TR(NULL, "clap_plugin_audio_ports.count", T_MAIN, 0);
    if (!ap->count(p, input)) return 0;
    clap_audio_port_info_t info;
    TR(NULL, "clap_plugin_audio_ports.get", T_MAIN, 0);
    if (!ap->get(p, 0, input, &info)) return 2;
    return info.channel_count >= 2 ? 2 : (int)info.channel_count;
}

static void read_params(PlugInst *pi)
{
    Clap *c = CL(pi);
    TR(pi, "clap_plugin_params.count", T_MAIN, 0);
    int np = c->params ? (int)c->params->count(c->plugin) : 0;
    if (plug_params_alloc(pi, np) != 0) return;
    for (int i = 0; i < np; i++) {
        clap_param_info_t info;
        memset(&info, 0, sizeof info);
        PlugParam *q = &pi->pinfo[i];
        TR(pi, "clap_plugin_params.get_info", T_MAIN, 0);
        if (!c->params->get_info(c->plugin, (uint32_t)i, &info)) {
            q->hidden = 1;
            continue;
        }
        snprintf(q->name, sizeof q->name, "%.63s", info.name);
        if (!q->name[0]) snprintf(q->name, sizeof q->name, "Setting %d", i + 1);   /* (some plugins leave it blank) */
        q->min = info.min_value, q->max = info.max_value, q->def = info.default_value;
        q->stepped = (info.flags & CLAP_PARAM_IS_STEPPED) != 0;
        q->hidden = (info.flags & (CLAP_PARAM_IS_HIDDEN | CLAP_PARAM_IS_READONLY)) != 0;
        q->id = info.id;
        TR(pi, "clap_plugin_params.get_value", T_MAIN, 0);
        if (!c->params->get_value(c->plugin, info.id, &pi->val[i])) pi->val[i] = info.default_value;
    }
}

static void note_input(PlugInst *pi)
{
    Clap *c = CL(pi);
    const clap_plugin_note_ports_t *np = c->plugin->get_extension(c->plugin, CLAP_EXT_NOTE_PORTS);
    clap_note_port_info_t info;
    TR(pi, "clap_plugin_note_ports.count/get", T_MAIN, 0);
    if (!np || !np->count(c->plugin, true) || !np->get(c->plugin, 0, true, &info)) return;
    pi->instrument = 1;
    c->midi_notes = !(info.supported_dialects & CLAP_NOTE_DIALECT_CLAP) && (info.supported_dialects & CLAP_NOTE_DIALECT_MIDI);
}

static int cl_open(PlugInst *pi, const PlugInfo *info, const void *state, size_t n, char *err, size_t errlen)
{
    const clap_plugin_entry_t *e = lib_entry(info->path);
    TR(pi, "clap_plugin_entry.get_factory", T_ANY, 0);
    const clap_plugin_factory_t *f = e ? e->get_factory(CLAP_PLUGIN_FACTORY_ID) : NULL;
    Clap *c = calloc(1, sizeof *c);
    if (!f || !c) {
        free(c);
        snprintf(err, errlen, "%s won't load", info->name);
        return -1;
    }
    pi->impl = c;
    c->pi = pi;
    c->host = (clap_host_t){CLAP_VERSION_INIT, c, "tinydaw", "tinydaw", "", "1", host_ext, host_restart, host_process,
                            host_callback};
    TR(pi, "clap_plugin_factory.create_plugin", T_ANY, 0);
    c->plugin = f->create_plugin(f, &c->host, info->id);
    TR(pi, "clap_plugin.init", T_MAIN, 0);
    if (!c->plugin || !c->plugin->init(c->plugin)) {
        if (c->plugin) c->plugin->destroy(c->plugin);
        free(c);
        snprintf(err, errlen, "%s wouldn't start", info->name);
        return -1;
    }
    const clap_plugin_t *p = c->plugin;
    c->params = p->get_extension(p, CLAP_EXT_PARAMS);
    c->state = p->get_extension(p, CLAP_EXT_STATE);
    c->gui = p->get_extension(p, CLAP_EXT_GUI);
    c->timer = p->get_extension(p, CLAP_EXT_TIMER_SUPPORT);
    c->fdsup = p->get_extension(p, CLAP_EXT_POSIX_FD_SUPPORT);
    c->lat = p->get_extension(p, CLAP_EXT_LATENCY);
    c->tail = p->get_extension(p, CLAP_EXT_TAIL);
    const clap_plugin_render_t *render = p->get_extension(p, CLAP_EXT_RENDER);
    if (render && pi->offline) {                /* an export: no real-time constraint, its best quality */
        TR(pi, "clap_plugin_render.set", T_MAIN, S_INACTIVE);
        render->set(p, CLAP_RENDER_OFFLINE);
    }
    pi->in_ch = main_channels(pi, p, 1);
    pi->out_ch = main_channels(pi, p, 0);
    note_input(pi);
    if (state && n && c->state) {
        Stream b = {(unsigned char *)state, n, n, 0};
        clap_istream_t is = {&b, is_read};
        TR(pi, "clap_plugin_state.load", T_MAIN, 0);
        c->state->load(p, &is);
    }
    TR(pi, "clap_plugin.activate", T_MAIN, S_INACTIVE);
    if (pi->out_ch < 1 || !p->activate(p, pi->rate, 1, PLUG_MAX_FRAMES)) {
        snprintf(err, errlen, "%s wouldn't start at %.0f Hz", info->name, pi->rate);
        TR(pi, "clap_plugin.destroy", T_MAIN, S_INACTIVE);
        p->destroy(p);
        free(c);
        return -1;
    }
    TR(pi, "clap_plugin_latency.get", T_MAIN, 0);
    pi->latency = c->lat ? (int)c->lat->get(p) : 0;
    read_params(pi);
    return 0;
}

static void cl_close(PlugInst *pi)
{
    Clap *c = CL(pi);
    const clap_plugin_t *p = c->plugin;
    if (pi->active) {                   /* (processing was stopped already: plug_close) */
        TR(pi, "clap_plugin.deactivate", T_MAIN, S_ACTIVE | S_NOT_PROC);
        p->deactivate(p);
        pi->active = 0;
    }
    TR(pi, "clap_plugin.destroy", T_MAIN, S_INACTIVE);
    p->destroy(p);
    free(c);
}

/* events handed to the plugin */
static uint32_t CLAP_ABI in_size(const clap_input_events_t *l) { return (uint32_t)((Clap *)l->ctx)->nev; }
static const clap_event_header_t *CLAP_ABI in_get(const clap_input_events_t *l, uint32_t i)
{
    Clap *c = l->ctx;
    return i < (uint32_t)c->nev ? c->evp[i] : NULL;
}
static bool CLAP_ABI out_push(const clap_output_events_t *l, const clap_event_header_t *h)
{
    Clap *c = l->ctx;                   /* the plugin moved a parameter itself: keep our copy right */
    TR_IN(c->pi, "clap_output_events.try_push", T_AUDIO | T_FLUSH);
    if (h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_VALUE)
        plug_param_reported(c->pi, ((const clap_event_param_value_t *)h)->param_id, ((const clap_event_param_value_t *)h)->value);
    return true;
}

static void push(Clap *c, const Ev *e) { c->ev[c->nev] = *e, c->evp[c->nev] = &c->ev[c->nev].h, c->nev++; }

static void add_params(PlugInst *pi, int frames)   /* each at its frame (the last one, if it's past this call) */
{
    Clap *c = CL(pi);
    for (int k = 0; k < pi->npend; k++) {
        int i = pi->pend[k].param, at = pi->pend[k].frame;
        if (i < 0 || i >= pi->np) continue;
        at = at >= frames ? (frames > 0 ? frames - 1 : 0) : at;
        Ev e = {.p = {{sizeof(clap_event_param_value_t), (uint32_t)at, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0},
                      pi->pinfo[i].id, NULL, -1, -1, -1, -1, pi->pend[k].v}};
        push(c, &e);
    }
    pi->npend = 0;
}

static int cl_run_events(PlugInst *pi, int k, int n0, int n1, int first, int process)
{
    Clap *c = CL(pi);
    const clap_plugin_t *p = c->plugin;
    c->nev = 0;
    Ev t = {.t = {{sizeof(clap_event_transport_t), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0},
                  CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE | (pi->playing ? CLAP_TRANSPORT_IS_PLAYING : 0),
                  (clap_beattime)(pi->beats * CLAP_BEATTIME_FACTOR), 0, pi->bpm, 0, 0, 0, 0, 0, 0, 0, 4, 4}};
    if (process) push(c, &t);
    if (first) add_params(pi, k);
    for (int i = n0; i < n1; i++) {
        const PlugNote *nt = &pi->notes[i];
        Ev e;
        if (c->midi_notes)
            e.m = (clap_event_midi_t){{sizeof(clap_event_midi_t), (uint32_t)nt->frame, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0},
                                      0, {(uint8_t)(nt->on ? 0x90 : 0x80), (uint8_t)nt->key, (uint8_t)(nt->vel * 127 + 0.5f)}};
        else
            e.n = (clap_event_note_t){{sizeof(clap_event_note_t), (uint32_t)nt->frame, CLAP_CORE_EVENT_SPACE_ID,
                                       (uint16_t)(nt->on ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF), 0},
                                      -1, 0, 0, nt->key, nt->vel};
        push(c, &e);
    }
    for (int a = 1; a < c->nev; a++) {          /* in time order, as CLAP requires (stable: a note keeps its place) */
        const clap_event_header_t *x = c->evp[a];
        int b = a;
        for (; b > 0 && c->evp[b - 1]->time > x->time; b--) c->evp[b] = c->evp[b - 1];
        c->evp[b] = x;
    }
    clap_input_events_t ie = {c, in_size, in_get};
    clap_output_events_t oe = {c, out_push};
    if (!process) {                     /* only parameters: flush them */
        TR(pi, "clap_plugin_params.flush", T_FLUSH, 0);
        if (c->params && c->params->flush) c->params->flush(p, &ie, &oe);
        c->nev = 0;
        return 1;
    }
    clap_audio_buffer_t in = {pi->in, NULL, (uint32_t)pi->in_ch, 0, 0}, out = {pi->out, NULL, (uint32_t)pi->out_ch, 0, 0};
    clap_process_t pr = {pi->steady, (uint32_t)k, &c->ev[0].t, &in, &out, pi->in_ch ? 1 : 0, 1, &ie, &oe};
    TR(pi, "clap_plugin.process", T_AUDIO, S_ACTIVE | S_PROC);
    int ok = p->process(p, &pr) != CLAP_PROCESS_ERROR;
    c->nev = 0;
    return ok;
}

static void cl_run(PlugInst *pi, int k, int n0, int n1, int first)
{
    const clap_plugin_t *p = CL(pi)->plugin;
    if (!pi->processing) {
        TR(pi, "clap_plugin.start_processing", T_AUDIO, S_ACTIVE | S_NOT_PROC);
        if (p->start_processing && !p->start_processing(p)) goto through;
        pi->processing = 1;
    }
    if (cl_run_events(pi, k, n0, n1, first, 1)) return;
through:                                /* it failed: an effect lets the sound through, an instrument is silent */
    for (int ch = 0; ch < 2; ch++)
        for (int i = 0; i < k; i++) pi->out[ch][i] = pi->in_ch ? pi->in[ch][i] : 0;
}

static int cl_set_state(PlugInst *pi, const void *data, size_t n, char *err, size_t errlen)
{
    Clap *c = CL(pi);
    if (!c->state) { snprintf(err, errlen, "this plugin keeps no state"); return -1; }
    Stream b = {(unsigned char *)data, n, n, 0};
    clap_istream_t is = {&b, is_read};
    TR(pi, "clap_plugin_state.load", T_MAIN, 0);
    if (!c->state->load(c->plugin, &is)) { snprintf(err, errlen, "the plugin rejected its state"); return -1; }
    if (c->params)                                   /* the host's copy catches up at the next idle */
        atomic_store(&pi->want_rescan, 1);
    return 0;
}

static unsigned char *cl_save(PlugInst *pi, size_t *n)
{
    Clap *c = CL(pi);
    if (!c->state) return NULL;
    Stream b = {0};
    clap_ostream_t os = {&b, os_write};
    TR(pi, "clap_plugin_state.save", T_MAIN, 0);
    if (!c->state->save(c->plugin, &os)) {
        free(b.buf);
        return NULL;
    }
    *n = b.n;
    return b.buf ? b.buf : malloc(1);
}

static int cl_value_text(const PlugInst *pi, int i, double v, char *buf, size_t n)
{
    Clap *c = CL(pi);
    TR((PlugInst *)pi, "clap_plugin_params.value_to_text", T_MAIN, 0);
    return c->params && c->params->value_to_text &&
           c->params->value_to_text(c->plugin, pi->pinfo[i].id, v, buf, (uint32_t)n);
}

static void cl_idle(PlugInst *pi)
{
    Clap *c = CL(pi);
    const clap_plugin_t *p = c->plugin;
    if (atomic_exchange(&pi->want_rescan, 0) && c->params) {
        for (int i = 0; i < pi->np; i++) {
            TR(pi, "clap_plugin_params.get_value", T_MAIN, 0);
            c->params->get_value(p, pi->pinfo[i].id, &pi->val[i]);
        }
        plug_values_reread(pi);
    }
    if (atomic_exchange(&c->want_callback, 0)) {
        TR(pi, "clap_plugin.on_main_thread", T_MAIN, 0);
        if (p->on_main_thread) p->on_main_thread(p);
    }
}

static void cl_stop(PlugInst *pi)
{
    const clap_plugin_t *p = CL(pi)->plugin;
    TR(pi, "clap_plugin.stop_processing", T_AUDIO, S_ACTIVE | S_PROC);
    if (p->stop_processing) p->stop_processing(p);
    pi->processing = 0;
}

static int cl_restart(PlugInst *pi)
{
    Clap *c = CL(pi);
    const clap_plugin_t *p = c->plugin;
    if (pi->active) {
        TR(pi, "clap_plugin.deactivate", T_MAIN, S_ACTIVE | S_NOT_PROC);
        p->deactivate(p);
        pi->active = 0;
    }
    pi->in_ch = main_channels(pi, p, 1);       /* (a restart may come with new ports) */
    pi->out_ch = main_channels(pi, p, 0);
    note_input(pi);
    TR(pi, "clap_plugin.activate", T_MAIN, S_INACTIVE);
    pi->active = pi->out_ch >= 1 && p->activate(p, pi->rate, 1, PLUG_MAX_FRAMES);
    TR(pi, "clap_plugin_latency.get", T_MAIN, 0);
    pi->latency = c->lat && pi->active ? (int)c->lat->get(p) : 0;
    return pi->active;
}

static void cl_flush(PlugInst *pi) { cl_run_events(pi, 0, 0, 0, 1, 0); }   /* (the audio role while active) */

static long cl_tail(PlugInst *pi)
{
    Clap *c = CL(pi);
    if (!c->tail || !pi->active) return 0;
    TR(pi, "clap_plugin_tail.get", T_MAIN | T_AUDIO, S_ACTIVE);
    uint32_t t = c->tail->get(c->plugin);
    return t >= INT32_MAX ? PLUG_TAIL_INFINITE : (long)t;
}

/* its window: inside ours if it can be, else its own (floating) */
static int cl_has_gui(PlugInst *pi)
{
    Clap *c = CL(pi);
    if (!c->gui) return 0;
    TR(pi, "clap_plugin_gui.is_api_supported", T_MAIN, 0);
    if (c->gui->is_api_supported(c->plugin, GUI_API, false)) return 1;
    return c->gui->is_api_supported(c->plugin, GUI_API, true) ? 2 : 0;
}

static int cl_gui_open(PlugInst *pi, uintptr_t parent, int *w, int *h)
{
    Clap *c = CL(pi);
    const clap_plugin_t *p = c->plugin;
    int floating = !parent;
    *w = *h = 0;
    TR(pi, "clap_plugin_gui.is_api_supported/create", T_MAIN, 0);
    if (!c->gui || !c->gui->is_api_supported(p, GUI_API, floating) || !c->gui->create(p, GUI_API, floating)) return 0;
    c->gui_created = 1;
    if (floating) {
        TR(pi, "clap_plugin_gui.suggest_title", T_MAIN, 0);
        c->gui->suggest_title(p, pi->id);
    } else {
        clap_window_t win = {GUI_API, {0}};
#ifdef _WIN32
        win.win32 = (clap_hwnd)parent;
#else
        win.x11 = (clap_xwnd)parent;
#endif
        uint32_t ww = 400, hh = 300;
        TR(pi, "clap_plugin_gui.get_size", T_MAIN, 0);
        c->gui->get_size(p, &ww, &hh);
        *w = (int)ww, *h = (int)hh;
        TR(pi, "clap_plugin_gui.set_parent", T_MAIN, 0);
        if (!c->gui->set_parent(p, &win)) {
            c->gui->destroy(p);
            c->gui_created = 0;
            return 0;
        }
    }
    TR(pi, "clap_plugin_gui.show", T_MAIN, 0);
    c->gui->show(p);
    return 1;
}

static void cl_gui_close(PlugInst *pi)
{
    Clap *c = CL(pi);
    if (!c->gui_created) return;
    TR(pi, "clap_plugin_gui.hide/destroy", T_MAIN, 0);
    c->gui->hide(c->plugin);
    c->gui->destroy(c->plugin);
    c->gui_created = 0;
}

static int cl_gui_resizable(PlugInst *pi)
{
    TR(pi, "clap_plugin_gui.can_resize", T_MAIN, 0);
    return CL(pi)->gui->can_resize(CL(pi)->plugin);
}

static void cl_gui_set_size(PlugInst *pi, int *w, int *h)
{
    Clap *c = CL(pi);
    uint32_t ww = (uint32_t)*w, hh = (uint32_t)*h;
    TR(pi, "clap_plugin_gui.can_resize/adjust_size/set_size", T_MAIN, 0);
    if (c->gui->can_resize(c->plugin)) {
        c->gui->adjust_size(c->plugin, &ww, &hh);
        c->gui->set_size(c->plugin, ww, hh);
    } else {
        c->gui->get_size(c->plugin, &ww, &hh);
    }
    *w = (int)ww, *h = (int)hh;
}

const PlugOps PLUG_CLAP_OPS = {.scan_file = scan_file, .open = cl_open, .close = cl_close, .run = cl_run, .save = cl_save,
                               .set_state = cl_set_state,
                               .value_text = cl_value_text, .idle = cl_idle, .stop = cl_stop, .restart = cl_restart,
                               .flush = cl_flush, .ui_param = NULL, .tail = cl_tail, .gui_open = cl_gui_open, .gui_close = cl_gui_close,
                               .gui_resizable = cl_gui_resizable, .gui_set_size = cl_gui_set_size, .has_gui = cl_has_gui};
