/* A tiny CLAP plugin for tinydaw's self-test: a stereo gain with one parameter ("Gain", in dB) and state.
 * Built as build/tinydaw-test.clap; not installed anywhere. */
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
} Gain;

static const char *const FEATURES[] = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, CLAP_PLUGIN_FEATURE_STEREO, NULL};
static const clap_plugin_descriptor_t DESC = {
    CLAP_VERSION_INIT, "org.tinydaw.test-gain", "tinydaw test gain", "tinydaw", "", "", "", "1.0",
    "A gain for tinydaw's self-test", FEATURES};

static bool g_init(const clap_plugin_t *p) { (void)p; return true; }
static void g_destroy(const clap_plugin_t *p) { free(p->plugin_data); }
static bool g_activate(const clap_plugin_t *p, double r, uint32_t a, uint32_t b) { (void)p, (void)r, (void)a, (void)b; return true; }
static void g_deactivate(const clap_plugin_t *p) { (void)p; }
static bool g_start(const clap_plugin_t *p) { (void)p; return true; }
static void g_stop(const clap_plugin_t *p) { (void)p; }
static void g_reset(const clap_plugin_t *p) { (void)p; }
static void g_main(const clap_plugin_t *p) { (void)p; }

static void take(Gain *g, const clap_input_events_t *in)
{
    for (uint32_t i = 0; in && i < in->size(in); i++) {
        const clap_event_header_t *h = in->get(in, i);
        if (h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_VALUE &&
            ((const clap_event_param_value_t *)h)->param_id == GAIN_ID)
            g->gain_db = ((const clap_event_param_value_t *)h)->value;
    }
}

static clap_process_status g_process(const clap_plugin_t *p, const clap_process_t *pr)
{
    Gain *g = p->plugin_data;
    take(g, pr->in_events);
    float k = (float)pow(10, g->gain_db / 20);
    for (uint32_t c = 0; c < 2; c++)
        for (uint32_t i = 0; i < pr->frames_count; i++)
            pr->audio_outputs[0].data32[c][i] = pr->audio_inputs[0].data32[c][i] * k;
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

/* state: the gain as text */
static bool st_save(const clap_plugin_t *p, const clap_ostream_t *s)
{
    char buf[64];
    int n = snprintf(buf, sizeof buf, "gain %.17g", ((Gain *)p->plugin_data)->gain_db);
    return s->write(s, buf, (uint64_t)n) == n;
}
static bool st_load(const clap_plugin_t *p, const clap_istream_t *s)
{
    char buf[64] = "";
    int64_t n = s->read(s, buf, sizeof buf - 1);
    return n > 0 && sscanf(buf, "gain %lf", &((Gain *)p->plugin_data)->gain_db) == 1;
}
static const clap_plugin_state_t STATE = {st_save, st_load};

/* one stereo port in and out */
static uint32_t ap_count(const clap_plugin_t *p, bool in) { (void)p, (void)in; return 1; }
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

static const void *g_ext(const clap_plugin_t *p, const char *id)
{
    (void)p;
    if (!strcmp(id, CLAP_EXT_PARAMS)) return &PARAMS;
    if (!strcmp(id, CLAP_EXT_STATE)) return &STATE;
    if (!strcmp(id, CLAP_EXT_AUDIO_PORTS)) return &PORTS;
    return NULL;
}

/* factory and entry */
static uint32_t f_count(const clap_plugin_factory_t *f) { (void)f; return 1; }
static const clap_plugin_descriptor_t *f_desc(const clap_plugin_factory_t *f, uint32_t i) { (void)f; return i ? NULL : &DESC; }
static const clap_plugin_t *f_create(const clap_plugin_factory_t *f, const clap_host_t *host, const char *id)
{
    (void)f;
    if (strcmp(id, DESC.id)) return NULL;
    Gain *g = calloc(1, sizeof *g);
    if (!g) return NULL;
    g->host = host;
    g->plugin = (clap_plugin_t){&DESC, g, g_init, g_destroy, g_activate, g_deactivate, g_start, g_stop, g_reset,
                                g_process, g_ext, g_main};
    return &g->plugin;
}
static const clap_plugin_factory_t FACTORY = {f_count, f_desc, f_create};

static bool e_init(const char *path) { (void)path; return true; }
static void e_deinit(void) {}
static const void *e_factory(const char *id) { return strcmp(id, CLAP_PLUGIN_FACTORY_ID) ? NULL : &FACTORY; }

CLAP_EXPORT const clap_plugin_entry_t clap_entry = {CLAP_VERSION_INIT, e_init, e_deinit, e_factory};
