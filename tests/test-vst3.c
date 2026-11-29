/* A tiny VST3 plugin for tinydaw's self-test: a stereo gain with one parameter ("Gain", -24..+24 dB as
 * 0..1) and state. One object is its component, processor and controller (three function tables).
 * Built as build/tinydaw-test.vst3 (a bundle); not installed anywhere. */
#include <vst3_c_api.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CALL SMTG_STDMETHODCALLTYPE
#define OK Steinberg_kResultOk
#define NO Steinberg_kResultFalse
typedef Steinberg_tresult tresult;

static const Steinberg_TUID CID = SMTG_INLINE_UID(0x7D1A2B3C, 0x11224455, 0x66778899, 0xAABBCCDD);

typedef struct {
    Steinberg_Vst_IComponentVtbl *comp;
    Steinberg_Vst_IAudioProcessorVtbl *proc;
    Steinberg_Vst_IEditControllerVtbl *ctrl;
    int refs;
    double norm;                /* the gain, 0..1 = -24..+24 dB */
} Gain;

#define FROM(self, field) ((Gain *)((char *)(self) - offsetof(Gain, field)))
static int same(const Steinberg_TUID a, const Steinberg_TUID b) { return memcmp(a, b, 16) == 0; }
static double db(double norm) { return -24 + 48 * norm; }

static tresult qi(Gain *g, const Steinberg_TUID iid, void **obj)
{
    if (same(iid, Steinberg_FUnknown_iid) || same(iid, Steinberg_IPluginBase_iid) || same(iid, Steinberg_Vst_IComponent_iid))
        *obj = &g->comp;
    else if (same(iid, Steinberg_Vst_IAudioProcessor_iid)) *obj = &g->proc;
    else if (same(iid, Steinberg_Vst_IEditController_iid)) *obj = &g->ctrl;
    else {
        *obj = NULL;
        return Steinberg_kNoInterface;
    }
    g->refs++;
    return OK;
}
static Steinberg_uint32 add(Gain *g) { return (Steinberg_uint32)++g->refs; }
static Steinberg_uint32 rel(Gain *g)
{
    if (--g->refs > 0) return (Steinberg_uint32)g->refs;
    free(g);
    return 0;
}

/* the component */
static tresult CALL c_qi(void *s, const Steinberg_TUID iid, void **o) { return qi(FROM(s, comp), iid, o); }
static Steinberg_uint32 CALL c_add(void *s) { return add(FROM(s, comp)); }
static Steinberg_uint32 CALL c_rel(void *s) { return rel(FROM(s, comp)); }
static tresult CALL c_init(void *s, struct Steinberg_FUnknown *ctx) { (void)s, (void)ctx; return OK; }
static tresult CALL c_term(void *s) { (void)s; return OK; }
static tresult CALL c_ctrl_cid(void *s, Steinberg_TUID cid) { (void)s, (void)cid; return NO; }   /* (no separate controller) */
static tresult CALL c_iomode(void *s, Steinberg_Vst_IoMode m) { (void)s, (void)m; return OK; }
static Steinberg_int32 CALL c_buses(void *s, Steinberg_Vst_MediaType t, Steinberg_Vst_BusDirection d) { (void)s, (void)d; return t == 0 ? 1 : 0; }
static tresult CALL c_bus_info(void *s, Steinberg_Vst_MediaType t, Steinberg_Vst_BusDirection d, Steinberg_int32 i, struct Steinberg_Vst_BusInfo *b)
{
    (void)s;
    if (t != 0 || i != 0) return NO;
    memset(b, 0, sizeof *b);
    b->mediaType = 0, b->direction = d, b->channelCount = 2, b->busType = 0;
    b->flags = Steinberg_Vst_BusInfo_BusFlags_kDefaultActive;
    b->name[0] = 'M', b->name[1] = 0;
    return OK;
}
static tresult CALL c_routing(void *s, struct Steinberg_Vst_RoutingInfo *a, struct Steinberg_Vst_RoutingInfo *b) { (void)s, (void)a, (void)b; return NO; }
static tresult CALL c_activate_bus(void *s, Steinberg_Vst_MediaType t, Steinberg_Vst_BusDirection d, Steinberg_int32 i, Steinberg_TBool on) { (void)s, (void)t, (void)d, (void)i, (void)on; return OK; }
static tresult CALL c_active(void *s, Steinberg_TBool on) { (void)s, (void)on; return OK; }
static tresult CALL c_set_state(void *s, struct Steinberg_IBStream *st)
{
    Gain *g = FROM(s, comp);
    double v;
    Steinberg_int32 got = 0;
    st->lpVtbl->read(st, &v, sizeof v, &got);
    if (got == (Steinberg_int32)sizeof v && v >= 0 && v <= 1) g->norm = v;
    return OK;
}
static tresult CALL c_get_state(void *s, struct Steinberg_IBStream *st)
{
    Gain *g = FROM(s, comp);
    Steinberg_int32 put = 0;
    return st->lpVtbl->write(st, &g->norm, sizeof g->norm, &put);
}
static Steinberg_Vst_IComponentVtbl COMP = {c_qi, c_add, c_rel, c_init, c_term, c_ctrl_cid, c_iomode, c_buses, c_bus_info,
                                            c_routing, c_activate_bus, c_active, c_set_state, c_get_state};

