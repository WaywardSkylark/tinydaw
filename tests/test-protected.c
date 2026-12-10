/* SPDX-License-Identifier: MIT */
/* Tiny CLAP plugins for tinydaw's protected-plugin tests, all in one shared object:
 *
 *   org.tinydaw.protected-gain          a stereo gain with one Gain parameter (dB) and text state
 *   org.tinydaw.protected-crash-process  the same gain, but process() aborts
 *   org.tinydaw.protected-hang-process   the same gain, but process() never returns
 *   org.tinydaw.protected-crash-state    the same gain, but state load aborts
 *   org.tinydaw.protected-crash-gui      the same gain with a GUI extension whose create() aborts
 *   org.tinydaw.protected-slow           the same gain, but process() sleeps about 150 ms
 *   org.tinydaw.protected-slow-state     the same gain, but state save/load sleeps 500 ms
 *   org.tinydaw.protected-very-slow-state  the same gain, but state save/load sleeps 5 s
 *   org.tinydaw.protected-slow-open      the same gain, but init() sleeps 3 s
 *   org.tinydaw.protected-busy-gui       the same gain, but GUI create() sleeps 3 s
 *
 * A protected host runs each one in a child process, so the crashes and the hang are contained and
 * the parent can report the track silent, restart it, and carry on. Built as
 * build/tinydaw-protected.clap; not installed anywhere. This is a runtime bridge fixture, not the
 * scanner fixture in tests/test-bad.c. */
#include <clap/clap.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

#define GAIN_ID 7

enum {
    MODE_GAIN,
    MODE_CRASH_PROCESS,
    MODE_HANG_PROCESS,
    MODE_CRASH_STATE,
    MODE_CRASH_GUI,
    MODE_SLOW,
    MODE_SLOW_STATE,
    MODE_VERY_SLOW_STATE,
    MODE_SLOW_OPEN,
    MODE_BUSY_GUI,
    MODE_COUNT
};

typedef struct {
    clap_plugin_t plugin;
    const clap_host_t *host;
    const clap_plugin_descriptor_t *desc;
    int mode;
    double gain_db;
} Gain;

/* One abort is all a test needs; SIGABRT is a normal crash for the host's waitpid. */
_Noreturn static void crash_now(void) { abort(); }

static void nap_ms(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    struct timespec t = {ms / 1000, (long)(ms % 1000) * 1000000L};
    nanosleep(&t, NULL);
#endif
}

static const char *const FEATURES[] = {
    CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_STEREO, NULL
};

#define DESC(id, name, text) \
    { CLAP_VERSION_INIT, id, name, "tinydaw", "", "", "", "1.0", text, FEATURES }

static const clap_plugin_descriptor_t GAIN_DESC =
    DESC("org.tinydaw.protected-gain", "tinydaw protected gain",
         "A stereo gain for tinydaw's protected-plugin tests");
static const clap_plugin_descriptor_t CRASH_PROCESS_DESC =
    DESC("org.tinydaw.protected-crash-process", "tinydaw protected crash process",
         "A gain that aborts in process(), for the protected-plugin tests");
static const clap_plugin_descriptor_t HANG_PROCESS_DESC =
    DESC("org.tinydaw.protected-hang-process", "tinydaw protected hang process",
         "A gain that never returns from process(), for the protected-plugin tests");
static const clap_plugin_descriptor_t CRASH_STATE_DESC =
    DESC("org.tinydaw.protected-crash-state", "tinydaw protected crash state",
         "A gain that aborts while loading state, for the protected-plugin tests");
static const clap_plugin_descriptor_t CRASH_GUI_DESC =
    DESC("org.tinydaw.protected-crash-gui", "tinydaw protected crash gui",
         "A gain whose GUI aborts when created, for the protected-plugin tests");
static const clap_plugin_descriptor_t SLOW_DESC =
    DESC("org.tinydaw.protected-slow", "tinydaw protected slow",
         "A gain that sleeps in process(), for the protected-plugin tests");
static const clap_plugin_descriptor_t SLOW_STATE_DESC =
    DESC("org.tinydaw.protected-slow-state", "tinydaw protected slow state",
         "A gain whose state save sleeps 500 ms, for the protected-plugin tests");
