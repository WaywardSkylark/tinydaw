/* SPDX-License-Identifier: MIT */
/* tinydaw: hosting plugins, CLAP (plug_clap.c) and VST3 (plug_vst3.c), behind one interface (plugin.c).
 * docs/plugin-contract.md says which thread may call what. In short: the main thread opens, closes,
 * saves and shows them; whatever thread holds the audio role (plug_audio_enter) processes them; the two
 * never wait for each other over parameter changes or notes (lock-free queues: *_ui and *_audio). */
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
/* Looks again at every standard folder, so a plugin installed since the last scan shows up. The
 * per-file cache means files that haven't changed are not loaded again. */
int plug_scan_again(void);
/* Scanning out of process: each plugin file is looked at by `exe --scan-plugin FILE` (a crash or a hang there
 * blocklists the file instead of taking tinydaw down), and what it finds is kept in `cache` until the file
 * changes. Without this (tools), files are loaded in-process. */
void plug_set_scanner(const char *exe, const char *cache);
int plug_scan_child(const char *path);          /* --scan-plugin: print what's in one file; the exit status */
int plug_blocked_count(void);
const char *plug_blocked(int i);                /* a file that crashed or hung when scanned */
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
PlugInst *plug_open(const char *id, double rate, const void *state, size_t n, int offline, char *err, size_t errlen);
/* `protected`: run a CLAP plugin in its own host process (Linux, and Windows since crash4b step 2). */
PlugInst *plug_open_ex(const char *id, double rate, const void *state, size_t n, int offline, int protected,
                       char *err, size_t errlen);
PlugInst *plug_open_at(const char *path, int format, int index, const char *id, double rate, const void *state,
                       size_t n, int offline, char *err, size_t errlen);
int plug_protected_supported(void);
int plug_is_protected(const PlugInst *pi);
int plug_starting(const PlugInst *pi);    /* protected: 1 while its host is opening/restarting (output is silence) */
int plug_protected_start_ready(const PlugInst *pi); /* worker finished; caller holds the audio lock */
void plug_protected_publish(PlugInst *pi);          /* publish the staged result; caller removed it from audio */
unsigned char *plug_protected_save_wait(PlugInst *pi, size_t *n, int ms);
int plug_crashed(const PlugInst *pi);
const char *plug_crash_text(const PlugInst *pi);
int plug_underruns(const PlugInst *pi);
int plug_child_pid(const PlugInst *pi);   /* protected: the host process, or 0 */
void plug_set_callback_frames(PlugInst *pi, int frames);
void plug_set_callback_frames_all(int frames);   /* audio thread: the live device buffer */
int plug_live_callback_frames(void);
int plug_rearms(const PlugInst *pi);
int plug_rearm_blocks(const PlugInst *pi);
void plug_reset_underruns(PlugInst *pi);
void plug_ref_set_error(int ref, const char *err);   /* runtime only: why a protected ref didn't open */
const char *plug_ref_error(int ref);
void plug_child_crash_clear(void);
void plug_child_crash_note(const char *id, long frame);
int plug_child_crash_take(char *id, size_t n, long *frame);   /* 1 if a protected child crashed */
void plug_request_restart(PlugInst *pi);
/* How long it keeps sounding after its input stops, in frames (PLUG_TAIL_INFINITE: until it's switched off). */
#define PLUG_TAIL_INFINITE 0x7fffffff
long plug_tail(PlugInst *pi);
void plug_close(PlugInst *pi);   /* the main thread, with no other thread able to process it */
const char *plug_id(const PlugInst *pi);
int plug_is_instrument(const PlugInst *pi);     /* takes notes (and maybe no audio) */

/* The audio role: runs n frames of interleaved stereo through it, in place (an instrument with no audio
 * input writes its sound over them). beats and bpm say where the song is; playing whether it's moving.
 * Changes and notes the interface sent, and notes queued by plug_note_audio, go in with these n. */
void plug_notes_release(PlugInst *pi);   /* note-offs for every key that's on (the audio role) */
void plug_process(PlugInst *pi, float *stereo, int n, long frame, double beats, double bpm, int playing);   /* frame: the song's, exact */
void plug_note_audio(PlugInst *pi, int frame, int key, float vel, int on);   /* `frame` into the next call */
void plug_set_audio(PlugInst *pi, int i, double v);                          /* reaches it in the next call */
void plug_set_audio_at(PlugInst *pi, int i, double v, int frame);            /* at `frame` into the next call */
double plug_get_audio(const PlugInst *pi, int i);

/* The interface (or the MIDI thread, for notes): queued for the next plug_process, without waiting. */
void plug_set_ui(PlugInst *pi, int i, double v);
void plug_note_ui(PlugInst *pi, int key, float vel, int on);

/* Its state as the plugin saves it (malloc'd, *n bytes), or NULL. The main thread; it waits briefly for
 * the audio thread to carry changes already sent. If none does, it takes lock(1)/lock(0) to carry them. */
unsigned char *plug_save(PlugInst *pi, size_t *n, void (*lock)(int on));
unsigned char *plug_save_wait(PlugInst *pi, size_t *n, void (*lock)(int on), int ms); /* explicit Save */
int plug_state_set(PlugInst *pi, const void *data, size_t n, char *err, size_t errlen);

/* A plugin that asked for a restart (its latency or ports changed). plug_restart does it: the main thread,
 * with no other thread able to process it (take it out of its mixer first). 1 if it came back. */
int plug_wants_restart(const PlugInst *pi);
int plug_restart(PlugInst *pi);
int plug_nparams(const PlugInst *pi);
const PlugParam *plug_param(const PlugInst *pi, int i);
int plug_param_index(const PlugInst *pi, uint32_t id);   /* -1 if it has no such parameter */
double plug_get(const PlugInst *pi, int i);         /* the interface's copy: as last set or reported */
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

/* The main thread, each frame: values plugins reported, and the timers, file descriptors and callbacks
 * they asked for. */
void plug_idle(void);
/* One instance's main-thread idle work: its on_main_thread callback, timers and file descriptors, but
 * no to_ui drain (the thread that owns that queue drains it). */
void plug_idle_main(PlugInst *pi);

/* The audio role (docs/plugin-contract.md): a thread holds it while it runs a mixer, whichever OS thread
 * that is. Calls nest. */
void plug_audio_enter(void);
void plug_audio_leave(void);

#endif
