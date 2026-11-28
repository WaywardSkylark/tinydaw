/* tinydaw: hosting CLAP plugins (plugin.c). Found by plug_scan, opened per mixer, run in a rack slot.
 * Everything here runs on the main thread except plug_process, which the audio thread calls. */
#ifndef PLUGIN_H
#define PLUGIN_H

#include <stddef.h>

typedef struct {
    char id[128], name[96], vendor[64];
    char path[1100];            /* the .clap file it's in */
    int index;                  /* its place in that file's factory */
    int effect, instrument;     /* takes audio in; plays notes */
} PlugInfo;

/* Looks through the standard CLAP folders (and CLAP_PATH, and `extra` if given) for plugins. Loads each
 * file to ask what's in it, so it's done once, when the plugins are first wanted. Returns how many. */
int plug_scan(const char *extra);
int plug_count(void);
const PlugInfo *plug_info(int i);
int plug_find(const char *id);  /* its index, or -1 */

typedef struct PlugInst PlugInst;
typedef struct {
    char name[64];
    double min, max, def;
    int stepped, hidden;
} PlugParam;

/* A running copy of plugin `id`, restored from `state` (n bytes, may be NULL), ready to process at `rate`.
 * NULL when it isn't installed or won't start; err says why. */
PlugInst *plug_open(const char *id, double rate, const void *state, size_t n, char *err, size_t errlen);
void plug_close(PlugInst *pi);
/* The audio thread: runs n frames of interleaved stereo through it, in place. beats and bpm say where
 * the song is (for tempo-synced effects); playing whether it's moving. */
void plug_process(PlugInst *pi, float *stereo, int n, double beats, double bpm, int playing);
/* Its state as the plugin saves it (malloc'd, *n bytes), or NULL. */
unsigned char *plug_save(PlugInst *pi, size_t *n);
int plug_nparams(const PlugInst *pi);
const PlugParam *plug_param(const PlugInst *pi, int i);
double plug_get(const PlugInst *pi, int i);         /* its value as last set or reported */
/* Sets a parameter. It reaches the plugin on the next plug_process: call holding the audio lock. */
void plug_set(PlugInst *pi, int i, double v);
void plug_value_text(const PlugInst *pi, int i, double v, char *buf, size_t n);   /* "-6.0 dB", as the plugin says */
const char *plug_id(const PlugInst *pi);
void plug_idle(void);           /* the main thread, each frame: callbacks plugins asked for */

#endif