static const clap_plugin_descriptor_t VERY_SLOW_STATE_DESC =
    DESC("org.tinydaw.protected-very-slow-state", "tinydaw protected very slow state",
         "A gain whose state save sleeps 5 s, for the protected-plugin tests");
static const clap_plugin_descriptor_t SLOW_OPEN_DESC =
    DESC("org.tinydaw.protected-slow-open", "tinydaw protected slow open",
         "A gain that sleeps 3 s while opening, for the protected-plugin tests");
static const clap_plugin_descriptor_t BUSY_GUI_DESC =
    DESC("org.tinydaw.protected-busy-gui", "tinydaw protected busy gui",
         "A gain whose window takes 3 s to create, for the protected-plugin tests");

static const clap_plugin_descriptor_t *const DESCS[] = {
    &GAIN_DESC, &CRASH_PROCESS_DESC, &HANG_PROCESS_DESC,
    &CRASH_STATE_DESC, &CRASH_GUI_DESC, &SLOW_DESC,
    &SLOW_STATE_DESC, &VERY_SLOW_STATE_DESC, &SLOW_OPEN_DESC, &BUSY_GUI_DESC
};
#define NPLUGS ((uint32_t)(sizeof DESCS / sizeof DESCS[0]))

static bool p_init(const clap_plugin_t *p)
{
    Gain *g = p->plugin_data;
    if (g->mode == MODE_SLOW_OPEN) nap_ms(3000);
    return true;
}
static void p_destroy(const clap_plugin_t *p) { free(p->plugin_data); }
static bool p_activate(const clap_plugin_t *p, double rate, uint32_t min_frames, uint32_t max_frames)
{
    (void)p; (void)rate; (void)min_frames; (void)max_frames;
    return true;
}
static void p_deactivate(const clap_plugin_t *p) { (void)p; }
static bool p_start(const clap_plugin_t *p) { (void)p; return true; }
static void p_stop(const clap_plugin_t *p) { (void)p; }
static void p_reset(const clap_plugin_t *p) { (void)p; }
static void p_main(const clap_plugin_t *p) { (void)p; }

static void one(Gain *g, const clap_event_header_t *h)
{
    if (!h || h->space_id != CLAP_CORE_EVENT_SPACE_ID) return;
    if (h->type == CLAP_EVENT_PARAM_VALUE) {
        const clap_event_param_value_t *e = (const void *)h;
        if (e->param_id == GAIN_ID) g->gain_db = e->value;
    }
}

static clap_process_status p_process(const clap_plugin_t *p, const clap_process_t *pr)
{
    Gain *g = p->plugin_data;
    if (g->mode == MODE_CRASH_PROCESS) crash_now();
    if (g->mode == MODE_HANG_PROCESS) for (;;) nap_ms(1000);
    if (g->mode == MODE_SLOW) nap_ms(150);

    uint32_t ne = pr->in_events ? pr->in_events->size(pr->in_events) : 0, e = 0;
    uint32_t n = pr->frames_count;
    for (uint32_t i = 0; i < n; i++) {
        for (; e < ne; e++) {
            const clap_event_header_t *h = pr->in_events->get(pr->in_events, e);
            if (h->time > i) break;
            one(g, h);
        }
        float k = (float)pow(10.0, g->gain_db / 20.0);
        for (uint32_t c = 0; c < 2; c++) {
            float *out = pr->audio_outputs_count ? pr->audio_outputs[0].data32[c] : NULL;
            const float *in = pr->audio_inputs_count ? pr->audio_inputs[0].data32[c] : NULL;
            if (out) out[i] = in ? in[i] * k : 0;
        }
    }
    for (; e < ne; e++) one(g, pr->in_events->get(pr->in_events, e));
    return CLAP_PROCESS_CONTINUE;
}

