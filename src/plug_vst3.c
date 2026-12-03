/* SPDX-License-Identifier: MIT */
/* tinydaw: VST3 plugins, through Steinberg's C API (third_party/vst3, BSD-style licence). See plugin_impl.h.
 * VST3 is COM-like: everything is an object with a table of functions, and the host has to provide a few of
 * its own (the host application, parameter changes, events, streams, the window frame, the run loop).
 * Ours live inside the V3 struct of each plugin and never die before it, so their reference counts are
 * kept only for show. Parameters are shown in plain units: 0..1, or 0..steps for stepped ones. */
#include "plugin_impl.h"
#include "compat.h"

#include <vst3_c_api.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define VIEW_TYPE "HWND"
#define ARCH_DIR "x86_64-win"
#define BIN_EXT ".vst3"
#else
#define VIEW_TYPE "X11EmbedWindowID"
#define ARCH_DIR "x86_64-linux"
#define BIN_EXT ".so"
#endif

#define OK Steinberg_kResultOk
#define CALL SMTG_STDMETHODCALLTYPE
#define V(obj) (obj)->lpVtbl
typedef Steinberg_tresult tresult;

static int same(const Steinberg_TUID a, const Steinberg_TUID b) { return memcmp(a, b, 16) == 0; }

static void from16(const Steinberg_char16 *s, char *out, size_t n)   /* UTF-16 (the BMP) to UTF-8 */
{
    size_t k = 0;
    for (int i = 0; s[i] && i < 128 && k + 4 < n; i++) {
        unsigned c = (uint16_t)s[i];
        if (c < 0x80) out[k++] = (char)c;
        else if (c < 0x800) out[k++] = (char)(0xC0 | c >> 6), out[k++] = (char)(0x80 | (c & 63));
        else out[k++] = (char)(0xE0 | c >> 12), out[k++] = (char)(0x80 | (c >> 6 & 63)), out[k++] = (char)(0x80 | (c & 63));
    }
    out[k] = 0;
}

/* ---- modules: each loaded and entered once, and kept for good */

#define MAX_MODS 256
typedef struct { char path[1100]; Steinberg_IPluginFactory *f; } Mod;
static Mod mods[MAX_MODS];
static int nmods;

static Steinberg_IPluginFactory *module_factory(const char *path)
{
    for (int i = 0; i < nmods; i++)
        if (!strcmp(mods[i].path, path)) return mods[i].f;
    if (nmods >= MAX_MODS) return NULL;
    Mod *m = &mods[nmods++];            /* remembered even when it fails, so it isn't tried again */
    snprintf(m->path, sizeof m->path, "%s", path);
    m->f = NULL;
    char bin[1400];
    const char *base = path_base(path);
    size_t blen = strlen(base) >= 5 ? strlen(base) - 5 : 0;  /* the name without ".vst3" */
    snprintf(bin, sizeof bin, "%s/Contents/" ARCH_DIR "/%.*s" BIN_EXT, path, (int)blen, base);
    void *lib = plug_lib_open(bin);     /* a bundle; or the old single file */
    if (!lib) lib = plug_lib_open(path);
    if (!lib) return NULL;
#ifdef _WIN32
    typedef int (*InitDll)(void);
    InitDll init = (InitDll)plug_lib_sym(lib, "InitDll");
    if (init && !init()) return NULL;
#else
    typedef int (*ModuleEntry)(void *);
    ModuleEntry entry = (ModuleEntry)plug_lib_sym(lib, "ModuleEntry");
    if (entry && !entry(lib)) return NULL;
#endif
    typedef Steinberg_IPluginFactory *(CALL *GetFactory)(void);
    GetFactory gf = (GetFactory)plug_lib_sym(lib, "GetPluginFactory");
    m->f = gf ? gf() : NULL;
    return m->f;
}

/* "vst3:" and the class id's 32 hex digits, in the same order on every system (Windows lays the id out
 * COM's way, with the first eight bytes swapped about), so a song finds its plugins wherever it's opened */
