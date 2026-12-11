/* SPDX-License-Identifier: MIT */
/* tinydaw: the crash-protected plugin bridge, phase 3.  One child --plugin-host per instance. */
#ifndef TINYDAW_PROTECTED_H
#define TINYDAW_PROTECTED_H

#include <stdatomic.h>
#include <stdint.h>
#include <sys/types.h>

#define PH_MAGIC 0x54445850u          /* "TDXP" */
#define PH_VERSION 1u
#define PH_MAX_FRAMES 4096
#define PH_MAX_EVENTS 1024
#define PH_MAX_FEEDBACK 256
#define PH_BUFS 16

typedef struct {
    uint32_t frame;                    /* into the block */
    uint16_t kind;                     /* PH_EV_* */
    uint16_t key;
    uint16_t on;
    uint32_t param;
    float vel;
    double val;
} PhEvent;

enum { PH_EV_NOTE = 1, PH_EV_PARAM = 2, PH_EV_RESTART = 3 };

/* Shared by parent and child.  The sequence numbers order the audio double buffers; transport is
 * written before seq_in and read after it.  The child owns seq_out and heartbeat. */
typedef struct {
    atomic_uint magic, version;
    atomic_uint seq_in, seq_out;
    atomic_uint frames;
    atomic_int latency, in_ch, out_ch, instrument, has_gui;
    atomic_int closed;
    atomic_ullong heartbeat;     /* legacy/main: the main thread */
    atomic_ullong audio_beat;    /* the audio thread, only while it is alive */
    atomic_ullong main_beat;     /* the control/GUI/timer thread */
    atomic_int main_busy;        /* a declared long main-thread call: state/open/gui */
    double bpm, beats;
    int64_t song_frame;
    int playing;
    uint32_t ev_n[PH_BUFS];
    PhEvent ev[PH_BUFS][PH_MAX_EVENTS];
    atomic_uint fb_head, fb_tail;
    PhEvent fb[PH_MAX_FEEDBACK];
    float in[PH_BUFS][2][PH_MAX_FRAMES];
    float out[PH_BUFS][2][PH_MAX_FRAMES];
} PhShm;

/* Control messages: a 8-byte header followed by `len` bytes.  PHM_GUI_CLOSED is unsolicited: the
 * child's window was closed from its title bar, so it is not part of the ordered reply queue. */
enum {
    PHM_OPEN = 1, PHM_OPEN_REPLY, PHM_CLOSE, PHM_STATE_GET, PHM_STATE_REPLY,
    PHM_STATE_SET, PHM_GUI_OPEN, PHM_GUI_REPLY, PHM_GUI_CLOSE, PHM_PING, PHM_PONG,
    PHM_GUI_CLOSED
};
typedef struct { uint32_t type, len; } PhMsg;

#define PH_PATH_LIMIT 1100
typedef struct {
    uint32_t magic;
    double rate;
    uint32_t offline;
    uint32_t id_len;
    uint32_t state_len;
    uint32_t path_len;
    uint32_t format, index;
} PhOpen;

typedef struct {
    uint32_t magic, status, nparams, latency, tail, in_ch, out_ch, instrument, has_gui;
    char error[200];
} PhOpenReply;

typedef struct {
    char name[64];
    double min, max, def, current;
    uint32_t id, stepped, hidden;
} PhParamWire;

typedef struct { uint32_t status, n; } PhStateReply;
typedef struct { uint32_t status, w, h; } PhGuiReply;

/* parent entry points (protected.c) */
int plug_protected_supported(void);

/* child entry point (plugin_host.c): called from main before SDL starts */
int plug_host_run(const char *shm_name, intptr_t ctrl_fd, intptr_t wake_fd, pid_t parent_pid);

#endif