/* parameters: one Gain in dB */
static uint32_t pa_count(const clap_plugin_t *p) { (void)p; return 1; }
static bool pa_info(const clap_plugin_t *p, uint32_t i, clap_param_info_t *info)
{
    (void)p;
    if (i) return false;
    memset(info, 0, sizeof *info);
    info->id = GAIN_ID;
    info->flags = CLAP_PARAM_IS_AUTOMATABLE;
    snprintf(info->name, sizeof info->name, "Gain");
    info->min_value = -24;
    info->max_value = 24;
    info->default_value = 0;
    return true;
}
static bool pa_get(const clap_plugin_t *p, clap_id id, double *v)
{
    if (id != GAIN_ID) return false;
    *v = ((Gain *)p->plugin_data)->gain_db;
    return true;
}
static bool pa_text(const clap_plugin_t *p, clap_id id, double v, char *buf, uint32_t n)
{
    (void)p;
    if (id != GAIN_ID) return false;
    snprintf(buf, n, "%.1f dB", v);
    return true;
}
static bool pa_value(const clap_plugin_t *p, clap_id id, const char *s, double *v)
{
    (void)p;
    if (id != GAIN_ID) return false;
    *v = atof(s);
    return true;
}
static void pa_flush(const clap_plugin_t *p, const clap_input_events_t *in, const clap_output_events_t *out)
{
    (void)out;
    for (uint32_t i = 0; in && i < in->size(in); i++) one(p->plugin_data, in->get(in, i));
}
static const clap_plugin_params_t PARAMS = {pa_count, pa_info, pa_get, pa_text, pa_value, pa_flush};

/* state: the gain as text. A crash-state plugin aborts as soon as the host loads any state. */
static bool st_save(const clap_plugin_t *p, const clap_ostream_t *s)
{
    Gain *g = p->plugin_data;
    if (g->mode == MODE_SLOW_STATE) nap_ms(500);
    if (g->mode == MODE_VERY_SLOW_STATE) nap_ms(5000);
    char buf[64];
    int n = snprintf(buf, sizeof buf, "gain %.17g", g->gain_db);
    for (int done = 0; done < n;) {
        int64_t k = s->write(s, buf + done, (uint64_t)(n - done));
        if (k <= 0) return false;
        done += (int)k;
    }
    return true;
}
static bool st_load(const clap_plugin_t *p, const clap_istream_t *s)
{
    Gain *g = p->plugin_data;
    if (g->mode == MODE_CRASH_STATE) crash_now();
    if (g->mode == MODE_SLOW_STATE) nap_ms(500);
    if (g->mode == MODE_VERY_SLOW_STATE) nap_ms(5000);
    char buf[64] = "";
    size_t got = 0;
    for (int64_t k; got < sizeof buf - 1 && (k = s->read(s, buf + got, sizeof buf - 1 - got)) != 0; got += (size_t)k)
        if (k < 0) return false;
    buf[got] = 0;
    double v;
    if (sscanf(buf, "gain %lf", &v) != 1 || !(v >= -24 && v <= 24)) return false;
    if (v != g->gain_db) {
        g->gain_db = v;
        const clap_host_params_t *hp = g->host ? g->host->get_extension(g->host, CLAP_EXT_PARAMS) : NULL;
        if (hp && hp->rescan) hp->rescan(g->host, CLAP_PARAM_RESCAN_VALUES);
    }
    return true;
}
static const clap_plugin_state_t STATE = {st_save, st_load};

/* one stereo in and out */
static uint32_t ap_count(const clap_plugin_t *p, bool in) { (void)p; (void)in; return 1; }
static bool ap_get(const clap_plugin_t *p, uint32_t i, bool in, clap_audio_port_info_t *info)
{
    (void)p;
    if (i) return false;
    memset(info, 0, sizeof *info);
    info->id = in ? 0 : 1;
    snprintf(info->name, sizeof info->name, "%s", in ? "In" : "Out");
    info->flags = CLAP_AUDIO_PORT_IS_MAIN;
    info->channel_count = 2;
    info->port_type = CLAP_PORT_STEREO;
    info->in_place_pair = CLAP_INVALID_ID;
    return true;
}
static const clap_plugin_audio_ports_t PORTS = {ap_count, ap_get};

/* Only the crash-gui descriptor has a window. Its create() aborts before any real API is used, so
 * this is safe in a headless test: the protected host never needs X11 or Win32 to reach the crash. */