static void cid_text(const Steinberg_TUID cid, char *out)
{
    const unsigned char *b = (const unsigned char *)cid;
#if SMTG_COM_COMPATIBLE
    static const int ORDER[16] = {3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
#else
    static const int ORDER[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
#endif
    strcpy(out, "vst3:");
    for (int i = 0; i < 16; i++) sprintf(out + 5 + 2 * i, "%02X", b[ORDER[i]]);
}

static void scan_file(const char *path)
{
    Steinberg_IPluginFactory *f = module_factory(path);
    if (!f) return;
    Steinberg_IPluginFactory2 *f2 = NULL;
    if ((TR(NULL, "queryInterface", T_ANY, 0), V(f))->queryInterface(f, Steinberg_IPluginFactory2_iid, (void **)&f2) != OK) f2 = NULL;
    struct Steinberg_PFactoryInfo fi;
    memset(&fi, 0, sizeof fi);
    (TR(NULL, "getFactoryInfo", T_MAIN, 0), V(f))->getFactoryInfo(f, &fi);
    int n = (TR(NULL, "countClasses", T_MAIN, 0), V(f))->countClasses(f);
    for (int i = 0; i < n; i++) {
        struct Steinberg_PClassInfo ci;
        struct Steinberg_PClassInfo2 c2;
        memset(&c2, 0, sizeof c2);
        if ((TR(NULL, "getClassInfo", T_MAIN, 0), V(f))->getClassInfo(f, i, &ci) != OK || strcmp(ci.category, "Audio Module Class")) continue;
        int has2 = f2 && (TR(NULL, "getClassInfo2", T_MAIN, 0), V(f2))->getClassInfo2(f2, i, &c2) == OK;
        PlugInfo p;
        memset(&p, 0, sizeof p);
        cid_text(ci.cid, p.id);
        snprintf(p.name, sizeof p.name, "%s", ci.name);
        snprintf(p.vendor, sizeof p.vendor, "%s", has2 && c2.vendor[0] ? c2.vendor : fi.vendor);
        snprintf(p.path, sizeof p.path, "%s", path);
        p.format = PLUG_VST3;
        p.index = i;
        p.instrument = has2 && strstr(c2.subCategories, "Instrument") != NULL;
        p.effect = !p.instrument || (has2 && strstr(c2.subCategories, "Fx") != NULL);
        plug_found(&p);
    }
    if (f2) (TR(NULL, "release", T_ANY, 0), V(f2))->release(f2);
}

/* ---- the host's objects: each struct starts with its function table, then points back at its plugin */

typedef struct V3 V3;
typedef struct { void *vtbl; V3 *v; } Obj;

#define MAX_QUEUES (PLUG_MAX_PEND + 16)
#define QPOINTS 32              /* a parameter's points in one process call (more: the last one moves) */
typedef struct { void *vtbl; V3 *v; Steinberg_Vst_ParamID id; int npoints; int32_t at[QPOINTS]; double val[QPOINTS]; } Queue;
typedef struct { void *vtbl; V3 *v; Queue *q; int nq, cap; } Changes;
typedef struct { void *vtbl; V3 *v; struct Steinberg_Vst_Event ev[PLUG_MAX_NOTES]; int n; } Events;
typedef struct { void *vtbl; V3 *v; unsigned char *buf; size_t n, cap, pos; } Stream;
typedef struct { Steinberg_Linux_IEventHandler *h; int fd; } FdReg;
typedef struct { Steinberg_Linux_ITimerHandler *h; int id; } TimerReg;

struct V3 {
    PlugInst *pi;
    Steinberg_Vst_IComponent *comp;
    Steinberg_Vst_IAudioProcessor *proc;
    Steinberg_Vst_IEditController *ctrl;
    int ctrl_separate;
    Steinberg_Vst_IConnectionPoint *cp_comp, *cp_ctrl;
    Steinberg_IPlugView *view;
    Obj host, handler, frame, runloop, support, to_ctrl, to_comp;   /* (to_*: the connection proxies) */
    Changes in_changes, out_changes;
    Events in_events, out_events;
    Queue in_q[MAX_QUEUES], out_q[MAX_QUEUES];
    int nin, nout, in_bus_ch[8], out_bus_ch[8];
    struct Steinberg_Vst_AudioBusBuffers ins[8], outs[8];
    float *in_ptr[8][16], *out_ptr[8][16];   /* each bus's channels (past the first bus: silence, or scratch) */
    float *zero, *scratch;
    int *steps;                         /* each parameter's steps (0: continuous) */
    int has_gui;                        /* -1 until asked (asking makes a view) */
    FdReg fds[PLUG_MAX_FDS];
    TimerReg timers[PLUG_MAX_TIMERS];
    struct Steinberg_Vst_ProcessContext ctx;
};

static tresult CALL qi_none(void *self, const Steinberg_TUID iid, void **obj) { (void)self, (void)iid; *obj = NULL; return Steinberg_kNoInterface; }
static Steinberg_uint32 CALL ref1(void *self) { (void)self; return 1; }
#define BACK(self) (((Obj *)(self))->v)

/* the host application (also what the plugin is initialised with) */
static tresult CALL host_qi(void *self, const Steinberg_TUID iid, void **obj);
static tresult CALL host_name(void *self, Steinberg_Vst_String128 name)
{
    TR_IN(BACK(self)->pi, "IHostApplication.getName", T_MAIN);
    const char *s = "tinydaw";
    int i = 0;
    for (; s[i]; i++) name[i] = s[i];
    name[i] = 0;
    return OK;
}
/* messages (what a plugin's window and its sound send each other) and their attribute lists: the plugin
 * owns these, so they're counted for real */
typedef struct Attr { char *id; int kind; int64_t i; double f; void *data; uint32_t n; struct Attr *next; } Attr;
typedef struct { void *vtbl; int refs; Attr *attrs; } AttrList;
typedef struct { void *vtbl; int refs; char *id; AttrList *list; } Message;

static Attr *attr(AttrList *l, const char *id, int make)
{
    for (Attr *a = l->attrs; a; a = a->next)
        if (!strcmp(a->id, id)) return a;
    if (!make) return NULL;
    Attr *a = calloc(1, sizeof *a);
    if (!a || !(a->id = strdup(id))) {
        free(a);
        return NULL;
    }
    a->next = l->attrs;
    l->attrs = a;
    return a;
}
static tresult CALL al_qi(void *self, const Steinberg_TUID iid, void **obj)
{
    if (same(iid, Steinberg_FUnknown_iid) || same(iid, Steinberg_Vst_IAttributeList_iid)) {
        ((AttrList *)self)->refs++;
        *obj = self;
        return OK;
    }
    return qi_none(self, iid, obj);
}
static Steinberg_uint32 CALL al_ref(void *self) { return (Steinberg_uint32)++((AttrList *)self)->refs; }
static Steinberg_uint32 CALL al_release(void *self)
{
    AttrList *l = self;
    if (--l->refs > 0) return (Steinberg_uint32)l->refs;
    for (Attr *a = l->attrs, *nx; a; a = nx) {
        nx = a->next;
        free(a->id);
        free(a->data);
        free(a);
    }
    free(l);
    return 0;
}
static tresult CALL al_set_int(void *self, const char *id, Steinberg_int64 v)
{
    Attr *a = attr(self, id, 1);
    if (!a) return Steinberg_kOutOfMemory;
    a->kind = 1, a->i = v;
    return OK;
}
static tresult CALL al_get_int(void *self, const char *id, Steinberg_int64 *v)
{
    Attr *a = attr(self, id, 0);
    if (!a || a->kind != 1) return Steinberg_kResultFalse;
    *v = a->i;
    return OK;
}
static tresult CALL al_set_float(void *self, const char *id, double v)
{
    Attr *a = attr(self, id, 1);
    if (!a) return Steinberg_kOutOfMemory;
    a->kind = 2, a->f = v;
    return OK;
}
static tresult CALL al_get_float(void *self, const char *id, double *v)
{
    Attr *a = attr(self, id, 0);
    if (!a || a->kind != 2) return Steinberg_kResultFalse;
    *v = a->f;
    return OK;
}
static tresult CALL al_set_bin(void *self, const char *id, const void *data, Steinberg_uint32 n)
{
    Attr *a = attr(self, id, 1);
    void *copy = malloc(n ? n : 1);
    if (!a || !copy) {
        free(copy);
        return Steinberg_kOutOfMemory;
    }
    if (n) memcpy(copy, data, n);
    free(a->data);
    a->kind = 3, a->data = copy, a->n = n;
    return OK;
}
static tresult CALL al_get_bin(void *self, const char *id, const void **data, Steinberg_uint32 *n)
{
    Attr *a = attr(self, id, 0);
    if (!a || a->kind != 3) return Steinberg_kResultFalse;
    *data = a->data, *n = a->n;
    return OK;
}
static tresult CALL al_set_str(void *self, const char *id, const Steinberg_Vst_TChar *s)
{
    uint32_t n = 0;
    while (s[n]) n++;
    tresult r = al_set_bin(self, id, s, (n + 1) * (uint32_t)sizeof *s);
    if (r == OK) attr(self, id, 0)->kind = 4;
    return r;
}
static tresult CALL al_get_str(void *self, const char *id, Steinberg_Vst_TChar *s, Steinberg_uint32 bytes)
{
    Attr *a = attr(self, id, 0);
    if (!a || a->kind != 4 || bytes < sizeof *s) return Steinberg_kResultFalse;
    uint32_t k = a->n < bytes ? a->n : bytes;
    memcpy(s, a->data, k);
    s[k / sizeof *s - 1] = 0;
    return OK;
}
static Steinberg_Vst_IAttributeListVtbl ATTR_VT = {al_qi, al_ref, al_release, al_set_int, al_get_int, al_set_float,
                                                   al_get_float, al_set_str, al_get_str, al_set_bin, al_get_bin};

static tresult CALL m_qi(void *self, const Steinberg_TUID iid, void **obj)
{
    if (same(iid, Steinberg_FUnknown_iid) || same(iid, Steinberg_Vst_IMessage_iid)) {
        ((Message *)self)->refs++;
        *obj = self;
        return OK;
    }
    return qi_none(self, iid, obj);
}
static Steinberg_uint32 CALL m_ref(void *self) { return (Steinberg_uint32)++((Message *)self)->refs; }
static Steinberg_uint32 CALL m_release(void *self)
{
    Message *m = self;
    if (--m->refs > 0) return (Steinberg_uint32)m->refs;
    al_release(m->list);
    free(m->id);
    free(m);
    return 0;
}
static Steinberg_FIDString CALL m_get_id(void *self) { return ((Message *)self)->id; }
static void CALL m_set_id(void *self, Steinberg_FIDString id)
{
    Message *m = self;
    free(m->id);
    m->id = id ? strdup(id) : NULL;
}
static struct Steinberg_Vst_IAttributeList *CALL m_attrs(void *self) { return (struct Steinberg_Vst_IAttributeList *)((Message *)self)->list; }
static Steinberg_Vst_IMessageVtbl MESSAGE_VT = {m_qi, m_ref, m_release, m_get_id, m_set_id, m_attrs};

static tresult CALL host_create(void *self, Steinberg_TUID cid, Steinberg_TUID iid, void **obj)
{
    TR_IN(BACK(self)->pi, "IHostApplication.createInstance", T_MAIN);
    *obj = NULL;
    if (same(cid, Steinberg_Vst_IMessage_iid) && same(iid, Steinberg_Vst_IMessage_iid)) {
        Message *m = calloc(1, sizeof *m);
        AttrList *l = calloc(1, sizeof *l);
        if (!m || !l) {
            free(m);
            free(l);
            return Steinberg_kOutOfMemory;
        }
        *l = (AttrList){&ATTR_VT, 1, NULL};
        *m = (Message){&MESSAGE_VT, 1, NULL, l};
        *obj = m;
        return OK;
    }
    if (same(cid, Steinberg_Vst_IAttributeList_iid) && same(iid, Steinberg_Vst_IAttributeList_iid)) {
        AttrList *l = calloc(1, sizeof *l);
        if (!l) return Steinberg_kOutOfMemory;
        *l = (AttrList){&ATTR_VT, 1, NULL};
        *obj = l;
        return OK;
    }
    return Steinberg_kNoInterface;
}
static Steinberg_Vst_IHostApplicationVtbl HOST_VT = {host_qi, ref1, ref1, host_name, host_create};

/* the component handler: the plugin's own window moved a parameter, or wants a restart */
static tresult CALL h_qi(void *self, const Steinberg_TUID iid, void **obj)
{
    if (same(iid, Steinberg_FUnknown_iid) || same(iid, Steinberg_Vst_IComponentHandler_iid)) {
        *obj = self;
        return OK;
    }
    return qi_none(self, iid, obj);
}
static tresult CALL h_begin(void *self, Steinberg_Vst_ParamID id) { (void)id; TR_IN(BACK(self)->pi, "IComponentHandler.beginEdit", T_MAIN); return OK; }
static tresult CALL h_end(void *self, Steinberg_Vst_ParamID id) { (void)id; TR_IN(BACK(self)->pi, "IComponentHandler.endEdit", T_MAIN); return OK; }
static tresult CALL h_perform(void *self, Steinberg_Vst_ParamID id, Steinberg_Vst_ParamValue norm)
{
    TR_IN(BACK(self)->pi, "IComponentHandler.performEdit", T_MAIN);
    V3 *v = BACK(self);
    int i = plug_param_index(v->pi, id);
    if (i < 0) return Steinberg_kResultFalse;
    double plain = v->steps[i] ? norm * v->steps[i] : norm;
    v->pi->val[i] = plain;
    plug_send(v->pi, (PlugMsg){PM_PARAM, 0, i, plain});   /* (the controller knows already: it told us) */
    return OK;
}
static tresult CALL h_restart(void *self, Steinberg_int32 flags)
{
    TR_IN(BACK(self)->pi, "IComponentHandler.restartComponent", T_MAIN);
    V3 *v = BACK(self);
    if (flags & (1 << 3 | 1 << 0 | 1 << 2)) atomic_store(&v->pi->want_restart, 1);   /* kLatencyChanged, kReloadComponent, kIoChanged */
    if (flags & (1 << 1)) atomic_store(&v->pi->want_rescan, 1);   /* kParamValuesChanged: read them again, at idle */
    return OK;
}
static Steinberg_Vst_IComponentHandlerVtbl HANDLER_VT = {h_qi, ref1, ref1, h_begin, h_perform, h_end, h_restart};

/* the run loop (Linux): the plugin's window registers file descriptors and timers here */
static tresult CALL rl_qi(void *self, const Steinberg_TUID iid, void **obj)
{
    if (same(iid, Steinberg_FUnknown_iid) || same(iid, Steinberg_Linux_IRunLoop_iid)) {
        *obj = self;
        return OK;
    }
    return qi_none(self, iid, obj);
}
static void on_fd(PlugInst *pi, void *ctx, int fd, int flags)
{
    (void)pi, (void)flags;
    Steinberg_Linux_IEventHandler *h = ctx;
    (TR(NULL, "onFDIsSet", T_MAIN, 0), V(h))->onFDIsSet(h, fd);
}
static void on_timer(PlugInst *pi, void *ctx, int id)
{
    (void)pi, (void)id;
    Steinberg_Linux_ITimerHandler *h = ctx;
    (TR(NULL, "onTimer", T_MAIN, 0), V(h))->onTimer(h);
}
static tresult CALL rl_add_fd(void *self, struct Steinberg_Linux_IEventHandler *h, Steinberg_Linux_FileDescriptor fd)
{
    TR_IN(BACK(self)->pi, "IRunLoop.registerEventHandler", T_MAIN);
    V3 *v = BACK(self);
    for (int i = 0; i < PLUG_MAX_FDS; i++)
        if (!v->fds[i].h) {
            if (!plug_fd_add(v->pi, fd, 1, on_fd, h)) return Steinberg_kResultFalse;
            v->fds[i] = (FdReg){h, fd};
            return OK;
        }
    return Steinberg_kResultFalse;
}
static tresult CALL rl_remove_fd(void *self, struct Steinberg_Linux_IEventHandler *h)
{
    TR_IN(BACK(self)->pi, "IRunLoop.unregisterEventHandler", T_MAIN);
    V3 *v = BACK(self);
    for (int i = 0; i < PLUG_MAX_FDS; i++)
        if (v->fds[i].h == h) {
            plug_fd_remove(v->pi, v->fds[i].fd);
            v->fds[i].h = NULL;
        }
    return OK;
}
static tresult CALL rl_add_timer(void *self, struct Steinberg_Linux_ITimerHandler *h, Steinberg_Linux_TimerInterval ms)
{
    TR_IN(BACK(self)->pi, "IRunLoop.registerTimer", T_MAIN);
    V3 *v = BACK(self);
    for (int i = 0; i < PLUG_MAX_TIMERS; i++)
        if (!v->timers[i].h) {
            int id = plug_timer_add(v->pi, (int)ms, on_timer, h);
            if (id < 0) return Steinberg_kResultFalse;
            v->timers[i] = (TimerReg){h, id};
            return OK;
        }
    return Steinberg_kResultFalse;
}
static tresult CALL rl_remove_timer(void *self, struct Steinberg_Linux_ITimerHandler *h)
{
    TR_IN(BACK(self)->pi, "IRunLoop.unregisterTimer", T_MAIN);
    V3 *v = BACK(self);
    for (int i = 0; i < PLUG_MAX_TIMERS; i++)
        if (v->timers[i].h == h) {
            plug_timer_remove(v->pi, v->timers[i].id);
            v->timers[i].h = NULL;
        }
    return OK;
}
static Steinberg_Linux_IRunLoopVtbl RUNLOOP_VT = {rl_qi, ref1, ref1, rl_add_fd, rl_remove_fd, rl_add_timer, rl_remove_timer};

/* IPlugInterfaceSupport: which of the plugin's interfaces tinydaw uses */
static tresult CALL sup_qi(void *self, const Steinberg_TUID iid, void **obj)
{
    if (same(iid, Steinberg_FUnknown_iid) || same(iid, Steinberg_Vst_IPlugInterfaceSupport_iid)) {
        *obj = self;
        return OK;
    }
    return qi_none(self, iid, obj);
}
static tresult CALL sup_is(void *self, const Steinberg_TUID iid)
{
    TR_IN(BACK(self)->pi, "IPlugInterfaceSupport.isPlugInterfaceSupported", T_MAIN);
    const Steinberg_TUID *used[] = {&Steinberg_Vst_IComponent_iid, &Steinberg_Vst_IAudioProcessor_iid, &Steinberg_Vst_IEditController_iid,
                                    &Steinberg_Vst_IConnectionPoint_iid, &Steinberg_IPlugView_iid};
    for (size_t i = 0; i < sizeof used / sizeof used[0]; i++)
        if (same(iid, *used[i])) return OK;
    return Steinberg_kResultFalse;
}
static Steinberg_Vst_IPlugInterfaceSupportVtbl SUPPORT_VT = {sup_qi, ref1, ref1, sup_is};

/* The component and the controller talk through these, as in the reference host's ConnectionProxy: a
 * message is passed on only on the main thread (one sent while processing is refused, as the SDK does). */
static tresult CALL cx_qi(void *self, const Steinberg_TUID iid, void **obj)
{
    if (same(iid, Steinberg_FUnknown_iid) || same(iid, Steinberg_Vst_IConnectionPoint_iid)) {
        *obj = self;
        return OK;
    }
    return qi_none(self, iid, obj);
}
static tresult CALL cx_connect(void *self, struct Steinberg_Vst_IConnectionPoint *o) { (void)self, (void)o; return OK; }
static tresult CALL cx_notify(void *self, int to_ctrl, struct Steinberg_Vst_IMessage *m)
{
    if (!plug_on_main()) {                      /* refused before anything of the instance is touched: a plugin's */
        TR_IN(NULL, "IConnectionPoint.notify", T_MAIN);   /* own thread may call this while it's being closed */
        return Steinberg_kResultFalse;
    }
    V3 *v = BACK(self);
    Steinberg_Vst_IConnectionPoint *to = to_ctrl ? v->cp_ctrl : v->cp_comp;
    TR_IN(v->pi, "IConnectionPoint.notify", T_MAIN);
    if (!to) return Steinberg_kResultFalse;
    return (TR(v->pi, "notify", T_MAIN, 0), V(to))->notify(to, m);
}
static tresult CALL cx_notify_ctrl(void *self, struct Steinberg_Vst_IMessage *m) { return cx_notify(self, 1, m); }
static tresult CALL cx_notify_comp(void *self, struct Steinberg_Vst_IMessage *m) { return cx_notify(self, 0, m); }
static Steinberg_Vst_IConnectionPointVtbl TO_CTRL_VT = {cx_qi, ref1, ref1, cx_connect, cx_connect, cx_notify_ctrl};
static Steinberg_Vst_IConnectionPointVtbl TO_COMP_VT = {cx_qi, ref1, ref1, cx_connect, cx_connect, cx_notify_comp};

static tresult CALL host_qi(void *self, const Steinberg_TUID iid, void **obj)
{
    if (same(iid, Steinberg_FUnknown_iid) || same(iid, Steinberg_Vst_IHostApplication_iid)) {
        *obj = self;
        return OK;
    }
    if (same(iid, Steinberg_Vst_IPlugInterfaceSupport_iid)) {
        *obj = &BACK(self)->support;
        return OK;
    }
#ifndef _WIN32
    if (same(iid, Steinberg_Linux_IRunLoop_iid)) {
        *obj = &BACK(self)->runloop;
        return OK;
    }
#endif
    return qi_none(self, iid, obj);
}

/* the window's frame: the plugin asks to be resized */
static tresult CALL fr_qi(void *self, const Steinberg_TUID iid, void **obj)
{
    if (same(iid, Steinberg_FUnknown_iid) || same(iid, Steinberg_IPlugFrame_iid)) {
        *obj = self;
        return OK;
    }
#ifndef _WIN32
    if (same(iid, Steinberg_Linux_IRunLoop_iid)) {
        *obj = &BACK(self)->runloop;
        return OK;
    }
#endif
    return qi_none(self, iid, obj);
}
static tresult CALL fr_resize(void *self, struct Steinberg_IPlugView *view, struct Steinberg_ViewRect *r)
{
    TR_IN(BACK(self)->pi, "IPlugFrame.resizeView", T_MAIN);
    V3 *v = BACK(self);
    v->pi->gui_resize_w = r->right - r->left;
    v->pi->gui_resize_h = r->bottom - r->top;
    v->pi->gui_resize = 1;
    (TR(v ? v->pi : NULL, "onSize", T_MAIN, 0), V(view))->onSize(view, r);
    return OK;
}
static Steinberg_IPlugFrameVtbl FRAME_VT = {fr_qi, ref1, ref1, fr_resize};

/* parameter changes: queues of (offset, value) points, one queue a parameter */
static tresult CALL q_qi(void *self, const Steinberg_TUID iid, void **obj)
{
    if (same(iid, Steinberg_FUnknown_iid) || same(iid, Steinberg_Vst_IParamValueQueue_iid)) {
        *obj = self;
        return OK;
    }
    return qi_none(self, iid, obj);
}
static Steinberg_Vst_ParamID CALL q_id(void *self) { return ((Queue *)self)->id; }
static Steinberg_int32 CALL q_count(void *self) { return ((Queue *)self)->npoints; }
static tresult CALL q_get(void *self, Steinberg_int32 i, Steinberg_int32 *at, Steinberg_Vst_ParamValue *val)
{
    Queue *q = self;
    if (i < 0 || i >= q->npoints) return Steinberg_kResultFalse;
    *at = q->at[i], *val = q->val[i];
    return OK;
}
static tresult CALL q_add(void *self, Steinberg_int32 at, Steinberg_Vst_ParamValue val, Steinberg_int32 *index)
{
    Queue *q = self;
    int k = q->npoints < QPOINTS ? q->npoints++ : QPOINTS - 1;
    q->at[k] = at, q->val[k] = val;
    if (index) *index = k;
    return OK;
}
static Steinberg_Vst_IParamValueQueueVtbl QUEUE_VT = {q_qi, ref1, ref1, q_id, q_count, q_get, q_add};

static tresult CALL c_qi(void *self, const Steinberg_TUID iid, void **obj)
{
    if (same(iid, Steinberg_FUnknown_iid) || same(iid, Steinberg_Vst_IParameterChanges_iid)) {
        *obj = self;
        return OK;
    }
    return qi_none(self, iid, obj);
}
static Steinberg_int32 CALL c_count(void *self) { return ((Changes *)self)->nq; }
static struct Steinberg_Vst_IParamValueQueue *CALL c_get(void *self, Steinberg_int32 i)
{
    Changes *c = self;
    return i >= 0 && i < c->nq ? (struct Steinberg_Vst_IParamValueQueue *)&c->q[i] : NULL;
}
static struct Steinberg_Vst_IParamValueQueue *CALL c_add(void *self, const Steinberg_Vst_ParamID *id, Steinberg_int32 *index)
{
    Changes *c = self;
    for (int i = 0; i < c->nq; i++)
        if (c->q[i].id == *id) {
            if (index) *index = i;
            return (struct Steinberg_Vst_IParamValueQueue *)&c->q[i];
        }
    if (c->nq >= c->cap) return NULL;
    Queue *q = &c->q[c->nq];
    q->vtbl = &QUEUE_VT, q->v = c->v, q->id = *id, q->npoints = 0;
    if (index) *index = c->nq;
    c->nq++;
    return (struct Steinberg_Vst_IParamValueQueue *)q;
}
static Steinberg_Vst_IParameterChangesVtbl CHANGES_VT = {c_qi, ref1, ref1, c_count, c_get, c_add};

/* events: notes in, anything out is dropped */
static tresult CALL e_qi(void *self, const Steinberg_TUID iid, void **obj)
{
    if (same(iid, Steinberg_FUnknown_iid) || same(iid, Steinberg_Vst_IEventList_iid)) {
        *obj = self;
        return OK;
    }
    return qi_none(self, iid, obj);
}
static Steinberg_int32 CALL e_count(void *self) { return ((Events *)self)->n; }
static tresult CALL e_get(void *self, Steinberg_int32 i, struct Steinberg_Vst_Event *e)
{
    Events *l = self;
    if (i < 0 || i >= l->n) return Steinberg_kResultFalse;
    *e = l->ev[i];
    return OK;
}
static tresult CALL e_add(void *self, struct Steinberg_Vst_Event *e) { (void)self, (void)e; return OK; }
static Steinberg_Vst_IEventListVtbl EVENTS_VT = {e_qi, ref1, ref1, e_count, e_get, e_add};

/* streams, for state */
static tresult CALL s_qi(void *self, const Steinberg_TUID iid, void **obj)
{
    if (same(iid, Steinberg_FUnknown_iid) || same(iid, Steinberg_IBStream_iid)) {
        *obj = self;
        return OK;
    }
    return qi_none(self, iid, obj);
}
static tresult CALL s_read(void *self, void *buf, Steinberg_int32 n, Steinberg_int32 *got)
{
    Stream *s = self;
    size_t k = n < 0 ? 0 : s->n - s->pos < (size_t)n ? s->n - s->pos : (size_t)n;
    memcpy(buf, s->buf + s->pos, k);
    s->pos += k;
    if (got) *got = (Steinberg_int32)k;
    return OK;
}
static tresult CALL s_write(void *self, void *buf, Steinberg_int32 n, Steinberg_int32 *put)
{
    Stream *s = self;
    if (n < 0) return Steinberg_kInvalidArgument;
    if (s->pos + (size_t)n > s->cap) {
        size_t cap = (s->pos + (size_t)n) * 2 + 256;
        unsigned char *nb = realloc(s->buf, cap);
        if (!nb) return Steinberg_kOutOfMemory;
        s->buf = nb, s->cap = cap;
    }
    memcpy(s->buf + s->pos, buf, (size_t)n);
    s->pos += (size_t)n;
    if (s->pos > s->n) s->n = s->pos;
    if (put) *put = n;
    return OK;
}
static tresult CALL s_seek(void *self, Steinberg_int64 pos, Steinberg_int32 mode, Steinberg_int64 *result)
{
    Stream *s = self;
    Steinberg_int64 p = mode == 0 ? pos : mode == 1 ? (Steinberg_int64)s->pos + pos : (Steinberg_int64)s->n + pos;
    if (p < 0 || (size_t)p > s->n) return Steinberg_kResultFalse;
    s->pos = (size_t)p;
    if (result) *result = p;
    return OK;
}
static tresult CALL s_tell(void *self, Steinberg_int64 *pos) { *pos = (Steinberg_int64)((Stream *)self)->pos; return OK; }
static Steinberg_IBStreamVtbl STREAM_VT = {s_qi, ref1, ref1, s_read, s_write, s_seek, s_tell};

/* ---- a running plugin */

#define VV(pi) ((V3 *)(pi)->impl)
#define STATE_MAGIC "TDV3"

static int find_class(const PlugInfo *info, Steinberg_IPluginFactory *f, Steinberg_TUID cid)
{
    struct Steinberg_PClassInfo ci;
    if ((TR(NULL, "getClassInfo", T_MAIN, 0), V(f))->getClassInfo(f, info->index, &ci) != OK) return 0;
    char id[64];
    cid_text(ci.cid, id);
    if (strcmp(id, info->id)) return 0;
    memcpy(cid, ci.cid, 16);
    return 1;
}

static void load_state(V3 *v, const unsigned char *d, size_t n)
{
    uint32_t a, b;                      /* ours: "TDV3", the component's bytes, the controller's */
    if (n < 12 || memcmp(d, STATE_MAGIC, 4)) return;
    memcpy(&a, d + 4, 4);
    if (8 + (size_t)a + 4 > n) return;
    memcpy(&b, d + 8 + a, 4);
    if (12 + (size_t)a + b > n) return;
    Stream s = {&STREAM_VT, v, (unsigned char *)d + 8, a, a, 0};
    (TR(NULL, "setState", T_MAIN, 0), V(v->comp))->setState(v->comp, (struct Steinberg_IBStream *)&s);
    if (v->ctrl) {
        s.pos = 0;
        (TR(NULL, "setComponentState", T_MAIN, 0), V(v->ctrl))->setComponentState(v->ctrl, (struct Steinberg_IBStream *)&s);
        Stream c = {&STREAM_VT, v, (unsigned char *)d + 12 + a, b, b, 0};
        if (b) (TR(NULL, "setState", T_MAIN, 0), V(v->ctrl))->setState(v->ctrl, (struct Steinberg_IBStream *)&c);
    }
}

static void read_params(PlugInst *pi)
{
    V3 *v = VV(pi);
    int np = v->ctrl ? (TR(v ? v->pi : NULL, "getParameterCount", T_MAIN, 0), V(v->ctrl))->getParameterCount(v->ctrl) : 0;
    if (plug_params_alloc(pi, np) != 0) return;
    v->steps = calloc((size_t)(np ? np : 1), sizeof *v->steps);
    if (!v->steps) {
        pi->np = 0;
        return;
    }
    for (int i = 0; i < np; i++) {
        struct Steinberg_Vst_ParameterInfo info;
        memset(&info, 0, sizeof info);
        PlugParam *q = &pi->pinfo[i];
        if ((TR(v ? v->pi : NULL, "getParameterInfo", T_MAIN, 0), V(v->ctrl))->getParameterInfo(v->ctrl, i, &info) != OK) {
            q->hidden = 1;
            continue;
        }
        from16(info.title, q->name, sizeof q->name);
        if (!q->name[0]) snprintf(q->name, sizeof q->name, "Setting %d", i + 1);
        v->steps[i] = info.stepCount > 0 ? info.stepCount : 0;
        q->id = info.id;
        q->min = 0;
        q->max = v->steps[i] ? v->steps[i] : 1;
        q->def = v->steps[i] ? info.defaultNormalizedValue * v->steps[i] : info.defaultNormalizedValue;
        q->stepped = v->steps[i] > 0;
        q->hidden = (info.flags & (Steinberg_Vst_ParameterInfo_ParameterFlags_kIsHidden |
                                   Steinberg_Vst_ParameterInfo_ParameterFlags_kIsReadOnly)) != 0 ||
                    !strncmp(q->name, "MIDI CC ", 8);   /* (a controller per channel, for MIDI mapping: thousands of them) */
        double nrm = (TR(v ? v->pi : NULL, "getParamNormalized", T_MAIN, 0), V(v->ctrl))->getParamNormalized(v->ctrl, info.id);
        pi->val[i] = v->steps[i] ? nrm * v->steps[i] : nrm;
    }
}

/* the buses: the first audio bus each way carries the sound; any others get silence, or a scratch buffer */
static void set_buses(PlugInst *pi)
{
    V3 *v = VV(pi);
    Steinberg_Vst_IComponent *c = v->comp;
    v->nin = (TR(v ? v->pi : NULL, "getBusCount", T_MAIN, 0), V(c))->getBusCount(c, Steinberg_Vst_MediaTypes_kAudio, Steinberg_Vst_BusDirections_kInput);
    v->nout = (TR(v ? v->pi : NULL, "getBusCount", T_MAIN, 0), V(c))->getBusCount(c, Steinberg_Vst_MediaTypes_kAudio, Steinberg_Vst_BusDirections_kOutput);
    v->nin = v->nin > 8 ? 8 : v->nin;
    v->nout = v->nout > 8 ? 8 : v->nout;
    Steinberg_Vst_SpeakerArrangement in[8], out[8];
    for (int dir = 0; dir < 2; dir++) {
        int nb = dir ? v->nout : v->nin;
        for (int b = 0; b < nb; b++) {
            struct Steinberg_Vst_BusInfo bi;
            memset(&bi, 0, sizeof bi);
            (TR(v ? v->pi : NULL, "getBusInfo", T_MAIN, 0), V(c))->getBusInfo(c, Steinberg_Vst_MediaTypes_kAudio, dir, b, &bi);
            int ch = bi.channelCount < 0 ? 0 : bi.channelCount > 16 ? 16 : bi.channelCount;
            if (b == 0 && ch > 2) ch = 2;   /* the main bus: asked for as stereo (or mono) */
            (dir ? v->out_bus_ch : v->in_bus_ch)[b] = ch;
            (dir ? out : in)[b] = b > 0 ? (Steinberg_Vst_SpeakerArrangement)0 : ch == 1 ? Steinberg_Vst_SpeakerArr_kMono
                                : ch == 2 ? Steinberg_Vst_SpeakerArr_kStereo : 0;
            (TR(v ? v->pi : NULL, "activateBus", T_MAIN, S_INACTIVE), V(c))->activateBus(c, Steinberg_Vst_MediaTypes_kAudio, dir, b, 1);   /* all on: some expect it */
        }
    }
    if (v->proc && (v->nin || v->nout)) {      /* ask for the main buses' layout; others stay as they are */
        for (int b = 1; b < v->nin; b++) (TR(v ? v->pi : NULL, "getBusArrangement", T_MAIN, 0), V(v->proc))->getBusArrangement(v->proc, 0, b, &in[b]);
        for (int b = 1; b < v->nout; b++) (TR(v ? v->pi : NULL, "getBusArrangement", T_MAIN, 0), V(v->proc))->getBusArrangement(v->proc, 1, b, &out[b]);
        (TR(v ? v->pi : NULL, "setBusArrangements", T_MAIN, S_INACTIVE), V(v->proc))->setBusArrangements(v->proc, in, v->nin, out, v->nout);
    }
    int nev = (TR(v ? v->pi : NULL, "getBusCount", T_MAIN, 0), V(c))->getBusCount(c, Steinberg_Vst_MediaTypes_kEvent, Steinberg_Vst_BusDirections_kInput);
    for (int b = 0; b < nev; b++) (TR(v ? v->pi : NULL, "activateBus", T_MAIN, S_INACTIVE), V(c))->activateBus(c, Steinberg_Vst_MediaTypes_kEvent, Steinberg_Vst_BusDirections_kInput, b, b == 0);
    pi->instrument = nev > 0;
    pi->in_ch = v->nin ? v->in_bus_ch[0] : 0;
    pi->out_ch = v->nout ? v->out_bus_ch[0] : 0;
    for (int b = 0; b < 8; b++)
        for (int k = 0; k < 16; k++) {
            v->in_ptr[b][k] = b == 0 && k < 2 ? pi->in[k] : v->zero;
            v->out_ptr[b][k] = b == 0 && k < 2 ? pi->out[k] : v->scratch;
        }
    for (int b = 0; b < v->nin; b++)
        v->ins[b] = (struct Steinberg_Vst_AudioBusBuffers){v->in_bus_ch[b], 0, {.Steinberg_Vst_AudioBusBuffers_channelBuffers32 = v->in_ptr[b]}};
    for (int b = 0; b < v->nout; b++)
        v->outs[b] = (struct Steinberg_Vst_AudioBusBuffers){v->out_bus_ch[b], 0, {.Steinberg_Vst_AudioBusBuffers_channelBuffers32 = v->out_ptr[b]}};
}

static int start(PlugInst *pi)
{
    V3 *v = VV(pi);
    struct Steinberg_Vst_ProcessSetup ps = {pi->offline ? Steinberg_Vst_ProcessModes_kOffline : Steinberg_Vst_ProcessModes_kRealtime,
                                            Steinberg_Vst_SymbolicSampleSizes_kSample32, PLUG_MAX_FRAMES, pi->rate};
    if ((TR(v ? v->pi : NULL, "setupProcessing", T_MAIN, S_INACTIVE), V(v->proc))->setupProcessing(v->proc, &ps) != OK) return 0;
    pi->setup_done = 1;
    TR(pi, "setActive(true)", T_MAIN, S_SETUP | S_INACTIVE);
    if (V(v->comp)->setActive(v->comp, 1) != OK) return 0;
    pi->latency = (int)(TR(v ? v->pi : NULL, "getLatencySamples", T_MAIN, S_SETUP), V(v->proc))->getLatencySamples(v->proc);
    return 1;
}

static void v_close(PlugInst *pi);

static int v_open(PlugInst *pi, const PlugInfo *info, const void *state, size_t n, char *err, size_t errlen)
{
    Steinberg_IPluginFactory *f = module_factory(info->path);
    V3 *v = calloc(1, sizeof *v);
    Steinberg_TUID cid;
    if (!f || !v || !find_class(info, f, cid)) {
        free(v);
        snprintf(err, errlen, "%s won't load", info->name);
        return -1;
    }
    pi->impl = v;
    v->pi = pi;
    v->has_gui = -1;
    v->host = (Obj){&HOST_VT, v};
    v->handler = (Obj){&HANDLER_VT, v};
    v->frame = (Obj){&FRAME_VT, v};
    v->runloop = (Obj){&RUNLOOP_VT, v};
    v->support = (Obj){&SUPPORT_VT, v};
    v->to_ctrl = (Obj){&TO_CTRL_VT, v};
    v->to_comp = (Obj){&TO_COMP_VT, v};
    v->in_changes = (Changes){&CHANGES_VT, v, v->in_q, 0, MAX_QUEUES};
    v->out_changes = (Changes){&CHANGES_VT, v, v->out_q, 0, MAX_QUEUES};
    v->in_events.vtbl = v->out_events.vtbl = &EVENTS_VT;
    v->zero = calloc(PLUG_MAX_FRAMES, sizeof(float));
    v->scratch = calloc(PLUG_MAX_FRAMES, sizeof(float));
    if (!v->zero || !v->scratch ||
        (TR(v ? v->pi : NULL, "createInstance", T_MAIN, 0), V(f))->createInstance(f, cid, Steinberg_Vst_IComponent_iid, (void **)&v->comp) != OK || !v->comp ||
        (TR(v ? v->pi : NULL, "initialize", T_MAIN, 0), V(v->comp))->initialize(v->comp, (struct Steinberg_FUnknown *)&v->host) != OK) {
        if (v->comp) (TR(v ? v->pi : NULL, "release", T_ANY, 0), V(v->comp))->release(v->comp);
        v->comp = NULL;
        v_close(pi);
        snprintf(err, errlen, "%s wouldn't start", info->name);
        return -1;
    }
    if ((TR(v ? v->pi : NULL, "queryInterface", T_ANY, 0), V(v->comp))->queryInterface(v->comp, Steinberg_Vst_IAudioProcessor_iid, (void **)&v->proc) != OK) v->proc = NULL;
    if ((TR(v ? v->pi : NULL, "queryInterface", T_ANY, 0), V(v->comp))->queryInterface(v->comp, Steinberg_Vst_IEditController_iid, (void **)&v->ctrl) != OK) {
        v->ctrl = NULL;                 /* a separate controller: made from its own class, then connected */
        Steinberg_TUID ccid;
        if ((TR(v ? v->pi : NULL, "getControllerClassId", T_MAIN, 0), V(v->comp))->getControllerClassId(v->comp, ccid) == OK &&
            (TR(v ? v->pi : NULL, "createInstance", T_MAIN, 0), V(f))->createInstance(f, ccid, Steinberg_Vst_IEditController_iid, (void **)&v->ctrl) == OK && v->ctrl) {
            if ((TR(v ? v->pi : NULL, "initialize", T_MAIN, 0), V(v->ctrl))->initialize(v->ctrl, (struct Steinberg_FUnknown *)&v->host) != OK) {
                (TR(v ? v->pi : NULL, "release", T_ANY, 0), V(v->ctrl))->release(v->ctrl);
                v->ctrl = NULL;
            } else {
                v->ctrl_separate = 1;
                if ((TR(v ? v->pi : NULL, "queryInterface", T_ANY, 0), V(v->comp))->queryInterface(v->comp, Steinberg_Vst_IConnectionPoint_iid, (void **)&v->cp_comp) == OK &&
                    (TR(v ? v->pi : NULL, "queryInterface", T_ANY, 0), V(v->ctrl))->queryInterface(v->ctrl, Steinberg_Vst_IConnectionPoint_iid, (void **)&v->cp_ctrl) == OK) {
                    (TR(v ? v->pi : NULL, "connect", T_MAIN, 0), V(v->cp_comp))->connect(v->cp_comp, (Steinberg_Vst_IConnectionPoint *)&v->to_ctrl);
                    (TR(v ? v->pi : NULL, "connect", T_MAIN, 0), V(v->cp_ctrl))->connect(v->cp_ctrl, (Steinberg_Vst_IConnectionPoint *)&v->to_comp);
                } else {
                    if (v->cp_comp) (TR(v ? v->pi : NULL, "release", T_ANY, 0), V(v->cp_comp))->release(v->cp_comp);
                    v->cp_comp = v->cp_ctrl = NULL;
                }
            }
        }
    }
    if (!v->proc) {
        v_close(pi);
        snprintf(err, errlen, "%s has no audio processor", info->name);
        return -1;
    }
    if (v->ctrl) (TR(v ? v->pi : NULL, "setComponentHandler", T_MAIN, 0), V(v->ctrl))->setComponentHandler(v->ctrl, (struct Steinberg_Vst_IComponentHandler *)&v->handler);
    set_buses(pi);
    if (pi->out_ch < 1 || !start(pi)) {
        v_close(pi);
        snprintf(err, errlen, "%s wouldn't start at %.0f Hz", info->name, pi->rate);
        return -1;
    }
    pi->active = 1;                     /* (so closing deactivates it, should what follows fail) */
    if (state && n) load_state(v, state, n);   /* after it knows the rate and block size: some need them */
    else if (v->ctrl) {                 /* the controller starts from the component's settings */
        Stream s = {&STREAM_VT, v, NULL, 0, 0, 0};
        if ((TR(v ? v->pi : NULL, "getState", T_MAIN, 0), V(v->comp))->getState(v->comp, (struct Steinberg_IBStream *)&s) == OK) {
            s.pos = 0;
            (TR(v ? v->pi : NULL, "setComponentState", T_MAIN, 0), V(v->ctrl))->setComponentState(v->ctrl, (struct Steinberg_IBStream *)&s);
        }
        free(s.buf);
    }
    pi->latency = (int)(TR(v ? v->pi : NULL, "getLatencySamples", T_MAIN, S_SETUP), V(v->proc))->getLatencySamples(v->proc);   /* (a state can change it) */
    v->ctx.sampleRate = pi->rate;
    read_params(pi);
    return 0;
}

static void v_close(PlugInst *pi)
{
    V3 *v = VV(pi);
    if (!v) return;
    if (v->view) {
        (TR(v ? v->pi : NULL, "removed", T_MAIN, 0), V(v->view))->removed(v->view);
        (TR(v ? v->pi : NULL, "release", T_ANY, 0), V(v->view))->release(v->view);
    }
    if (v->comp && pi->active) {        /* (processing was stopped already: plug_close) */
        TR(pi, "setActive(false)", T_MAIN, S_ACTIVE | S_NOT_PROC);
        V(v->comp)->setActive(v->comp, 0);
        pi->active = 0;
    }
    if (v->cp_comp && v->cp_ctrl) {
        (TR(v ? v->pi : NULL, "disconnect", T_MAIN, 0), V(v->cp_comp))->disconnect(v->cp_comp, (Steinberg_Vst_IConnectionPoint *)&v->to_ctrl);
        (TR(v ? v->pi : NULL, "disconnect", T_MAIN, 0), V(v->cp_ctrl))->disconnect(v->cp_ctrl, (Steinberg_Vst_IConnectionPoint *)&v->to_comp);
    }
    if (v->cp_comp) (TR(v ? v->pi : NULL, "release", T_ANY, 0), V(v->cp_comp))->release(v->cp_comp);
    if (v->cp_ctrl) (TR(v ? v->pi : NULL, "release", T_ANY, 0), V(v->cp_ctrl))->release(v->cp_ctrl);
    if (v->ctrl) {
        if (v->ctrl_separate) (TR(v ? v->pi : NULL, "terminate", T_MAIN, S_INACTIVE), V(v->ctrl))->terminate(v->ctrl);
        (TR(v ? v->pi : NULL, "release", T_ANY, 0), V(v->ctrl))->release(v->ctrl);
    }
    if (v->proc) (TR(v ? v->pi : NULL, "release", T_ANY, 0), V(v->proc))->release(v->proc);
    if (v->comp) {
        (TR(v ? v->pi : NULL, "terminate", T_MAIN, S_INACTIVE), V(v->comp))->terminate(v->comp);
        (TR(v ? v->pi : NULL, "release", T_ANY, 0), V(v->comp))->release(v->comp);
    }
    free(v->zero);
    free(v->scratch);
    free(v->steps);
    free(v);
    pi->impl = NULL;
}

static void add_change(V3 *v, Steinberg_Vst_ParamID id, double norm, int at)   /* a point at `at` (in frame order) */
{
    Steinberg_int32 k;
    Queue *q = (Queue *)c_add(&v->in_changes, &id, &k);
    if (!q) return;
    norm = norm < 0 ? 0 : norm > 1 ? 1 : norm;
    if (q->npoints && q->at[q->npoints - 1] == at) q->val[q->npoints - 1] = norm;
    else q_add(q, at, norm, NULL);
}

static void v_run(PlugInst *pi, int k, int n0, int n1, int first)
{
    V3 *v = VV(pi);
    v->in_changes.nq = v->out_changes.nq = 0;
    v->in_events.n = 0;
    if (first) {
        for (int j = 0; j < pi->npend; j++) {
            int i = pi->pend[j].param;
            int at = pi->pend[j].frame >= k ? (k > 0 ? k - 1 : 0) : pi->pend[j].frame;
            if (i >= 0 && i < pi->np) add_change(v, pi->pinfo[i].id, v->steps[i] ? pi->pend[j].v / v->steps[i] : pi->pend[j].v, at);
        }
        pi->npend = 0;
    }
    for (int i = n0; i < n1 && v->in_events.n < PLUG_MAX_NOTES; i++) {
        const PlugNote *nt = &pi->notes[i];
        struct Steinberg_Vst_Event e;
        memset(&e, 0, sizeof e);
        e.sampleOffset = nt->frame;
        if (nt->on) {
            e.type = Steinberg_Vst_Event_EventTypes_kNoteOnEvent;
            e.Steinberg_Vst_Event_noteOn = (struct Steinberg_Vst_NoteOnEvent){0, nt->key, 0, nt->vel, 0, -1};
        } else {
            e.type = Steinberg_Vst_Event_EventTypes_kNoteOffEvent;
            e.Steinberg_Vst_Event_noteOff = (struct Steinberg_Vst_NoteOffEvent){0, nt->key, 0, -1, 0};
        }
        v->in_events.ev[v->in_events.n++] = e;
    }
    if (!pi->processing) {
        TR(pi, "setProcessing(true)", T_ANY, S_ACTIVE);
        V(v->proc)->setProcessing(v->proc, 1);   /* (some return an error and process anyway) */
        pi->processing = 1;
    }
    struct Steinberg_Vst_ProcessContext *c = &v->ctx;
    c->state = Steinberg_Vst_ProcessContext_StatesAndFlags_kTempoValid | Steinberg_Vst_ProcessContext_StatesAndFlags_kProjectTimeMusicValid |
               Steinberg_Vst_ProcessContext_StatesAndFlags_kTimeSigValid | Steinberg_Vst_ProcessContext_StatesAndFlags_kContTimeValid |
               (pi->playing ? Steinberg_Vst_ProcessContext_StatesAndFlags_kPlaying : 0);
    c->projectTimeSamples = pi->song_frame;
    c->continousTimeSamples = pi->steady;
    c->projectTimeMusic = pi->beats;
    c->tempo = pi->bpm;
    c->timeSigNumerator = c->timeSigDenominator = 4;
    for (int b = 0; b < v->nout; b++) v->outs[b].silenceFlags = 0;
    struct Steinberg_Vst_ProcessData d = {pi->offline ? Steinberg_Vst_ProcessModes_kOffline : Steinberg_Vst_ProcessModes_kRealtime,
                                         Steinberg_Vst_SymbolicSampleSizes_kSample32, k,
                                         v->nin, v->nout, v->ins, v->outs,
                                         (struct Steinberg_Vst_IParameterChanges *)&v->in_changes,
                                         (struct Steinberg_Vst_IParameterChanges *)&v->out_changes,
                                         (struct Steinberg_Vst_IEventList *)&v->in_events,
                                         (struct Steinberg_Vst_IEventList *)&v->out_events, c};
    if ((TR(v ? v->pi : NULL, "process", T_AUDIO, S_ACTIVE | S_PROC), V(v->proc))->process(v->proc, &d) != OK) {   /* it failed: an effect lets the sound through, an instrument is silent */
        for (int ch = 0; ch < 2; ch++)
            for (int i = 0; i < k; i++) pi->out[ch][i] = pi->in_ch ? pi->in[ch][i] : 0;
        return;
    }
    for (int q = 0; q < v->out_changes.nq; q++) {   /* parameters it moved itself */
        Queue *oq = &v->out_q[q];
        int i = plug_param_index(pi, oq->id);
        if (i >= 0 && oq->npoints) pi->val[i] = v->steps[i] ? oq->val[oq->npoints - 1] * v->steps[i] : oq->val[oq->npoints - 1];
    }
}

static unsigned char *v_save(PlugInst *pi, size_t *n)
{
    V3 *v = VV(pi);
    Stream a = {&STREAM_VT, v, NULL, 0, 0, 0}, b = {&STREAM_VT, v, NULL, 0, 0, 0};
    if ((TR(v ? v->pi : NULL, "getState", T_MAIN, 0), V(v->comp))->getState(v->comp, (struct Steinberg_IBStream *)&a) != OK) a.n = 0;
    if (v->ctrl && (TR(v ? v->pi : NULL, "getState", T_MAIN, 0), V(v->ctrl))->getState(v->ctrl, (struct Steinberg_IBStream *)&b) != OK) b.n = 0;
    unsigned char *out = malloc(12 + a.n + b.n);
    if (out) {
        uint32_t la = (uint32_t)a.n, lb = (uint32_t)b.n;
        memcpy(out, STATE_MAGIC, 4);
        memcpy(out + 4, &la, 4);
        if (a.n) memcpy(out + 8, a.buf, a.n);
        memcpy(out + 8 + a.n, &lb, 4);
        if (b.n) memcpy(out + 12 + a.n, b.buf, b.n);
        *n = 12 + a.n + b.n;
    }
    free(a.buf);
    free(b.buf);
    return out;
}

static int v_value_text(const PlugInst *pi, int i, double val, char *buf, size_t n)
{
    V3 *v = VV(pi);
    Steinberg_Vst_String128 s;
    memset(s, 0, sizeof s);
    if (!v->ctrl || (TR(v ? v->pi : NULL, "getParamStringByValue", T_MAIN, 0), V(v->ctrl))->getParamStringByValue(v->ctrl, pi->pinfo[i].id, v->steps[i] ? val / v->steps[i] : val, s) != OK)
        return 0;
    from16(s, buf, n);
    return buf[0] != 0;
}

static void v_idle(PlugInst *pi)
{
    V3 *v = VV(pi);
    if (!atomic_exchange(&pi->want_rescan, 0)) return;
    for (int i = 0; i < pi->np; i++) {
        double n = (TR(pi, "getParamNormalized", T_MAIN, 0), V(v->ctrl))->getParamNormalized(v->ctrl, pi->pinfo[i].id);
        pi->val[i] = v->steps[i] ? n * v->steps[i] : n;
    }
    plug_values_reread(pi);
}

static void v_stop(PlugInst *pi)
{
    V3 *v = VV(pi);
    TR(pi, "setProcessing(false)", T_ANY, S_ACTIVE);
    V(v->proc)->setProcessing(v->proc, 0);
    pi->processing = 0;
}

static int v_restart(PlugInst *pi)     /* the reference host's order: setActive(false), then set up and start again */
{
    V3 *v = VV(pi);
    if (pi->active) {
        TR(pi, "setActive(false)", T_MAIN, S_ACTIVE | S_NOT_PROC);
        V(v->comp)->setActive(v->comp, 0);
        pi->active = 0;
    }
    pi->setup_done = 0;
    set_buses(pi);                      /* (kIoChanged: the buses may be new) */
    pi->active = start(pi);
    return pi->active;
}

static long v_tail(PlugInst *pi)
{
    V3 *v = VV(pi);
    if (!pi->setup_done) return 0;
    uint32_t t = (TR(pi, "getTailSamples", T_MAIN, S_SETUP), V(v->proc))->getTailSamples(v->proc);
    return t == Steinberg_Vst_kInfiniteTail || t >= INT32_MAX ? PLUG_TAIL_INFINITE : (long)t;
}

static void v_ui_param(PlugInst *pi, int i, double v_)   /* the controller learns of it now (the UI thread) */
{
    V3 *v = VV(pi);
    if (v->ctrl) (TR(pi, "setParamNormalized", T_MAIN, 0), V(v->ctrl))->setParamNormalized(v->ctrl, pi->pinfo[i].id, v->steps[i] ? v_ / v->steps[i] : v_);
}

/* its window */
static int v_has_gui(PlugInst *pi)
{
    V3 *v = VV(pi);
    if (v->has_gui >= 0) return v->has_gui;
    v->has_gui = 0;
    Steinberg_IPlugView *view = v->ctrl ? (TR(v ? v->pi : NULL, "createView", T_MAIN, 0), V(v->ctrl))->createView(v->ctrl, "editor") : NULL;
    if (!view) return 0;
    v->has_gui = (TR(v ? v->pi : NULL, "isPlatformTypeSupported", T_MAIN, 0), V(view))->isPlatformTypeSupported(view, VIEW_TYPE) == OK;
    (TR(v ? v->pi : NULL, "release", T_ANY, 0), V(view))->release(view);
    return v->has_gui;
}

static int v_gui_open(PlugInst *pi, uintptr_t parent, int *w, int *h)
{
    V3 *v = VV(pi);
    *w = *h = 0;
    if (!v->ctrl || !parent) return 0;  /* (VST3 windows always go inside ours) */
    Steinberg_IPlugView *view = (TR(v ? v->pi : NULL, "createView", T_MAIN, 0), V(v->ctrl))->createView(v->ctrl, "editor");
    if (!view) return 0;
    (TR(v ? v->pi : NULL, "setFrame", T_MAIN, 0), V(view))->setFrame(view, (struct Steinberg_IPlugFrame *)&v->frame);
    if ((TR(v ? v->pi : NULL, "isPlatformTypeSupported", T_MAIN, 0), V(view))->isPlatformTypeSupported(view, VIEW_TYPE) != OK || (TR(v ? v->pi : NULL, "attached", T_MAIN, 0), V(view))->attached(view, (void *)parent, VIEW_TYPE) != OK) {
        (TR(v ? v->pi : NULL, "release", T_ANY, 0), V(view))->release(view);
        return 0;
    }
    struct Steinberg_ViewRect r = {0, 0, 400, 300};
    (TR(v ? v->pi : NULL, "getSize", T_MAIN, 0), V(view))->getSize(view, &r);
    *w = r.right - r.left, *h = r.bottom - r.top;
    v->view = view;
    return 1;
}

static void v_gui_close(PlugInst *pi)
{
    V3 *v = VV(pi);
    if (!v->view) return;
    (TR(v ? v->pi : NULL, "removed", T_MAIN, 0), V(v->view))->removed(v->view);
    (TR(v ? v->pi : NULL, "release", T_ANY, 0), V(v->view))->release(v->view);
    v->view = NULL;
}

static int v_gui_resizable(PlugInst *pi) { return VV(pi)->view && (TR((PlugInst *)pi, "canResize", T_MAIN, 0), V(VV(pi)->view))->canResize(VV(pi)->view) == OK; }

static void v_gui_set_size(PlugInst *pi, int *w, int *h)
{
    V3 *v = VV(pi);
    struct Steinberg_ViewRect r = {0, 0, *w, *h};
    if ((TR(v ? v->pi : NULL, "canResize", T_MAIN, 0), V(v->view))->canResize(v->view) == OK) {
        (TR(v ? v->pi : NULL, "checkSizeConstraint", T_MAIN, 0), V(v->view))->checkSizeConstraint(v->view, &r);
        (TR(v ? v->pi : NULL, "onSize", T_MAIN, 0), V(v->view))->onSize(v->view, &r);
    } else {
        (TR(v ? v->pi : NULL, "getSize", T_MAIN, 0), V(v->view))->getSize(v->view, &r);
    }
    *w = r.right - r.left, *h = r.bottom - r.top;
}

const PlugOps PLUG_VST3_OPS = {.scan_file = scan_file, .open = v_open, .close = v_close, .run = v_run, .save = v_save,
                               .value_text = v_value_text, .idle = v_idle, .stop = v_stop, .restart = v_restart,
                               .flush = NULL, .ui_param = v_ui_param, .tail = v_tail, .gui_open = v_gui_open, .gui_close = v_gui_close,
                               .gui_resizable = v_gui_resizable, .gui_set_size = v_gui_set_size, .has_gui = v_has_gui};
