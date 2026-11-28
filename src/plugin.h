/* tinydaw: hosting plugins, CLAP (plug_clap.c) and VST3 (plug_vst3.c), behind one interface (plugin.c).
 * Everything here runs on the main thread except plug_process and plug_note from the mixer, which the
 * audio thread calls (the UI calls plug_set and plug_note holding the audio lock). */
#ifndef PLUGIN_H
#define PLUGIN_H

#include <stddef.h>
#include <stdint.h>

enum { PLUG_CLAP, PLUG_VST3, PLUG_FORMATS };
extern const char *const PLUG_FORMAT_NAMES[PLUG_FORMATS];

typedef struct {
    char id[128], name[96], vendor[64];
    char path[1100];            /* the file (or VST3 bundle) it's in */
    int format;                 /* PLUG_* */
    int index;                  /* its place in that file's factory */
    int effect, instrument;     /* takes audio in; plays notes */
} PlugInfo;

/* Looks through the standard folders for both formats (and CLAP_PATH / VST3_PATH, and `extra` if
 * given). Loads each file to ask what's in it, so it's done once, when plugins are first wanted. */
int plug_scan(const char *extra);
int plug_count(void);
const PlugInfo *plug_info(int i);
int plug_find(const char *id);  /* its index, or -1 */

typedef struct PlugInst PlugInst;
typedef struct {
    char name[64];
    double min, max, def;
    int stepped, hidden;
    uint32_t id;                /* the plugin's own id for it, which stays put between its versions */
} PlugParam;

/* A running copy of plugin `id`, restored from `state` (n bytes, may be NULL), ready to process at `rate`.
 * NULL when it isn't installed or won't start; err says why. */
PlugInst *plug_open(const char *id, double rate, const void *state, size_t n, char *err, size_t errlen);
void plug_close(PlugInst *pi);
const char *plug_id(const PlugInst *pi);
int plug_is_instrument(const PlugInst *pi);     /* takes notes (and maybe no audio) */

/* The audio thread: runs n frames of interleaved stereo through it, in place (an instrument with no
 * audio input writes its sound over them). beats and bpm say where the song is; playing whether it's
 * moving. Notes queued by plug_note are played at their frames within these n. */
void plug_process(PlugInst *pi, float *stereo, int n, double beats, double bpm, int playing);
/* A note on (vel > 0) or off, `frame` frames into the next plug_process call. */
void plug_note(PlugInst *pi, int frame, int key, float vel, int on);

/* Its state as the plugin saves it (malloc'd, *n bytes), or NULL. Call holding the audio lock. */
unsigned char *plug_save(PlugInst *pi, size_t *n);
int plug_nparams(const PlugInst *pi);
const PlugParam *plug_param(const PlugInst *pi, int i);
int plug_param_index(const PlugInst *pi, uint32_t id);   /* -1 if it has no such parameter */
double plug_get(const PlugInst *pi, int i);         /* its value as last set or reported */
/* Sets a parameter. It reaches the plugin on the next plug_process: the UI calls this holding the
 * audio lock, the mixer from the audio thread. */
void plug_set(PlugInst *pi, int i, double v);
void plug_value_text(const PlugInst *pi, int i, double v, char *buf, size_t n);   /* "-6.0 dB", as the plugin says */
int plug_latency(const PlugInst *pi);           /* frames it delays the sound by (as of its last start) */

/* Its own window. plug_gui_open puts it inside `parent` (an X11 Window or a Win32 HWND) and gives its
 * size; 0 if it has none for this system. */
int plug_has_gui(PlugInst *pi);
int plug_gui_open(PlugInst *pi, uintptr_t parent, int *w, int *h);
void plug_gui_close(PlugInst *pi);
int plug_gui_is_open(const PlugInst *pi);
int plug_gui_resizable(PlugInst *pi);
void plug_gui_set_size(PlugInst *pi, int *w, int *h);   /* the window was resized: what the plugin makes of it */
int plug_gui_take_resize(PlugInst *pi, int *w, int *h); /* the plugin asked for a new size */
int plug_gui_take_closed(PlugInst *pi);                  /* the plugin closed its window itself */

/* The main thread, each frame: timers, file descriptors and callbacks plugins asked for, and restarts
 * (which deactivate a plugin, so they take the audio lock: lock(1) / lock(0)). */
void plug_idle(void (*lock)(int on));

#endif
