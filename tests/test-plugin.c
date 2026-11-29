/* Tiny CLAP plugins for tinydaw's self-test, in one file: a stereo gain with one parameter ("Gain", in dB)
 * and state, and a synth that plays a sine at each note's pitch (one note at a time) with a latency of
 * 64 frames reported. Built as build/tinydaw-test.clap; not installed anywhere. */
#include <clap/clap.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define GAIN_ID 7

typedef struct {
    clap_plugin_t plugin;
    const clap_host_t *host;
    double gain_db;
    int synth, key;             /* the synth: the note sounding (-1 none) */
    double phase, rate, amp;
    float dl[64];               /* the synth really is 64 frames late, as it says */
    int dpos;
} Gain;

static const char *const FEATURES[] = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_STEREO, NULL};
static const clap_plugin_descriptor_t DESC = {
    CLAP_VERSION_INIT, "org.tinydaw.test-gain", "tinydaw test gain", "tinydaw", "", "", "", "1.0",
    "A gain for tinydaw's self-test", FEATURES};
static const char *const SYNTH_FEATURES[] = {CLAP_PLUGIN_FEATURE_INSTRUMENT, CLAP_PLUGIN_FEATURE_SYNTHESIZER, NULL};
static const clap_plugin_descriptor_t SYNTH = {
    CLAP_VERSION_INIT, "org.tinydaw.test-synth", "tinydaw test synth", "tinydaw", "", "", "", "1.0",
    "A sine synth for tinydaw's self-test", SYNTH_FEATURES};

static bool g_init(const clap_plugin_t *p) { (void)p; return true; }
static void g_destroy(const clap_plugin_t *p) { free(p->plugin_data); }
static bool g_activate(const clap_plugin_t *p, double r, uint32_t a, uint32_t b)
{
    (void)a, (void)b;
    ((Gain *)p->plugin_data)->rate = r;
    return true;
}
static void g_deactivate(const clap_plugin_t *p) { (void)p; }
static bool g_start(const clap_plugin_t *p) { (void)p; return true; }
static void g_stop(const clap_plugin_t *p) { (void)p; }
static void g_reset(const clap_plugin_t *p) { (void)p; }
static void g_main(const clap_plugin_t *p) { (void)p; }

static void one(Gain *g, const clap_event_header_t *h)
{
    if (h->space_id != CLAP_CORE_EVENT_SPACE_ID) return;
    if (h->type == CLAP_EVENT_PARAM_VALUE && ((const clap_event_param_value_t *)h)->param_id == GAIN_ID)
        g->gain_db = ((const clap_event_param_value_t *)h)->value;
    const clap_event_note_t *n = (const void *)h;
    if (h->type == CLAP_EVENT_NOTE_ON) g->key = n->key, g->amp = 0.5 * n->velocity;
    if (h->type == CLAP_EVENT_NOTE_OFF && (n->key == g->key || n->key < 0)) g->key = -1;
}

static void take(Gain *g, const clap_input_events_t *in)
{
    for (uint32_t i = 0; in && i < in->size(in); i++) one(g, in->get(in, i));
}

static clap_process_status g_process(const clap_plugin_t *p, const clap_process_t *pr)
{
    Gain *g = p->plugin_data;
    if (g->synth) {                     /* events at their frames; a sine while a note is on */
        uint32_t ne = pr->in_events->size(pr->in_events), e = 0;
        for (uint32_t i = 0; i < pr->frames_count; i++) {
            for (; e < ne && pr->in_events->get(pr->in_events, e)->time <= i; e++) one(g, pr->in_events->get(pr->in_events, e));
            float v = 0;
            if (g->key >= 0) {
                v = (float)(g->amp * sin(g->phase));
                g->phase += 2 * 3.14159265358979 * 440 * pow(2, (g->key - 69) / 12.0) / g->rate;
            }
            float late = g->dl[g->dpos];
            g->dl[g->dpos] = v;
            g->dpos = (g->dpos + 1) % 64;
            pr->audio_outputs[0].data32[0][i] = pr->audio_outputs[0].data32[1][i] = late;
        }
        for (; e < ne; e++) one(g, pr->in_events->get(pr->in_events, e));
        return CLAP_PROCESS_CONTINUE;
    }
    uint32_t ne = pr->in_events->size(pr->in_events), e = 0;   /* each change at its own frame */
    for (uint32_t i = 0; i < pr->frames_count; i++) {
        for (; e < ne && pr->in_events->get(pr->in_events, e)->time <= i; e++) one(g, pr->in_events->get(pr->in_events, e));
        float k = (float)pow(10, g->gain_db / 20);
        for (uint32_t c = 0; c < 2; c++) pr->audio_outputs[0].data32[c][i] = pr->audio_inputs[0].data32[c][i] * k;
    }
    for (; e < ne; e++) one(g, pr->in_events->get(pr->in_events, e));
    return CLAP_PROCESS_CONTINUE;
}

