/* SPDX-License-Identifier: MIT */
/* tinydaw: what plugin.c shares with the format hosts (plug_clap.c, plug_vst3.c). Not for the rest. */
#ifndef PLUGIN_IMPL_H
#define PLUGIN_IMPL_H

#include "plugin.h"
#include "plug_trace.h"

#include <stdatomic.h>

#define PLUG_MAX_FRAMES 4096    /* the most a format's run() gets; longer blocks go in pieces */
#define PLUG_MAX_PEND 256       /* parameter changes waiting for the next process call */
#define PLUG_MAX_NOTES 1024     /* notes waiting */
#define PLUG_MAX_TIMERS 16
#define PLUG_MAX_FDS 16

typedef struct { int param; double v; int frame; } PlugPend;   /* frame: into the next plug_process call */

/* A lock-free single-producer single-consumer queue (docs/plugin-contract.md, "Rules tinydaw adds"). */
#define PLUG_QUEUE 4096
enum { PM_PARAM, PM_NOTE_ON, PM_NOTE_OFF, PM_SYNC };   /* PM_SYNC: the plugin's own value, for the audio copy only */
typedef struct { short kind, key; int i; double v; } PlugMsg;
typedef struct { PlugMsg m[PLUG_QUEUE]; atomic_uint head, tail; } PlugQueue;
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
    int (*set_state)(PlugInst *pi, const void *data, size_t n, char *err, size_t errlen);
    int (*value_text)(const PlugInst *pi, int i, double v, char *buf, size_t n);
    void (*idle)(PlugInst *pi);                  /* the main thread, each frame: callbacks it asked for */
    void (*stop)(PlugInst *pi);                  /* stop processing: the audio role, while processing */
    int (*restart)(PlugInst *pi);                /* deactivate, activate again (main, not processing); 1 = ok */
    void (*flush)(PlugInst *pi);                 /* hand over pi->pend without processing (the audio role), or NULL */
    void (*ui_param)(PlugInst *pi, int i, double v);   /* the interface set one: tell the plugin's editor (main), or NULL */
    long (*tail)(PlugInst *pi);                  /* its tail in frames (main), PLUG_TAIL_INFINITE */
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
    unsigned char held[128];    /* notes on, per key (the audio role): what a jump must let go of */
    long song_frame;            /* where in the song this block starts (frames, exact) */
    int rolling;                /* the last block was the timeline playing */
    int offline;                /* opened for an export or a bounce: the format's offline mode */
    int active, processing;
    int setup_done;             /* VST3: setupProcessing called since it was last active */
    int in_ch, out_ch;          /* the main ports' channels: 0..2 (0 in = an instrument with no audio in) */
    int cb_frames;              /* 0: the live device buffer (plug_live_callback_frames); >0: a test's own */
    int instrument;             /* takes notes */
    int latency;
    float *in[2], *out[2];      /* PLUG_MAX_FRAMES each */
    double beats, bpm;          /* the transport for this process call */
    int playing;
    int64_t steady;
    int np;
    PlugParam *pinfo;
    double *val;                /* parameter values as the interface knows them (the main thread's) */
    double *aval;               /* and as the audio thread knows them */
    PlugQueue *to_audio;        /* the interface's changes and notes, for the audio thread */
    PlugQueue *to_ui;           /* values the plugin reported while processing, for the interface */
    atomic_flag producing;      /* (the interface and the MIDI thread both send notes: one at a time) */
    atomic_uint sent, applied;  /* changes queued, and how many of them a process call has carried */
    atomic_int want_restart;    /* the plugin asked for a restart (latency or ports changed) */
    atomic_int want_rescan;     /* its values changed on its own (a preset, a loaded state): read them again (main) */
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
void plug_param_reported(PlugInst *pi, uint32_t id, double v);   /* the plugin moved one itself (the audio role) */
void plug_values_reread(PlugInst *pi);   /* (main) pi->val was just read from the plugin: bring the audio copy along */
void plug_send(PlugInst *pi, PlugMsg m);        /* to the audio thread (the interface's side) */
int plug_on_main(void);
int plug_in_audio(void);        /* this thread holds the audio role now (it's running a mixer) */
void *plug_lib_open(const char *path);
void *plug_lib_sym(void *lib, const char *name);
int plug_timer_add(PlugInst *pi, int period_ms, PlugTimerFn fn, void *ctx);   /* its id, or -1 */
void plug_timer_remove(PlugInst *pi, int id);
int plug_fd_add(PlugInst *pi, int fd, int flags, PlugFdFn fn, void *ctx);      /* flags: 1 read, 2 write, 4 error */
void plug_fd_modify(PlugInst *pi, int fd, int flags);
void plug_fd_remove(PlugInst *pi, int fd);

#endif