/* the processor */
static tresult CALL p_qi(void *s, const Steinberg_TUID iid, void **o) { return qi(FROM(s, proc), iid, o); }
static Steinberg_uint32 CALL p_add(void *s) { return add(FROM(s, proc)); }
static Steinberg_uint32 CALL p_rel(void *s) { return rel(FROM(s, proc)); }
static tresult CALL p_set_arr(void *s, Steinberg_Vst_SpeakerArrangement *i, Steinberg_int32 ni, Steinberg_Vst_SpeakerArrangement *o, Steinberg_int32 no) { (void)s, (void)i, (void)ni, (void)o, (void)no; return OK; }
static tresult CALL p_get_arr(void *s, Steinberg_Vst_BusDirection d, Steinberg_int32 i, Steinberg_Vst_SpeakerArrangement *a) { (void)s, (void)d, (void)i; *a = Steinberg_Vst_SpeakerArr_kStereo; return OK; }
static tresult CALL p_size(void *s, Steinberg_int32 sz) { (void)s; return sz == Steinberg_Vst_SymbolicSampleSizes_kSample32 ? OK : NO; }
static Steinberg_uint32 CALL p_latency(void *s) { (void)s; return 0; }
static tresult CALL p_setup(void *s, struct Steinberg_Vst_ProcessSetup *ps) { (void)s, (void)ps; return OK; }
static tresult CALL p_processing(void *s, Steinberg_TBool on) { (void)s, (void)on; return OK; }
static tresult CALL p_process(void *s, struct Steinberg_Vst_ProcessData *d)
{
    Gain *g = FROM(s, proc);
    struct Steinberg_Vst_IParameterChanges *pc = d->inputParameterChanges;
    struct Steinberg_Vst_IParamValueQueue *q = NULL;      /* the gain's points: it steps at each one's offset */
    for (int i = 0; pc && i < pc->lpVtbl->getParameterCount(pc); i++)
        if (pc->lpVtbl->getParameterData(pc, i)->lpVtbl->getParameterId(pc->lpVtbl->getParameterData(pc, i)) == 0)
            q = pc->lpVtbl->getParameterData(pc, i);
    Steinberg_int32 np = q ? q->lpVtbl->getPointCount(q) : 0, p = 0, at = 0;
    double v = 0;
    if (d->numInputs < 1 || d->numOutputs < 1) return OK;
    for (int i = 0; i < d->numSamples; i++) {
        while (p < np && q->lpVtbl->getPoint(q, p, &at, &v) == OK && at <= i) g->norm = v, p++;
        float k = (float)pow(10, db(g->norm) / 20);
        for (int c = 0; c < 2; c++)
            d->outputs[0].Steinberg_Vst_AudioBusBuffers_channelBuffers32[c][i] = d->inputs[0].Steinberg_Vst_AudioBusBuffers_channelBuffers32[c][i] * k;
    }
    while (p < np && q->lpVtbl->getPoint(q, p, &at, &v) == OK) g->norm = v, p++;
    return OK;
}
static Steinberg_uint32 CALL p_tail(void *s) { (void)s; return 0; }
static Steinberg_Vst_IAudioProcessorVtbl PROC = {p_qi, p_add, p_rel, p_set_arr, p_get_arr, p_size, p_latency, p_setup,
                                                 p_processing, p_process, p_tail};