/* parameters */
static uint32_t pa_count(const clap_plugin_t *p) { (void)p; return 1; }
static bool pa_info(const clap_plugin_t *p, uint32_t i, clap_param_info_t *info)
{
    (void)p;
    if (i) return false;
    memset(info, 0, sizeof *info);
    info->id = GAIN_ID;
    info->flags = CLAP_PARAM_IS_AUTOMATABLE;
    snprintf(info->name, sizeof info->name, "Gain");
    info->min_value = -24, info->max_value = 24, info->default_value = 0;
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
static bool pa_value(const clap_plugin_t *p, clap_id id, const char *s, double *v) { (void)p, (void)id; *v = atof(s); return true; }
static void pa_flush(const clap_plugin_t *p, const clap_input_events_t *in, const clap_output_events_t *out)
{
    (void)out;
    take(p->plugin_data, in);
}
static const clap_plugin_params_t PARAMS = {pa_count, pa_info, pa_get, pa_text, pa_value, pa_flush};

/* state: the gain as text. Streams may take or give a few bytes a call, so both loop; a load that changes
 * the gain tells the host to read the values again (params.rescan). */
static bool st_save(const clap_plugin_t *p, const clap_ostream_t *s)
{
    char buf[64];
    int n = snprintf(buf, sizeof buf, "gain %.17g", ((Gain *)p->plugin_data)->gain_db);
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
    char buf[64] = "";
    size_t got = 0;
    for (int64_t k; got < sizeof buf - 1 && (k = s->read(s, buf + got, sizeof buf - 1 - got)) != 0; got += (size_t)k)
        if (k < 0) return false;
    buf[got] = 0;
    double v;
    if (sscanf(buf, "gain %lf", &v) != 1 || !(v >= -24 && v <= 24)) return false;
    if (v != g->gain_db) {
        g->gain_db = v;
        const clap_host_params_t *hp = g->host->get_extension(g->host, CLAP_EXT_PARAMS);
        if (hp && hp->rescan) hp->rescan(g->host, CLAP_PARAM_RESCAN_VALUES);
    }
    return true;
}
static const clap_plugin_state_t STATE = {st_save, st_load};

/* one stereo port in and out (the synth: out only), and the synth's note input */
static uint32_t ap_count(const clap_plugin_t *p, bool in) { return in && ((Gain *)p->plugin_data)->synth ? 0 : 1; }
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

static uint32_t np_count(const clap_plugin_t *p, bool in) { (void)p; return in ? 1 : 0; }
static bool np_get(const clap_plugin_t *p, uint32_t i, bool in, clap_note_port_info_t *info)
{
    (void)p;
    if (i || !in) return false;
    memset(info, 0, sizeof *info);
    info->supported_dialects = CLAP_NOTE_DIALECT_CLAP;
    info->preferred_dialect = CLAP_NOTE_DIALECT_CLAP;
    snprintf(info->name, sizeof info->name, "Notes");
    return true;
}
static const clap_plugin_note_ports_t NOTE_PORTS = {np_count, np_get};

static uint32_t lat_get(const clap_plugin_t *p) { (void)p; return 64; }
static const clap_plugin_latency_t LATENCY = {lat_get};

static const void *g_ext(const clap_plugin_t *p, const char *id)
{
    if (((Gain *)p->plugin_data)->synth) {
        if (!strcmp(id, CLAP_EXT_NOTE_PORTS)) return &NOTE_PORTS;
        if (!strcmp(id, CLAP_EXT_LATENCY)) return &LATENCY;
    }
    if (!strcmp(id, CLAP_EXT_PARAMS)) return &PARAMS;
    if (!strcmp(id, CLAP_EXT_STATE)) return &STATE;
    if (!strcmp(id, CLAP_EXT_AUDIO_PORTS)) return &PORTS;
    return NULL;
}

/* factory and entry */
static uint32_t f_count(const clap_plugin_factory_t *f) { (void)f; return 2; }
static const clap_plugin_descriptor_t *f_desc(const clap_plugin_factory_t *f, uint32_t i) { (void)f; return i == 0 ? &DESC : i == 1 ? &SYNTH : NULL; }
static const clap_plugin_t *f_create(const clap_plugin_factory_t *f, const clap_host_t *host, const char *id)
{
    (void)f;
    int synth = !strcmp(id, SYNTH.id);
    if (strcmp(id, DESC.id) && !synth) return NULL;
    Gain *g = calloc(1, sizeof *g);
    if (!g) return NULL;
    g->host = host;
    g->synth = synth;
    g->key = -1;
    g->plugin = (clap_plugin_t){synth ? &SYNTH : &DESC, g, g_init, g_destroy, g_activate, g_deactivate, g_start, g_stop, g_reset,
                                g_process, g_ext, g_main};
    return &g->plugin;
}
static const clap_plugin_factory_t FACTORY = {f_count, f_desc, f_create};

static bool e_init(const char *path) { (void)path; return true; }
static void e_deinit(void) {}
static const void *e_factory(const char *id) { return strcmp(id, CLAP_PLUGIN_FACTORY_ID) ? NULL : &FACTORY; }

CLAP_EXPORT const clap_plugin_entry_t clap_entry = {CLAP_VERSION_INIT, e_init, e_deinit, e_factory};