static bool gui_supported(const clap_plugin_t *p, const char *api, bool floating)
{
    (void)p;
    (void)floating;
    return api && (!strcmp(api, CLAP_WINDOW_API_X11) || !strcmp(api, CLAP_WINDOW_API_WIN32));
}
static bool gui_create(const clap_plugin_t *p, const char *api, bool floating)
{
    Gain *g = p->plugin_data;
    (void)api;
    (void)floating;
    if (g->mode == MODE_BUSY_GUI) { nap_ms(3000); return true; }
    crash_now();
}
static void gui_destroy(const clap_plugin_t *p) { (void)p; }
static bool gui_get_size(const clap_plugin_t *p, uint32_t *w, uint32_t *h)
{
    (void)p;
    *w = 400;
    *h = 300;
    return true;
}
static bool gui_can_resize(const clap_plugin_t *p) { (void)p; return false; }
static bool gui_adjust_size(const clap_plugin_t *p, uint32_t *w, uint32_t *h)
{
    (void)p;
    (void)w;
    (void)h;
    return true;
}
static bool gui_set_size(const clap_plugin_t *p, uint32_t w, uint32_t h)
{
    (void)p;
    (void)w;
    (void)h;
    return true;
}
static bool gui_set_parent(const clap_plugin_t *p, const clap_window_t *window)
{
    (void)p;
    (void)window;
    return true;
}
static void gui_suggest_title(const clap_plugin_t *p, const char *title)
{
    (void)p;
    (void)title;
}
static bool gui_show(const clap_plugin_t *p) { (void)p; return true; }
static bool gui_hide(const clap_plugin_t *p) { (void)p; return true; }
static const clap_plugin_gui_t GUI = {
    .is_api_supported = gui_supported,
    .get_preferred_api = NULL,
    .create = gui_create,
    .destroy = gui_destroy,
    .set_scale = NULL,
    .get_size = gui_get_size,
    .can_resize = gui_can_resize,
    .get_resize_hints = NULL,
    .adjust_size = gui_adjust_size,
    .set_size = gui_set_size,
    .set_parent = gui_set_parent,
    .set_transient = NULL,
    .suggest_title = gui_suggest_title,
    .show = gui_show,
    .hide = gui_hide
};

static const void *p_ext(const clap_plugin_t *p, const char *id)
{
    Gain *g = p->plugin_data;
    if (!strcmp(id, CLAP_EXT_PARAMS)) return &PARAMS;
    if (!strcmp(id, CLAP_EXT_STATE)) return &STATE;
    if (!strcmp(id, CLAP_EXT_AUDIO_PORTS)) return &PORTS;
    if ((g->mode == MODE_CRASH_GUI || g->mode == MODE_BUSY_GUI) && !strcmp(id, CLAP_EXT_GUI)) return &GUI;
    return NULL;
}

static uint32_t f_count(const clap_plugin_factory_t *f)
{
    (void)f;
    return NPLUGS;
}
static const clap_plugin_descriptor_t *f_desc(const clap_plugin_factory_t *f, uint32_t i)
{
    (void)f;
    return i < NPLUGS ? DESCS[i] : NULL;
}
static const clap_plugin_t *f_create(const clap_plugin_factory_t *f, const clap_host_t *host, const char *id)
{
    (void)f;
    uint32_t i;
    for (i = 0; i < NPLUGS; i++)
        if (!strcmp(id, DESCS[i]->id)) break;
    if (i == NPLUGS) return NULL;
    Gain *g = calloc(1, sizeof *g);
    if (!g) return NULL;
    g->host = host;
    g->desc = DESCS[i];
    g->mode = (int)i;
    g->gain_db = 0;
    g->plugin = (clap_plugin_t){g->desc, g, p_init, p_destroy, p_activate, p_deactivate, p_start, p_stop, p_reset,
                                p_process, p_ext, p_main};
    return &g->plugin;
}
static const clap_plugin_factory_t FACTORY = {f_count, f_desc, f_create};

static bool e_init(const char *path)
{
    (void)path;
    return true;
}
static void e_deinit(void) {}
static const void *e_factory(const char *id)
{
    return strcmp(id, CLAP_PLUGIN_FACTORY_ID) ? NULL : &FACTORY;
}

CLAP_EXPORT const clap_plugin_entry_t clap_entry = {CLAP_VERSION_INIT, e_init, e_deinit, e_factory};