/* the controller */
static tresult CALL e_qi(void *s, const Steinberg_TUID iid, void **o) { return qi(FROM(s, ctrl), iid, o); }
static Steinberg_uint32 CALL e_add(void *s) { return add(FROM(s, ctrl)); }
static Steinberg_uint32 CALL e_rel(void *s) { return rel(FROM(s, ctrl)); }
static tresult CALL e_init(void *s, struct Steinberg_FUnknown *ctx) { (void)s, (void)ctx; return OK; }
static tresult CALL e_term(void *s) { (void)s; return OK; }
static tresult CALL e_comp_state(void *s, struct Steinberg_IBStream *st) { return c_set_state(&FROM(s, ctrl)->comp, st); }
static tresult CALL e_set_state(void *s, struct Steinberg_IBStream *st) { (void)s, (void)st; return OK; }
static tresult CALL e_get_state(void *s, struct Steinberg_IBStream *st) { (void)s, (void)st; return OK; }
static Steinberg_int32 CALL e_count(void *s) { (void)s; return 1; }
static tresult CALL e_info(void *s, Steinberg_int32 i, struct Steinberg_Vst_ParameterInfo *p)
{
    (void)s;
    if (i != 0) return NO;
    memset(p, 0, sizeof *p);
    const char *t = "Gain";
    for (int k = 0; t[k]; k++) p->title[k] = p->shortTitle[k] = t[k];
    p->units[0] = 'd', p->units[1] = 'B';
    p->defaultNormalizedValue = 0.5;
    p->flags = Steinberg_Vst_ParameterInfo_ParameterFlags_kCanAutomate;
    return OK;
}
static tresult CALL e_to_text(void *s, Steinberg_Vst_ParamID id, Steinberg_Vst_ParamValue v, Steinberg_Vst_String128 out)
{
    (void)s;
    if (id != 0) return NO;
    char b[32];
    snprintf(b, sizeof b, "%.1f dB", db(v));
    int k = 0;
    for (; b[k]; k++) out[k] = b[k];
    out[k] = 0;
    return OK;
}
static tresult CALL e_from_text(void *s, Steinberg_Vst_ParamID id, Steinberg_Vst_TChar *t, Steinberg_Vst_ParamValue *v)
{
    (void)s;
    if (id != 0 || !t || !v) return NO;
    char b[32];
    int k = 0;
    for (; t[k] && k < 31; k++) b[k] = t[k] < 128 ? (char)t[k] : '?';
    b[k] = 0;
    double d;
    if (sscanf(b, "%lf", &d) != 1 || d < -24 || d > 24) return NO;   /* ("-6.0 dB", or just the number) */
    *v = (d + 24) / 48;
    return OK;
}
static Steinberg_Vst_ParamValue CALL e_to_plain(void *s, Steinberg_Vst_ParamID id, Steinberg_Vst_ParamValue v) { (void)s, (void)id; return db(v); }
static Steinberg_Vst_ParamValue CALL e_to_norm(void *s, Steinberg_Vst_ParamID id, Steinberg_Vst_ParamValue v) { (void)s, (void)id; return (v + 24) / 48; }
static Steinberg_Vst_ParamValue CALL e_get(void *s, Steinberg_Vst_ParamID id) { return id == 0 ? FROM(s, ctrl)->norm : 0; }
static tresult CALL e_set(void *s, Steinberg_Vst_ParamID id, Steinberg_Vst_ParamValue v)
{
    if (id != 0) return NO;
    FROM(s, ctrl)->norm = v;
    return OK;
}
static tresult CALL e_handler(void *s, struct Steinberg_Vst_IComponentHandler *h) { (void)s, (void)h; return OK; }
static struct Steinberg_IPlugView *CALL e_view(void *s, Steinberg_FIDString name) { (void)s, (void)name; return NULL; }
static Steinberg_Vst_IEditControllerVtbl CTRL = {e_qi, e_add, e_rel, e_init, e_term, e_comp_state, e_set_state, e_get_state,
                                                 e_count, e_info, e_to_text, e_from_text, e_to_plain, e_to_norm, e_get, e_set,
                                                 e_handler, e_view};

/* the factory */
static tresult CALL f_qi(void *s, const Steinberg_TUID iid, void **o)
{
    if (same(iid, Steinberg_FUnknown_iid) || same(iid, Steinberg_IPluginFactory_iid)) {
        *o = s;
        return OK;
    }
    *o = NULL;
    return Steinberg_kNoInterface;
}
static Steinberg_uint32 CALL f_ref(void *s) { (void)s; return 1; }
static tresult CALL f_info(void *s, struct Steinberg_PFactoryInfo *i)
{
    (void)s;
    memset(i, 0, sizeof *i);
    snprintf(i->vendor, sizeof i->vendor, "tinydaw");
    return OK;
}
static Steinberg_int32 CALL f_count(void *s) { (void)s; return 1; }
static tresult CALL f_class(void *s, Steinberg_int32 i, struct Steinberg_PClassInfo *c)
{
    (void)s;
    if (i != 0) return NO;
    memset(c, 0, sizeof *c);
    memcpy(c->cid, CID, 16);
    c->cardinality = 0x7FFFFFFF;
    snprintf(c->category, sizeof c->category, "Audio Module Class");
    snprintf(c->name, sizeof c->name, "tinydaw test vst3 gain");
    return OK;
}
static tresult CALL f_create(void *s, Steinberg_FIDString cid, Steinberg_FIDString iid, void **o)
{
    (void)s;
    *o = NULL;
    if (memcmp(cid, CID, 16)) return Steinberg_kNoInterface;
    Gain *g = calloc(1, sizeof *g);
    if (!g) return Steinberg_kOutOfMemory;
    g->comp = &COMP, g->proc = &PROC, g->ctrl = &CTRL, g->norm = 0.5;
    if (qi(g, iid, o) != OK) {
        free(g);
        return Steinberg_kNoInterface;
    }
    return OK;
}
static Steinberg_IPluginFactoryVtbl FACTORY_VT = {f_qi, f_ref, f_ref, f_info, f_count, f_class, f_create};
static Steinberg_IPluginFactory FACTORY = {&FACTORY_VT};

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
EXPORT int InitDll(void) { return 1; }
EXPORT int ExitDll(void) { return 1; }
#else
#define EXPORT __attribute__((visibility("default")))
EXPORT int ModuleEntry(void *h) { (void)h; return 1; }
EXPORT int ModuleExit(void) { return 1; }
#endif
EXPORT Steinberg_IPluginFactory *CALL GetPluginFactory(void) { return &FACTORY; }
