/* tinydaw: what plugin.c shares with the format hosts (plug_clap.c, plug_vst3.c). Not for the rest. */
#ifndef PLUGIN_IMPL_H
#define PLUGIN_IMPL_H

#include "plugin.h"

#define PLUG_MAX_FRAMES 4096    /* the most a format's run() gets; longer blocks go in pieces */
#define PLUG_MAX_PEND 256       /* parameter changes waiting for the next process call */
#define PLUG_MAX_NOTES 1024     /* notes waiting */
#define PLUG_MAX_TIMERS 16
#define PLUG_MAX_FDS 16

typedef struct { int param; double v; } PlugPend;
typedef struct { int frame; short key, on; float vel; } PlugNote;
typedef void (*PlugTimerFn)(PlugInst *pi, void *ctx, int id);
typedef void (*PlugFdFn)(PlugInst *pi, void *ctx, int fd, int flags);

typedef struct PlugOps {
    /* adds what's in a plugin file to the list (plug_found) */
    void (*scan_file)(const char *path);
    /* creates, restores `state`, activates at pi->rate, fills ports and parameters (plug_params_alloc). 0 = ok */
    int (*open)(PlugInst *pi, const PlugInfo *info, const void *state, size_t n, char *err, size_t errlen);
    void (*close)(PlugInst *pi);
    /* one piece of k frames: pi->in -> pi->out, the notes pi->notes[n0..n1) (frames relative to this piece),
     * then pi->pend (only on the first piece: pass npend 0 after) */
    void (*run)(PlugInst *pi, int k, int n0, int n1, int first);
    unsigned char *(*save)(PlugInst *pi, size_t *n);
    int (*value_text)(const PlugInst *pi, int i, double v, char *buf, size_t n);
    void (*idle)(PlugInst *pi, void (*lock)(int on));
    int (*gui_open)(PlugInst *pi, uintptr_t parent, int *w, int *h);   /* 0 = it has none */
    void (*gui_close)(PlugInst *pi);
    int (*gui_resizable)(PlugInst *pi);
    void (*gui_set_size)(PlugInst *pi, int *w, int *h);
    int (*has_gui)(PlugInst *pi);
} PlugOps;

extern const PlugOps PLUG_CLAP_OPS, PLUG_VST3_OPS;

struct PlugInst {
    const PlugOps *ops;
    void *impl;                 /* the format's own state */
    char id[128];
    double rate;
    int active, processing;
    int in_ch, out_ch;          /* the main ports' channels: 0..2 (0 in = an instrument with no audio in) */
    int instrument;             /* takes notes */
    int latency;
    float *in[2], *out[2];      /* PLUG_MAX_FRAMES each */
    double beats, bpm;          /* the transport for this process call */
    int playing;
    int64_t steady;
    int np;
    PlugParam *pinfo;
    double *val;
    PlugPend pend[PLUG_MAX_PEND];
    int npend;
    PlugNote notes[PLUG_MAX_NOTES];
    int nnotes;
    int gui_open, gui_resize_w, gui_resize_h, gui_resize, gui_closed;
    struct { int id, period_ms; double next; PlugTimerFn fn; void *ctx; } timers[PLUG_MAX_TIMERS];
    int ntimers, next_timer;
    struct { int fd, flags; PlugFdFn fn; void *ctx; } fds[PLUG_MAX_FDS];
    int nfds;
};

/* for the formats */
void plug_found(const PlugInfo *info);          /* a plugin in a file being scanned (dupes are dropped) */
int plug_params_alloc(PlugInst *pi, int np);    /* pinfo and val for np parameters; 0 = ok */
void plug_param_reported(PlugInst *pi, uint32_t id, double v);   /* the plugin moved one itself */
int plug_on_main(void);
void *plug_lib_open(const char *path);
void *plug_lib_sym(void *lib, const char *name);
int plug_timer_add(PlugInst *pi, int period_ms, PlugTimerFn fn, void *ctx);   /* its id, or -1 */
void plug_timer_remove(PlugInst *pi, int id);
int plug_fd_add(PlugInst *pi, int fd, int flags, PlugFdFn fn, void *ctx);      /* flags: 1 read, 2 write, 4 error */
void plug_fd_modify(PlugInst *pi, int fd, int flags);
void plug_fd_remove(PlugInst *pi, int fd);

#endif
