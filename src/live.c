/* SPDX-License-Identifier: MIT */
#include "tuning.h"
/* tinydaw: pads, live input, the library, the Generator, the Singer, tones. */
#include "ui.h"
#include "midi_out.h"
#include "sf.h"

#include "workspace_presets.h"
#include <SDL_syswm.h>

static void take_pad_note_off(int pad, long frame);
Bind binds[NPADS];
int learn_pad = -1, learned = -1, binds_changed;
int inst_midi = 1;               /* MIDI notes not on a pad play the instrument */
int synth_keys;                  /* the computer keyboard plays the selected track's Synth */
int midi_send_clock;             /* optional MIDI clock; off by default */
static int synth_key_note[SDL_NUM_SCANCODES], synth_key_track[SDL_NUM_SCANCODES];
static unsigned char synth_key_down[SDL_NUM_SCANCODES];
Uint32 pad_flash[NPADS], key_flash, joy_flash[8], midi_flash[MIDI_MAX_DEVICES];
int midi_ok;
int mouse_pad = -1;
SDL_Joystick *joys[MAX_JOYS];
int njoys, joy_gc[MAX_JOYS];
Sint16 axis_rest[MAX_JOYS][16];
Uint8 axis_on[MAX_JOYS][16], hat_bits[MAX_JOYS][4];

const char *const JB_NAMES[JB_COUNT] = {"Off", "Left stick up/down", "Right stick up/down",
                                               "Left stick left/right", "Right stick left/right"};

int joy_bend = JB_RIGHT_Y;
int stick_axis[MAX_JOYS][4];
SDL_GameController *joy_ctl[MAX_JOYS];
int joy_style[MAX_JOYS], active_joy = -1;
char joy_guid[MAX_JOYS][33], joy_name[MAX_JOYS][96];
RecEv recq[512];
int nrecq;

void binds_default(void)
{
    static const SDL_Scancode keys[NPADS] = {
        SDL_SCANCODE_1, SDL_SCANCODE_2, SDL_SCANCODE_3, SDL_SCANCODE_4,
        SDL_SCANCODE_Q, SDL_SCANCODE_W, SDL_SCANCODE_E, SDL_SCANCODE_R,
        SDL_SCANCODE_A, SDL_SCANCODE_S, SDL_SCANCODE_D, SDL_SCANCODE_F,
        SDL_SCANCODE_Z, SDL_SCANCODE_X, SDL_SCANCODE_C, SDL_SCANCODE_V};
    for (int i = 0; i < NPADS; i++)
        binds[i] = (Bind){keys[i], i < 12 ? i : 100 + (i - 12), 36 + i};   /* buttons, then hat 1 directions */
}

/* ---- controller layouts: a named set of button-to-pad bindings for one controller model ---- */
#define MAX_LAYOUTS 64
typedef struct {
    char guid[33], name[64];
    int style;
    int code[NPADS];
} CtrlLayout;
static CtrlLayout layouts[MAX_LAYOUTS];
static int nlayouts;
typedef struct { char guid[33], name[64]; } LayoutActive;
static LayoutActive lactive[MAX_LAYOUTS];
static int nlactive;
static int binds_legacy_joy;                 /* an old file's pad lines, with no layouts in it yet */

static void layout_enc(const char *in, char *out, size_t n)
{
    size_t k = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && k + 4 < n; p++) {
        if (isalnum(*p) || *p == '-' || *p == '_' || *p == '.') out[k++] = (char)*p;
        else k += (size_t)snprintf(out + k, n - k, "%%%02X", *p);
    }
    out[k] = 0;
}

static void layout_dec(const char *in, char *out, size_t n)
{
    size_t k = 0;
    while (*in && k + 1 < n) {
        if (in[0] == '%' && isxdigit((unsigned char)in[1]) && isxdigit((unsigned char)in[2])) {
            char hex[3] = {in[1], in[2], 0};
            out[k++] = (char)strtol(hex, NULL, 16);
            in += 3;
        } else out[k++] = *in++;
    }
    out[k] = 0;
}

static int layout_find(const char *guid, const char *name)
{
    for (int i = 0; i < nlayouts; i++)
        if (!strcmp(layouts[i].guid, guid) && !strcmp(layouts[i].name, name)) return i;
    return -1;
}

static int layout_first(const char *guid)
{
    for (int i = 0; i < nlayouts; i++) if (!strcmp(layouts[i].guid, guid)) return i;
    return -1;
}

static const char *layout_active_name(const char *guid)
{
    for (int i = 0; i < nlactive; i++) if (!strcmp(lactive[i].guid, guid)) return lactive[i].name;
    return NULL;
}

static void layout_set_active(const char *guid, const char *name)
{
    int i;
    for (i = 0; i < nlactive; i++) if (!strcmp(lactive[i].guid, guid)) break;
    if (i >= nlactive) {
        if (nlactive >= MAX_LAYOUTS) return;
        snprintf(lactive[i].guid, sizeof lactive[i].guid, "%s", guid);
        nlactive++;
    }
    snprintf(lactive[i].name, sizeof lactive[i].name, "%s", name);
}

static int layout_active_index(const char *guid)
{
    const char *an = layout_active_name(guid);
    int i = an ? layout_find(guid, an) : -1;
    if (i < 0) {
        i = layout_first(guid);
        if (i >= 0) layout_set_active(guid, layouts[i].name);
    }
    return i;
}

static int ctrl_raw_axis(SDL_GameController *c, int axis)
{
    if (!c) return -1;
    SDL_GameControllerButtonBind b = SDL_GameControllerGetBindForAxis(c, (SDL_GameControllerAxis)axis);
    return b.bindType == SDL_CONTROLLER_BINDTYPE_AXIS ? b.value.axis : -1;
}

static int ctrl_raw_button(SDL_GameController *c, int button)
{
    if (!c) return button;
    SDL_GameControllerButtonBind b = SDL_GameControllerGetBindForButton(c, (SDL_GameControllerButton)button);
    if (b.bindType == SDL_CONTROLLER_BINDTYPE_BUTTON) return b.value.button;
    if (b.bindType == SDL_CONTROLLER_BINDTYPE_HAT) {
        int d = b.value.hat.hat_mask & SDL_HAT_UP ? 0 : b.value.hat.hat_mask & SDL_HAT_RIGHT ? 1
              : b.value.hat.hat_mask & SDL_HAT_DOWN ? 2 : 3;
        return 100 + b.value.hat.hat * 4 + d;
    }
    if (b.bindType == SDL_CONTROLLER_BINDTYPE_AXIS) return 200 + b.value.axis * 2;
    return button;
}

static void layout_default_codes(int style, SDL_GameController *c, int *code)
{
    for (int i = 0; i < NPADS; i++) code[i] = -1;
    if (style == CTRL_STYLE_UNKNOWN) {
        for (int i = 0; i < NPADS; i++) code[i] = i < 12 ? i : 100 + (i - 12);
        return;
    }
    static const struct { int button, pad; } MAP[] = {
        {SDL_CONTROLLER_BUTTON_A, 0}, {SDL_CONTROLLER_BUTTON_B, 1}, {SDL_CONTROLLER_BUTTON_X, 2},
        {SDL_CONTROLLER_BUTTON_Y, 3}, {SDL_CONTROLLER_BUTTON_LEFTSHOULDER, 4},
        {SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, 5}, {SDL_CONTROLLER_BUTTON_BACK, 6},
        {SDL_CONTROLLER_BUTTON_START, 7}, {SDL_CONTROLLER_BUTTON_LEFTSTICK, 8},
        {SDL_CONTROLLER_BUTTON_RIGHTSTICK, 9}, {SDL_CONTROLLER_BUTTON_DPAD_UP, 10},
        {SDL_CONTROLLER_BUTTON_DPAD_RIGHT, 11}, {SDL_CONTROLLER_BUTTON_DPAD_DOWN, 12},
        {SDL_CONTROLLER_BUTTON_DPAD_LEFT, 13},
    };
    for (size_t i = 0; i < sizeof MAP / sizeof *MAP; i++) {
        int raw = ctrl_raw_button(c, MAP[i].button);
        code[MAP[i].pad] = raw;
    }
    int lt = ctrl_raw_axis(c, SDL_CONTROLLER_AXIS_TRIGGERLEFT);
    int rt = ctrl_raw_axis(c, SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
    if (lt >= 0) code[14] = 200 + lt * 2;
    if (rt >= 0) code[15] = 200 + rt * 2;
}

static int layout_add(const char *guid, const char *name, int style, const int *code)
{
    int i = layout_find(guid, name);
    if (i < 0) {
        if (nlayouts >= MAX_LAYOUTS) return -1;
        i = nlayouts++;
        memset(&layouts[i], 0, sizeof layouts[i]);
        snprintf(layouts[i].guid, sizeof layouts[i].guid, "%.32s", guid);
        snprintf(layouts[i].name, sizeof layouts[i].name, "%.63s", name);
    }
    layouts[i].style = style;
    for (int p = 0; p < NPADS; p++) layouts[i].code[p] = code[p];
    return i;
}

static int layout_apply(int i)
{
    if (i < 0 || i >= nlayouts) return 0;
    CtrlLayout *L = &layouts[i];
    for (int p = 0; p < NPADS; p++) binds[p].joy = L->code[p];
    layout_set_active(L->guid, L->name);
    return 1;
}

static void layout_sync_active(void)
{
    if (active_joy < 0 || active_joy >= njoys) return;
    int i = layout_active_index(joy_guid[active_joy]);
    if (i < 0) return;
    for (int p = 0; p < NPADS; p++) layouts[i].code[p] = binds[p].joy;
}

static void layout_load_line(char *line)
{
    char guid[64], enc[256];
    int at = 0;
    if (sscanf(line, "layout %63s %255s %n", guid, enc, &at) >= 2) {
        char name[64];
        int style = CTRL_STYLE_UNKNOWN, code[NPADS];
        layout_dec(enc, name, sizeof name);
        const char *q = line + at;
        int ok = sscanf(q, "%d%n", &style, &at) == 1;
        q += at;
        for (int p = 0; ok && p < NPADS; p++) {
            int used = 0;
            ok = sscanf(q, " %d%n", &code[p], &used) == 1;
            q += used;
        }
        if (ok) layout_add(guid, name, style, code);
    } else if (sscanf(line, "layout_active %63s %255s", guid, enc) == 2) {
        char name[64];
        layout_dec(enc, name, sizeof name);
        layout_set_active(guid, name);
    }
}

const char *binds_file(void)
{
    static char path[1024];
    if (!path[0]) {
        char dir[900];
        user_dir("config", dir, sizeof dir);
        ensure_dir(dir);
        snprintf(path, sizeof path, "%s/pads.conf", dir);
    }
    return path;
}

void binds_load(void)
{
    binds_default();
    nlayouts = nlactive = 0;
    binds_legacy_joy = 0;
    FILE *f = fopen(binds_file(), "r");
    if (!f) return;
    int any_joy = 0;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        int i, k, j, m, v;
        if (sscanf(line, "pad %d key %d joy %d midi %d", &i, &k, &j, &m) == 4 && i >= 0 && i < NPADS) {
            binds[i] = (Bind){k, j, m};
            if (j >= 0) any_joy = 1;
        } else if (sscanf(line, "joy_bend %d", &v) == 1 && v >= 0 && v < JB_COUNT)
            joy_bend = v;
        else if (sscanf(line, "instrument_midi %d", &v) == 1)
            inst_midi = v != 0;
        else if (sscanf(line, "synth_keys %d", &v) == 1)
            synth_keys = v != 0;
        else if (!strncmp(line, "layout ", 7) || !strncmp(line, "layout_active ", 14))
            layout_load_line(line);
    }
    fclose(f);
    binds_legacy_joy = any_joy && nlayouts == 0;
}

void binds_save(void)
{
    FILE *f = fopen(binds_file(), "w");
    if (!f) return;
    fprintf(f, "# tinydaw pad inputs: SDL scancode, controller input, MIDI note (-1 = none)\n");
    for (int i = 0; i < NPADS; i++)
        fprintf(f, "pad %d key %d joy %d midi %d\n", i, binds[i].key, binds[i].joy, binds[i].midi);
    fprintf(f, "instrument_midi %d\n", inst_midi);
    fprintf(f, "synth_keys %d\n", synth_keys);
    fprintf(f, "joy_bend %d\n", joy_bend);
    layout_sync_active();
    for (int i = 0; i < nlayouts; i++) {
        char enc[256];
        layout_enc(layouts[i].name, enc, sizeof enc);
        fprintf(f, "layout %s %s %d", layouts[i].guid, enc, layouts[i].style);
        for (int p = 0; p < NPADS; p++) fprintf(f, " %d", layouts[i].code[p]);
        fprintf(f, "\n");
    }
    for (int i = 0; i < nlactive; i++) {
        char enc[256];
        layout_enc(lactive[i].name, enc, sizeof enc);
        fprintf(f, "layout_active %s %s\n", lactive[i].guid, enc);
    }
    fclose(f);
}

const char *ctrl_style_name(int style)
{
    return style == CTRL_STYLE_XBOX ? "Xbox style" : style == CTRL_STYLE_NINTENDO ? "Nintendo style"
                                                                                : "unknown controller";
}

/* The letters as the controller prints them. SDL's face-button positions are the same everywhere;
 * Nintendo swaps the labels, not the physical places. */
const char *ctrl_button_label(int style, int button)
{
    switch (button) {
    case SDL_CONTROLLER_BUTTON_A: return style == CTRL_STYLE_NINTENDO ? "B" : "A";
    case SDL_CONTROLLER_BUTTON_B: return style == CTRL_STYLE_NINTENDO ? "A" : "B";
    case SDL_CONTROLLER_BUTTON_X: return style == CTRL_STYLE_NINTENDO ? "Y" : "X";
    case SDL_CONTROLLER_BUTTON_Y: return style == CTRL_STYLE_NINTENDO ? "X" : "Y";
    case SDL_CONTROLLER_BUTTON_BACK: return style == CTRL_STYLE_NINTENDO ? "Select" : "Back";
    case SDL_CONTROLLER_BUTTON_START: return "Start";
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return style == CTRL_STYLE_NINTENDO ? "L" : "LB";
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return style == CTRL_STYLE_NINTENDO ? "R" : "RB";
    case SDL_CONTROLLER_BUTTON_LEFTSTICK: return "L stick";
    case SDL_CONTROLLER_BUTTON_RIGHTSTICK: return "R stick";
    case SDL_CONTROLLER_BUTTON_DPAD_UP: return "D-pad up";
    case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: return "D-pad right";
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN: return "D-pad down";
    case SDL_CONTROLLER_BUTTON_DPAD_LEFT: return "D-pad left";
    case SDL_CONTROLLER_BUTTON_GUIDE: return "Guide";
    case SDL_CONTROLLER_BUTTON_MISC1: return "Misc";
    case SDL_CONTROLLER_BUTTON_TOUCHPAD: return style == CTRL_STYLE_NINTENDO ? "Touch" : "Touchpad";
    default: return "Button";
    }
}

static void joy_label_raw(int code, char *buf, size_t n)
{
    static const char *dirs[4] = {"up", "right", "down", "left"};
    if (code < 0) snprintf(buf, n, "-");
    else if (code < 100) snprintf(buf, n, "button %d", code);
    else if (code < 200) snprintf(buf, n, "hat%s %s", (code - 100) / 4 ? "2" : "", dirs[(code - 100) % 4]);
    else snprintf(buf, n, "axis %d%c", (code - 200) / 2, (code - 200) % 2 ? '-' : '+');
}

void ctrl_code_name(int code, char *buf, size_t n)
{
    int k = active_joy >= 0 && active_joy < njoys ? active_joy : -1;
    if (k < 0)
        for (int i = 0; i < njoys && k < 0; i++) if (joy_ctl[i]) k = i;
    SDL_GameController *c = k >= 0 ? joy_ctl[k] : NULL;
    int style = k >= 0 ? joy_style[k] : CTRL_STYLE_UNKNOWN;
    if (!c) {
        if (style != CTRL_STYLE_UNKNOWN && code >= 0 && code < SDL_CONTROLLER_BUTTON_MAX)
            snprintf(buf, n, "%s", ctrl_button_label(style, code));
        else joy_label_raw(code, buf, n);
        return;
    }
    if (style == CTRL_STYLE_UNKNOWN) {
        joy_label_raw(code, buf, n);
        return;
    }
    if (code >= 0 && code < 100) {
        for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; b++) {
            SDL_GameControllerButtonBind q = SDL_GameControllerGetBindForButton(c, (SDL_GameControllerButton)b);
            if (q.bindType == SDL_CONTROLLER_BINDTYPE_BUTTON && q.value.button == code) {
                snprintf(buf, n, "%s", ctrl_button_label(style, b));
                return;
            }
        }
        if (code < SDL_CONTROLLER_BUTTON_MAX) snprintf(buf, n, "%s", ctrl_button_label(style, code));
        else snprintf(buf, n, "Button %d", code);
        return;
    }
    if (code < 200) {
        static const char *dirs[4] = {"up", "right", "down", "left"};
        snprintf(buf, n, "D-pad%s %s", (code - 100) / 4 ? " 2" : "", dirs[(code - 100) % 4]);
        return;
    }
    int axis = (code - 200) / 2, sign = (code - 200) % 2;
    for (int a = 0; a < SDL_CONTROLLER_AXIS_MAX; a++) {
        SDL_GameControllerButtonBind q = SDL_GameControllerGetBindForAxis(c, (SDL_GameControllerAxis)a);
        if (q.bindType == SDL_CONTROLLER_BINDTYPE_AXIS && q.value.axis == axis) {
            if (a == SDL_CONTROLLER_AXIS_LEFTX || a == SDL_CONTROLLER_AXIS_LEFTY)
                snprintf(buf, n, "L stick %s", a == SDL_CONTROLLER_AXIS_LEFTX ? (sign ? "left" : "right")
                                                                             : (sign ? "down" : "up"));
            else if (a == SDL_CONTROLLER_AXIS_RIGHTX || a == SDL_CONTROLLER_AXIS_RIGHTY)
                snprintf(buf, n, "R stick %s", a == SDL_CONTROLLER_AXIS_RIGHTX ? (sign ? "left" : "right")
                                                                              : (sign ? "down" : "up"));
            else if (a == SDL_CONTROLLER_AXIS_TRIGGERLEFT) snprintf(buf, n, "LT");
            else if (a == SDL_CONTROLLER_AXIS_TRIGGERRIGHT) snprintf(buf, n, "RT");
            else snprintf(buf, n, "Axis %d%c", axis, sign ? '-' : '+');
            return;
        }
    }
    snprintf(buf, n, "Axis %d%c", axis, sign ? '-' : '+');
}

void joy_label(int code, char *buf, size_t n)
{
    ctrl_code_name(code, buf, n);
}

void midi_label(int code, char *buf, size_t n)
{
    if (code < 0) snprintf(buf, n, "-");
    else if (code >= MIDI_CC) snprintf(buf, n, "CC %d", code - MIDI_CC);
    else note_name(code, buf, n);
}

void bind_label(int pad, char *buf, size_t n)   /* short, for the pad itself */
{
    char a[64], b[32];
    joy_label(binds[pad].joy, a, sizeof a);
    midi_label(binds[pad].midi, b, sizeof b);
    snprintf(buf, n, "%s  %s", binds[pad].joy >= 0 ? a : "", binds[pad].midi >= 0 ? b : "");
}

void rec_push_vel(int pad, int note, int down, int vel)
{
    if (!pads_rec || !P.playing || countin_left > 0 || nrecq >= (int)(sizeof recq / sizeof *recq)) return;
    recq[nrecq++] = (RecEv){pad, note, down, vel, P.playhead};
}

void rec_push(int pad, int note, int down) { rec_push_vel(pad, note, down, 100); }

unsigned live_rr;                /* round-robin count for live hits */

static int pad_note_track[NPADS];
static unsigned char pad_note_down[NPADS];

/* A track is gone: forget the live notes and pad targets that pointed at it. Called under the
 * audio lock, before the project arrays move. */
void live_track_removed(int t)
{
    for (int i = 0; i < SDL_NUM_SCANCODES; i++) {
        if (!synth_key_down[i] && !synth_key_track[i]) continue;
        if (synth_key_track[i] == t) synth_key_down[i] = 0, synth_key_track[i] = -1;
        else if (synth_key_track[i] > t) synth_key_track[i]--;
    }
    for (int i = 0; i < NPADS; i++) {
        if (pad_note_track[i] == t) pad_note_track[i] = -1, pad_note_down[i] = 0;
        else if (pad_note_track[i] > t) pad_note_track[i]--;
    }
}

void pad_hit(int pad, int vel, int down)
{
    Pad *pd = &P.pads[pad];
    if (down) pad_flash[pad] = SDL_GetTicks();
    if (pd->kind == PAD_NOTE) {                 /* a note on a track's Synth or plugin */
        int t = down ? (pd->track >= 0 && pd->track < P.ntracks ? pd->track : 0) : pad_note_track[pad];
        if (t < 0 || t >= P.ntracks) t = 0;
        if (down) {
            pad_note_track[pad] = t;
            pad_note_down[pad] = 1;
            if (P.tracks[t].midi_out[0] && !P.tracks[t].synth)
                midi_out_note(P.tracks[t].midi_out, P.tracks[t].midi_ch ? P.tracks[t].midi_ch : 1,
                              pd->note, vel, 1, 0);
            if (P.tracks[t].synth) synth_live_note(MX, &P, t, pd->note, vel / 127.0f, 1);
            else if (P.tracks[t].sf) { LOCK(); sf_live_note(MX, &P, t, pd->note, vel / 127.0f, 1); UNLOCK(); }
            else if (P.tracks[t].instrument > 0) {
                PlugInst *pi = mixer_plugin(MX, P.tracks[t].instrument - 1);
                if (pi) plug_note_ui(pi, pd->note, vel / 127.0f, 1);
                else status("%s's instrument isn't installed: that pad has no sound", P.tracks[t].name);
            } else status("%s has no instrument: set one on the pad's track", P.tracks[t].name);
            rec_push(pad, pd->note, 1);
        } else if (pad_note_down[pad]) {
            pad_note_down[pad] = 0;
            if (P.tracks[t].midi_out[0] && !P.tracks[t].synth)
                midi_out_note(P.tracks[t].midi_out, P.tracks[t].midi_ch ? P.tracks[t].midi_ch : 1,
                              pd->note, 0, 0, 0);
            if (P.tracks[t].synth) synth_live_note(MX, &P, t, pd->note, 0, 0);
            else if (P.tracks[t].sf) { LOCK(); sf_live_note(MX, &P, t, pd->note, 0, 0); UNLOCK(); }
            else if (P.tracks[t].instrument > 0) {
                PlugInst *pi = mixer_plugin(MX, P.tracks[t].instrument - 1);
                if (pi) plug_note_ui(pi, pd->note, 0, 0);
            }
            rec_push(pad, pd->note, 0);
        }
        return;
    }
    if (pd->sample < 0 || pd->sample >= P.nsamples) return;
    int target = 60 + pd->pitch, root = 0, sbase = pd->sample;
    if (sbase >= 0 && sbase < P.nsamples && P.samples[sbase].set) sbase = sample_for_note(&P, sbase, target, &root);
    else root = 60;                             /* a plain sound: the pad's Pitch is semitones from as recorded */
    int smp = sample_pick(&P, sbase, vel / 127.0f, live_rr++);   /* its layer for this velocity */
    float gain = pd->volume * (float)vel / 127.0f;
    double step = tuning_ratio(&P, target, root);
    switch (pd->mode) {
    case PAD_ONESHOT:
        if (!down) return;
        voice_stop(&P, pad, -1);            /* choke: a new hit cuts the last one off */
        voice_start(&P, smp, step, gain, 0, pad, -1);
        rec_push(pad, -1, 1);
        break;
    case PAD_HOLD:
        voice_stop(&P, pad, -1);
        if (down) voice_start(&P, smp, step, gain, 0, pad, -1);
        rec_push(pad, -1, down);
        break;
    case PAD_LOOP:                          /* press to start, press again to stop */
        if (!down) return;
        if (voice_playing(&P, pad)) {
            voice_stop(&P, pad, -1);
            rec_push(pad, -1, 0);
        } else {
            voice_start(&P, smp, step, gain, 1, pad, -1);
            rec_push(pad, -1, 1);
        }
        break;
    }
}

/* the instrument track's plugin, if it has one: live notes play it (call holding the audio lock) */
static PlugInst *live_instrument(void)
{
    int t = P.inst_track;
    return t >= 0 && t < P.ntracks && P.tracks[t].instrument > 0 ? mixer_plugin(MX, P.tracks[t].instrument - 1) : NULL;
}

/* The track live notes should play: the selected track's own Synth, else the Pads instrument
 * track if what plays it is the Synth. -1: neither. (Call with the audio lock held, or only to ask.) */
int live_synth_track(void)
{
    int t = sel_track;
    if (t >= 0 && t < P.ntracks && P.tracks[t].synth) return t;
    t = P.inst_track;
    if (t >= 0 && t < P.ntracks && P.tracks[t].synth) return t;
    return -1;
}

void inst_note(int note, int vel, int down)
{
    int st = live_synth_track();
    if (st >= 0) {                              /* the track's built-in Synth plays it */
        synth_live_note(MX, &P, st, note, vel / 127.0f, down);
        if (down) rec_push_vel(-1, note, 1, vel);
        else rec_push(-1, note, 0);
        return;
    }
    int sft = P.inst_track;
    if (sft >= 0 && sft < P.ntracks && P.tracks[sft].sf) {
        LOCK();                                 /* the voices are the audio thread's */
        sf_live_note(MX, &P, sft, note, vel / 127.0f, down);
        UNLOCK();
        if (down) rec_push_vel(-1, note, 1, vel); else rec_push(-1, note, 0);
        return;
    }
    PlugInst *pi = live_instrument();
    if (pi) {
        int mt = P.inst_track;
        if (mt >= 0 && mt < P.ntracks && P.tracks[mt].midi_out[0])
            midi_out_note(P.tracks[mt].midi_out, P.tracks[mt].midi_ch ? P.tracks[mt].midi_ch : 1,
                          note, down ? vel : 0, down, 0);
        plug_note_ui(pi, note, vel / 127.0f, down);
        if (down) rec_push_vel(-1, note, 1, vel);
        else rec_push(-1, note, 0);
        return;
    }
    if (P.inst_sample < 0) return;
    if (P.inst_track >= 0 && P.inst_track < P.ntracks && P.tracks[P.inst_track].midi_out[0])
        midi_out_note(P.tracks[P.inst_track].midi_out,
                      P.tracks[P.inst_track].midi_ch ? P.tracks[P.inst_track].midi_ch : 1,
                      note, down ? vel : 0, down, 0);
    voice_stop(&P, -1, note);
    if (!down) {
        rec_push(-1, note, 0);
        return;
    }
    int root = P.inst_root, s = P.inst_sample;
    if (s >= 0 && s < P.nsamples && P.samples[s].set) s = sample_for_note(&P, s, note, &root);
    voice_start(&P, sample_pick(&P, s, vel / 127.0f, live_rr++), tuning_ratio(&P, note, root),
                0.9f * (float)vel / 127.0f, 0, -1, note);
    rec_push_vel(-1, note, 1, vel);
}

/* Every live input ends up here, from the UI thread or the MIDI thread. */
void input_event(int src, int code, int vel, int down, int device)
{
    static int debug = -1;
    if (debug < 0) debug = getenv("TINYDAW_DEBUG_INPUT") != NULL;
    if (debug) fprintf(stderr, "input %s code %d vel %d %s device %d\n",
                       (const char *[]){"key", "controller", "midi", "mouse"}[src], code, vel, down ? "down" : "up", device);
    LOCK();
    Uint32 now = SDL_GetTicks();
    if (src == SRC_KEY) key_flash = now;
    else if (src == SRC_JOY && device >= 0 && device < MAX_JOYS) joy_flash[device] = now;
    else if (src == SRC_MIDI && device >= 0 && device < MIDI_MAX_DEVICES) midi_flash[device] = now;

    if (learn_pad >= 0 && down && src != SRC_MOUSE) {    /* bind this input to the pad */
        for (int i = 0; i < NPADS; i++) {               /* one input triggers one pad */
            if (src == SRC_KEY && binds[i].key == code) binds[i].key = -1;
            if (src == SRC_JOY && binds[i].joy == code) binds[i].joy = -1;
            if (src == SRC_MIDI && binds[i].midi == code) binds[i].midi = -1;
        }
        if (src == SRC_KEY) binds[learn_pad].key = code;
        if (src == SRC_JOY) binds[learn_pad].joy = code;
        if (src == SRC_MIDI) binds[learn_pad].midi = code;
        learned = learn_pad;
        learn_pad = -1;
        binds_changed = 1;
        UNLOCK();
        return;
    }
    int pad = -1;
    for (int i = 0; i < NPADS && pad < 0; i++) {
        if ((src == SRC_KEY && binds[i].key == code) || (src == SRC_JOY && binds[i].joy == code) ||
            (src == SRC_MIDI && binds[i].midi == code) || (src == SRC_MOUSE && i == code))
            pad = i;
    }
    if (pad >= 0) pad_hit(pad, vel, down);
    else if (src == SRC_MIDI && code < 128 && inst_midi && (P.inst_sample >= 0 || live_instrument() || live_synth_track() >= 0)) inst_note(code, vel, down);
    UNLOCK();
}

/* The computer keyboard as a piano, in the usual tracker layout: the Z row is one octave from the
 * track's note (C by default), the Q row the octave above. Only while "Synth keys" is on, because
 * those letters are also the app's shortcuts. */
static int synth_key_offset(SDL_Scancode sc)
{
    switch (sc) {
    case SDL_SCANCODE_Z: return 0;
    case SDL_SCANCODE_S: return 1;
    case SDL_SCANCODE_X: return 2;
    case SDL_SCANCODE_D: return 3;
    case SDL_SCANCODE_C: return 4;
    case SDL_SCANCODE_V: return 5;
    case SDL_SCANCODE_G: return 6;
    case SDL_SCANCODE_B: return 7;
    case SDL_SCANCODE_H: return 8;
    case SDL_SCANCODE_N: return 9;
    case SDL_SCANCODE_J: return 10;
    case SDL_SCANCODE_M: return 11;
    case SDL_SCANCODE_Q: return 12;
    case SDL_SCANCODE_2: return 13;
    case SDL_SCANCODE_W: return 14;
    case SDL_SCANCODE_3: return 15;
    case SDL_SCANCODE_E: return 16;
    case SDL_SCANCODE_R: return 17;
    case SDL_SCANCODE_5: return 18;
    case SDL_SCANCODE_T: return 19;
    case SDL_SCANCODE_6: return 20;
    case SDL_SCANCODE_Y: return 21;
    case SDL_SCANCODE_7: return 22;
    case SDL_SCANCODE_U: return 23;
    default: return -1;
    }
}

/* A key went down or up. 1 = the keyboard is playing the Synth and took it; 0 = leave it to the
 * shortcuts. An up always lets go of a note this key started, even after Synth keys was turned off. */
int synth_key_event(SDL_Scancode sc, int down)
{
    if (sc < 0 || sc >= SDL_NUM_SCANCODES) return 0;
    if (!down) {
        if (!synth_key_down[sc]) return 0;
        synth_key_down[sc] = 0;
        int note = synth_key_note[sc];
        int t = synth_key_track[sc];
        LOCK();
        synth_live_note(MX, &P, t, note, 0, 0);
        rec_push(-1, note, 0);
        UNLOCK();
        return 1;
    }
    if (!synth_keys) return 0;
    int off = synth_key_offset(sc);
    if (off < 0) return 0;
    if (synth_key_down[sc]) return 1;            /* held: a repeated key doesn't retrigger it */
    LOCK();
    int t = live_synth_track();
    int base = t >= 0 ? P.tracks[t].synth_sound.note : 60;
    int note = base + off;
    if (t >= 0 && note >= 0 && note <= 127) {
        synth_live_note(MX, &P, t, note, 110 / 127.0f, 1);
        rec_push_vel(-1, note, 1, 110);
        synth_key_note[sc] = note;
        synth_key_track[sc] = t;
        synth_key_down[sc] = 1;
        UNLOCK();
        return 1;
    }
    UNLOCK();
    return 0;
}

void midi_in(int code, int velocity, int device, void *ud)
{
    (void)ud;
    if (code == MIDI_BEND || code >= MIDI_CCV) {    /* continuous controls: not pads */
        LOCK();
        if (code == MIDI_BEND) {
            float b = (velocity - 8192) / 8192.0f;
            P.bend = b < -1 ? -1 : b > 1 ? 1 : b;
        } else if (code == MIDI_CCV + 1) {
            P.modwheel = velocity / 127.0f;
        }
        if (device >= 0 && device < MIDI_MAX_DEVICES) midi_flash[device] = SDL_GetTicks();
        UNLOCK();
        return;
    }
    input_event(SRC_MIDI, code, velocity ? velocity : 0, velocity > 0, device);
}

/* ---- controllers */

int joy_index(SDL_JoystickID id)
{
    for (int i = 0; i < njoys; i++)
        if (SDL_JoystickInstanceID(joys[i]) == id) return i;
    return -1;
}

/* Called on connect (and when the active pad changes): apply this model's active layout, or make
 * the sensible default. An old pads.conf (pad lines, no layouts) keeps exactly what it had. */
static void layout_on_connect(int k)
{
    if (k < 0 || k >= njoys || !joy_guid[k][0]) return;
    int style = joy_style[k];
    int i = layout_active_index(joy_guid[k]);
    if (i < 0) {
        int code[NPADS];
        if (binds_legacy_joy) {
            for (int p = 0; p < NPADS; p++) code[p] = binds[p].joy;
            binds_legacy_joy = 0;
        } else layout_default_codes(style, joy_ctl[k], code);
        i = layout_add(joy_guid[k], "Default", style, code);
        if (i < 0) return;
    }
    layout_apply(i);
    binds_save();
}

static int layout_count_for(const char *guid)
{
    int n = 0;
    for (int i = 0; i < nlayouts; i++) if (!strcmp(layouts[i].guid, guid)) n++;
    return n;
}

static int layout_nth(const char *guid, int n)
{
    for (int i = 0; i < nlayouts; i++)
        if (!strcmp(layouts[i].guid, guid) && n-- == 0) return i;
    return -1;
}

/* The layout controls, shared by Pads, Drums and Settings. Caller draws the section heading. */
int controller_layout_section(int x, int y, int w)
{
    if (active_joy < 0 || active_joy >= njoys) {
        return wrapped(x, y, w, "Plug in a game controller to set its pad layout.", DIM) + 6;
    }
    const char *guid = joy_guid[active_joy];
    int n = layout_count_for(guid);
    int cur = layout_active_index(guid);
    static char lname[64];
    static int shown = -1;
    if (shown != cur && tf.buf != lname) {
        snprintf(lname, sizeof lname, "%s", cur >= 0 ? layouts[cur].name : "Default");
        shown = cur;
    }
    char buf[220];
    snprintf(buf, sizeof buf, "%.80s  (%.30s)", joy_name[active_joy], ctrl_style_name(joy_style[active_joy]));
    text_clip((SDL_Rect){x, y, w, font_h + 2}, x, y, buf, HEAD);
    y += font_h + 6;
    if (n <= 0) {
        text(x, y, "No layout yet: it appears when the controller connects.", DIM);
        return y + font_h + 8;
    }
    static const char *names[MAX_LAYOUTS];
    static char enc[MAX_LAYOUTS][64];
    int pick = 0;
    for (int i = 0; i < n; i++) {
        int li = layout_nth(guid, i);
        snprintf(enc[i], sizeof enc[i], "%s", layouts[li].name);
        names[i] = enc[i];
        if (li == cur) pick = i;
    }
    if (dropdown((SDL_Rect){x, y, w, 28}, "Layout: ", names, n, &pick, 0)) {
        int li = layout_nth(guid, pick);
        if (li >= 0) {
            layout_apply(li);
            binds_save();
            status("Layout \"%s\" for %s", layouts[li].name, joy_name[active_joy]);
        }
    }
    y += 34;
    text(x, y, "Name", DIM);
    textfield((SDL_Rect){x + 44, y, w - 116, 26}, lname, sizeof lname, 0, "layout name");
    if (button((SDL_Rect){x + w - 66, y, 66, 26}, "Rename", 0)) {
        if (!lname[0]) status("A layout needs a name");
        else if (layout_find(guid, lname) >= 0 && layout_find(guid, lname) != cur)
            status("This controller already has a layout called \"%s\"", lname);
        else if (cur >= 0) {
            char old[64];
            snprintf(old, sizeof old, "%s", layouts[cur].name);
            snprintf(layouts[cur].name, sizeof layouts[cur].name, "%.63s", lname);
            layout_set_active(guid, layouts[cur].name);
            binds_save();
            status("Renamed \"%s\" to \"%s\"", old, layouts[cur].name);
        }
    }
    y += 32;
    int bw = (w - 12) / 3;
    if (button2((SDL_Rect){x, y, bw, 26}, "Duplicate", 0, cur >= 0)) {
        char copy[64];
        snprintf(copy, sizeof copy, "Copy");
        for (int k = 2; layout_find(guid, copy) >= 0 && k < 99; k++) snprintf(copy, sizeof copy, "Copy %d", k);
        int li = cur >= 0 ? layout_add(guid, copy, layouts[cur].style, layouts[cur].code) : -1;
        if (li >= 0) {
            layout_apply(li);
            binds_save();
            status("Duplicated the layout as \"%s\"", copy);
        }
    }
    if (button2((SDL_Rect){x + bw + 6, y, bw, 26}, "Reset", 0, cur >= 0)) {
        int style = joy_style[active_joy];
        layout_default_codes(style, joy_ctl[active_joy], layouts[cur].code);
        layouts[cur].style = style;
        layout_apply(cur);
        binds_save();
        status("\"%s\" is back to the default for %s", layouts[cur].name, ctrl_style_name(style));
    }
    if (button2((SDL_Rect){x + 2 * (bw + 6), y, bw, 26}, "Delete", 0, n > 1)) {
        int which = cur;
        if (which >= 0) {
            char gone[64];
            snprintf(gone, sizeof gone, "%s", layouts[which].name);
            memmove(&layouts[which], &layouts[which + 1], (size_t)(nlayouts - which - 1) * sizeof layouts[0]);
            nlayouts--;
            int first = layout_first(guid);
            if (first >= 0) {
                layout_apply(first);
                binds_save();
                status("Deleted \"%s\"; %s now uses \"%s\"", gone, joy_name[active_joy], layouts[first].name);
            }
        }
    }
    y += 34;
    tip((SDL_Rect){x, y, w, 26}, "The buttons are kept per controller model, in the settings folder. "
                                  "Existing pads.conf bindings still load; the first layout is made from them");
    y = wrapped(x, y, w, "Select a pad in Pads, then Learn input, and press a button.", DIM) + 4;
    if (button((SDL_Rect){x, y, 150, 26}, "Learn this pad", 0)) {
        learn_pad = pad_sel;
        status("Press a controller button to bind pad %d%s", pad_sel + 1,
               pad_sel < 0 ? "" : " - change pads in Pads");
    }
    tip((SDL_Rect){x, y, 150, 26}, "Bind the selected pad to the next controller button you press");
    y += 34;
    return y;
}

static int ctrl_has_ci(const char *hay, const char *needle)
{
    if (!hay || !needle[0]) return 0;
    size_t n = strlen(needle);
    for (; *hay; hay++) if (!strncasecmp(hay, needle, n)) return 1;
    return 0;
}

/* SDL knows the type and mapping; the name catches the controllers SDL maps as generic. */
int ctrl_style_of(SDL_GameController *ctl, const char *name)
{
    if (ctl) {
        SDL_GameControllerType type = SDL_GameControllerGetType(ctl);
#if SDL_VERSION_ATLEAST(2, 0, 12)
        if (type == SDL_CONTROLLER_TYPE_XBOX360 || type == SDL_CONTROLLER_TYPE_XBOXONE) return CTRL_STYLE_XBOX;
#endif
        char *map = SDL_GameControllerMapping(ctl);
        int nint = ctrl_has_ci(map, "nintendo") || ctrl_has_ci(map, "switch") || ctrl_has_ci(map, "joy-con");
        int xbox = ctrl_has_ci(map, "xbox") || ctrl_has_ci(map, "xinput");
        int map_ok = map != NULL;
        SDL_free(map);
        if (nint) return CTRL_STYLE_NINTENDO;
        if (xbox) return CTRL_STYLE_XBOX;
#if SDL_VERSION_ATLEAST(2, 0, 14)
        if (type == SDL_CONTROLLER_TYPE_PS3 || type == SDL_CONTROLLER_TYPE_PS4 || type == SDL_CONTROLLER_TYPE_PS5)
            return CTRL_STYLE_UNKNOWN;         /* no PlayStation names here: other tools do that */
#endif
        /* A third-party pad SDL has a mapping for: its buttons sit where an Xbox pad's do, and almost
         * all of them print the same letters, so name them that way instead of "button 3". */
        if (map_ok) return CTRL_STYLE_XBOX;
    }
    if (ctrl_has_ci(name, "nintendo") || ctrl_has_ci(name, "switch") || ctrl_has_ci(name, "joy-con"))
        return CTRL_STYLE_NINTENDO;
    if (ctrl_has_ci(name, "xbox") || ctrl_has_ci(name, "xinput")) return CTRL_STYLE_XBOX;
    return CTRL_STYLE_UNKNOWN;
}

void joy_added(int device_index)
{
    if (njoys >= MAX_JOYS) return;
    SDL_Joystick *j = SDL_JoystickOpen(device_index);
    if (!j) return;
    if (joy_index(SDL_JoystickInstanceID(j)) >= 0) return;   /* already open */
    int k = njoys++;
    joys[k] = j;
    joy_gc[k] = SDL_IsGameController(device_index);
    memset(axis_on[k], 0, sizeof axis_on[k]);
    memset(hat_bits[k], 0, sizeof hat_bits[k]);
    static const int GUESS[4] = {0, 1, 2, 3};   /* the usual layout when SDL has no mapping */
    static const SDL_GameControllerAxis GC[4] = {SDL_CONTROLLER_AXIS_LEFTX, SDL_CONTROLLER_AXIS_LEFTY,
                                                 SDL_CONTROLLER_AXIS_RIGHTX, SDL_CONTROLLER_AXIS_RIGHTY};
    joy_ctl[k] = joy_gc[k] ? SDL_GameControllerOpen(device_index) : NULL;
    for (int i = 0; i < 4; i++) {
        stick_axis[k][i] = GUESS[i];
        if (joy_ctl[k]) {
            SDL_GameControllerButtonBind b = SDL_GameControllerGetBindForAxis(joy_ctl[k], GC[i]);
            if (b.bindType == SDL_CONTROLLER_BINDTYPE_AXIS) stick_axis[k][i] = b.value.axis;
        }
    }
    for (int a = 0; a < 16 && a < SDL_JoystickNumAxes(j); a++) {
        Sint16 rest = 0;
        if (!SDL_JoystickGetAxisInitialState(j, a, &rest)) rest = 0;
        axis_rest[k][a] = rest;
    }
    SDL_JoystickGUID id = SDL_JoystickGetDeviceGUID(device_index);
    SDL_JoystickGetGUIDString(id, joy_guid[k], sizeof joy_guid[k]);
    const char *friendly = joy_ctl[k] ? SDL_GameControllerName(joy_ctl[k]) : NULL;
    if (!friendly) friendly = SDL_JoystickName(j);
    snprintf(joy_name[k], sizeof joy_name[k], "%s", friendly ? friendly : "Controller");
    joy_style[k] = ctrl_style_of(joy_ctl[k], joy_name[k]);
    active_joy = k;
    layout_on_connect(k);
    status("Controller connected: %s (%s)", joy_name[k], ctrl_style_name(joy_style[k]));
}

void joy_removed(SDL_JoystickID id)
{
    int k = joy_index(id);
    if (k < 0) return;
    char gone[96];
    snprintf(gone, sizeof gone, "%s", joy_name[k][0] ? joy_name[k] : SDL_JoystickName(joys[k]));
    status("Controller disconnected: %s", gone);
    if (joy_ctl[k]) SDL_GameControllerClose(joy_ctl[k]);
    SDL_JoystickClose(joys[k]);
    for (int i = k; i < njoys - 1; i++) {
        joys[i] = joys[i + 1];
        joy_ctl[i] = joy_ctl[i + 1];
        memcpy(stick_axis[i], stick_axis[i + 1], sizeof stick_axis[i]);
        joy_gc[i] = joy_gc[i + 1];
        joy_style[i] = joy_style[i + 1];
        memcpy(joy_guid[i], joy_guid[i + 1], sizeof joy_guid[i]);
        memcpy(joy_name[i], joy_name[i + 1], sizeof joy_name[i]);
        memcpy(axis_rest[i], axis_rest[i + 1], sizeof axis_rest[i]);
        memcpy(axis_on[i], axis_on[i + 1], sizeof axis_on[i]);
        memcpy(hat_bits[i], hat_bits[i + 1], sizeof hat_bits[i]);
    }
    njoys--;
    if (active_joy == k) active_joy = -1;
    else if (active_joy > k) active_joy--;
    if (active_joy < 0)
        for (int i = 0; i < njoys; i++) if (joy_ctl[i]) { active_joy = i; break; }
    if (active_joy >= 0) layout_on_connect(active_joy);
}

/* Controller events as numbered inputs: buttons 0-99, hat directions 100+, axis pushes 200+. */
void joy_event(const SDL_Event *e)
{
    switch (e->type) {
    case SDL_JOYBUTTONDOWN:
    case SDL_JOYBUTTONUP: {
        int k = joy_index(e->jbutton.which);
        if (k >= 0 && e->jbutton.button < 100)
            input_event(SRC_JOY, e->jbutton.button, 127, e->type == SDL_JOYBUTTONDOWN, k);
        break;
    }
    case SDL_JOYHATMOTION: {
        int k = joy_index(e->jhat.which), h = e->jhat.hat;
        if (k < 0 || h >= 2) break;
        static const Uint8 bit[4] = {SDL_HAT_UP, SDL_HAT_RIGHT, SDL_HAT_DOWN, SDL_HAT_LEFT};
        for (int d = 0; d < 4; d++) {
            int was = hat_bits[k][h] & bit[d], is = e->jhat.value & bit[d];
            if (!was != !is) input_event(SRC_JOY, 100 + h * 4 + d, 127, is != 0, k);
        }
        hat_bits[k][h] = e->jhat.value;
        break;
    }
    case SDL_JOYAXISMOTION: {                /* sticks and triggers act as buttons past 60% */
        int k = joy_index(e->jaxis.which), a = e->jaxis.axis;
        if (k < 0 || a >= 16) break;
        if (joy_bend != JB_OFF && a == stick_axis[k][(joy_bend == JB_LEFT_Y ? 1 : joy_bend == JB_RIGHT_Y ? 3
                                                     : joy_bend == JB_LEFT_X ? 0 : 2)]) {
            /* the bend stick: up (or right) bends up, with a small dead zone, back to centre on release */
            double v = e->jaxis.value / 32767.0;
            if (joy_bend == JB_LEFT_Y || joy_bend == JB_RIGHT_Y) v = -v;
            double m = fabs(v) < 0.12 ? 0 : (fabs(v) - 0.12) / 0.88;
            float b = (float)(v < 0 ? -m : m);
            LOCK();
            P.bend = b < -1 ? -1 : b > 1 ? 1 : b;
            UNLOCK();
            break;
        }
        int d = e->jaxis.value - axis_rest[k][a];
        int range = axis_rest[k][a] < -16000 || axis_rest[k][a] > 16000 ? 65535 : 32767;
        int on_pos = d > range * 0.6, on_neg = d < -range * 0.6;
        int off_pos = d < range * 0.4, off_neg = d > -range * 0.4;
        if (!(axis_on[k][a] & 1) && on_pos) { axis_on[k][a] |= 1; input_event(SRC_JOY, 200 + a * 2, 127, 1, k); }
        else if ((axis_on[k][a] & 1) && off_pos) { axis_on[k][a] &= ~1; input_event(SRC_JOY, 200 + a * 2, 127, 0, k); }
        if (!(axis_on[k][a] & 2) && on_neg) { axis_on[k][a] |= 2; input_event(SRC_JOY, 201 + a * 2, 127, 1, k); }
        else if ((axis_on[k][a] & 2) && off_neg) { axis_on[k][a] &= ~2; input_event(SRC_JOY, 201 + a * 2, 127, 0, k); }
        break;
    }
    }
}

Held held_pad[NPADS];

void rec_close(Held *h, long end)
{
    if (!h->on) return;
    h->on = 0;
    long len = end - h->start;
    if (len <= 0) len = P.loop_end > h->start ? P.loop_end - h->start : SR / 10;   /* wrapped round a loop */
    long frames = P.samples[h->sample].frames;
    if (h->loop) {                          /* a looping pad: repeat the sound to fill the time */
        for (long at = 0; at < len; at += frames)
            clip_add(h->sample, h->track, h->start + at, 0, len - at < frames ? len - at : frames);
    } else {
        long l = len < frames ? len : frames;
        clip_add(h->sample, h->track, h->start, 0, l < SR / 100 ? SR / 100 : l);
    }
}

/* ---- takes: a recording from when it starts to when it stops lands on an open track (one with
 * nothing on it from the take's start on), or on a new track when there's none */
T_take take;

int rec_quantize = 1;            /* recorded notes snap to the grid when the take ends */

/* Filled shapes as triangles, not rows of lines: solid and smooth at any interface size. */
void poly_fill(const float *xy, int n, Col c)   /* a convex polygon, n points */
{
    SDL_Vertex v[72];
    int idx[210], ni = 0;
    if (n > 72) n = 72;
    for (int i = 0; i < n; i++) {
        v[i].position = (SDL_FPoint){xy[2 * i], xy[2 * i + 1]};
        v[i].color = (SDL_Color){c.r, c.g, c.b, c.a};
        v[i].tex_coord = (SDL_FPoint){0, 0};
    }
    for (int i = 1; i + 1 < n; i++) {
        idx[ni++] = 0;
        idx[ni++] = i;
        idx[ni++] = i + 1;
    }
    SDL_RenderGeometry(ren, NULL, v, n, idx, ni);
}

void disc_small(int cx, int cy, int r, Col c)
{
    float xy[2 * 40], fr = r + 0.5f;
    for (int i = 0; i < 40; i++) {
        float a = (float)i / 40 * 6.2831853f;
        xy[2 * i] = cx + 0.5f + fr * cosf(a);
        xy[2 * i + 1] = cy + 0.5f + fr * sinf(a);
    }
    poly_fill(xy, 40, c);
}

int take_track_for(int from_track)
{
    if (take.track >= 0) return take.track;
    for (int t = 0; t < P.ntracks; t++) {
        int busy = 0;
        for (int c = 0; c < P.nclips && !busy; c++)
            busy = P.clips[c].track == t && P.clips[c].start + P.clips[c].length > take.start;
        if (!busy) {
            int empty = 1;                      /* an unused track takes on the sound being played */
            for (int c = 0; c < P.nclips && empty; c++) empty = P.clips[c].track != t;
            if (empty && from_track >= 0 && from_track < P.ntracks && from_track != t) {
                LOCK();
                char name[32];
                snprintf(name, sizeof name, "%s", P.tracks[t].name);
                P.tracks[t] = P.tracks[from_track];
                snprintf(P.tracks[t].name, sizeof P.tracks[t].name, "%s", name);
                P.tracks[t].mute = P.tracks[t].solo = 0;
                UNLOCK();
            }
            return take.track = t;
        }
    }
    if (P.ntracks < MAX_TRACKS) {               /* none free: a new one, sounding the same */
        LOCK();
        int t = project_add_track(&P, NULL);
        if (t >= 0 && from_track >= 0 && from_track < P.ntracks) {
            P.tracks[t] = P.tracks[from_track];
            P.tracks[t].mute = P.tracks[t].solo = 0;
        }
        if (t >= 0) snprintf(P.tracks[t].name, sizeof P.tracks[t].name, "Take %d", take.number);
        UNLOCK();
        if (t >= 0) return take.track = t;
    }
    return from_track >= 0 && from_track < P.ntracks ? from_track : 0;   /* full: where it was playing */
}

/* Notes played on the instrument go into one note clip per take, on the take's track. */
int take_note_clip(long at)
{
    if (take.note_clip >= 0 && take.note_clip < P.nclips) return take.note_clip;
    int s = sample_base(&P, P.inst_sample);
    if (s < 0 || s >= P.nsamples) return -1;
    long start = bar_floor(at);
    int t = take_track_for(P.inst_track < P.ntracks ? P.inst_track : 0);
    int c = clip_add(s, t, start, 0, bar_len_at(start));
    if (c < 0) return -1;
    LOCK();
    P.clips[c].pattern = pattern_new_id(&P);
    P.clips[c].root = P.inst_root;
    UNLOCK();
    return take.note_clip = c;
}

static void take_fit_clip(int ci)         /* the clip grows by bars to hold every note */
{
    if (ci < 0 || ci >= P.nclips) return;
    Clip *c = &P.clips[ci];
    long end = c->start - c->offset + pattern_end(&P, c->pattern), len = bar_ceil(end) - c->start;
    if (len > c->length) {
        LOCK();
        c->length = len;
        UNLOCK();
    }
}

void take_note_fit(void) { take_fit_clip(take.note_clip); }

void take_note_on(int note, int vel, long frame)
{
    int c = take_note_clip(frame);
    if (c < 0) return;
    Clip *cl = &P.clips[c];
    if (frame < cl->start) {                     /* the loop came round to before the clip: it starts earlier */
        long ns = bar_floor(frame), d = cl->start - ns;
        LOCK();
        for (int i = 0; i < P.nnotes; i++)
            if (P.notes[i].pattern == cl->pattern) P.notes[i].start += d;
        cl->start = ns;
        cl->length += d;
        UNLOCK();
    }
    if (take.held[note] >= 0) take_note_off(note, frame);
    int i = note_add(cl->pattern, note, frame - cl->start + cl->offset, SR / 8, vel / 127.0f);
    take.held[note] = i;
    take.notes++;
    take_note_fit();
}

void take_note_off(int note, long frame)
{
    int i = take.held[note];
    take.held[note] = -1;
    if (i < 0 || i >= P.nnotes || take.note_clip < 0 || take.note_clip >= P.nclips) return;
    Clip *cl = &P.clips[take.note_clip];
    long abs = cl->start - cl->offset + P.notes[i].start, len = frame - abs;
    if (len <= 0) len = P.loop_end > abs ? P.loop_end - abs : SR / 10;   /* held round the end of a loop */
    LOCK();
    P.notes[i].length = len < SR / 100 ? SR / 100 : len;
    UNLOCK();
    take_note_fit();
}

void take_notes_finish(void)
{
    for (int p = 0; p < NPADS; p++)
        if (take.pad_held[p] >= 0) take_pad_note_off(p, P.playhead);
    for (int t = 0; t < MAX_TRACKS; t++) {
        int c = take.pad_clip[t];
        if (c < 0 || c >= P.nclips) continue;
        Clip *cl = &P.clips[c];
        if (rec_quantize) notes_quantize(cl->pattern, cl->start - cl->offset, NULL, quant_grid(), 1.0);
        take_fit_clip(c);
    }
    if (take.note_clip < 0 || take.note_clip >= P.nclips) return;
    for (int k = 0; k < 128; k++)
        if (take.held[k] >= 0) take_note_off(k, P.playhead);
    Clip *cl = &P.clips[take.note_clip];
    if (rec_quantize) notes_quantize(cl->pattern, cl->start - cl->offset, NULL, quant_grid(), 1.0);
    take_fit_clip(take.note_clip);
}

/* A note pad records into a note clip on the pad's own track. */
static int take_pad_clip(int track, long at)
{
    if (track < 0 || track >= P.ntracks) return -1;
    if (take.pad_clip[track] >= 0 && take.pad_clip[track] < P.nclips) return take.pad_clip[track];
    int s = P.inst_sample, root = P.inst_root;
    if (s < 0 || s >= P.nsamples || P.samples[s].removed) {
        int c4 = 60;
        s = chord_sample(&c4, 1, "C4", 4);
        root = 60;
    }
    if (s < 0) return -1;
    long start = bar_floor(at);
    int c = clip_add(s, track, start, 0, bar_len_at(start));
    if (c < 0) return -1;
    LOCK();
    P.clips[c].pattern = pattern_new_id(&P);
    P.clips[c].root = root;
    UNLOCK();
    return take.pad_clip[track] = c;
}

static void take_pad_note_on(int pad, int vel, long frame)
{
    if (pad < 0 || pad >= NPADS) return;
    int track = P.pads[pad].track;
    int c = take_pad_clip(track, frame);
    if (c < 0) return;
    Clip *cl = &P.clips[c];
    if (frame < cl->start) {
        long ns = bar_floor(frame), d = cl->start - ns;
        LOCK();
        for (int i = 0; i < P.nnotes; i++)
            if (P.notes[i].pattern == cl->pattern) P.notes[i].start += d;
        cl->start = ns;
        cl->length += d;
        UNLOCK();
    }
    if (take.pad_held[pad] >= 0) take_pad_note_off(pad, frame);
    int i = note_add(cl->pattern, P.pads[pad].note, frame - cl->start + cl->offset, SR / 8, vel / 127.0f);
    take.pad_held[pad] = i;
    take.pad_clip_of[pad] = c;
    take.notes++;
    if (take.track < 0) take.track = track;
    take_fit_clip(c);
}

static void take_pad_note_off(int pad, long frame)
{
    if (pad < 0 || pad >= NPADS) return;
    int i = take.pad_held[pad], c = take.pad_clip_of[pad];
    take.pad_held[pad] = take.pad_clip_of[pad] = -1;
    if (i < 0 || i >= P.nnotes || c < 0 || c >= P.nclips) return;
    Clip *cl = &P.clips[c];
    long abs = cl->start - cl->offset + P.notes[i].start, len = frame - abs;
    if (len <= 0) len = P.loop_end > abs ? P.loop_end - abs : SR / 10;
    LOCK();
    P.notes[i].length = len < SR / 100 ? SR / 100 : len;
    UNLOCK();
    take_fit_clip(c);
}

/* each frame: a take starts once play and Rec are both on (after any count-in), and ends when
 * either stops */
void take_check(void)
{
    mic_save_waiting();
    int now = pads_rec && P.playing && countin_left == 0;
    if (now && !take.on) {
        take.on = 1;
        take.track = -1;
        take.hits = 0;
        take.number++;
        take.start = P.playhead;
        take.since = SDL_GetTicks();
        take.note_clip = -1;
        take.notes = 0;
        for (int i = 0; i < 128; i++) take.held[i] = -1;
        for (int i = 0; i < MAX_TRACKS; i++) take.pad_clip[i] = -1;
        for (int i = 0; i < NPADS; i++) take.pad_held[i] = take.pad_clip_of[i] = -1;
        mic_take_start();                       /* and the microphone, if a track is armed for it */
    } else if (!now && take.on) {
        take.on = 0;
        double secs = (SDL_GetTicks() - take.since) / 1000.0;
        rec_drain();                            /* what was played up to the end belongs to this take */
        take_notes_finish();
        int mc = mic_take_end();
        if (mic_takes_made <= 0) {
            int waiting = 0;
            for (int i = 0; i < MAX_TRACKS; i++) waiting |= mic[i].save_pending;
            if (waiting) return;
        }
        if (mic_takes_made > 0) {
            char pos[48];
            pos_text(P.clips[mc].start, pos, sizeof pos);
            if (mic_takes_made > 1)
                status("Recorded %d microphone takes in %.1f s, from %s%s", mic_takes_made,
                       (double)P.clips[mc].length / SR, pos, take.hits || take.notes ? " (and what you played)" : "");
            else
                status("Recorded %.1f s from the microphone onto %s, from %s%s", (double)P.clips[mc].length / SR,
                       P.tracks[P.clips[mc].track].name, pos, take.hits || take.notes ? " (and what you played)" : "");
            return;
        }
        if (take.notes && !take.hits)
            status("Recorded %d note%s in %.1f s into a note clip on track %d (%s)%s", take.notes,
                   take.notes == 1 ? "" : "s", secs, take.track + 1, P.tracks[take.track].name,
                   rec_quantize ? ", quantized" : "");
        else if (take.hits)
            status("Recorded %d hit%s%s in %.1f s onto track %d (%s)", take.hits, take.hits == 1 ? "" : "s",
                   take.notes ? " and some notes" : "", secs, take.track + 1, P.tracks[take.track].name);
        else
            status("Recording stopped: nothing was played (%.1f s)", secs);
    }
}

/* Rec: arms recording, and starts playing (after the count-in, if there is one) when stopped. */
void rec_toggle(void)
{
    pads_rec = !pads_rec;
    if (pads_rec && !P.playing) toggle_play();
    if (pads_rec)
        status(countin_left > 0 ? "Recording after the count-in: play the pads or a MIDI keyboard"
                                : "Recording: play the pads or a MIDI keyboard; Stop or Rec ends the take");
    else if (!take.on)
        status("Recording off");
}

/* the take's own clock beside the transport: red while recording */
void rec_timer(SDL_Rect r)
{
    char buf[32];
    if (take.on) {
        double t = (SDL_GetTicks() - take.since) / 1000.0;
        snprintf(buf, sizeof buf, "REC %d:%04.1f", (int)(t / 60), fmod(t, 60));
        fill(r, rgb(190, 45, 40));
        if ((SDL_GetTicks() / 500) % 2 == 0) disc_small(r.x + 10, r.y + r.h / 2, 4, rgb(255, 255, 255));
        text_center((SDL_Rect){r.x + 14, r.y, r.w - 14, r.h}, buf, rgb(255, 255, 255));
    } else if (pads_rec) {
        outline(r, rgb(200, 60, 55));
        text_center(r, P.playing && countin_left > 0 ? "count-in..." : "REC armed", rgb(220, 70, 60));
    }
}

void rec_drain(void)
{
    RecEv evs[512];
    int n;
    LOCK();
    n = nrecq;
    memcpy(evs, recq, (size_t)n * sizeof *evs);
    nrecq = 0;
    UNLOCK();
    for (int i = 0; i < n; i++) {
        RecEv *e = &evs[i];
        if (e->pad >= 0) {
            Pad *pd = &P.pads[e->pad];
            Held *h = &held_pad[e->pad];
            if (pd->kind == PAD_NOTE) {
                if (e->down) take_pad_note_on(e->pad, e->vel, e->frame);
                else take_pad_note_off(e->pad, e->frame);
                continue;
            }
            if (!e->down) {
                rec_close(h, e->frame);
                continue;
            }
            if (pd->sample < 0) continue;
            LOCK();
            int s = sample_pitched(&P, pd->sample, pd->pitch);
            UNLOCK();
            if (s < 0) continue;
            int track = take_track_for(pd->track < P.ntracks ? pd->track : P.ntracks - 1);
            take.hits++;
            rec_close(h, e->frame);
            if (pd->mode == PAD_ONESHOT) clip_add(s, track, snap(e->frame), 0, P.samples[s].frames);
            else *h = (Held){1, snap(e->frame), s, track, pd->mode == PAD_LOOP};
        } else if (e->note >= 0 && e->note < 128) {   /* the instrument: notes in a note clip */
            if (!e->down) take_note_off(e->note, e->frame);
            else if (P.inst_sample >= 0) take_note_on(e->note, e->vel, e->frame);
        }
    }
    if (!P.playing || !pads_rec) {          /* stopped: finish anything still held */
        for (int i = 0; i < NPADS; i++) rec_close(&held_pad[i], P.playhead);
    }
}

/* ---- the Pads pane */

int pad_sel, pads_scroll, pads_content_h, pads_view_h, pads_dock_y, pads_dock_x, pads_dock_w;
char pads_heading[96];                 /* the selected pad's name and number, the page's one heading */
int track_delete_pending = -1;

SDL_Rect pad_rects[NPADS], inst_drop;
const char *MODE_NAMES[PAD_MODES] = {"One-shot", "Hold", "Loop"};

void pad_assign(int pad, int sample)
{
    LOCK();
    P.pads[pad].sample = sample;
    UNLOCK();
    pad_sel = pad;
    status("Pad %d plays \"%s\"", pad + 1, P.samples[sample].name);
}

/* The pad under the pointer, or -1 (the Pads page has to be the one its dock shows). */
int pad_at_mouse(void)
{
    if (!pads_open) return -1;
    for (int i = 0; i < NPADS; i++)
        if (hit(pad_rects[i])) return i;
    return -1;
}

/* Library drops onto a pad or the instrument slot. Returns 1 when it was one. */
int pads_drop(int sample)
{
    int pad = pad_at_mouse();
    if (pad >= 0) {
        pad_assign(pad, sample);
        return 1;
    }
    if (!pads_open) return 0;
    if (hit(inst_drop)) {
        LOCK();
        P.inst_sample = sample;
        UNLOCK();
        status("MIDI input plays \"%s\" (unpitched at %s)", P.samples[sample].name, "the root note");
        return 1;
    }
    return 0;
}

void track_picker(int x, int y, const char *label, int *track)
{
    text(x, y + 6, label, DIM);
    int lx = x + text_w(label) + 8;
    track_dropdown((SDL_Rect){lx, y, 160, 26}, "", track);
}

void device_row(int x, int y, int w, const char *name, Uint32 flash, Col c)
{
    Uint32 age = SDL_GetTicks() - flash;
    Col dot = flash && age < 200 ? HEAD : shade(c, 0.9f);
    fill((SDL_Rect){x, y + 4, 9, 9}, dot);
    text_clip((SDL_Rect){x + 16, y, w - 16, font_h + 2}, x + 16, y, name, TEXT);
}

int devices_section(int x, int y, int w)
{
    char buf[160];
    text(x, y, "MIDI", DIM);
    y += font_h + 8;
    device_row(x, y, w, "Computer keyboard", key_flash, ACCENT);
    text(x + 16, y + font_h + 2, "plays pads", DIM);
    y += 2 * font_h + 8;
    if (button((SDL_Rect){x, y, w, 26}, synth_keys ? "Synth keys: on (takes the letter keys)" : "Synth keys: off",
               synth_keys)) {
        synth_keys = !synth_keys;
        binds_save();
        status(synth_keys ? "The Z and Q rows play the selected track's Synth (Settings > Input turns it off)"
                          : "The letter keys are shortcuts again");
    }
    y += 30;
    if (button((SDL_Rect){x, y, w, 26}, midi_send_clock ? "Send MIDI clock: on" : "Send MIDI clock: off", midi_send_clock)) {
        midi_send_clock = !midi_send_clock;
        midi_out_set_clock(midi_send_clock);
        status(midi_send_clock ? "Sending MIDI clock (24 ppqn) on every output port" : "MIDI clock off");
    }
    y += 30;
    y = wrapped(x + 4, y, w - 4, "Z and Q rows: 24 notes from the track's note", DIM) + 4;
    for (int i = 0; i < njoys; i++) {
        snprintf(buf, sizeof buf, "%.90s  (%.30s)", joy_name[i][0] ? joy_name[i] : SDL_JoystickName(joys[i]),
                 ctrl_style_name(joy_style[i]));
        device_row(x, y, w, buf, joy_flash[i], TRACK_COL[5]);
        y += font_h + 6;
    }
    char names[MIDI_MAX_DEVICES][64];
    int nm = midi_ok ? midi_devices(names, MIDI_MAX_DEVICES) : 0;
    for (int i = 0; i < nm; i++) {
        snprintf(buf, sizeof buf, "MIDI input: %.63s", names[i]);
        device_row(x, y, w, buf, midi_flash[i], TRACK_COL[3]);
        y += font_h + 6;
    }
    if (!njoys) {
        text(x + 16, y, "No controllers connected", DIM);
        y += font_h + 6;
    }
    if (!nm) {
        snprintf(buf, sizeof buf, midi_ok ? "No MIDI input devices: plug in a keyboard or pad controller" : "MIDI input off: %s",
                 midi_error());
        text_clip((SDL_Rect){x + 16, y, w - 16, font_h + 2}, x + 16, y, buf, DIM);
        y += font_h + 6;
    }
    return y;
}

/* The binding list in Settings: every pad, with the names on this controller. */
int bindings_section(int x, int y, int w)
{
    char jb[64], kb[32], mb[32], line[180];
    for (int i = 0; i < NPADS; i++) {
        joy_label(binds[i].joy, jb, sizeof jb);
        midi_label(binds[i].midi, mb, sizeof mb);
        snprintf(kb, sizeof kb, "%s", binds[i].key >= 0 ? SDL_GetScancodeName(binds[i].key) : "-");
        snprintf(line, sizeof line, "Pad %d", i + 1);
        SDL_Rect r = {x, y, w, 2 * font_h + 6};
        fill(r, i % 2 ? PANEL : tone(PANEL, 1.1f));
        text(x + 4, y + 3, line, HEAD);
        text_clip((SDL_Rect){x + 52, y + 3, w - 56, font_h + 2}, x + 52, y + 3, jb, TEXT);
        snprintf(line, sizeof line, "key %s   MIDI %s", kb, mb);
        text_clip((SDL_Rect){x + 52, y + 5 + font_h, w - 56, font_h + 2}, x + 52, y + 5 + font_h, line, DIM);
        tip(r, "Pad %d: controller %s, key %s, MIDI %s", i + 1, jb, kb, mb);
        y += 2 * font_h + 6;
    }
    return y;
}

const char *const PAD_PRESETS[PAD_PRESET_COUNT] = {"Drum kit", "Drums + chords", "Chords of the key",
                                                          "Scale notes", "Bass notes", "Beat loops"};

int gn_sel;

static int pads_fill_empty(void)
{
    int smp = 0, filled = 0;
    LOCK();
    for (int i = 0; i < NPADS && smp < P.nsamples; i++)
        if (P.pads[i].sample < 0) {
            while (smp < P.nsamples && (P.samples[smp].pitched || P.samples[smp].removed || P.samples[smp].hidden)) smp++;
            if (smp >= P.nsamples) break;
            P.pads[i].kind = PAD_SAMPLE;
            P.pads[i].note = 0;
            P.pads[i].sample = smp++;
            filled++;
        }
    UNLOCK();
    return filled;
}

static void pads_clear_all(void)
{
    LOCK();
    voices_clear(&P);
    for (int i = 0; i < NPADS; i++) {
        P.pads[i].kind = PAD_SAMPLE;
        P.pads[i].note = 0;
        P.pads[i].sample = -1;
    }
    UNLOCK();
}

int pads_content(int x, int y, int w)
{
    char buf[160], b2[160];
    Uint32 now = SDL_GetTicks();

    /* The page's name is on its dock tab; the two bodies are Play (the pads) and the MIDI input's
     * own instrument. A sub-tab called "Pads" said the page name a second time. */
    static const char *const SUBS[] = {"Play", "Instrument sound"};
    y = subtabs_pop(RI_PADS, x, y, w, SUBS, 2, &pads_sub);
    if (pads_sub == 0) {
    static int preset_layout;
    int compact = w >= 520, bx = x, by = y;
    if (compact) {                              /* one compact toolbar above the grid */
        int rw = 48, qw = 104, lw = 48, fw = 96, cw = 56, gx = 4;
        int presetw = w - (rw + qw + lw + fw + cw + 5 * gx);
        if (presetw < 120) presetw = 120;
        if (button((SDL_Rect){bx, by, rw, 28}, pads_rec ? "● Rec" : "Rec", pads_rec)) rec_toggle();
        if (button((SDL_Rect){bx + rw + gx, by, qw, 28}, rec_quantize ? "Quantize: on" : "Quantize: off", rec_quantize))
            rec_quantize = !rec_quantize;
        int px = bx + rw + gx + qw + gx;
        if (dropdown((SDL_Rect){px, by, presetw, 28}, "Preset: ", PAD_PRESETS, PAD_PRESET_COUNT, &preset_layout, 0))
            load_pad_preset(preset_layout);
        px += presetw + gx;
        if (button((SDL_Rect){px, by, lw, 28}, "Load", 0)) load_pad_preset(preset_layout);
        px += lw + gx;
        if (button((SDL_Rect){px, by, fw, 28}, "Fill", 0)) {
            int filled = pads_fill_empty();
            status(filled ? "Put %d library sounds on the empty pads" : "No empty pads, or the library is empty", filled);
        }
        px += fw + gx;
        if (button((SDL_Rect){px, by, cw, 28}, "Clear", 0)) pads_clear_all();
        tip((SDL_Rect){bx, by, rw, 28}, "Record pad hits and MIDI notes (snap %s)", SNAP_NAMES[snap_i]);
        tip((SDL_Rect){bx + rw + gx, by, qw, 28}, "Quantize recorded notes to the Snap grid");
        tip((SDL_Rect){px - cw - fw - gx, by, fw, 28}, "Fill the empty pads from the library");
        y = by + 34;
    } else {
        if (button((SDL_Rect){bx, by, 70, 28}, pads_rec ? "● Rec" : "Rec", pads_rec)) rec_toggle();
        if (button((SDL_Rect){bx + 76, by, w - 76, 28}, rec_quantize ? "Quantize: on" : "Quantize: off", rec_quantize))
            rec_quantize = !rec_quantize;
        y = by + 32;
        if (dropdown((SDL_Rect){bx, y, w - 54, 28}, "Preset: ", PAD_PRESETS, PAD_PRESET_COUNT, &preset_layout, 0))
            load_pad_preset(preset_layout);
        if (button((SDL_Rect){bx + w - 50, y, 50, 28}, "Load", 0)) load_pad_preset(preset_layout);
        y += 32;
        int hw = (w - 4) / 2;
        if (button((SDL_Rect){bx, y, hw, 28}, "Fill", 0)) {
            int filled = pads_fill_empty();
            status(filled ? "Put %d library sounds on the empty pads" : "No empty pads, or the library is empty", filled);
        }
        if (button((SDL_Rect){bx + hw + 4, y, w - hw - 4, 28}, "Clear", 0)) pads_clear_all();
        y += 32;
    }
    int wide = w >= 700;
    int sidew = wide ? 280 : 0, ggap = 10;
    int gw = wide ? w - sidew - ggap : w;
    int gap = 4, pw = (gw - 3 * gap) / 4;
    int body_top = pads_dock_y + 12;
    int avail = pads_view_h - (y - body_top) - 18;
    int ph = (avail - 3 * gap) / 4;
    if (ph < 32) ph = 32;                    /* all four rows in the default 1280x720 dock */
    if (ph > 76) ph = 76;
    int grid_top = y + 4;
    y = grid_top;
    for (int i = 0; i < NPADS; i++) {
        SDL_Rect r = {x + (i % 4) * (pw + gap), y + (i / 4) * (ph + gap), pw, ph};
        pad_rects[i] = r;
        Pad *pd = &P.pads[i];
        int has = pd->kind == PAD_NOTE || (pd->sample >= 0 && pd->sample < P.nsamples);
        char bl[96];
        bind_label(i, bl, sizeof bl);
        if (pd->kind == PAD_NOTE) {
            char nn[16];
            note_name(pd->note, nn, sizeof nn);
            tip(r, "Pad %d: plays %s on its track's instrument. Input%s%s. Click or press its key to play; right-click to clear",
                i + 1, nn, bl[0] ? ": " : "s: none", bl);
        } else if (has)
            tip(r, "Pad %d: %s. Input%s%s. Click or press its key to play; right-click to copy, paste or clear", i + 1,
                P.samples[pd->sample].name, bl[0] ? ": " : "s: none", bl);
        else
            tip(r, "Pad %d is empty (input%s%s): drag a library sound onto it, or right-click to paste one", i + 1,
                bl[0] ? ": " : "s: none", bl);
        Uint32 age = now - pad_flash[i];
        float glow = pad_flash[i] && age < 250 ? 1.0f - age / 250.0f : 0;
        Col base = has ? wash(TRACK_COL[pd->track % MAX_TRACKS], 0.34f + 0.5f * glow) : tone(PANEL2, 1 + glow);
        if (has && voice_playing(&P, i) && pd->mode == PAD_LOOP) base = wash(TRACK_COL[pd->track % MAX_TRACKS], 0.6f);
        int hov = hit(r) && drag.kind == D_NONE;
        int drop = (drag.kind == D_LIB || drag.kind == D_TH) && hit(r);
        fill(r, hov ? tone(base, 1.2f) : base);
        outline(r, drop ? HEAD : i == pad_sel ? ACCENT : LINE);
        if (i == pad_sel) outline((SDL_Rect){r.x + 1, r.y + 1, r.w - 2, r.h - 2}, ACCENT);
        if (learn_pad == i && (now / 300) % 2) outline((SDL_Rect){r.x + 2, r.y + 2, r.w - 4, r.h - 4}, HEAD);
        const char *kname = binds[i].key >= 0 ? SDL_GetScancodeName(binds[i].key) : "";
        text(r.x + 6, r.y + 2, kname, HEAD);
        snprintf(b2, sizeof b2, "%d", i + 1);
        text(r.x + r.w - 6 - text_w(b2), r.y + 4, b2, DIM);
        if (pd->kind == PAD_NOTE) {
            char nn[16], who[32];
            note_name(pd->note, nn, sizeof nn);
            track_instrument_label(&P.tracks[pd->track < P.ntracks ? pd->track : 0], who, sizeof who);
            snprintf(b2, sizeof b2, "%s · %.12s", nn, who);
        } else snprintf(b2, sizeof b2, "%s", has ? P.samples[pd->sample].name : "empty");
        text_clip((SDL_Rect){r.x + 4, r.y, r.w - 8, r.h}, r.x + 6,
                  r.y + (ph < 52 ? 17 : 8 + font_h), b2, has ? TEXT : DIM);
        bind_label(i, buf, sizeof buf);
        if (ph >= 52)
            text_clip((SDL_Rect){r.x + 4, r.y, r.w - 8, r.h}, r.x + 6, r.y + r.h - font_h - 5, buf, DIM);
        if (hov && lpress) {                /* click: select and play */
            pad_sel = i;
            mouse_pad = i;
            input_event(SRC_MOUSE, i, 110, 1, -1);
            lpress = 0;
        }
        if (hov && rpress) {                /* right-click: copy, paste, clear */
            rpress = 0;
            pad_sel = i;
            cm_open(CM_PAD, i);
        }
    }
    int grid_bottom = y + 4 * (ph + gap) + 8;
    if (wide) {
        x += gw + ggap;
        y = grid_top;
    } else {
        y = grid_bottom;
    }

    /* the selected pad: its name and number are the heading, so the page does not repeat itself */
    Pad *pd = &P.pads[pad_sel];
    if (pd->kind == PAD_NOTE) {
        char nn[16];
        note_name(pd->note, nn, sizeof nn);
        snprintf(pads_heading, sizeof pads_heading, "PAD %d  ·  %s", pad_sel + 1, nn);
    } else if (pd->sample >= 0 && pd->sample < P.nsamples)
        snprintf(pads_heading, sizeof pads_heading, "PAD %d  ·  %.48s", pad_sel + 1, P.samples[pd->sample].name);
    else
        snprintf(pads_heading, sizeof pads_heading, "PAD %d  ·  empty", pad_sel + 1);
    text_clip((SDL_Rect){x, y, w, font_h + 2}, x, y, pads_heading, HEAD);
    y += font_h + 8;
    if (pd->kind == PAD_NOTE) {
        char nn[16], who[64];
        note_name(pd->note, nn, sizeof nn);
        track_instrument_label(&P.tracks[pd->track < P.ntracks ? pd->track : 0], who, sizeof who);
        snprintf(buf, sizeof buf, "%s on %.20s (%s)", nn, P.tracks[pd->track < P.ntracks ? pd->track : 0].name, who);
        text_clip((SDL_Rect){x, y, w, font_h + 2}, x, y, buf, DIM);
        y += font_h + 4;
        if (button((SDL_Rect){x, y, w, 26}, "Use a library sample instead", 0)) {
            LOCK();
            pd->kind = PAD_SAMPLE;
            pd->sample = -1;
            pd->note = 0;
            UNLOCK();
        }
        y += 32;
        int nv = pd->note;
        note_number((SDL_Rect){x, y, 150, 26}, "Note", &nv);
        if (nv != pd->note) {
            LOCK();
            pd->note = nv;
            UNLOCK();
        }
        text(x + 160, y + 6, "plays while held", DIM);
        y += 34;
    } else {
        if (pd->sample < 0) {
            text_clip((SDL_Rect){x, y, w, font_h + 2}, x, y, "(empty: drag a library sound onto a pad)", DIM);
            y += font_h + 8;
        } else y += 8;
        if (button((SDL_Rect){x, y, w, 26}, "Play a note on a track's instrument instead", 0)) {
            LOCK();
            pd->kind = PAD_NOTE;
            pd->sample = -1;
            pd->note = 60;
            UNLOCK();
        }
        y += 32;
        for (int m = 0; m < PAD_MODES; m++)
            if (button((SDL_Rect){x + m * 96, y, 90, 26}, MODE_NAMES[m], pd->mode == m)) {
                LOCK();
                voice_stop(&P, pad_sel, -1);
                pd->mode = m;
                UNLOCK();
            }
        text(x + 3 * 96 + 6, y + 6, pd->mode == PAD_ONESHOT ? "plays to the end" : pd->mode == PAD_HOLD ?
             "plays while held" : "press to start/stop", DIM);
        y += 34;
        static double vol, pitch;
        if (!(drag.kind == D_NUM && drag.num == &vol)) vol = pd->volume;
        if (!(drag.kind == D_NUM && drag.num == &pitch)) pitch = pd->pitch;
        int hw = (w - 8) / 2;
        number((SDL_Rect){x, y, hw, 26}, "Volume", &vol, 0, 1.5, 0.005, "%.2f");
        number((SDL_Rect){x + hw + 8, y, hw, 26}, "Pitch", &pitch, -24, 24, 0.1, "%+.0f st");
        if ((float)vol != pd->volume || (int)lround(pitch) != pd->pitch) {
            LOCK();
            pd->volume = (float)vol;
            pd->pitch = (int)lround(pitch);
            UNLOCK();
        }
        y += 34;
        double *pp = fproxy(&pd->pan);
        char pt[24];
        pan_text((float)*pp, pt, sizeof pt);
        number_text((SDL_Rect){x, y, hw, 26}, "Pan", pp, -1, 1, 0.005, pt);
        fcommit(&pd->pan, pp);
        text(x + hw + 12, y + 6, "uses its track's effects", DIM);
        y += 34;
    }
    track_picker(x, y, "Track", &pd->track);
    if (button((SDL_Rect){x + w - 220, y, 110, 26}, learn_pad == pad_sel ? "Press input..." : "Learn input",
               learn_pad == pad_sel))
        learn_pad = learn_pad == pad_sel ? -1 : pad_sel;
    if (button((SDL_Rect){x + w - 104, y, 104, 26}, "Clear inputs", 0)) {
        LOCK();
        binds[pad_sel] = (Bind){-1, -1, -1};
        UNLOCK();
        binds_changed = 1;
    }
    y += 34;
    char jb[32], mb[32];
    joy_label(binds[pad_sel].joy, jb, sizeof jb);
    midi_label(binds[pad_sel].midi, mb, sizeof mb);
    snprintf(buf, sizeof buf, "Inputs:  key %s   controller %s   MIDI %s",
             binds[pad_sel].key >= 0 ? SDL_GetScancodeName(binds[pad_sel].key) : "-", jb, mb);
    text_clip((SDL_Rect){x, y, w, font_h + 2}, x, y, buf, learn_pad >= 0 ? HEAD : TEXT);
    y += font_h + 4;
    text(x, y, learn_pad >= 0 ? "Press a key, button or MIDI note (Esc cancels)"
                              : "Learn input, then press a key, button or MIDI note", DIM);
    y += font_h + 18;
    if (section_begin(x, &y, w, "CONTROLLER LAYOUT")) {
        y = controller_layout_section(x, y, w);
        section_end(&y);
    }
    } else {
    /* the instrument sound: the sound, not the MIDI input */
    if (section_begin(x, &y, w, "WHAT MIDI PLAYS")) {
    int hw = (w - 8) / 2;
    text(x, y, "The sound MIDI input plays when a note isn't on a pad.", DIM);
    y += font_h + 2;
    text(x, y, "It is a sound, not your keyboard. Pick your keyboard", DIM);
    text(x, y + font_h + 2, "(MIDI input) in Settings > Input.", DIM);
    y += 2 * font_h + 8;
    inst_drop = (SDL_Rect){x, y, w, 30};
    if (hit(inst_drop) && rpress && drag.kind == D_NONE) {
        rpress = 0;
        cm_open(CM_INST, 0);
    }
    int idrop = drag.kind == D_LIB && hit(inst_drop);
    fill(inst_drop, idrop ? PANEL3 : PANEL2);
    outline(inst_drop, idrop ? HEAD : LINE);
    snprintf(buf, sizeof buf, "%s", P.inst_sample >= 0 ? P.samples[P.inst_sample].name : "drop a library sound here");
    text_clip((SDL_Rect){x + 4, y, w - 150, 30}, x + 10, y + (30 - font_h) / 2, buf, P.inst_sample >= 0 ? TEXT : DIM);
    if (button((SDL_Rect){x + w - 140, y + 2, 136, 26}, "Generator sound", 0)) {
        GenParams g = G;
        g.a4 = P.a4;
        if (g.wave >= WAVE_NOISE) g.wave = WAVE_TRIANGLE;
        g.note = P.inst_root;
        if (g.release_ms < 80) g.release_ms = 80;
        int s = sample_generate(&P, &g);
        if (s >= 0) {
            LOCK();
            P.inst_sample = s;
            UNLOCK();
            status("MIDI input plays the generator's %s sound", WAVE_NAMES[g.wave]);
        }
    }
    y += 38;
    note_number((SDL_Rect){x, y, hw, 26}, "Root note", &P.inst_root);
    if (button((SDL_Rect){x + hw + 8, y, hw, 26}, inst_midi ? "MIDI input: on" : "MIDI input: off", inst_midi)) {
        inst_midi = !inst_midi;
        binds_changed = 1;
    }
    y += 34;
    track_picker(x, y, "Track", &P.inst_track);
    if (button((SDL_Rect){x + w - 150, y, 150, 26}, "No MIDI on pads", 0)) {
        LOCK();
        for (int i = 0; i < NPADS; i++) binds[i].midi = -1;
        UNLOCK();
        binds_changed = 1;
        status("MIDI input no longer triggers pads: every key plays the instrument sound");
    }
    y += 34;
    text(x, y, "Pads use MIDI input notes 36-51 (C2-D#3) by default,", DIM);
    text(x, y + font_h + 2, "like most pad controllers. Playing a piano keyboard?", DIM);
    text(x, y + 2 * font_h + 4, "Press No MIDI on pads: every note plays this", DIM);
    text(x, y + 3 * font_h + 6, "instrument sound.", DIM);
    y += 4 * font_h + 14;
    section_end(&y);
    }
    }
    return y;
}

void pads_pane(void)
{
    SDL_Rect pane = {L.pane_x, L.top, L.pane_w, H - L.top - L.status};
    pads_view_h = pane.h;
    pads_dock_y = pane.y;
    pads_dock_x = pane.x;
    pads_dock_w = pane.w;
    fill(pane, PANEL);
    line(pane.x + pane.w - 1, pane.y, pane.x + pane.w - 1, pane.y + pane.h, LINE);
    int inside = hit(pane), saved_press = lpress;
    if (!inside) lpress = 0;
    int max_scroll = pads_content_h - pane.h > 0 ? pads_content_h - pane.h : 0;
    pads_scroll = pads_scroll < 0 ? 0 : pads_scroll > max_scroll ? max_scroll : pads_scroll;
    SDL_RenderSetClipRect(ren, &pane);
    int y0 = pane.y + 12 - pads_scroll;
    int y = pads_content(pane.x + 14, y0, pane.w - 28);
    pads_content_h = y - y0 + 12;
    (void)max_scroll;
    scrollbar(pane, &pads_scroll, pads_content_h);
    SDL_RenderSetClipRect(ren, NULL);
    if (!inside) lpress = saved_press;
}

/* Keys go to the pads while the pane is open, unless Ctrl/Alt is held or a dialog is up. */
int pads_take_key(SDL_Keysym k)
{
    return (pads_open || show_open) && !(k.mod & (KMOD_CTRL | KMOD_ALT | KMOD_GUI)) && !menu_open && !confirm_act &&
           !export_open;
}

/* ---- File menu and the "save changes?" question */

SDL_Rect file_btn, met_btn, snap_rect, bpm_rect, a4_rect, ts_rect, change_flag[MAX_METER];

int met_open;

int menu_item(SDL_Rect r, const char *label, const char *shortcut, int enabled)
{
    int hov = enabled && hit(r);
    if (hov) fill(r, PANEL3);
    text(r.x + 12, r.y + (r.h - font_h) / 2, label, enabled ? TEXT : tone(DIM, 0.7f));
    if (shortcut) text(r.x + r.w - 12 - text_w(shortcut), r.y + (r.h - font_h) / 2, shortcut, DIM);
    if (hov && lpress) {
        lpress = 0;
        return 1;
    }
    return 0;
}

char example_path[16][1024], example_title[16][96];
int nexamples, example_pick;

void examples_scan(void)
{
    nexamples = 0;
    char dir[1100] = "examples";
    char *base = SDL_GetBasePath();
    if (base) {
        snprintf(dir, sizeof dir, "%sexamples", base);
        SDL_free(base);
    }
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d)) && nexamples < 16) {
        size_t n = strlen(e->d_name);
        if (n < 6 || strcmp(e->d_name + n - 5, ".tdaw")) continue;
        snprintf(example_path[nexamples], sizeof example_path[0], "%.900s/%.100s", dir, e->d_name);
        snprintf(example_title[nexamples], sizeof example_title[0], "%.*s", (int)(n - 5), e->d_name);
        FILE *f = fopen(example_path[nexamples], "r");      /* its title line, if it has one */
        char line_[200];
        for (int k = 0; f && k < 4 && fgets(line_, sizeof line_, f); k++)
            if (!strncmp(line_, "title ", 6)) {
                line_[strcspn(line_, "\r\n")] = 0;
                snprintf(example_title[nexamples], sizeof example_title[0], "%.90s", line_ + 6);
            }
        if (f) fclose(f);
        nexamples++;
    }
    closedir(d);
    for (int i = 0; i < nexamples; i++)                        /* in title order */
        for (int j = i + 1; j < nexamples; j++)
            if (strcmp(example_title[j], example_title[i]) < 0) {
                char t[1024];
                memcpy(t, example_path[i], sizeof t);
                memcpy(example_path[i], example_path[j], sizeof t);
                memcpy(example_path[j], t, sizeof t);
                char u[96];
                memcpy(u, example_title[i], sizeof u);
                memcpy(example_title[i], example_title[j], sizeof u);
                memcpy(example_title[j], u, sizeof u);
            }
}

char recent[RECENT_MAX][1024];
int nrecent, recent_read, recent_pick = -1, recent_map_[RECENT_MAX];

const char *recent_file(void)
{
    static char path[1024];
    const char *e = SDL_getenv("TINYDAW_RECENT_FILE");
    if (e && *e) return e;
    if (!path[0]) {
        char dir[900];
        user_dir("config", dir, sizeof dir);
        snprintf(path, sizeof path, "%s/recent.txt", dir);
    }
    return path;
}

void recent_load(void)
{
    recent_read = 1;
    nrecent = 0;
    if (headless && !SDL_getenv("TINYDAW_RECENT_FILE")) return;
    FILE *f = fopen(recent_file(), "r");
    char line_[1100];
    while (f && nrecent < RECENT_MAX && fgets(line_, sizeof line_, f)) {
        line_[strcspn(line_, "\r\n")] = 0;
        if (line_[0]) snprintf(recent[nrecent++], sizeof recent[0], "%.1023s", line_);
    }
    if (f) fclose(f);
}

void recent_add(const char *path)        /* to the front of the list (opened or saved) */
{
    if (!recent_read) recent_load();
    if (!path || !path[0] || (headless && !SDL_getenv("TINYDAW_RECENT_FILE"))) return;
    char keep[1024];
    snprintf(keep, sizeof keep, "%s", path);
    int w = 0;
    for (int i = 0; i < nrecent; i++)
        if (strcmp(recent[i], keep)) memmove(recent[w++], recent[i], sizeof recent[0]);
    nrecent = w < RECENT_MAX - 1 ? w : RECENT_MAX - 1;
    memmove(recent[1], recent[0], (size_t)nrecent * sizeof recent[0]);
    snprintf(recent[0], sizeof recent[0], "%s", keep);
    nrecent++;
    FILE *f = fopen(recent_file(), "w");
    if (!f) return;
    for (int i = 0; i < nrecent; i++) fprintf(f, "%s\n", recent[i]);
    fclose(f);
}

long file_mtime(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 ? (long)st.st_mtime : -1;
}

BrowseItem *bcache;                      /* every project looked at so far, read again when it changes */
int nbcache, capbcache;
int bitems[512], nbitems;                /* the tab's projects, as indexes into bcache */
int browse_open, browse_tab, browse_scroll, browse_content_h, browse_editing = -1;
char browse_q[64], browse_tag[48], browse_tags_buf[128];
SDL_Rect browse_card_r[512], browse_open_r[512], browse_another_r, browse_close_r;

int browse_item(const char *path)        /* the cached look at a project (read now if new or changed) */
{
    long mt = file_mtime(path);
    if (mt < 0) return -1;
    for (int i = 0; i < nbcache; i++)
        if (!strcmp(bcache[i].path, path)) {
            if (bcache[i].mtime != mt) {
                bcache[i].mtime = mt;
                bcache[i].ok = project_peek(path, &bcache[i].info) == 0;
            }
            return bcache[i].ok ? i : -1;
        }
    if (nbcache >= capbcache) {
        int nc = capbcache ? capbcache * 2 : 32;
        BrowseItem *nb = realloc(bcache, sizeof(BrowseItem) * (size_t)nc);
        if (!nb) return -1;
        bcache = nb;
        capbcache = nc;
    }
    BrowseItem *b = &bcache[nbcache];
    snprintf(b->path, sizeof b->path, "%s", path);
    b->mtime = mt;
    b->ok = project_peek(path, &b->info) == 0;
    return b->ok ? nbcache++ : -1;
}

void browse_walk(const char *dir, int depth)   /* every .tdaw in a folder and the ones under it */
{
    DIR *d = opendir(dir);
    struct dirent *e;
    while (d && (e = readdir(d)) && nbitems < 512) {
        if (e->d_name[0] == '.') continue;
        char p[1100];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        size_t n = strlen(e->d_name);
        if (n > 5 && !strcmp(e->d_name + n - 5, ".tdaw")) {
            int i = browse_item(p);
            if (i >= 0) bitems[nbitems++] = i;
        } else if (depth > 0) {
            struct stat st;
            if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) browse_walk(p, depth - 1);
        }
    }
    if (d) closedir(d);
}

int browse_cmp_mtime(const void *a, const void *b)
{
    long x = bcache[*(const int *)a].mtime, y = bcache[*(const int *)b].mtime;
    return x < y ? 1 : x > y ? -1 : 0;
}

void browse_projects_dir(char *buf, size_t n)
{
    const char *e = SDL_getenv("TINYDAW_PROJECTS_DIR");
    if (e && *e) {
        snprintf(buf, n, "%s", e);
        return;
    }
    char m[900];
    user_dir("music", m, sizeof m);
    snprintf(buf, n, "%s/tinydaw", m);
}

void browse_scan(void)
{
    nbitems = 0;
    if (browse_tab == 0) {                       /* recent: in the order they were last used */
        if (!recent_read) recent_load();
        for (int i = 0; i < nrecent && nbitems < 512; i++) {
            int k = browse_item(recent[i]);
            if (k >= 0) bitems[nbitems++] = k;
        }
    } else if (browse_tab == 1) {                /* yours: newest first */
        char d[1000];
        browse_projects_dir(d, sizeof d);
        browse_walk(d, 2);
        qsort(bitems, (size_t)nbitems, sizeof(int), browse_cmp_mtime);
    } else {
        examples_scan();
        for (int i = 0; i < nexamples && nbitems < 512; i++) {
            int k = browse_item(example_path[i]);
            if (k >= 0) bitems[nbitems++] = k;
        }
    }
}

void browse_examples(void)
{
    browse_tab = 2;
    browse_show();
}

void browse_show(void)
{
    if (!recent_read) recent_load();
    browse_open = 1;
    browse_scroll = 0;
    browse_editing = -1;
    if (!nrecent && browse_tab == 0) browse_tab = 1;
    browse_scan();
}

void browse_name(const BrowseItem *b, char *buf, size_t n)   /* its title, or its file name */
{
    if (b->info.title[0]) {
        snprintf(buf, n, "%s", b->info.title);
        return;
    }
    const char *base = path_base(b->path);
    size_t len = strlen(base);
    snprintf(buf, n, "%.*s", (int)(len > 5 ? len - 5 : len), base);
}

int has_tag(const char *tags, const char *tag)   /* comma-separated, any case */
{
    char tmp[128];
    snprintf(tmp, sizeof tmp, "%s", tags);
    for (char *t = strtok(tmp, ","); t; t = strtok(NULL, ",")) {
        while (*t == ' ') t++;
        size_t n = strlen(t);
        while (n && t[n - 1] == ' ') t[--n] = 0;
        if (!strcasecmp(t, tag)) return 1;
    }
    return 0;
}

int browse_matches(const BrowseItem *b)
{
    if (browse_tag[0] && !has_tag(b->info.tags, browse_tag)) return 0;
    if (!browse_q[0]) return 1;
    char name[128], hay[400];
    browse_name(b, name, sizeof name);
    snprintf(hay, sizeof hay, "%.127s %.120s %.127s", name, path_base(b->path), b->info.tags);
    for (char *q = hay; *q; q++) *q = (char)tolower((unsigned char)*q);
    char nd[64];
    snprintf(nd, sizeof nd, "%s", browse_q);
    for (char *q = nd; *q; q++) *q = (char)tolower((unsigned char)*q);
    return strstr(hay, nd) != NULL;
}

void browse_thumb(SDL_Rect r, const ProjectInfo *in)   /* its first 16 bars: sections, then each track's clips */
{
    fill(r, PANEL2);
    double fpb = in->ts_num * 4.0 / (in->ts_den ? in->ts_den : 4) * 60.0 / (in->bpm > 0 ? in->bpm : 120) * in->rate;
    double span = 16 * fpb;
    for (int b = 1; b < 16; b++) {
        int x = r.x + (int)(b * fpb / span * r.w);
        line(x, r.y, x, r.y + r.h - 1, b % 4 ? tone(PANEL2, 1.08f) : tone(PANEL2, 1.25f));
    }
    for (int i = 0; i < in->npsec; i++) {
        int x0 = r.x + (int)(in->sections[i].bar * fpb / span * r.w), x1 = r.x + (int)((in->sections[i].bar + in->sections[i].bars) * fpb / span * r.w);
        if (x0 >= r.x + r.w) continue;
        if (x1 > r.x + r.w) x1 = r.x + r.w;
        fill((SDL_Rect){x0, r.y, x1 - x0 - 1, 4}, sec_col(in->sections[i].name));
    }
    int rows = in->ntracks > 0 ? (in->ntracks < 12 ? in->ntracks : 12) : 1, top = r.y + 6, rh = (r.h - 7) / rows;
    for (int i = 0; i < in->npeek; i++) {
        int t = in->clips[i].track;
        if (t >= rows) continue;
        int x0 = r.x + (int)(in->clips[i].start / span * r.w), x1 = r.x + (int)((in->clips[i].start + in->clips[i].length) / span * r.w);
        if (x0 >= r.x + r.w) continue;
        if (x1 > r.x + r.w) x1 = r.x + r.w;
        if (x1 - x0 < 2) x1 = x0 + 2;
        fill((SDL_Rect){x0, top + t * rh, x1 - x0, rh > 2 ? rh - 1 : 1}, TRACK_COL[t % 16]);
    }
    outline(r, LINE);
}

void browse_when(long mt, char *buf, size_t n)   /* "today 14:02", "yesterday", "3 Nov 2026" */
{
    time_t now = time(NULL), t = (time_t)mt;
    struct tm a = *localtime(&now), b = *localtime(&t);
    if (a.tm_year == b.tm_year && a.tm_yday == b.tm_yday) strftime(buf, n, "today %H:%M", &b);
    else if (a.tm_year == b.tm_year && a.tm_yday - b.tm_yday == 1) snprintf(buf, n, "yesterday");
    else strftime(buf, n, "%d %b %Y", &b);
}

void browse_open_item(int k)
{
    const BrowseItem *b = &bcache[k];
    browse_open = 0;
    if (browse_tab == 2) {                        /* an example: an untitled copy, as the menu does */
        snprintf(act_path, sizeof act_path, "%s", b->path);
        request(ACT_OPEN_EXAMPLE, b->path);
    } else {
        request(ACT_OPEN_PATH, b->path);
    }
}

void browse_tags_commit(int k)
{
    BrowseItem *b = &bcache[k];
    char clean[128];                             /* "a, b ,c" as "a, b, c" */
    int w = 0;
    char tmp[128];
    snprintf(tmp, sizeof tmp, "%s", browse_tags_buf);
    clean[0] = 0;
    for (char *t = strtok(tmp, ","); t; t = strtok(NULL, ",")) {
        while (*t == ' ') t++;
        size_t n = strlen(t);
        while (n && t[n - 1] == ' ') t[--n] = 0;
        if (!n) continue;
        w += snprintf(clean + w, sizeof clean - (size_t)w, w ? ", %s" : "%s", t);
        if (w >= (int)sizeof clean - 1) break;
    }
    char *full = full_path(b->path);
    int open_now = proj_path[0] && full && !strcmp(full, proj_path);
    free(full);
    if (project_set_tags(b->path, clean) != 0) {
        status("Couldn't write the tags into %s", path_base(b->path));
        return;
    }
    if (open_now) snprintf(P.tags, sizeof P.tags, "%s", clean);   /* (and the open copy, so a save keeps them) */
    snprintf(b->info.tags, sizeof b->info.tags, "%s", clean);
    b->mtime = file_mtime(b->path);
    status(clean[0] ? "Tags on %s: %s" : "No tags on %s now", path_base(b->path), clean);
}

void browse_draw(void)
{
    SDL_Rect all = {0, 0, W, H};
    fill(all, BG);
    int x = 20, y = 14, w = W - 40;
    browse_another_r = (SDL_Rect){x, y, 150, 30};       /* the primary action, at the left edge */
    if (button(browse_another_r, "Another file...", 0)) {
        browse_open = 0;
        request(ACT_OPEN, NULL);
    }
    tip(browse_another_r, "Open a project from anywhere with your system's file dialog");
    text(x + 164, y + 6, "PROJECTS", DIM);
    static const char *const TABS[3] = {"Recent", "My projects", "Examples"};
    int tab = browse_tab;
    subtabs(x + 244, y, 420, TABS, 3, &tab);
    if (tab != browse_tab) {
        browse_tab = tab;
        browse_scroll = 0;
        browse_editing = -1;
        browse_tag[0] = 0;
        tf_end(1);
        browse_scan();
    }
    SDL_Rect sq = {x + 678, y, W - 124 - (x + 678), 30};
    if (sq.w > 120) textfield(sq, browse_q, sizeof browse_q, 0, "search by name or tag");
    browse_close_r = (SDL_Rect){x + w - 92, y, 92, 30};    /* Close at the right edge, as other dialogs */
    if (button(browse_close_r, "Close", 0)) browse_open = 0;
    y += 44;

    /* the tags in this tab, to filter by */
    char seen[40][48];
    int nseen = 0, tx = x;
    for (int i = 0; i < nbitems && nseen < 40; i++) {
        char tmp[128];
        snprintf(tmp, sizeof tmp, "%s", bcache[bitems[i]].info.tags);
        for (char *t = strtok(tmp, ","); t && nseen < 40; t = strtok(NULL, ",")) {
            while (*t == ' ') t++;
            size_t n = strlen(t);
            while (n && t[n - 1] == ' ') t[--n] = 0;
            int dup = !n;
            for (int k = 0; k < nseen && !dup; k++) dup = !strcasecmp(seen[k], t);
            if (!dup) snprintf(seen[nseen++], sizeof seen[0], "%.47s", t);
        }
    }
    if (nseen) {
        text(tx, y + 5, "Tags:", DIM);
        tx += text_w("Tags:") + 10;
        for (int k = 0; k < nseen; k++) {
            int cw = text_w(seen[k]) + 16;
            if (tx + cw > x + w) break;
            int on = !strcasecmp(browse_tag, seen[k]);
            if (button((SDL_Rect){tx, y, cw, 24}, seen[k], on)) {
                if (on) browse_tag[0] = 0;
                else snprintf(browse_tag, sizeof browse_tag, "%.47s", seen[k]);
                browse_scroll = 0;
            }
            tx += cw + 6;
        }
        y += 32;
    }

    /* the cards */
    SDL_Rect area = {x, y, w, H - y - 10};
    int cw = 300, ch = 172, gap = 14, cols = (w + gap) / (cw + gap);
    cols = cols < 1 ? 1 : cols;
    cw = (w - (cols - 1) * gap) / cols;
    int shown[512], ns = 0;
    for (int i = 0; i < nbitems; i++)
        if (browse_matches(&bcache[bitems[i]])) shown[ns++] = bitems[i];
    browse_content_h = ((ns + cols - 1) / cols) * (ch + gap);
    int maxs = browse_content_h - area.h > 0 ? browse_content_h - area.h : 0;
    if (hit(area) && wheel_y) {
        browse_scroll -= wheel_y * 60;
        wheel_y = 0;
    }
    browse_scroll = browse_scroll < 0 ? 0 : browse_scroll > maxs ? maxs : browse_scroll;
    if (!ns) {
        const char *why = browse_tab == 0 ? "Nothing opened or saved lately: projects you open or save show up here."
                        : browse_tab == 1 ? "No projects yet in Music/tinydaw: save one (Ctrl+S) and it shows up here."
                                          : "No examples found next to the program.";
        text(x, y + 10, browse_q[0] || browse_tag[0] ? "Nothing matches." : why, DIM);
    }
    SDL_RenderSetClipRect(ren, &area);
    char buf[200], nm[128], when[48];
    char *open_full = proj_path[0] ? full_path(proj_path) : NULL;
    for (int i = 0; i < ns; i++) {
        int k = shown[i];
        const BrowseItem *b = &bcache[k];
        const ProjectInfo *in = &b->info;
        SDL_Rect r = {x + (i % cols) * (cw + gap), y + (i / cols) * (ch + gap) - browse_scroll, cw, ch};
        browse_card_r[i] = r;
        if (r.y + r.h < area.y || r.y > area.y + area.h) continue;
        int hov = hit(r) && hit(area) && browse_editing != k;
        fill(r, hov ? PANEL3 : PANEL);
        outline(r, hov ? ACCENT : LINE);
        browse_thumb((SDL_Rect){r.x + 8, r.y + 8, r.w - 16, 66}, in);
        browse_open_r[i] = (SDL_Rect){r.x + r.w - 62, r.y + 7, 54, 22};
        if (button(browse_open_r[i], "Open", 0)) {
            lpress = 0;
            free(open_full);
            open_full = NULL;
            SDL_RenderSetClipRect(ren, NULL);
            browse_open_item(k);
            return;
        }
        browse_name(b, nm, sizeof nm);
        int is_open = open_full && !strcmp(open_full, b->path);
        int ty = r.y + 82;
        text_clip((SDL_Rect){r.x + 10, ty, r.w - 20, font_h + 2}, r.x + 10, ty, nm, is_open ? ACCENT : HEAD);
        ty += font_h + 6;
        char key[40] = "";
        if (in->has_key && in->key_scale >= 0 && in->key_scale < NSCALES)
            snprintf(key, sizeof key, " · %s %s", pitch_name(in->key_root, key_uses_flats(in->key_root, in->key_scale)),
                     SCALES[in->key_scale].name);
        snprintf(buf, sizeof buf, "%.0f BPM%s · %d:%02d · %d track%s%s", in->bpm, key, (int)in->seconds / 60,
                 (int)in->seconds % 60, in->ntracks, in->ntracks == 1 ? "" : "s", in->nscenes ? " · session" : "");
        text_clip((SDL_Rect){r.x + 10, ty, r.w - 20, font_h + 2}, r.x + 10, ty, buf, TEXT);
        ty += font_h + 5;
        browse_when(b->mtime, when, sizeof when);
        snprintf(buf, sizeof buf, "%s%s", is_open ? "open now · " : "", when);
        text_clip((SDL_Rect){r.x + 10, ty, r.w - 20, font_h + 2}, r.x + 10, ty, buf, DIM);
        ty += font_h + 7;
        SDL_Rect tb = {r.x + r.w - 62, ty - 2, 54, 22};   /* tags, and the button that edits them */
        if (browse_editing == k) {
            SDL_Rect fr = {r.x + 8, ty - 2, r.w - 16, 24};
            textfield(fr, browse_tags_buf, sizeof browse_tags_buf, 0, "tags, with commas");
            if (tf.buf != browse_tags_buf) {      /* Enter or a click away keeps them; Esc leaves them */
                if (strcmp(browse_tags_buf, b->info.tags)) browse_tags_commit(k);
                browse_editing = -1;
            }
            continue;
        }
        int cx = r.x + 10;
        if (in->tags[0]) {
            char tmp[128];
            snprintf(tmp, sizeof tmp, "%s", in->tags);
            for (char *t = strtok(tmp, ","); t; t = strtok(NULL, ",")) {
                while (*t == ' ') t++;
                int tw2 = text_w(t) + 12;
                if (cx + tw2 > tb.x - 4) break;
                fill((SDL_Rect){cx, ty - 1, tw2, font_h + 4}, wash(ACCENT, 0.35f));
                text(cx + 6, ty + 1, t, TEXT);
                cx += tw2 + 4;
            }
        } else if (browse_tab != 2) {
            text(cx, ty + 1, "no tags", tone(DIM, 0.8f));
        }
        if (browse_tab != 2) {                    /* (the examples' tags stay as they come) */
            if (button(tb, "Tags", 0)) {
                browse_editing = k;
                snprintf(browse_tags_buf, sizeof browse_tags_buf, "%s", in->tags);
                tf_end(1);
                tf.buf = browse_tags_buf;
                tf.cap = sizeof browse_tags_buf;
                tf.path = 0;
                tf.caret = (size_t)-1;
                tf_drawn = 1;
                tf.r = (SDL_Rect){r.x + 8, ty - 2, r.w - 16, 24};
                snprintf(tf.orig, sizeof tf.orig, "%s", browse_tags_buf);
                SDL_StartTextInput();
            }
            tip(tb, "Words to find it by, with commas between them (they're kept in the project file)");
        }
        if (hov && lpress) {
            lpress = 0;
            free(open_full);
            open_full = NULL;
            SDL_RenderSetClipRect(ren, NULL);
            browse_open_item(k);
            return;
        }
        if (hov) tip(r, "%s: click to open it%s", b->path, browse_tab == 2 ? " (as an untitled copy)" : "");
    }
    free(open_full);
    SDL_RenderSetClipRect(ren, NULL);
    lpress = rpress = 0;                         /* nothing under the browser takes clicks */
}

void recent_menu(SDL_Rect anchor)        /* the newest few, as a drop-down */
{
    if (!recent_read) recent_load();
    int n = 0;
    for (int i = 0; i < nrecent && n < 10; i++)
        if (file_mtime(recent[i]) >= 0) {
            recent_map_[n] = i;
            snprintf(dd.items[n++], sizeof dd.items[0], "%.46s", path_base(recent[i]));
        }
    if (!n) {
        status("Nothing opened or saved lately");
        return;
    }
    dd.open = 1;
    dd_pop = -1;                                    /* the File menu is the main window's */
    dd.sel = &recent_pick;
    recent_pick = -1;
    dd.n = n;
    dd.anchor = anchor;
}

void examples_menu(SDL_Rect anchor)   /* the list of examples, as a drop-down */
{
    examples_scan();
    if (!nexamples) {
        status("No examples found: they belong in an examples folder next to the program");
        return;
    }
    dd.open = 1;
    dd_pop = -1;                                    /* the File menu is the main window's */
    dd.sel = &example_pick;
    example_pick = -1;
    dd.n = nexamples;
    for (int i = 0; i < nexamples; i++) snprintf(dd.items[i], sizeof dd.items[i], "%.46s", example_title[i]);
    dd.anchor = anchor;
}

int menu_nlabels;                /* the menu's items, for the self-test */
char menu_labels[64][64];
int menu_bottom;                    /* the y under the last row (Quit), for the self-test */

enum { FM_PROJECT, FM_CREATE, FM_SONG, FM_WINDOWS };
enum {
    M_NEW, M_BROWSE, M_RECENT, M_OPENFILE, M_SAVE, M_SAVEAS, M_RECOVER, M_EXAMPLES,
    M_DRAW, M_ROLL, M_RANDOM, M_RANDOMGUI,
    M_SLICE, M_FOLLOW, M_MIDIIN, M_MIDIOUT, M_EXPORT,
    M_CONSOLE, M_PLUGINS, M_SHOW, M_SETTINGS, M_WS_COMPOSE, M_WS_MIX, M_WS_SOUND, M_WS_LIVE, M_QUIT,
    M_LOCK, M_RESET, M_PANEL0
};

void file_menu(void)
{
    static const struct { const char *label, *keys; int act; int heading; } ITEMS[] = {
        /* Kept short on purpose: what the top bar and the rail already offer (the piano roll, Plugins,
         * Settings, the mixing console) is not repeated here, and Open... holds recent projects and examples. */
        {"PROJECT", NULL, -1, 1},
        {"New", "Ctrl+N", M_NEW, 0},
        {"Open a project or example...", "Ctrl+O", M_BROWSE, 0},
        {"Open a file from disk...", NULL, M_OPENFILE, 0},
        {"Save", "Ctrl+S", M_SAVE, 0},
        {"Save As...", "Ctrl+Shift+S", M_SAVEAS, 0},
        {"Recover unsaved work", NULL, M_RECOVER, 0},
        {"CREATE", NULL, -1, 1},
        {"Draw your music...", "F6", M_DRAW, 0},
        {"Random song...", NULL, M_RANDOM, 0},
        {"Random songs window...", NULL, M_RANDOMGUI, 0},
        {"SONG", NULL, -1, 1},
        {"Slice clips at the playhead", "S", M_SLICE, 0},
        {"Follow the playhead", "Shift+F", M_FOLLOW, 0},
        {"Import a MIDI file...", NULL, M_MIDIIN, 0},
        {"Export MIDI...", NULL, M_MIDIOUT, 0},
        {"Export...", "Ctrl+E", M_EXPORT, 0},
        {"VIEW", NULL, -1, 1},
        {"Full-screen show", "F11", M_SHOW, 0},
        {"PANELS", NULL, -1, 1},
        {"Create", NULL, M_PANEL0 + RI_SOUNDS, 0},
        {"Mixer", NULL, M_PANEL0 + RI_MIXER, 0},
        {"Drums", NULL, M_PANEL0 + RI_DRUMS, 0},
        {"Plugins", NULL, M_PANEL0 + RI_PLUGINS, 0},
        {"Pads", NULL, M_PANEL0 + RI_PADS, 0},
        {"Theory", NULL, M_PANEL0 + RI_THEORY, 0},
        {"Visual", NULL, M_PANEL0 + RI_VISUAL, 0},
        {"Synth", NULL, M_PANEL0 + RI_SYNTH, 0},
        {"Settings", NULL, M_PANEL0 + RI_SETTINGS, 0},
        {"Inspector", NULL, M_PANEL0 + RI_INSPECTOR, 0},
        {"LAYOUT", NULL, -1, 1},
        {"Workspace: Compose", "Ctrl+Alt+1", M_WS_COMPOSE, 0},
        {"Workspace: Mix", "Ctrl+Alt+2", M_WS_MIX, 0},
        {"Workspace: Sound design", "Ctrl+Alt+3", M_WS_SOUND, 0},
        {"Workspace: Live", "Ctrl+Alt+4", M_WS_LIVE, 0},
        {"Lock layout", "Ctrl+Shift+L", M_LOCK, 0},
        {"Reset layout", NULL, M_RESET, 0},
        {"Quit", "Ctrl+Q", M_QUIT, 0},
    };
    int recover = autosave_exists();            /* offered only when there is something to recover */
    int n = sizeof ITEMS / sizeof *ITEMS, heads = 0, rows = 0;
    int ws_cur = wsp_check_current();       /* a hand edit clears the tick before it is drawn */
    menu_nlabels = 0;
    for (int i = 0; i < n; i++) heads += ITEMS[i].heading, rows += !ITEMS[i].heading && (ITEMS[i].act != M_RECOVER || recover);
    int w = 336, mh = 20, ih, my = file_btn.y + file_btn.h + 2;
    int room = H - my - 6 - (font_h + 14) - 8 - heads * mh;   /* the room the items have */
    /* A short window can't hold every row: the Panels section goes (the rail has the same pages)
     * and the headings tighten, so Quit is always on screen. */
    int tight = rows * 17 > room;
    if (tight) {
        rows -= RI_COUNT, heads--, mh = 14;
        room = H - my - 6 - (font_h + 14) - 8 - heads * mh;
    }
    ih = rows ? room / rows : 24;
    if (ih > 28) ih = 28;
    if (ih < 17) ih = 17;
    int hgt = rows * ih + heads * mh;
    SDL_Rect m = {file_btn.x, my, w, hgt + font_h + 14};
    fill(m, PANEL);
    outline(m, LINE);
    int y = m.y + 5, act = -1;
    SDL_Rect anchor = {m.x + m.w - 4, m.y + 4, 4, 4};
    for (int i = 0; i < n; i++) {
        if (ITEMS[i].act == M_RECOVER && !recover) continue;
        if (tight && ((ITEMS[i].act >= M_PANEL0 && ITEMS[i].act < M_PANEL0 + RI_COUNT) ||
                      !strcmp(ITEMS[i].label, "PANELS"))) continue;
        if (ITEMS[i].heading) {
            line(m.x + 10, y + mh / 2, m.x + w - 10, y + mh / 2, LINE);
            if (ITEMS[i].label[0]) fill((SDL_Rect){m.x + 10, y, text_w(ITEMS[i].label) + 8, mh}, PANEL);
            text(m.x + 14, y + (mh - font_h) / 2, ITEMS[i].label, DIM);
            y += mh;
            continue;
        }
        char ticked[128];
        const char *label = ITEMS[i].label;
        if (ITEMS[i].act >= M_PANEL0 && ITEMS[i].act < M_PANEL0 + RI_COUNT && panel_shown(ITEMS[i].act - M_PANEL0)) {
            snprintf(ticked, sizeof ticked, "\xE2\x9C\x93 %s", ITEMS[i].label);   /* a tick */
            label = ticked;
        }
        if (ITEMS[i].act >= M_WS_COMPOSE && ITEMS[i].act <= M_WS_LIVE && ws_cur == ITEMS[i].act - M_WS_COMPOSE) {
            snprintf(ticked, sizeof ticked, "\xE2\x9C\x93 %s", ITEMS[i].label);   /* a tick */
            label = ticked;
        }
        if (menu_nlabels < 64) snprintf(menu_labels[menu_nlabels++], sizeof menu_labels[0], "%.63s", label);
        if (menu_item((SDL_Rect){m.x + 1, y, w - 2, ih}, label, ITEMS[i].keys, 1)) {
            act = ITEMS[i].act;
            anchor = (SDL_Rect){m.x + m.w - 4, y, 4, 4};
        }
        y += ih;
    }
    menu_bottom = y;
    line(m.x + 10, y + 4, m.x + w - 10, y + 4, LINE);
    text(m.x + 14, y + 8, "tinydaw " TINYDAW_VERSION, DIM);
    if (act >= 0 || lpress || rpress) menu_open = 0;   /* any click closes it */
    lpress = rpress = 0;
    switch (act) {
    case M_NEW: request(ACT_NEW, NULL); break;
    case M_BROWSE: browse_show(); break;
    case M_RECENT: recent_menu((SDL_Rect){m.x + m.w - 4, anchor.y, 4, 4}); break;
    case M_OPENFILE: request(ACT_OPEN, NULL); break;
    case M_EXAMPLES: examples_menu((SDL_Rect){m.x + m.w - 4, anchor.y, 4, 4}); break;
    case M_SAVE: save_project(0); break;
    case M_SAVEAS: save_project(1); break;
    case M_RECOVER: request(ACT_RECOVER, NULL); break;
    case M_DRAW: canvas_open(); break;
    case M_ROLL: roll_toggle(); break;
    case M_RANDOM: random_song(); break;
    case M_RANDOMGUI: random_gui_window(); break;
    case M_SLICE: slice_at_playhead(); break;
    case M_FOLLOW:
        follow_playhead = !follow_playhead;
        status(follow_playhead ? "Following the playhead" : "The view stays where you put it (Shift+F follows again)");
        break;
    case M_MIDIIN: midi_file_dialog(0); break;
    case M_MIDIOUT: midi_file_dialog(1); break;
    case M_EXPORT: open_export(); break;
    case M_CONSOLE: mixwin_open(); break;
    case M_PLUGINS: show_panel(RI_PLUGINS); break;
    case M_SHOW: show_toggle(); break;
    case M_SETTINGS: if (!settings_open) open_panel(RI_SETTINGS); break;
    case M_WS_COMPOSE: wsp_apply(WSP_COMPOSE); break;
    case M_WS_MIX: wsp_apply(WSP_MIX); break;
    case M_WS_SOUND: wsp_apply(WSP_SOUND); break;
    case M_WS_LIVE: wsp_apply(WSP_LIVE); break;
    case M_QUIT: request(ACT_QUIT, NULL); break;
    case M_LOCK:
        ws_locked(!ws_is_locked());
        settings_save();
        status(ws_is_locked() ? "Layout locked: the docks stay as they are" : "Layout unlocked");
        break;
    case M_RESET:
        ws_reset();
        settings_save();
        status("The Compose layout is back");
        break;
    default:
        if (act >= M_PANEL0 && act < M_PANEL0 + RI_COUNT) open_panel(act - M_PANEL0);
        break;
    }
}

/* the change in force at frame f (index into P.changes), or -1 for the song's start */
int change_at(long f)
{
    int bar = (int)floor(meter_bars(&P, f) + 1e-9), k = -1;
    for (int i = 0; i < P.nchanges; i++)
        if (P.changes[i].bar <= bar) k = i;
    return k;
}

/* A change at the playhead's bar, starting with what's in force there. Returns its index. */
int change_add_here(void)
{
    int bar = (int)floor(meter_bars(&P, P.playhead) + 1e-9);
    if (bar < 1) {
        status("Bar 1's tempo and time signature are the song's own: set them with BPM and the box beside it");
        return -1;
    }
    for (int i = 0; i < P.nchanges; i++)
        if (P.changes[i].bar == bar) {
            status("Bar %d already has a change: BPM and the time signature box edit it", bar + 1);
            return i;
        }
    if (P.nchanges >= MAX_METER) {
        status("That's as many changes as a song can have (%d)", MAX_METER);
        return -1;
    }
    double bpm;
    int num, den;
    meter_at(&P, P.playhead, &bpm, &num, &den, NULL, NULL, NULL);
    int k = P.nchanges;
    while (k > 0 && P.changes[k - 1].bar > bar) k--;
    tempo_capture();
    LOCK();
    memmove(&P.changes[k + 1], &P.changes[k], (size_t)(P.nchanges - k) * sizeof(MeterChange));
    P.changes[k] = (MeterChange){bar, bpm, num, den};
    P.nchanges++;
    P.playhead = meter_bar_frame(&P, bar);
    UNLOCK();
    tempo_request();
    status("A change at bar %d: set its tempo with BPM and its time signature in the box beside it", bar + 1);
    return k;
}

void change_remove(int k)
{
    if (k < 0 || k >= P.nchanges) return;
    int bar = P.changes[k].bar;
    tempo_capture();
    LOCK();
    memmove(&P.changes[k], &P.changes[k + 1], (size_t)(P.nchanges - k - 1) * sizeof(MeterChange));
    P.nchanges--;
    UNLOCK();
    tempo_request();
    status("Removed the change at bar %d", bar + 1);
}

double se_map(const SongEdit *e, double x, int *gone)
{
    double len = e->b - e->a;
    *gone = 0;
    switch (e->mode) {
    case SE_MOVE:
        if (e->t <= e->a) {
            if (x >= e->a && x < e->b) return x - (e->a - e->t);
            if (x >= e->t && x < e->a) return x + len;
        } else {
            if (x >= e->a && x < e->b) return x + (e->t - e->b);
            if (x >= e->b && x < e->t) return x - len;
        }
        return x;
    case SE_COPY: return x >= e->b ? x + len : x;
    default:
        if (x >= e->a && x < e->b) *gone = 1;
        return x >= e->b ? x - len : x;
    }
}

void se_split_at(long f)            /* clips crossing frame f become two */
{
    int n = P.nclips;
    for (int c = 0; c < n && P.nclips < MAX_CLIPS; c++) {
        Clip *cl = &P.clips[c];
        if (cl->start >= f || cl->start + cl->length <= f) continue;
        long cut = f - cl->start;
        Clip r = *cl;
        r.start = f;
        r.offset = cl->offset + cut;
        r.length = cl->length - cut;
        r.fade_in = 0;
        if (r.fade_out > r.length) r.fade_out = 0;
        cl->length = cut;
        cl->fade_out = 0;
        if (cl->fade_in > cl->length) cl->fade_in = 0;
        P.clips[P.nclips] = r;
        csel[P.nclips] = 0;
        P.nclips++;
    }
}

/* where a frame is, as a whole bar and how far into it (0..1) */
void se_where(long f, int *bar, double *into)
{
    double x = meter_bars(&P, f);
    int b = (int)floor(x + 1e-9);
    long b0 = meter_bar_frame(&P, b), b1 = meter_bar_frame(&P, b + 1);
    *bar = b;
    *into = b1 > b0 ? (double)(f - b0) / (b1 - b0) : 0;
}

long se_frame(int bar, double into)
{
    long b0 = meter_bar_frame(&P, bar), b1 = meter_bar_frame(&P, bar + 1);
    return b0 + (long)llround(into * (b1 - b0));
}

void song_edit(SongEdit e)
{
    if (e.b <= e.a) return;
    int len = e.b - e.a;
    LOCK();
    /* 1. the tempo and time signature written out where the edit's edges are, so each part keeps its own */
    MeterChange m[MAX_METER + 8];
    int nm = 0;
    m[nm++] = (MeterChange){0, P.bpm, P.ts_num, P.ts_den};
    for (int i = 0; i < P.nchanges; i++) m[nm++] = P.changes[i];
    int edges[3] = {e.a, e.b, e.mode == SE_MOVE ? e.t : 0};
    for (int k = 0; k < 3; k++) {
        int bar = edges[k], have = 0;
        if (bar <= 0) continue;
        for (int i = 0; i < nm; i++) have |= m[i].bar == bar;
        if (have || nm >= MAX_METER + 8) continue;
        double bpm;
        int num, den;
        meter_at(&P, meter_bar_frame(&P, bar), &bpm, &num, &den, NULL, NULL, NULL);
        m[nm++] = (MeterChange){bar, bpm, num, den};
    }
    /* 2. clips split at the edges, then where everything is, in bars */
    se_split_at(meter_bar_frame(&P, e.a));
    se_split_at(meter_bar_frame(&P, e.b));
    if (e.mode == SE_MOVE) se_split_at(meter_bar_frame(&P, e.t));
    int *cb = malloc(sizeof(int) * (size_t)(P.nclips + 1)), *ab = malloc(sizeof(int) * (size_t)(P.nautos + 1));
    double *ci = malloc(sizeof(double) * (size_t)(P.nclips + 1)), *ai = malloc(sizeof(double) * (size_t)(P.nautos + 1));
    if (!cb || !ab || !ci || !ai) {
        UNLOCK();
        free(cb), free(ab), free(ci), free(ai);
        status("Out of memory");
        return;
    }
    for (int c = 0; c < P.nclips; c++) se_where(P.clips[c].start, &cb[c], &ci[c]);
    for (int i = 0; i < P.nautos; i++) se_where(P.autos[i].at, &ab[i], &ai[i]);
    /* chords split at the edges too, and where each starts, in bars; and the key written out at the
     * edges, like the tempo, so each part keeps its own */
    for (int k = 0; k < 3; k++)
        if (k < 2 || e.mode == SE_MOVE) chord_split(&P, meter_beats(&P, meter_bar_frame(&P, edges[k] > 0 ? edges[k] : 0)));
    static int chb[MAX_CHORDS];
    static double chi[MAX_CHORDS];
    for (int i = 0; i < P.nchords; i++) se_where(meter_beats_frame(&P, P.chords[i].at), &chb[i], &chi[i]);
    KeyChange km[MAX_KEYS + 4];
    int nkm = 0;
    km[nkm++] = (KeyChange){0, P.key_root, P.key_scale};
    for (int i = 0; i < P.nkeys; i++) km[nkm++] = P.keys[i];
    for (int k = 0; k < 3; k++) {
        int bar = edges[k], have = 0;
        if (bar <= 0 || (k == 2 && e.mode != SE_MOVE)) continue;
        for (int i = 0; i < nkm; i++) have |= km[i].bar == bar;
        if (have || nkm >= MAX_KEYS + 4) continue;
        KeyChange kc = {bar, 0, 0};
        key_at_bar(&P, bar, &kc.root, &kc.scale);
        km[nkm++] = kc;
    }
    /* 3. the tempo map, remapped */
    MeterChange nmap[2 * (MAX_METER + 8)];
    int nn = 0, gone;
    for (int i = 0; i < nm; i++) {
        double nb = se_map(&e, m[i].bar, &gone);
        if (!gone) nmap[nn++] = (MeterChange){(int)nb, m[i].bpm, m[i].num, m[i].den};
        if (e.mode == SE_COPY && m[i].bar >= e.a && m[i].bar < e.b) nmap[nn++] = (MeterChange){m[i].bar + len, m[i].bpm, m[i].num, m[i].den};
    }
    for (int i = 1; i < nn; i++)                 /* in bar order */
        for (int j = i; j > 0 && nmap[j - 1].bar > nmap[j].bar; j--) {
            MeterChange t = nmap[j];
            nmap[j] = nmap[j - 1];
            nmap[j - 1] = t;
        }
    if (nn && nmap[0].bar == 0) {
        P.bpm = nmap[0].bpm;
        P.ts_num = nmap[0].num;
        P.ts_den = nmap[0].den;
    }
    P.nchanges = 0;
    double pb = P.bpm;
    int pn = P.ts_num, pd = P.ts_den;
    for (int i = 0; i < nn; i++) {               /* only real changes, once a bar */
        if (nmap[i].bar <= 0 || (i + 1 < nn && nmap[i + 1].bar == nmap[i].bar)) continue;
        if (nmap[i].bpm == pb && nmap[i].num == pn && nmap[i].den == pd) continue;
        if (P.nchanges >= MAX_METER) break;
        P.changes[P.nchanges++] = nmap[i];
        pb = nmap[i].bpm;
        pn = nmap[i].num;
        pd = nmap[i].den;
    }
    /* 4. clips and automation to their new places */
    int n0 = P.nclips, w = 0;
    for (int c = 0; c < n0; c++) {
        Clip cl = P.clips[c];
        if (e.mode == SE_COPY && cb[c] >= e.a && cb[c] < e.b && P.nclips < MAX_CLIPS) {   /* the copy */
            Clip cp = cl;
            cp.start = se_frame(cb[c] + len, ci[c]);
            P.clips[P.nclips] = cp;
            csel[P.nclips] = 0;
            cb[P.nclips] = -1;
            P.nclips++;
        }
        double nb = se_map(&e, cb[c], &gone);
        if (gone) continue;
        cl.start = se_frame((int)nb, ci[c]);
        P.clips[w] = cl;
        csel[w] = 0;
        w++;
    }
    for (int c = n0; c < P.nclips; c++) {       /* the copies, after what was kept */
        P.clips[w] = P.clips[c];
        csel[w] = 0;
        w++;
    }
    P.nclips = w;
    int na0 = P.nautos, wa = 0;
    static AutoPoint extra[MAX_AUTO];
    int nx = 0;
    for (int i = 0; i < na0; i++) {
        AutoPoint ap = P.autos[i];
        if (e.mode == SE_COPY && ab[i] >= e.a && ab[i] < e.b && nx < MAX_AUTO) {
            extra[nx] = ap;
            extra[nx++].at = se_frame(ab[i] + len, ai[i]);
        }
        double nb = se_map(&e, ab[i], &gone);
        if (gone) continue;
        ap.at = se_frame((int)nb, ai[i]);
        P.autos[wa++] = ap;
    }
    for (int i = 0; i < nx && wa < MAX_AUTO; i++) P.autos[wa++] = extra[i];
    P.nautos = wa;
    auto_sort(&P);
    /* 5. sections */
    int ws = 0, ns0 = P.nsections;
    Section copy = {0};
    int has_copy = 0;
    for (int i = 0; i < ns0; i++) {
        Section sc = P.sections[i];
        if (e.mode == SE_COPY && sc.bar == e.a && sc.bars == len) {
            copy = sc;
            copy.bar = e.b;
            has_copy = 1;
        }
        double nb = se_map(&e, sc.bar, &gone);
        if (gone) continue;
        sc.bar = (int)nb;
        P.sections[ws++] = sc;
    }
    P.nsections = ws;
    if (has_copy && P.nsections < MAX_SECTIONS) P.sections[P.nsections++] = copy;
    for (int i = 1; i < P.nsections; i++)
        for (int j = i; j > 0 && P.sections[j - 1].bar > P.sections[j].bar; j--) {
            Section t = P.sections[j];
            P.sections[j] = P.sections[j - 1];
            P.sections[j - 1] = t;
        }
    /* 6. chords, by bar and how far into it, under the new tempo map */
    {
        static SongChord out[MAX_CHORDS];
        int no = 0;
        for (int i = 0; i < P.nchords; i++) {
            SongChord c = P.chords[i];
            if (e.mode == SE_COPY && chb[i] >= e.a && chb[i] < e.b && no < MAX_CHORDS) {
                SongChord cp = c;
                cp.at = meter_beats(&P, se_frame(chb[i] + len, chi[i]));
                out[no++] = cp;
            }
            double nb = se_map(&e, chb[i], &gone);
            if (gone || no >= MAX_CHORDS) continue;
            c.at = meter_beats(&P, se_frame((int)nb, chi[i]));
            out[no++] = c;
        }
        memcpy(P.chords, out, (size_t)no * sizeof(SongChord));
        P.nchords = no;
        chords_sort(&P);
        for (int i = 0; i + 1 < P.nchords; i++)   /* rounding never makes two overlap */
            if (P.chords[i].at + P.chords[i].len > P.chords[i + 1].at) P.chords[i].len = P.chords[i + 1].at - P.chords[i].at;
        for (int i = P.nchords - 1; i >= 0; i--)
            if (P.chords[i].len <= 1e-6) chord_remove(&P, i);
    }
    /* 7. the key map, remapped like the tempo map */
    {
        KeyChange nk[2 * (MAX_KEYS + 4)];
        int nn2 = 0;
        for (int i = 0; i < nkm; i++) {
            double nb = se_map(&e, km[i].bar, &gone);
            if (!gone) nk[nn2++] = (KeyChange){(int)nb, km[i].root, km[i].scale};
            if (e.mode == SE_COPY && km[i].bar >= e.a && km[i].bar < e.b) nk[nn2++] = (KeyChange){km[i].bar + len, km[i].root, km[i].scale};
        }
        for (int i = 1; i < nn2; i++)
            for (int j = i; j > 0 && nk[j - 1].bar > nk[j].bar; j--) {
                KeyChange t = nk[j];
                nk[j] = nk[j - 1];
                nk[j - 1] = t;
            }
        int r0 = P.key_root, s0 = P.key_scale;
        for (int i = 0; i < nn2 && nk[i].bar == 0; i++) r0 = nk[i].root, s0 = nk[i].scale;
        P.key_root = r0;
        P.key_scale = s0;
        P.nkeys = 0;
        int pr = r0, ps = s0;
        for (int i = 0; i < nn2; i++) {           /* only real changes, once a bar */
            if (nk[i].bar <= 0 || (i + 1 < nn2 && nk[i + 1].bar == nk[i].bar)) continue;
            if (nk[i].root == pr && nk[i].scale == ps) continue;
            if (P.nkeys >= MAX_KEYS) break;
            P.keys[P.nkeys++] = nk[i];
            pr = nk[i].root;
            ps = nk[i].scale;
        }
    }
    UNLOCK();
    selected = -1;
    free(cb);
    free(ab);
    free(ci);
    free(ai);
}

/* The metronome's options and the tempo, under the arrow next to Click. */
void metronome_menu(void)
{
    int w = 380, h = 404 + 44 + 34 + (P.nchanges ? 30 : 0);
    SDL_Rect m = {met_btn.x + met_btn.w - w, met_btn.y + met_btn.h + 2, w, h};
    if (m.x < 4) m.x = 4;
    fill(m, PANEL);
    outline(m, LINE);
    int x = m.x + 14, y = m.y + 12, iw = w - 28, changed = 0;
    char buf[64];
    text(x, y, "METRONOME", DIM);
    y += font_h + 8;
    if (button((SDL_Rect){x, y, 110, 28}, MET.on ? "Click: on" : "Click: off", MET.on)) MET.on = !MET.on, changed = 1;
    double vol = MET.volume;
    number((SDL_Rect){x + 118, y, iw - 118, 28}, "Volume", &vol, 0, 1.5, 0.005, "%.2f");
    if ((float)vol != MET.volume) MET.volume = (float)vol, changed = 1;
    y += 36;
    text(x, y + 7, "Sound", DIM);
    int bw = (iw - 80 - 8) / 3;
    for (int i = 0; i < CLICK_SOUNDS; i++)
        if (button((SDL_Rect){x + 80 + i * (bw + 4), y, bw, 28}, CLICK_NAMES[i], MET.sound == i)) {
            MET.sound = i;
            metronome_prepare();
            changed = 1;
        }
    y += 34;
    text(x, y + 7, "Ticks", DIM);
    static const char *const SUBN[] = {"Beats", "8ths", "16ths"};
    static const int SUBV[] = {1, 2, 4};
    for (int i = 0; i < 3; i++)
        if (button((SDL_Rect){x + 80 + i * (bw + 4), y, bw, 28}, SUBN[i], MET.sub == SUBV[i])) MET.sub = SUBV[i], changed = 1;
    y += 34;
    if (button((SDL_Rect){x, y, iw, 28}, MET.accent ? "Louder first beat of each bar: on" : "Louder first beat of each bar: off",
               MET.accent))
        MET.accent = !MET.accent, changed = 1;
    y += 34;
    text(x, y + 7, "Count-in", DIM);
    static const char *const CIN[] = {"Off", "1 bar", "2 bars"};
    for (int i = 0; i < 3; i++)
        if (button((SDL_Rect){x + 80 + i * (bw + 4), y, bw, 28}, CIN[i], MET.countin == i)) MET.countin = i, changed = 1;
    y += 34;
    if (button((SDL_Rect){x + 80, y, iw - 80, 28}, MET.countin_rec_only ? "Only when recording (Rec)" : "Every time play starts",
               0))
        MET.countin_rec_only = !MET.countin_rec_only, changed = 1;
    y += 42;
    text(x, y, "TEMPO", DIM);
    y += font_h + 8;
    double tempo_before = P.bpm;
    number((SDL_Rect){x, y, 120, 28}, "BPM", &P.bpm, 40, 300, 0.25, "%.1f");
    static const char *const TB[] = {"-1", "+1", "/2", "x2"};
    for (int i = 0; i < 4; i++)
        if (button((SDL_Rect){x + 128 + i * 46, y, 42, 28}, TB[i], 0)) {
            double v = i == 0 ? P.bpm - 1 : i == 1 ? P.bpm + 1 : i == 2 ? P.bpm / 2 : P.bpm * 2;
            P.bpm = v < 40 ? 40 : v > 300 ? 300 : round(v * 4) / 4;
        }
    tempo_touch(tempo_before);
    y += 36;
    if (button((SDL_Rect){x, y, 150, 28}, "Tap tempo (T)", 0)) tap_tempo();
    {
        double bpm;
        long bl;
        meter_at(&P, P.playhead, &bpm, NULL, NULL, NULL, NULL, &bl);
        snprintf(buf, sizeof buf, "beat %.0f ms, bar %.2f s", 60000.0 / bpm, (double)bl / SR);
    }
    text_clip((SDL_Rect){x + 158, y, iw - 158, 28}, x + 158, y + 7, buf, DIM);
    y += 34;
    text(x, y + 7, "Tuning", DIM);                  /* A4: the pitch new sounds are made at */
    a4_rect = (SDL_Rect){x + 80, y, iw - 80, 28};
    number(a4_rect, "A4", &P.a4, 415, 466, 0.05, "%.1f Hz");
    tip(a4_rect, "A4 tuning, 415-466 Hz: new sounds use it (e.g. 432)");
    y += 34;
    {                                               /* tempo and time signature changes */
        int here = change_at(P.playhead), at_bar = here >= 0 && P.changes[here].bar ==
                                                   (int)floor(meter_bars(&P, P.playhead) + 1e-9);
        if (button((SDL_Rect){x, y, 220, 28}, "+ Change tempo / time here", 0)) change_add_here();
        if (button2((SDL_Rect){x + 226, y, iw - 226, 28}, "Remove it", 0, at_bar)) change_remove(here);
        y += 34;
        if (P.nchanges) {
            snprintf(buf, sizeof buf, "%d change%s: they show above the bar numbers", P.nchanges, P.nchanges == 1 ? "" : "s");
            text(x, y + 4, buf, DIM);
            y += 30;
        }
    }
    text(x, y + 2, "M toggles the click. BPM and the box beside it edit", DIM);
    text(x, y + font_h + 4, "the part of the song the playhead is in.", DIM);
    if (changed) settings_save();
    if ((lpress || rpress) && !hit(m) && !hit(met_btn)) met_open = 0;   /* a click outside closes it */
    if (hit(m)) lpress = rpress = 0;
}

int sf_picker_track = -1;
static char sf_picker_path[1024];
static SfPreset sf_presets[128];
static int sf_npresets, sf_ppick;

static void sf_assign(int track, const char *path, int kind, int bank, int prog)
{
    if (track < 0 || track >= P.ntracks) return;
    char err[240];
    int ok = sf_track_set(&P, track, path, kind, bank, prog, err, sizeof err) == 0;
    if (ok) {
        const SfInstrument *s = (const SfInstrument *)P.tracks[track].sf;
        if (s && s->unsupported)
            status("%s plays %s: %s (%d opcodes not supported)", P.tracks[track].name, kind == 2 ? "SFZ" : "SF2",
                   sf_name(s), s->unsupported);
        else
            status("%s plays %s: %s", P.tracks[track].name, kind == 2 ? "SFZ" : "SF2", s ? sf_name(s) : path);
        history_check();
    } else status("%s: %s (the setting is kept; it will load when the file returns)", P.tracks[track].name, err);
}

void sf_path_chosen(int track, const char *path)
{
    if (track < 0 || track >= P.ntracks || !path) return;
    size_t n = strlen(path);
    int sfz = n > 4 && !strcasecmp(path + n - 4, ".sfz");
    if (sfz) { sf_assign(track, path, 2, 0, 0); return; }
    char err[240];
    int np = sf2_presets(path, sf_presets, 128, err, sizeof err);
    if (np <= 0) { status("Cannot read that SoundFont: %s", err); return; }
    sf_picker_track = track;
    snprintf(sf_picker_path, sizeof sf_picker_path, "%s", path);
    sf_npresets = np;
    sf_ppick = 0;
}

void sf_picker_dialog(void)
{
    if (sf_picker_track < 0 || sf_picker_track >= P.ntracks) { sf_picker_track = -1; return; }
    fill((SDL_Rect){0, 0, W, H}, alpha(DARK, 170));
    int w = 600, h = 190, n = sf_npresets;
    SDL_Rect d = {(W - w) / 2, (H - h) / 2, w, h};
    fill(d, PANEL); outline(d, LINE);
    char title[160];
    snprintf(title, sizeof title, "\"%.60s\" SoundFont preset", P.tracks[sf_picker_track].name);
    text(d.x + 20, d.y + 18, title, TEXT);
    static char labels[128][96];
    static const char *ptrs[128];
    for (int i = 0; i < n; i++) {
        snprintf(labels[i], sizeof labels[i], "Bank %d  Program %d  %.63s", sf_presets[i].bank, sf_presets[i].program,
                 sf_presets[i].name);
        ptrs[i] = labels[i];
    }
    if (n > 0) dropdown((SDL_Rect){d.x + 20, d.y + 46, w - 40, 30}, "Preset: ", ptrs, n, &sf_ppick, 0);
    if (button((SDL_Rect){d.x + 20, d.y + h - 50, 120, 32}, "Cancel", 0)) sf_picker_track = -1;
    if (button((SDL_Rect){d.x + w - 150, d.y + h - 50, 130, 32}, "Use", 0) && n > 0) {
        int t = sf_picker_track;
        sf_picker_track = -1;
        sf_assign(t, sf_picker_path, 1, sf_presets[sf_ppick].bank, sf_presets[sf_ppick].program);
    }
}

static void tuning_install(const Tuning *t, const char *msg)
{
    LOCK();
    P.tuning = *t;
    UNLOCK();
    tuning_set_current(P.tuning.kind ? &P.tuning : NULL, P.key_root);
    status("%s", msg);
}

void tuning_choose_builtin(int which)
{
    Tuning t;
    tuning_builtin(&t, which);
    if (which == 0) tuning_equal(&t);
    char msg[160];
    snprintf(msg, sizeof msg, "Tuning: %s (%d notes per octave)", t.name, t.n);
    tuning_install(&t, msg);
}

void tuning_path_chosen(int kbm, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { status("Cannot open %s", path); return; }
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    if (n < 1 || n > (long)TUNING_TEXT) { fclose(f); status("That tuning file is too large"); return; }
    char *text = malloc((size_t)n + 1);
    if (!text) { fclose(f); return; }
    size_t got = fread(text, 1, (size_t)n, f);
    fclose(f);
    text[got] = 0;
    Tuning t = P.tuning;
    if (kbm) {
        char err[160];
        if (t.kind == 0) tuning_equal(&t);
        if (tuning_parse_kbm(text, &t, err, sizeof err) < 0) { status("Keyboard mapping: %s", err); free(text); return; }
        tuning_install(&t, "Loaded the Scala keyboard mapping");
    } else {
        Tuning u;
        char err[160];
        if (tuning_parse_scl(text, &u, err, sizeof err) < 0) { status("Scala scale: %s", err); free(text); return; }
        tuning_install(&u, "Loaded the Scala scale");
    }
    free(text);
}

int track_rec_first(const Track *t) { return t && t->rec_first > 0 ? t->rec_first : 1; }
int track_rec_channels(const Track *t) { return t && t->rec_ch == 1 ? 1 : 2; }

const char *track_rec_label(const Track *t, char *buf, size_t n)
{
    int f = track_rec_first(t), ch = track_rec_channels(t);
    if (ch == 2) snprintf(buf, n, "Inputs %d+%d", f, f + 1);
    else snprintf(buf, n, "Input %d", f);
    return buf;
}

void track_rec_set(int track, int first, int ch)
{
    if (track < 0 || track >= P.ntracks) return;
    first = first < 1 ? 1 : first > MAX_CAPTURE_CH ? MAX_CAPTURE_CH : first;
    ch = ch == 1 ? 1 : 2;
    if (ch == 2 && first >= MAX_CAPTURE_CH) first = MAX_CAPTURE_CH - 1;
    LOCK();
    P.tracks[track].rec_first = first;
    P.tracks[track].rec_ch = ch;
    UNLOCK();
    char b[48];
    status("%s records from %s", P.tracks[track].name, track_rec_label(&P.tracks[track], b, sizeof b));
    history_check();
}

int rec_picker_track = -1;
static int rec_picker_choice, rec_choices, rec_choice_first[MAX_CAPTURE_CH * 2], rec_choice_ch[MAX_CAPTURE_CH * 2];
static char rec_choice_label[MAX_CAPTURE_CH * 2][48];

static void rec_choices_build(const Track *t)
{
    int n = 0, f = track_rec_first(t), c = track_rec_channels(t);
    int lim = cap_dev ? cap_channels : MAX_CAPTURE_CH;
    if (lim < 2) lim = 2;
    if (lim > MAX_CAPTURE_CH) lim = MAX_CAPTURE_CH;
    rec_choices = 0;
    for (int i = 1; i <= lim && n < MAX_CAPTURE_CH * 2; i++) {
        snprintf(rec_choice_label[n], sizeof rec_choice_label[n], "Input %d", i);
        rec_choice_first[n] = i; rec_choice_ch[n] = 1;
        if (i == f && c == 1) rec_picker_choice = n;
        n++;
    }
    for (int i = 1; i + 1 <= lim && n < MAX_CAPTURE_CH * 2; i += 2) {
        snprintf(rec_choice_label[n], sizeof rec_choice_label[n], "Inputs %d+%d", i, i + 1);
        rec_choice_first[n] = i; rec_choice_ch[n] = 2;
        if (i == f && c == 2) rec_picker_choice = n;
        n++;
    }
    rec_choices = n;
}

void track_rec_picker(int track)
{
    if (track < 0 || track >= P.ntracks) return;
    rec_picker_track = track;
    rec_picker_choice = 0;
    rec_choices_build(&P.tracks[track]);
}

void track_rec_dialog(void)
{
    if (rec_picker_track < 0 || rec_picker_track >= P.ntracks) { rec_picker_track = -1; return; }
    fill((SDL_Rect){0, 0, W, H}, alpha(DARK, 170));
    int w = 500, h = 180;
    SDL_Rect d = {(W - w) / 2, (H - h) / 2, w, h};
    fill(d, PANEL); outline(d, LINE);
    char title[160], b[48];
    snprintf(title, sizeof title, "\"%.60s\" records from", P.tracks[rec_picker_track].name);
    text(d.x + 20, d.y + 18, title, TEXT);
    static const char *ptrs[MAX_CAPTURE_CH * 2];
    for (int i = 0; i < rec_choices; i++) ptrs[i] = rec_choice_label[i];
    int pick = rec_picker_choice;
    if (rec_choices) dropdown((SDL_Rect){d.x + 20, d.y + 48, w - 40, 30}, "", ptrs, rec_choices, &pick, 0);
    rec_picker_choice = pick;
    wrapped(d.x + 20, d.y + 86, w - 40, "Each armed track records its own take; two tracks may share an input.", DIM);
    char cur[96]; snprintf(cur, sizeof cur, "Now: %s", track_rec_label(&P.tracks[rec_picker_track], b, sizeof b));
    text(d.x + 20, d.y + 106, cur, DIM);
    if (button((SDL_Rect){d.x + 20, d.y + h - 48, 120, 30}, "Cancel", 0)) rec_picker_track = -1;
    if (button((SDL_Rect){d.x + w - 140, d.y + h - 48, 120, 30}, "Use", 0) && rec_choices) {
        int t = rec_picker_track;
        rec_picker_track = -1;
        track_rec_set(t, rec_choice_first[pick], rec_choice_ch[pick]);
    }
}

int midi_picker_track = -1;
static int midi_picker_port, midi_picker_ch = 1;

void track_midi_picker(int track)
{
    if (track < 0 || track >= P.ntracks) return;
    midi_picker_track = track;
    midi_picker_port = 0;
    midi_picker_ch = P.tracks[track].midi_ch ? P.tracks[track].midi_ch : 1;
    if (P.tracks[track].midi_out[0]) {
        char names[64][64];
        int n = midi_out_ports(names, 64);
        for (int i = 0; i < n; i++) if (!strcmp(names[i], P.tracks[track].midi_out)) midi_picker_port = i + 1;
    }
}

void track_midi_dialog(void)
{
    if (midi_picker_track < 0 || midi_picker_track >= P.ntracks) { midi_picker_track = -1; return; }
    fill((SDL_Rect){0, 0, W, H}, alpha(DARK, 170));
    int w = 560, h = 230;
    SDL_Rect d = {(W - w) / 2, (H - h) / 2, w, h};
    fill(d, PANEL);
    outline(d, LINE);
    char names[64][64], labels[65][64];
    static const char *ptrs[65];
    int n = midi_out_ports(names, 64);
    labels[0][0] = 0;
    snprintf(labels[0], sizeof labels[0], "Off (no MIDI out)");
    for (int i = 0; i < n; i++) snprintf(labels[i + 1], sizeof labels[i + 1], "%.63s", names[i]);
    for (int i = 0; i <= n; i++) ptrs[i] = labels[i];
    int pick = midi_picker_port;
    if (pick < 0 || pick > n) pick = 0;
    char title[160];
    snprintf(title, sizeof title, "\"%.60s\" sends MIDI to", P.tracks[midi_picker_track].name);
    text(d.x + 20, d.y + 18, title, TEXT);
    dropdown((SDL_Rect){d.x + 20, d.y + 44, w - 40, 28}, "Port: ", ptrs, n + 1, &pick, 0);
    midi_picker_port = pick;
    static const char *const CH[16] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12", "13", "14", "15", "16"};
    int ch = midi_picker_ch - 1;
    dropdown((SDL_Rect){d.x + 20, d.y + 82, 120, 28}, "Channel: ", CH, 16, &ch, 0);
    midi_picker_ch = ch + 1;
    wrapped(d.x + 154, d.y + 86, w - 174, n ? "Ports are live: a missing port is simply not listed."
            : "No MIDI outputs found. Install a port (or snd-virmidi) and reopen.", DIM);
    int by = d.y + h - 50;
    if (button((SDL_Rect){d.x + 20, by, 120, 32}, "Cancel", 0)) midi_picker_track = -1;
    if (button((SDL_Rect){d.x + w - 150, by, 130, 32}, "Use", 0)) {
        Track *t = &P.tracks[midi_picker_track];
        midi_out_all_notes_off();
        LOCK();
        snprintf(t->midi_out, sizeof t->midi_out, "%s", pick > 0 ? names[pick - 1] : "");
        t->midi_ch = midi_picker_ch;
        UNLOCK();
        status(pick > 0 ? "%s sends MIDI to %s, channel %d" : "%s no longer sends MIDI out",
               t->name, pick > 0 ? t->midi_out : "", midi_picker_ch);
        midi_picker_track = -1;
        history_check();
    }
}

void track_delete_dialog(void)
{
    if (track_delete_pending < 0 || track_delete_pending >= P.ntracks) {
        track_delete_pending = -1;
        return;
    }
    fill((SDL_Rect){0, 0, W, H}, alpha(DARK, 170));
    int w = 520, h = 150;
    SDL_Rect d = {(W - w) / 2, (H - h) / 2, w, h};
    fill(d, PANEL);
    outline(d, LINE);
    char buf[256];
    snprintf(buf, sizeof buf, "Delete \"%s\" and its clips?", P.tracks[track_delete_pending].name);
    text(d.x + 20, d.y + 20, buf, TEXT);
    text(d.x + 20, d.y + 24 + font_h + 6, "Ctrl+Z brings the track and its clips back.", DIM);
    int by = d.y + h - 50;
    if (button((SDL_Rect){d.x + 20, by, 120, 32}, "Cancel", 0)) track_delete_pending = -1;
    if (button((SDL_Rect){d.x + w - 150, by, 130, 32}, "Delete", 0)) {
        int t = track_delete_pending;
        char gone[32];
        snprintf(gone, sizeof gone, "%s", P.tracks[t].name);
        track_delete_pending = -1;
        project_delete_track(&P, t);
        history_check();
        status("Deleted \"%s\" and its clips: Ctrl+Z brings it back", gone);
    }
}

void confirm_dialog(void)
{
    fill((SDL_Rect){0, 0, W, H}, alpha(DARK, 170));
    int w = 520, h = 150;
    SDL_Rect d = {(W - w) / 2, (H - h) / 2, w, h};
    fill(d, PANEL);
    outline(d, LINE);
    char buf[1200];
    snprintf(buf, sizeof buf, "Save changes to %s?", proj_path[0] ? base_name(proj_path) : "this project");
    text(d.x + 20, d.y + 20, buf, TEXT);
    const char *what = confirm_act == ACT_QUIT ? "quit" : confirm_act == ACT_NEW ? "start a new project"
                     : "open another project";
    snprintf(buf, sizeof buf, "Your changes will be lost if you %s without saving.", what);
    text(d.x + 20, d.y + 24 + font_h + 6, buf, DIM);
    int by = d.y + h - 50;
    int act = confirm_act;
    if (button((SDL_Rect){d.x + 20, by, 120, 32}, "Don't save", 0)) {
        if (act == ACT_QUIT) remove(autosave_file());   /* you chose to throw it away */
        run_action(act);
    }
    if (button((SDL_Rect){d.x + w - 250, by, 110, 32}, "Cancel", 0)) confirm_act = ACT_NONE;
    if (button((SDL_Rect){d.x + w - 130, by, 110, 32}, "Save", 1)) {
        confirm_act = ACT_NONE;
        if (proj_path[0]) {
            if (save_to(proj_path) == 0) run_action(act);
        } else {
            after_save_act = act;
            file_dialog(1);
        }
    }
}

void waiting_overlay(const char *msg)
{
    fill((SDL_Rect){0, 0, W, H}, alpha(DARK, 150));
    SDL_Rect r = {(W - 360) / 2, (H - 60) / 2, 360, 60};
    fill(r, PANEL);
    outline(r, ACCENT);
    text_center(r, msg, TEXT);
}

void clip_variant(int ci, int semis, int reverse)
{
    if (ci == ED_LIB) clip_variant_c(&ed_lib, semis, reverse);
    else if (ci >= 0 && ci < P.nclips) clip_variant_c(&P.clips[ci], semis, reverse);
}

void clip_variant_c(Clip *c, int semis, int reverse)
{
    const Sample *old = &P.samples[c->sample];
    int old_rev = old->pitched ? old->reversed : 0;
    int base = sample_base(&P, c->sample);
    int ns = sample_variant(&P, base, semis, reverse);    /* made outside the lock: can take a moment */
    if (ns < 0) {
        status("Library is full");
        return;
    }
    if (ns == c->sample) return;
    if (c->pattern > 0) {                       /* a note clip: its notes play the shifted sound */
        LOCK();
        c->sample = ns;
        UNLOCK();
        return;
    }
    double ratio = (double)P.samples[ns].frames / old->frames;
    long nf = P.samples[ns].frames;
    long off = llround(c->offset * ratio), len = llround(c->length * ratio);
    if (!old_rev != !reverse) off = nf - off - len;         /* the same stretch of sound, mirrored */
    if (off < 0) off = 0;
    if (off > nf - 1) off = nf - 1;
    if (off + len > nf) len = nf - off;
    if (len < 1) len = 1;
    LOCK();
    c->sample = ns;
    c->offset = off;
    c->length = len;
    c->fade_in = llround(c->fade_in * ratio);
    c->fade_out = llround(c->fade_out * ratio);
    if (c->fade_in + c->fade_out > len) c->fade_in = c->fade_out = 0;
    UNLOCK();
}

int clip_semis(const Clip *c) { return P.samples[c->sample].pitched ? P.samples[c->sample].semis : 0; }

int clip_rev(const Clip *c) { return P.samples[c->sample].pitched ? P.samples[c->sample].reversed : 0; }

int track_has_fx(const Track *t)
{
    return t->filter || t->drive > 0 || t->eq[0] || t->eq[1] || t->eq[2] || t->delay_send > 0 ||
           t->reverb_send > 0 || t->duck > 0 || t->pan != 0;
}

/* ---- the Mixer pane */

int mixer_scroll, mixer_content_h;

/* Collapsible sections: every heading is a button that folds its controls away, and what is folded
 * stays folded for the run (not saved with the song). Panels draw a heading and its body with
 *     if (section_begin(x, &y, w, "TITLE")) { ...controls...; section_end(&y); }
 * so a folded one costs only its heading. */
typedef struct { char title[64]; int collapsed; SDL_Rect r; } T_sec;
static T_sec secs[96];
static int nsecs;

static T_sec *sec_find(const char *title, int add)
{
    for (int i = 0; i < nsecs; i++)
        if (!strcmp(secs[i].title, title)) return &secs[i];
    if (!add || nsecs >= (int)(sizeof secs / sizeof *secs)) return NULL;
    T_sec *s = &secs[nsecs++];
    memset(s, 0, sizeof *s);
    snprintf(s->title, sizeof s->title, "%s", title);
    return s;
}

int section_begin(int x, int *y, int w, const char *title)
{
    T_sec *s = sec_find(title, 1);
    int yy = *y, open = !s || !s->collapsed;
    SDL_Rect hd = {x, yy, w, font_h + 8};
    int hov = hit(hd) && drag.kind == D_NONE;
    line(x, yy + font_h / 2, x + w, yy + font_h / 2, hov ? ACCENT : LINE);
    int tw = text_w(title) + 12;
    fill((SDL_Rect){x, yy, tw, font_h + 2}, PANEL);
    text(x, yy, title, hov ? TEXT : DIM);
    int cx = x + w - 9, cy = yy + font_h / 2;     /* the fold marker: down open, right folded */
    if (open) {
        for (int i = 0; i < 4; i++) line(cx - 4 + i, cy - 2 + i, cx + 4 - i, cy - 2 + i, hov ? TEXT : DIM);
    } else {
        for (int i = 0; i < 4; i++) line(cx - 2 + i, cy - 4 + i, cx - 2 + i, cy + 4 - i, hov ? TEXT : DIM);
    }
    if (s) s->r = hd;
    if (hov && lpress) {
        lpress = 0;
        if (s) s->collapsed = !s->collapsed;
        open = s && !s->collapsed;
    }
    *y = yy + font_h + 10;
    return open;
}

void section_end(int *y) { *y += 10; }

int section_collapsed(const char *title)
{
    T_sec *s = sec_find(title, 0);
    return s ? s->collapsed : 0;
}

void section_set(const char *title, int collapsed)
{
    T_sec *s = sec_find(title, 1);
    if (s) s->collapsed = collapsed != 0;
}

SDL_Rect section_rect(const char *title)
{
    T_sec *s = sec_find(title, 0);
    return s ? s->r : (SDL_Rect){0, 0, 0, 0};
}

/* ---- Mixer > Clips > Pitch bend: a curve drawn over the selected clip(s), for any kind of clip */

SDL_Rect cb_box;                         /* where the curve is drawn (for the self-test) */

double cb_last = -1;                     /* the last point of a stroke, seconds from the origin */

/* The selected clip's own curve, ready to change: made if it has none, copied if other clips share it
 * (so editing one copy leaves the others), and given to every selected clip. */
Bend *cb_edit(void)
{
    if (selected < 0 || selected >= P.nclips) return NULL;
    Clip *c = &P.clips[selected];
    int shared = 0;
    for (int i = 0; i < P.nclips && c->bend; i++) shared |= i != selected && !csel[i] && P.clips[i].bend == c->bend;
    if (!c->bend || shared || !bend_find(&P, c->bend)) {
        const Bend *old = bend_find_c(&P, c->bend);
        Bend copy;
        int had = old != NULL;
        if (had) copy = *old;
        int id = bend_new(&P);
        if (!id) {
            status("Too many pitch curves in this song (%d)", MAX_BENDS);
            return NULL;
        }
        Bend *b = bend_find(&P, id);
        if (had) {
            copy.id = id;
            *b = copy;
        }
        LOCK();
        for (int i = 0; i < P.nclips; i++)
            if (i == selected || csel[i]) P.clips[i].bend = id;
        UNLOCK();
    } else {
        for (int i = 0; i < P.nclips; i++)
            if (csel[i]) P.clips[i].bend = c->bend;
    }
    return bend_find(&P, P.clips[selected].bend);
}

void cb_erase(Bend *b, double a, double z)
{
    if (a > z) {
        double t = a;
        a = z;
        z = t;
    }
    int w = 0;
    for (int i = 0; i < b->n; i++)
        if (b->at[i] < a || b->at[i] > z) {
            b->at[w] = b->at[i];
            b->semis[w++] = b->semis[i];
        }
    b->n = w;
}

void cb_put(Bend *b, double at, double semis)
{
    if (b->n >= BEND_POINTS || at < 0) return;
    int k = b->n;
    while (k > 0 && b->at[k - 1] > at) k--;
    memmove(&b->at[k + 1], &b->at[k], (size_t)(b->n - k) * sizeof(float));
    memmove(&b->semis[k + 1], &b->semis[k], (size_t)(b->n - k) * sizeof(float));
    b->at[k] = (float)at;
    b->semis[k] = (float)(semis < -24 ? -24 : semis > 24 ? 24 : semis);
    b->n++;
}

void cb_preset(int kind)
{
    if (kind == CBP_FLAT) {                      /* straight again: the clip lets go of its curve */
        LOCK();
        for (int i = 0; i < P.nclips; i++)
            if (i == selected || csel[i]) P.clips[i].bend = 0;
        UNLOCK();
        status("No pitch bend: the clip plays straight");
        return;
    }
    Bend *b = cb_edit();
    if (!b) return;
    const Clip *c = &P.clips[selected];
    double a = (double)c->offset / SR, z = (double)(c->offset + c->length) / SR;   /* the clip, in curve time */
    b->n = 0;
    if ((kind == CBP_SCOOP || kind == CBP_FALL) && c->pattern > 0) {   /* a note clip: each note */
        for (int i = 0; i < P.nnotes && b->n < BEND_POINTS - 3; i++) {
            const Note *nt = &P.notes[i];
            if (nt->pattern != c->pattern) continue;
            double s0 = (double)nt->start / SR, e0 = (double)(nt->start + nt->length) / SR;
            if (e0 < a || s0 > z) continue;
            int later = 0;                       /* a note straight after: no fall-off into it */
            for (int k = 0; k < P.nnotes && !later; k++)
                later = P.notes[k].pattern == c->pattern && P.notes[k].start > nt->start &&
                        (double)P.notes[k].start / SR - e0 < 0.1;
            if (kind == CBP_SCOOP) {
                double d = fmin(0.12, (e0 - s0) / 3);
                cb_erase(b, s0 - 0.002, s0 + d);
                cb_put(b, s0 - 0.001, 0);
                cb_put(b, s0, -1.5);
                cb_put(b, s0 + d, 0);
            } else if (!later) {
                double d = fmin(0.3, (e0 - s0) / 2);
                cb_erase(b, e0 - d, e0 + 0.002);
                cb_put(b, e0 - d, 0);
                cb_put(b, e0 - 0.001, -4);
                cb_put(b, e0 + 0.001, 0);
            }
        }
    } else if (kind == CBP_SCOOP) {             /* anything else: the clip's start, or its end */
        cb_put(b, a, -1.5);
        cb_put(b, a + fmin(0.12, (z - a) / 3), 0);
    } else if (kind == CBP_FALL) {
        cb_put(b, z - fmin(0.35, (z - a) / 2), 0);
        cb_put(b, z, -4);
    } else if (kind == CBP_VIB) {               /* 5.5 a second, a third of a semitone either way, easing in */
        double t = a, half = 1 / 11.0;
        int k = 0;
        cb_put(b, a, 0);
        for (t = a + 0.3; t < z && b->n < BEND_POINTS; t += half, k++) {
            double depth = 0.35 * fmin(1, (t - a - 0.3) / 0.5 + 0.2);
            cb_put(b, t, k % 2 ? -depth : depth);
        }
    } else if (kind == CBP_RISE || kind == CBP_DIVE) {
        cb_put(b, a, 0);
        cb_put(b, z, kind == CBP_RISE ? 12 : -12);
    }
    static const char *const SAY[CBP_COUNT] = {"", "Scooped up into", "Falling off at the end of", "Vibrato on",
                                               "Rising an octave over", "Diving an octave over"};
    status("%s %s. Draw over the curve to change it; Space to hear it", SAY[kind],
           c->pattern > 0 && (kind == CBP_SCOOP || kind == CBP_FALL) ? "each note" : "the clip");
}

int clip_bend_editor(int x, int y, int w)
{
    if (selected < 0 || selected >= P.nclips) return y;
    const Clip *c = &P.clips[selected];
    const Bend *b = bend_find_c(&P, c->bend);
    double a = (double)c->offset / SR, z = (double)(c->offset + c->length) / SR;
    if (z - a < 1e-3) z = a + 1e-3;
    int range = 12;
    for (int i = 0; b && i < b->n; i++)
        while (fabsf(b->semis[i]) > range && range < 24) range += 12;
    SDL_Rect r = {x, y, w, 120};
    cb_box = r;
    fill(r, PANEL2);
#define CX(t) (r.x + (int)(((t) - a) / (z - a) * r.w))
#define CY(st) (r.y + r.h / 2 - (int)((st) / (double)range * (r.h / 2 - 4)))
    for (int st = -range; st <= range; st++)     /* semitones; octaves stronger */
        if (st % 12 == 0 || range == 12)
            line(r.x, CY(st), r.x + r.w - 1, CY(st), st == 0 ? tone(PANEL2, 1.7f) : st % 12 == 0 ? tone(PANEL2, 1.4f) : tone(PANEL2, 1.12f));
    if (c->pattern > 0)                          /* a note clip: where its notes start */
        for (int i = 0; i < P.nnotes; i++)
            if (P.notes[i].pattern == c->pattern) {
                double s0 = (double)P.notes[i].start / SR, e0 = (double)(P.notes[i].start + P.notes[i].length) / SR;
                if (e0 < a || s0 > z) continue;
                int x0 = CX(s0 > a ? s0 : a), x1 = CX(e0 < z ? e0 : z);
                fill((SDL_Rect){x0, r.y + r.h - 5, x1 - x0 > 1 ? x1 - x0 - 1 : 1, 3}, tone(PANEL3, 1.4f));
            }
    int px0 = -1, py0 = 0;
    for (int px = 0; px < r.w; px++) {           /* the curve */
        double t = a + (z - a) * px / r.w;
        int yy = CY(b ? bend_at(b, t) : 0);
        yy = yy < r.y ? r.y : yy > r.y + r.h - 1 ? r.y + r.h - 1 : yy;
        if (px0 >= 0) {
            line(r.x + px0, py0, r.x + px, yy, ACCENT);
            line(r.x + px0, py0 + 1, r.x + px, yy + 1, ACCENT);
        }
        px0 = px;
        py0 = yy;
    }
    for (int i = 0; b && i < b->n; i++) {
        int bx = CX(b->at[i]), by = CY(b->semis[i]);
        if (bx >= r.x && bx < r.x + r.w) fill((SDL_Rect){bx - 2, by - 2, 5, 5}, HEAD);
    }
    char lab[16];
    snprintf(lab, sizeof lab, "+%d", range);
    text(r.x + 4, r.y + 2, lab, DIM);
    snprintf(lab, sizeof lab, "-%d", range);
    text(r.x + 4, r.y + r.h - font_h - 4, lab, DIM);
    outline(r, LINE);
    tip(r, "Draw the pitch over the clip, +/-%d semitones (Shift: whole semitones). Right-click rubs out a bend, "
           "Ctrl+drag rubs out along the way. Works on audio, note and drum clips", range);
    if (hit(r) && drag.kind == D_NONE && rpress) {
        rpress = 0;
        Bend *e = c->bend ? cb_edit() : NULL;
        double t = a + (z - a) * (mx - r.x) / r.w;
        if (e) cb_erase(e, t - (z - a) / 40, t + (z - a) / 40);
    }
    if (hit(r) && drag.kind == D_NONE && lpress) {
        if (cb_edit()) {
            drag = (typeof(drag)){.kind = (mods & KMOD_CTRL) ? D_CBENDX : D_CBEND, .sx = mx, .sy = my};
            cb_last = -1;
        }
        lpress = 0;
    }
    if ((drag.kind == D_CBEND || drag.kind == D_CBENDX) && ldown) {
        Bend *e = bend_find(&P, P.clips[selected].bend);
        double t = a + (z - a) * (mx - r.x) / r.w;
        t = t < a ? a : t > z ? z : t;
        double from = cb_last < 0 ? t : cb_last;
        if (e && drag.kind == D_CBENDX) {
            cb_erase(e, from - 0.01, t + 0.01);
        } else if (e) {
            double st = (double)(r.y + r.h / 2 - my) / (r.h / 2 - 4) * range;
            st = (mods & KMOD_SHIFT) ? round(st) : round(st * 20) / 20;
            if (t > from) cb_erase(e, from + 1e-6, t);   /* what the stroke passed over */
            else if (t < from) cb_erase(e, t, from - 1e-6);
            else cb_erase(e, t, t);
            if (e->n >= BEND_POINTS) status("A curve can have %d points", BEND_POINTS);
            cb_put(e, t, st);
        }
        cb_last = t;
    }
#undef CX
#undef CY
    y += r.h + 8;
    static const char *const PRE[CBP_COUNT] = {"Flat", "Scoops", "Fall-offs", "Vibrato", "Rise", "Dive"};
    static const char *const PTIP[CBP_COUNT] = {
        "No bend: the clip plays straight", "Up into each note from below (a note clip), or into the clip",
        "Dropping away at the end of each phrase (a note clip), or of the clip", "A gentle vibrato that eases in",
        "Up an octave over the clip", "Down an octave over the clip"};
    int bw = (w - 2 * 4) / 3;
    for (int i = 0; i < CBP_COUNT; i++) {
        SDL_Rect bb = {x + (i % 3) * (bw + 4), y + (i / 3) * 30, i % 3 == 2 ? w - 2 * (bw + 4) : bw, 26};
        tip(bb, "%s", PTIP[i]);
        if (button(bb, PRE[i], 0)) cb_preset(i);
    }
    y += 64;
    b = bend_find_c(&P, P.clips[selected].bend);
    if (!c->pattern) {                           /* audio: how the bend is made */
        int keep = b ? b->keep_time : 1;
        text(x, y + 6, "Audio", DIM);
        int hw2 = (w - 70 - 4) / 2;
        SDL_Rect k1 = {x + 70, y, hw2, 26}, k2 = {x + 70 + hw2 + 4, y, hw2, 26};
        tip(k1, "The pitch moves and the clip stays in time (made by pitch-shifting, rendered when you let go)");
        tip(k2, "Like a tape or turntable: bending up also runs faster, bending down slower");
        int pick = -1;
        if (button(k1, "Keep timing", keep)) pick = 1;
        if (button(k2, "Tape", !keep)) pick = 0;
        if (pick >= 0 && pick != keep) {
            Bend *e = cb_edit();
            if (e) {
                LOCK();
                e->keep_time = pick;
                UNLOCK();
                status(pick ? "Keeps its timing: the pitch alone moves" : "Tape: the speed moves with the pitch");
            }
        }
        y += 34;
    }
    return y;
}

const char *const PK_DIR[PK_KINDS] = {"Track", "Delay", "Reverb"};

const char *const TRACK_PRESET_NAMES[BUILTIN_TRACK] = {"Clean", "Warm tape", "Telephone", "Wide pad", "Pumping",
                                                               "Lo-fi crush", "Filter sweep", "Vocal", "Punchy drums", "Dub send",
                                                               "Dreamy", "Bitcrushed"};

const char *const DELAY_PRESET_NAMES[BUILTIN_DELAY] = {"Slapback", "Eighth echo", "Dotted 8th", "Triplet bounce",
                                                               "Dub quarter", "Long half"};

const char *const REVERB_PRESET_NAMES[BUILTIN_REVERB] = {"Room", "Plate", "Hall", "Cathedral", "Dark chamber"};

void preset_dir(int kind, char *buf, size_t n)
{
    const char *e = SDL_getenv("TINYDAW_PRESETS_DIR");
    char base[900];
    if (e && *e) snprintf(base, sizeof base, "%s", e);
    else {
        char m[800];
        user_dir("music", m, sizeof m);
        snprintf(base, sizeof base, "%s/tinydaw/Presets", m);
    }
    snprintf(buf, n, "%s/%s", base, PK_DIR[kind]);
}

void macro_set(Macro *m, const char *name, float value)
{
    memset(m, 0, sizeof *m);
    snprintf(m->name, sizeof m->name, "%s", name);
    m->value = value;
}

void macro_link(Macro *m, int param, float lo, float hi)
{
    if (m->nlinks < MACRO_LINKS) m->link[m->nlinks++] = (MacroLink){param, lo, hi, 0, 0};
}

/* a track's chain, everything but its name, level, pan, mute and solo, set to a built-in preset */
void builtin_track_preset(int i, Track *t)
{
    t->filter = FILT_OFF;
    t->cutoff = 1200;
    t->reso = 0.2f;
    t->eq[0] = t->eq[1] = t->eq[2] = 0;
    t->drive = t->delay_send = t->reverb_send = t->duck = 0;
    t->width = 1;
    t->comp_on = 0;
    t->comp_thresh = -18, t->comp_ratio = 3, t->comp_attack = 10, t->comp_release = 150, t->comp_makeup = 0;
    memset(t->macro, 0, sizeof t->macro);
    memset(&t->rack, 0, sizeof t->rack);
    Macro *m = t->macro;
    switch (i) {
    case 1:                                      /* warm tape */
        t->filter = FILT_LOW, t->cutoff = 9000, t->eq[0] = 2, t->eq[2] = -2, t->drive = 0.2f;
        t->comp_on = 1, t->comp_thresh = -18, t->comp_ratio = 2.5f;
        macro_set(&m[0], "Warmth", 0.3f);
        macro_link(&m[0], TP_DRIVE, 0.05f, 0.6f);
        macro_link(&m[0], TP_CUTOFF, 14000, 3000);
        break;
    case 2:                                      /* telephone */
        t->filter = FILT_BAND, t->cutoff = 1500, t->reso = 0.4f, t->eq[0] = -12, t->eq[2] = -8, t->drive = 0.35f;
        macro_set(&m[0], "Ring", 0.5f);
        macro_link(&m[0], TP_CUTOFF, 700, 3200);
        break;
    case 3:                                      /* wide pad */
        t->width = 1.8f, t->reverb_send = 0.5f, t->delay_send = 0.2f, t->eq[0] = -3;
        macro_set(&m[0], "Space", 0.5f);
        macro_link(&m[0], TP_REVERB, 0.2f, 0.85f);
        macro_link(&m[0], TP_WIDTH, 1.0f, 2.0f);
        break;
    case 4:                                      /* pumping */
        t->duck = 0.8f, t->comp_on = 1, t->comp_thresh = -20, t->comp_ratio = 4;
        macro_set(&m[0], "Pump", 0.8f);
        macro_link(&m[0], TP_DUCK, 0, 1);
        break;
    case 5:                                      /* lo-fi crush */
        t->filter = FILT_LOW, t->cutoff = 3500, t->drive = 0.6f, t->eq[2] = -6;
        macro_set(&m[0], "Dust", 0.5f);
        macro_link(&m[0], TP_DRIVE, 0.2f, 0.9f);
        macro_link(&m[0], TP_CUTOFF, 8000, 1800);
        break;
    case 6:                                      /* filter sweep */
        t->filter = FILT_LOW, t->cutoff = 2000, t->reso = 0.5f;
        macro_set(&m[0], "Sweep", 0.6f);
        macro_link(&m[0], TP_CUTOFF, 200, 16000);
        macro_set(&m[1], "Res", 0.4f);
        macro_link(&m[1], TP_RESO, 0.1f, 0.85f);
        break;
    case 7:                                      /* vocal */
        t->filter = FILT_HIGH, t->cutoff = 120, t->eq[1] = 1, t->eq[2] = 2, t->comp_on = 1, t->comp_thresh = -20;
        t->delay_send = 0.15f, t->reverb_send = 0.25f;
        macro_set(&m[0], "Air", 0.3f);
        macro_link(&m[0], TP_EQ_HIGH, 0, 6);
        macro_link(&m[0], TP_REVERB, 0.1f, 0.5f);
        break;
    case 8:                                      /* punchy drums */
        t->eq[0] = 3, t->eq[2] = 2, t->drive = 0.15f, t->comp_on = 1, t->comp_thresh = -16, t->comp_ratio = 4;
        t->comp_attack = 15;
        macro_set(&m[0], "Smash", 0.3f);
        macro_link(&m[0], TP_COMP, -10, -32);
        macro_link(&m[0], TP_DRIVE, 0, 0.5f);
        break;
    case 10:                                     /* dreamy: chorus into reverb, in the rack */
        t->eq[2] = 1;
        rack_fx_init(&t->rack.fx[0], FXR_CHORUS);
        rack_fx_init(&t->rack.fx[1], FXR_REVERB);
        t->rack.fx[1].p[0] = 0.8f, t->rack.fx[1].p[2] = 0.35f;
        t->rack.n = 2;
        macro_set(&m[0], "Dream", 0.5f);
        macro_link(&m[0], TP_RACK + 0 * FXR_PARAMS + 1, 0.1f, 0.9f);   /* the chorus's depth */
        macro_link(&m[0], TP_RACK + 1 * FXR_PARAMS + 2, 0.1f, 0.6f);   /* the reverb's mix */
        break;
    case 11:                                     /* bitcrushed: fewer bits, then a filter to tame it */
        rack_fx_init(&t->rack.fx[0], FXR_CRUSH);
        rack_fx_init(&t->rack.fx[1], FXR_FILTER);
        t->rack.fx[1].p[1] = 6000;
        t->rack.n = 2;
        macro_set(&m[0], "Crunch", 0.5f);
        macro_link(&m[0], TP_RACK + 0 * FXR_PARAMS + 0, 14, 4);         /* the crusher's bits */
        break;
    case 9:                                      /* dub send */
        t->delay_send = 0.6f, t->reverb_send = 0.3f, t->filter = FILT_HIGH, t->cutoff = 200;
        macro_set(&m[0], "Echo", 0.6f);
        macro_link(&m[0], TP_DELAY, 0, 1);
        break;
    }
}

void builtin_fx_preset(int kind, int i, MasterFx *fx)
{
    if (kind == PK_DELAY) {
        static const struct { int div; float fb, tone, level; int ping; } D[BUILTIN_DELAY] = {
            {0, 0.1f, 0.6f, 0.6f, 0}, {2, 0.35f, 0.5f, 0.55f, 0}, {4, 0.4f, 0.5f, 0.55f, 1},
            {1, 0.35f, 0.55f, 0.5f, 1}, {5, 0.65f, 0.3f, 0.6f, 1}, {7, 0.5f, 0.4f, 0.5f, 0}};
        fx->delay_div = D[i].div, fx->delay_feedback = D[i].fb, fx->delay_tone = D[i].tone;
        fx->delay_level = D[i].level, fx->pingpong = D[i].ping;
    } else {
        static const float R[BUILTIN_REVERB][3] = {{0.35f, 0.5f, 0.5f}, {0.6f, 0.3f, 0.6f}, {0.85f, 0.4f, 0.7f},
                                                   {0.97f, 0.2f, 0.75f}, {0.7f, 0.8f, 0.65f}};
        fx->reverb_size = R[i][0], fx->reverb_damp = R[i][1], fx->reverb_level = R[i][2];
    }
}

/* your own presets: key value lines */
int preset_write(int kind, const char *name, const Track *t, const MasterFx *fx)
{
    char d[1024], path[1300];
    preset_dir(kind, d, sizeof d);
    ensure_dir(d);
    snprintf(path, sizeof path, "%s/%s.preset", d, name);
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fprintf(f, "tinydaw-preset 1 %s\n", PK_DIR[kind]);
    if (kind == PK_TRACK) {
        fprintf(f, "chain %d %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g\n", t->filter, t->cutoff, t->reso, t->eq[0],
                t->eq[1], t->eq[2], t->drive, t->delay_send, t->reverb_send, t->duck, t->width);
        fprintf(f, "comp %d %.9g %.9g %.9g %.9g %.9g\n", t->comp_on, t->comp_thresh, t->comp_ratio, t->comp_attack,
                t->comp_release, t->comp_makeup);
        for (int k = 0; k < t->rack.n; k++) {     /* the rack, in order */
            const RackFx *x = &t->rack.fx[k];
            fprintf(f, "rack %d %d", x->kind, x->on);
            for (int j = 0; j < FXR_PARAMS; j++) fprintf(f, " %.9g", x->p[j]);
            fprintf(f, "\n");
        }
        for (int m = 0; m < TRACK_MACROS; m++) {
            const Macro *mc = &t->macro[m];
            if (!mc->name[0] && !mc->nlinks) continue;
            fprintf(f, "macro %d %.6g %s\n", m, mc->value, mc->name);
            for (int k = 0; k < mc->nlinks; k++)
                fprintf(f, "mlink %d %d %.9g %.9g\n", m, mc->link[k].param, mc->link[k].lo, mc->link[k].hi);
        }
    } else if (kind == PK_DELAY) {
        fprintf(f, "delay %d %.9g %.9g %.9g %d\n", fx->delay_div, fx->delay_feedback, fx->delay_tone, fx->delay_level,
                fx->pingpong);
    } else {
        fprintf(f, "reverb %.9g %.9g %.9g\n", fx->reverb_size, fx->reverb_damp, fx->reverb_level);
    }
    return fclose(f) == 0 ? 0 : -1;
}

int preset_read(int kind, const char *name, Track *t, MasterFx *fx)
{
    char d[1024], path[1300], line_[300];
    preset_dir(kind, d, sizeof d);
    snprintf(path, sizeof path, "%s/%s.preset", d, name);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    if (kind == PK_TRACK) {
        memset(t->macro, 0, sizeof t->macro);
        memset(&t->rack, 0, sizeof t->rack);
    }
    while (fgets(line_, sizeof line_, f)) {
        int m, nm = 0;
        float v;
        MacroLink l = {0};
        if (kind == PK_TRACK)
            if (sscanf(line_, "chain %d %f %f %f %f %f %f %f %f %f %f", &t->filter, &t->cutoff, &t->reso, &t->eq[0], &t->eq[1],
                       &t->eq[2], &t->drive, &t->delay_send, &t->reverb_send, &t->duck, &t->width) == 11) {
                if (t->filter < 0 || t->filter >= FILT_TYPES) t->filter = FILT_OFF;
                continue;
            }
        if (kind == PK_TRACK && sscanf(line_, "comp %d %f %f %f %f %f", &t->comp_on, &t->comp_thresh, &t->comp_ratio,
                                       &t->comp_attack, &t->comp_release, &t->comp_makeup) == 6)
            continue;
        if (kind == PK_TRACK && sscanf(line_, "macro %d %f %n", &m, &v, &nm) >= 2 && m >= 0 && m < TRACK_MACROS) {
            Macro *mc = &t->macro[m];
            mc->value = v < 0 ? 0 : v > 1 ? 1 : v;
            if (nm > 0) snprintf(mc->name, sizeof mc->name, "%.15s", line_ + nm);
            mc->name[strcspn(mc->name, "\r\n")] = 0;
            continue;
        }
        RackFx rx;
        memset(&rx, 0, sizeof rx);
        if (kind == PK_TRACK && sscanf(line_, "rack %d %d %f %f %f %f %f %f", &rx.kind, &rx.on, &rx.p[0], &rx.p[1], &rx.p[2],
                                       &rx.p[3], &rx.p[4], &rx.p[5]) >= 2 && rx.kind >= 0 && rx.kind < FXR_KINDS) {
            if (t->rack.n < RACK_SLOTS) t->rack.fx[t->rack.n++] = rx;
            continue;
        }
        if (kind == PK_TRACK && sscanf(line_, "mlink %d %d %f %f", &m, &l.param, &l.lo, &l.hi) == 4 && m >= 0 &&
            m < TRACK_MACROS && track_param_valid(l.param) && t->macro[m].nlinks < MACRO_LINKS) {
            t->macro[m].link[t->macro[m].nlinks++] = l;
            continue;
        }
        if (kind == PK_DELAY && sscanf(line_, "delay %d %f %f %f %d", &fx->delay_div, &fx->delay_feedback, &fx->delay_tone,
                                       &fx->delay_level, &fx->pingpong) == 5) {
            if (fx->delay_div < 0 || fx->delay_div >= DELAY_DIVS) fx->delay_div = 2;
            continue;
        }
        if (kind == PK_REVERB)
            sscanf(line_, "reverb %f %f %f", &fx->reverb_size, &fx->reverb_damp, &fx->reverb_level);
    }
    fclose(f);
    return 0;
}

/* the list a preset dropdown shows: "Choose a preset", the built-ins, then yours ("Saved: name") */
T_plist plist[PK_KINDS];

void preset_list(int kind)
{
    if (plist[kind].n && SDL_GetTicks() - plist[kind].at < 2000) return;   /* read again every couple of seconds */
    plist[kind].at = SDL_GetTicks();
    const char *const *bn = kind == PK_TRACK ? TRACK_PRESET_NAMES : kind == PK_DELAY ? DELAY_PRESET_NAMES : REVERB_PRESET_NAMES;
    int nb = kind == PK_TRACK ? BUILTIN_TRACK : kind == PK_DELAY ? BUILTIN_DELAY : BUILTIN_REVERB, n = 0;
    plist[kind].ptr[n++] = "Choose a preset...";
    for (int i = 0; i < nb; i++) plist[kind].ptr[n++] = bn[i];
    plist[kind].nbuilt = nb;
    char d[1024];
    preset_dir(kind, d, sizeof d);
    DIR *dir = headless && !SDL_getenv("TINYDAW_PRESETS_DIR") ? NULL : opendir(d);
    int k = 0;
    struct dirent *e;
    while (dir && (e = readdir(dir)) && k < 64) {
        size_t len = strlen(e->d_name);
        if (len < 8 || strcmp(e->d_name + len - 7, ".preset")) continue;
        snprintf(plist[kind].names[k], sizeof plist[kind].names[k], "Saved: %.*s", (int)(len - 7 < 38 ? len - 7 : 38), e->d_name);
        plist[kind].ptr[n++] = plist[kind].names[k++];
    }
    if (dir) closedir(dir);
    plist[kind].n = n;
}

/* applies item `i` of the list to the selected track or the shared effects */
void preset_apply(int kind, int i, Track *t)
{
    if (i <= 0 || i >= plist[kind].n) return;
    const char *label = plist[kind].ptr[i];
    Track tmp = t ? *t : P.tracks[0];
    MasterFx fx = P.fx;
    int ok = 0;
    if (i <= plist[kind].nbuilt) {
        if (kind == PK_TRACK) builtin_track_preset(i - 1, &tmp);
        else builtin_fx_preset(kind, i - 1, &fx);
        ok = 1;
    } else {
        ok = preset_read(kind, label + 7, &tmp, &fx) == 0;
    }
    if (!ok) {
        status("Couldn't read the preset \"%s\"", label);
        return;
    }
    LOCK();
    if (kind == PK_TRACK && t) {                 /* the chain; the track keeps its name, level, pan, mute and solo */
        Track keep = *t;
        *t = tmp;
        snprintf(t->name, sizeof t->name, "%s", keep.name);
        t->volume = keep.volume, t->pan = keep.pan, t->mute = keep.mute, t->solo = keep.solo;
    } else {
        P.fx = fx;
    }
    UNLOCK();
    status("%s: %s. Ctrl+Z puts it back", kind == PK_TRACK ? t->name : kind == PK_DELAY ? "Delay" : "Reverb", label);
}

/* a preset row: the list, and Save (which asks for a name in the same place) */
int preset_row(int x, int y, int w, int kind, Track *t)
{
    static int pick[PK_KINDS], naming = -1;
    static char name[40];
    preset_list(kind);
    if (naming == kind) {
        SDL_Rect fr = {x, y, w - 160, 26};
        textfield(fr, name, sizeof name, 0, "name the preset");
        if (!tf.buf && name[0] == 0) naming = -1;
        if (button((SDL_Rect){x + w - 154, y, 74, 26}, "Save", 1) || (!tf.buf && name[0])) {
            if (name[0]) {
                if (preset_write(kind, name, t, &P.fx) == 0) status("Saved the preset \"%s\": every project has it now", name);
                else status("Couldn't save the preset \"%s\"", name);
                plist[kind].n = 0;
            }
            tf_end(1);
            naming = -1;
        }
        if (button((SDL_Rect){x + w - 74, y, 74, 26}, "Cancel", 0)) {
            tf_end(0);
            naming = -1;
        }
        return y + 34;
    }
    pick[kind] = 0;
    if (dropdown((SDL_Rect){x, y, w - 86, 26}, kind == PK_TRACK ? "Preset: " : "", plist[kind].ptr, plist[kind].n, &pick[kind], 0))
        preset_apply(kind, pick[kind], t);
    tip((SDL_Rect){x, y, w - 86, 26}, kind == PK_TRACK ? "Set the whole effect chain from a preset (the track keeps its level and pan)"
                                                      : "Set it from a preset");
    if (button((SDL_Rect){x + w - 80, y, 80, 26}, "Save as", 0)) {
        naming = kind;
        name[0] = 0;
        tf_end(1);
        tf.buf = name;
        tf.cap = sizeof name;
        tf.path = 0;
        tf.caret = 0;
        tf_drawn = 1;
        tf.orig[0] = 0;
        SDL_StartTextInput();
    }
    tip((SDL_Rect){x + w - 80, y, 80, 26}, "Keep these settings as a preset of your own, in every project");
    return y + 34;
}

/* ---- macros: four knobs a track can have, each turning up to four of its settings at once */
int macro_open = -1;                     /* the macro whose links are showing */

/* track_param_info, plus plugins' parameters (whose names and ranges only the running plugin knows) */
#define PLUG_LINKS 64                    /* a plugin's parameters offered to macros (as many as show as sliders) */
#define MACRO_CHOICES (TP_COUNT + RACK_SLOTS * FXR_PARAMS + (RACK_SLOTS + 1) * PLUG_LINKS)
static int param_info(const Track *t, int tp, char *name, size_t nlen, float *lo, float *hi, int *lg, const char **fmt)
{
    int i;
    PlugInst *pi = track_param_plugin(MX, t, tp, &i);
    const PlugParam *q = plug_param(pi, i);
    if (tp < TP_PLUG || tp >= TP_PLUG_END) return track_param_info(t, tp, name, nlen, lo, hi, lg, fmt);
    if (!q) {
        if (name) snprintf(name, nlen, "(a plugin that isn't here)");
        *lo = 0, *hi = 1, *lg = 0;
        if (fmt) *fmt = "%.2f";
        return 0;
    }
    int slot = (tp - TP_PLUG) / 4096, ref = slot == RACK_SLOTS ? t->instrument - 1 : (int)t->rack.fx[slot].p[0];
    if (name) snprintf(name, nlen, "%.20s: %.24s", ref >= 0 && ref < P.nplugs ? P.plugs[ref].name : "Plugin", q->name);
    *lo = (float)q->min, *hi = (float)q->max, *lg = 0;
    if (fmt) *fmt = q->stepped ? "%.0f" : "%.3g";
    return 1;
}

/* what a macro can link to on track t: its strip's settings, every knob in its rack, then its plugins' parameters */
int macro_choices(const Track *t, int *ids, const char **names, int max)
{
    static char buf[MACRO_CHOICES][48];
    int n = 0;
    for (int p = 0; p < TP_COUNT && n < max; p++, n++) {
        ids[n] = p;
        names[n] = TRACK_PARAMS[p].name;
    }
    for (int s = 0; s < t->rack.n; s++)
        for (int k = 0; k < RACK_KIND(t->rack.fx[s].kind)->np && n < max; k++, n++) {
            float lo, hi;
            int lg;
            ids[n] = TP_RACK + s * FXR_PARAMS + k;
            track_param_info(t, ids[n], buf[n], sizeof buf[n], &lo, &hi, &lg, NULL);
            names[n] = buf[n];
        }
    for (int s = 0; s <= RACK_SLOTS; s++) {       /* (slot RACK_SLOTS: the instrument) */
        if (s < RACK_SLOTS && (s >= t->rack.n || t->rack.fx[s].kind != FXR_PLUGIN)) continue;
        int i0;
        PlugInst *pi = track_param_plugin(MX, t, TP_PLUG + s * 4096, &i0);
        for (int i = 0, k = 0; i < plug_nparams(pi) && i < 4096 && k < PLUG_LINKS && n < max; i++) {
            const PlugParam *q = plug_param(pi, i);
            if (q->hidden || q->max <= q->min) continue;
            float lo, hi;
            int lg;
            ids[n] = TP_PLUG + s * 4096 + i;
            param_info(t, ids[n], buf[n], sizeof buf[n], &lo, &hi, &lg, NULL);
            names[n] = buf[n];
            n++, k++;
        }
    }
    return n;
}

int macro_linked(const Track *t, int tp)
{
    for (int m = 0; m < TRACK_MACROS; m++)
        for (int k = 0; k < t->macro[m].nlinks; k++)
            if (t->macro[m].link[k].param == tp) return 1;
    return 0;
}

int macros_section(int x, int y, int w, Track *t, int ti)
{
    char buf[96];
    static int ids[MACRO_CHOICES];
    static const char *names[MACRO_CHOICES];
    int nch = macro_choices(t, ids, names, MACRO_CHOICES);
    for (int m = 0; m < TRACK_MACROS; m++) {
        Macro *mc = &t->macro[m];
        int nw = 110, bw = 86;
        SDL_Rect nr = {x, y, nw, 26};
        char ph[16];
        snprintf(ph, sizeof ph, "Macro %d", m + 1);
        textfield(nr, mc->name, sizeof mc->name, 0, ph);
        double v = mc->value;
        SDL_Rect sr = {x + nw + 8, y, w - nw - 8 - bw - 8, 26};
        if (mc->nlinks) {
            slider(sr, &v);
            if ((float)v != mc->value) {
                LOCK();
                mc->value = (float)v;
                UNLOCK();
            }
        } else {
            text_clip(sr, sr.x + 6, y + 6, "not linked to anything yet", DIM);
        }
        int has_auto = auto_lane(&P, ti, AUTO_MACRO1 + m, NULL);
        tip(sr, "%s: turns %d setting%s at once%s", mc->name[0] ? mc->name : ph, mc->nlinks, mc->nlinks == 1 ? "" : "s",
            has_auto ? " (automated: the track's A lane sets it)" : "");
        snprintf(buf, sizeof buf, macro_open == m ? "Done" : "Links (%d)", mc->nlinks);
        if (button((SDL_Rect){x + w - bw, y, bw, 26}, buf, macro_open == m)) macro_open = macro_open == m ? -1 : m;
        y += 32;
        if (macro_open != m) continue;
        for (int k = 0; k < mc->nlinks; k++) {    /* each link: what it turns, from where to where */
            MacroLink *l = &mc->link[k];
            int lw = (w - 30 - 8) / 3;
            if (l->has_pid) {                  /* a plugin parameter: where its id is in the plugin's list now */
                int i0, at;
                PlugInst *lp = track_param_plugin(MX, t, l->param, &i0);
                if (lp && (at = plug_param_index(lp, l->pid)) >= 0 && at != i0) {
                    LOCK();
                    l->param += at - i0;
                    UNLOCK();
                }
            }
            static int psel[TRACK_MACROS][MACRO_LINKS];
            psel[m][k] = 0;
            for (int c = 0; c < nch; c++)
                if (ids[c] == l->param) psel[m][k] = c;
            if (dropdown((SDL_Rect){x + 16, y, lw, 26}, "", names, nch, &psel[m][k], 0)) {
                float lo, hi;
                int lg;
                param_info(t, ids[psel[m][k]], NULL, 0, &lo, &hi, &lg, NULL);
                int idx;
                PlugInst *lp = track_param_plugin(MX, t, ids[psel[m][k]], &idx);
                LOCK();
                l->param = ids[psel[m][k]];
                l->has_pid = plug_param(lp, idx) != NULL;   /* a plugin's: kept by its id */
                l->pid = l->has_pid ? plug_param(lp, idx)->id : 0;
                l->lo = lo + (hi - lo) * (lg ? 0.01f : 0.25f);
                l->hi = lg ? hi * 0.6f : lo + (hi - lo) * 0.75f;
                UNLOCK();
            }
            float lo, hi;
            int lg;
            const char *fmt;
            param_info(t, l->param, NULL, 0, &lo, &hi, &lg, &fmt);
            double step = (hi - lo) / (lg ? 2000 : 400);
            fnumber((SDL_Rect){x + 16 + lw + 4, y, lw, 26}, "From", &l->lo, lo, hi, step, fmt);
            fnumber((SDL_Rect){x + 16 + 2 * (lw + 4), y, lw, 26}, "To", &l->hi, lo, hi, step, fmt);
            if (button((SDL_Rect){x + w - 22, y, 22, 26}, "x", 0)) {
                LOCK();
                memmove(&mc->link[k], &mc->link[k + 1], (size_t)(mc->nlinks - k - 1) * sizeof(MacroLink));
                mc->nlinks--;
                UNLOCK();
                break;
            }
            y += 30;
        }
        if (mc->nlinks < MACRO_LINKS && button((SDL_Rect){x + 16, y, 120, 26}, "+ Link", 0)) {
            int p = TP_CUTOFF;                     /* the first setting no macro turns yet */
            for (int q = TP_COUNT - 1; q >= 0; q--)
                if (!macro_linked(t, q) && q != TP_VOLUME && q != TP_PAN) p = q;
            const TrackParamInfo *pi = &TRACK_PARAMS[p];
            float cur = *track_param(t, p);
            LOCK();
            mc->link[mc->nlinks++] = (MacroLink){p, cur, pi->log ? (cur * 4 < pi->hi ? cur * 4 : pi->hi)
                                                                  : (cur + (pi->hi - pi->lo) * 0.5f < pi->hi ? cur + (pi->hi - pi->lo) * 0.5f : pi->hi), 0, 0};
            if (mc->nlinks == 1) mc->value = 0;
            UNLOCK();
        }
        text(x + 144, y + 6, "Each link turns a setting (or a rack knob) from one value to another", DIM);
        y += 34;
    }
    char lst[200] = "";
    for (int c = 0; c < nch; c++)
        if (macro_linked(t, ids[c])) {
            if (lst[0]) strncat(lst, ", ", sizeof lst - strlen(lst) - 1);
            strncat(lst, names[c], sizeof lst - strlen(lst) - 1);
        }
    if (lst[0]) {
        snprintf(buf, sizeof buf, "Set by the macros: %.70s", lst);
        text_clip((SDL_Rect){x, y, w, font_h + 4}, x, y, buf, ACCENT);
        y += font_h + 10;
    }
    return y;
}

/* ---- plugins (CLAP): the live mixer's copies, opened outside the audio lock and handed over inside it */

static void ui_lock(int on)
{
    if (on) LOCK();
    else UNLOCK();
}

/* plugins' own windows: an SDL window each, with the plugin drawing inside it */
static struct { SDL_Window *w; PlugInst *pi; } pwin[MAX_PLUGS];

static int plug_ref_used(int ref)
{
    for (int t = 0; t < P.ntracks; t++)
        for (int s = 0; s < P.tracks[t].rack.n; s++)
            if (P.tracks[t].rack.fx[s].kind == FXR_PLUGIN && (int)P.tracks[t].rack.fx[s].p[0] == ref) return 1;
    for (int b = 0; b < P.nbuses; b++)
        for (int s = 0; s < P.buses[b].rack.n; s++)
            if (P.buses[b].rack.fx[s].kind == FXR_PLUGIN && (int)P.buses[b].rack.fx[s].p[0] == ref) return 1;
    for (int t = 0; t < P.ntracks; t++)
        if (P.tracks[t].instrument == ref + 1) return 1;
    return 0;
}

static void plugin_window_close(int ref)
{
    if (!pwin[ref].w) return;
    if (pwin[ref].pi == mixer_plugin(MX, ref)) plug_gui_close(pwin[ref].pi);   /* (before its parent goes) */
    SDL_DestroyWindow(pwin[ref].w);
    pwin[ref].w = NULL;
    pwin[ref].pi = NULL;
}

int plugin_window_open(int ref) { return ref >= 0 && ref < MAX_PLUGS && pwin[ref].w; }

void plugin_window_toggle(int ref)
{
    PlugInst *pi = mixer_plugin(MX, ref);
    if (!pi || ref < 0 || ref >= MAX_PLUGS) return;
    if (pwin[ref].w || plug_gui_is_open(pi)) {
        if (pwin[ref].w) plugin_window_close(ref);
        else plug_gui_close(pi);
        return;
    }
    int kind = plug_has_gui(pi), w = 0, h = 0;
    if (!kind) {
        status("%s has no window of its own: its settings are in the rack", P.plugs[ref].name);
        return;
    }
    SDL_Window *sw = kind == 1 ? SDL_CreateWindow(P.plugs[ref].name, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 400, 300,
                                                  SDL_WINDOW_HIDDEN) : NULL;
    uintptr_t parent = 0;
    if (sw) {
        SDL_SysWMinfo wm;
        SDL_VERSION(&wm.version);
        if (SDL_GetWindowWMInfo(sw, &wm)) {
#if defined(_WIN32)
            if (wm.subsystem == SDL_SYSWM_WINDOWS) parent = (uintptr_t)wm.info.win.window;
#elif defined(SDL_VIDEO_DRIVER_X11)
            if (wm.subsystem == SDL_SYSWM_X11) parent = (uintptr_t)wm.info.x11.window;
#endif
        }
        if (!parent) {                          /* not X11 (Wayland): it can only have its own window, if any */
            SDL_DestroyWindow(sw);
            sw = NULL;
        }
    }
    if (!plug_gui_open(pi, parent, &w, &h)) {    /* (no parent: its own floating window, if it has one) */
        if (sw) SDL_DestroyWindow(sw);
        status("%s couldn't open its window here", P.plugs[ref].name);
        return;
    }
    if (sw) {
        SDL_SetWindowSize(sw, w > 0 ? w : 400, h > 0 ? h : 300);
        SDL_SetWindowResizable(sw, plug_gui_resizable(pi) ? SDL_TRUE : SDL_FALSE);
        SDL_ShowWindow(sw);
        pwin[ref].w = sw;
        pwin[ref].pi = pi;
    }
}

/* events in a plugin's window: the plugin handles them itself; ours are closing and resizing it */
int plugin_window_event(const SDL_Event *e)
{
    Uint32 id = e->type == SDL_WINDOWEVENT ? e->window.windowID : e->type == SDL_KEYDOWN || e->type == SDL_KEYUP ? e->key.windowID
              : e->type == SDL_MOUSEMOTION ? e->motion.windowID : e->type == SDL_MOUSEBUTTONDOWN || e->type == SDL_MOUSEBUTTONUP
              ? e->button.windowID : e->type == SDL_MOUSEWHEEL ? e->wheel.windowID : e->type == SDL_TEXTINPUT ? e->text.windowID : 0;
    if (!id) return 0;
    for (int r = 0; r < MAX_PLUGS; r++) {
        if (!pwin[r].w || SDL_GetWindowID(pwin[r].w) != id) continue;
        if (e->type == SDL_WINDOWEVENT && e->window.event == SDL_WINDOWEVENT_CLOSE) {
            plugin_window_close(r);
        } else if (e->type == SDL_WINDOWEVENT && e->window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
            int w = e->window.data1, h = e->window.data2, w0 = w, h0 = h;
            plug_gui_set_size(pwin[r].pi, &w, &h);
            if (w != w0 || h != h0) SDL_SetWindowSize(pwin[r].w, w, h);
        }
        return 1;
    }
    return 0;
}

void plugins_tick(void)
{
    plug_idle();
    mixer_plugins_sync(MX, &P, ui_lock);
    static unsigned char crash_seen[MAX_PLUGS];
    for (int r = 0; r < MAX_PLUGS; r++) {
        PlugInst *pi = mixer_plugin(MX, r);
        int bad = pi && plug_crashed(pi);
        if (bad && !crash_seen[r] && r < P.nplugs) {
            crash_seen[r] = 1;
            status("%s crashed; its track is silent. Use Restart plugin in its panel", P.plugs[r].name);
        } else if (!bad) crash_seen[r] = 0;
    }
    for (int r = 0; r < MAX_PLUGS; r++) {
        if (!pwin[r].w) continue;
        int w, h;
        if (pwin[r].pi != mixer_plugin(MX, r) || r >= P.nplugs || !plug_ref_used(r) || plug_gui_take_closed(pwin[r].pi))
            plugin_window_close(r);             /* its plugin is gone, or it was closed from inside */
        else if (plug_gui_take_resize(pwin[r].pi, &w, &h))
            SDL_SetWindowSize(pwin[r].w, w, h);
    }
}

static void plugins_capture_ms(int wait_ms)
{
    for (int i = 0; i < P.nplugs; i++) {
        PlugInst *pi = mixer_plugin(MX, i);
        if (!pi) continue;
        size_t n = 0;
        unsigned char *st = wait_ms > 0 ? plug_save_wait(pi, &n, ui_lock, wait_ms)
                                        : plug_save(pi, &n, ui_lock);
        if (!st) continue;
        if (n > PLUG_STATE_MAX) {
            free(st);
            status("Plugin state is too large; keeping the last saved state");
            continue;
        }
        free(P.plugs[i].state);
        P.plugs[i].state = st;
        P.plugs[i].nstate = n;
    }
}

void plugins_capture(void) { plugins_capture_ms(0); }        /* autosave: never waits */
void plugins_capture_wait(int ms) { plugins_capture_ms(ms); } /* explicit Save */

/* The interface moving a plugin's parameter (a slider, the stress test). */
void plugin_ui_set(PlugInst *pi, int i, double v) { plug_set_ui(pi, i, v); }   /* (lock-free: queued) */

/* a plugin slot's parameters as sliders, or why it isn't playing */
static int plugin_params(int x, int y, int w, const RackFx *f, int key, int s)
{
    int ref = (int)f->p[0];
    PlugInst *pi = mixer_plugin(MX, ref);
    if (!pi) {
        char buf[300];
        if (ref >= 0 && ref < P.nplugs && P.plugs[ref].protected && plug_ref_error(ref)[0])
            snprintf(buf, sizeof buf, "Protected host failed: %s", plug_ref_error(ref));
        else
            snprintf(buf, sizeof buf, "Not installed here (%s): the sound goes through untouched",
                     ref >= 0 && ref < P.nplugs ? P.plugs[ref].id : "?");
        text_clip((SDL_Rect){x + 16, y, w - 16, font_h + 4}, x + 16, y + 2, buf, DIM);
        y += font_h + 10;
        if (ref >= 0 && ref < P.nplugs && P.plugs[ref].protected) {
            if (button((SDL_Rect){x + 16, y, w - 32, 26}, "Protected: on (turn it off)", 1)) {
                LOCK();
                P.plugs[ref].protected = 0;
                P.plugs[ref].serial++;
                UNLOCK();
                status("%s will open natively", P.plugs[ref].name);
            }
            y += 30;
        }
        return y;
    }
    if (ref >= 0 && ref < P.nplugs && plug_starting(pi)) {
        text(x + 16, y + 4, "Starting the plugin…", DIM);
        y += 30;
        return y;
    }
    if (ref >= 0 && ref < P.nplugs) {
#ifndef _WIN32
        int prot = P.plugs[ref].protected;
        char label[80];
        {
        snprintf(label, sizeof label, "Protected: %s", prot ? "on" : "off");
        if (button((SDL_Rect){x + 16, y, w - 32, 26}, label, prot)) {
            size_t sn = 0;
            unsigned char *st = plug_save_wait(pi, &sn, ui_lock, 2000);
            LOCK();
            if (st) {
                free(P.plugs[ref].state);
                P.plugs[ref].state = st;
                P.plugs[ref].nstate = sn;
            }
            P.plugs[ref].protected = !prot;
            P.plugs[ref].serial++;
            UNLOCK();
            status("%s is %s: it will reopen that way", P.plugs[ref].name, prot ? "native" : "protected");
        }
        tip((SDL_Rect){x + 16, y, w - 32, 26}, "Run this instance in its own process: a crash takes only its track down; one block of extra latency");
        if (plug_crashed(pi)) {
            text_clip((SDL_Rect){x + 16, y + 30, w - 32, 26}, x + 16, y + 32, "Plugin crashed: it is silent until restarted", ACCENT);
            if (button((SDL_Rect){x + 16, y + 58, 150, 26}, "Restart plugin", 0)) {
                plug_request_restart(pi);
                status("Restarting %s", P.plugs[ref].name);
            }
            y += 90;
        } else {
            int ur = plug_underruns(pi);
            if (ur) {
                char u[64];
                snprintf(u, sizeof u, "Missed blocks: %d", ur);
                text(x + 16, y + 4, u, DIM);
                y += 24;
            } else {
                y += 32;
            }
        }
        }
#else
        text(x + 16, y + 4, "Protected plugin processes are Linux-only in this phase", DIM);
        y += 30;
#endif
    }
    enum { SHOWN = 64 };
    static double pv[MAX_TRACKS + MAX_BUSES + 1][RACK_SLOTS][SHOWN];
    int per = 2, kw = (w - 16 - (per - 1) * 6) / per, k = 0;
    for (int i = 0; i < plug_nparams(pi) && k < SHOWN; i++) {
        const PlugParam *q = plug_param(pi, i);
        if (q->hidden || q->max <= q->min) continue;
        double *v = &pv[key][s][k];
        if (!(drag.kind == D_NUM && drag.num == v)) *v = plug_get(pi, i);
        char shown[64];
        plug_value_text(pi, i, *v, shown, sizeof shown);
        SDL_Rect kr = {x + 16 + (k % per) * (kw + 6), y + (k / per) * 30, kw, 26};
        number_text(kr, q->name, v, q->min, q->max, q->stepped ? 1 : (q->max - q->min) / 400, shown);
        if (q->stepped) *v = round(*v);
        if (*v != plug_get(pi, i)) plugin_ui_set(pi, i, *v);
        k++;
    }
    if (!k) text(x + 16, y + 2, "No settings to show", DIM);
    return y + (k ? (k + per - 1) / per * 30 : font_h + 4) + 6;
}

/* ---- Plugins (Ctrl+4): what was found, and where this song uses it
 *
 * One place to see the CLAP and VST3 plugins on this computer: their name, format and vendor, and
 * whether this song has them in a rack slot, as a track's instrument sound, or not at all. The
 * scan is the same one the mixer uses (plug_scan / plug_scan_again); this page never opens, runs
 * or scans a plugin in a way of its own. */

SDL_Rect plugins_scan_r, plugins_list_r[512];
int plugins_nrows;
int plugins_sel = -1, plugins_filter;                 /* the row picked on the Plugins page */
char plugins_q[64];
int plugins_found_i[512], plugins_found_n;
SDL_Rect plugins_found_r[512];
SDL_Rect plugins_group_r[256];
int plugins_group_n;
SDL_Rect plugins_pane_r, plugins_draw_notes_r;
static int plugins_reveal;                    /* a new search should show its first row */
static char plugins_seen_q[64];
static int plugins_seen_filter;

/* Where ref (a Project.plugs index) is used, in plain words: "instrument sound on track 2", "rack on
 * Aux", or "" when no track or bus plays it. */
static void plug_ref_where(int ref, char *buf, size_t n)
{
    buf[0] = 0;
    size_t at = 0;
    for (int t = 0; t < P.ntracks && at < n; t++) {
        if (P.tracks[t].instrument - 1 == ref)
            at += (size_t)snprintf(buf + at, n - at, "%sinstrument sound on %s", at ? ", " : "", P.tracks[t].name);
        for (int s = 0; s < P.tracks[t].rack.n && at < n; s++)
            if (P.tracks[t].rack.fx[s].kind == FXR_PLUGIN && (int)lroundf(P.tracks[t].rack.fx[s].p[0]) == ref)
                at += (size_t)snprintf(buf + at, n - at, "%srack on %s", at ? ", " : "", P.tracks[t].name);
    }
    for (int b = 0; b < P.nbuses && at < n; b++)
        for (int s = 0; s < P.buses[b].rack.n && at < n; s++)
            if (P.buses[b].rack.fx[s].kind == FXR_PLUGIN && (int)lroundf(P.buses[b].rack.fx[s].p[0]) == ref)
                at += (size_t)snprintf(buf + at, n - at, "%srack on %s", at ? ", " : "", P.buses[b].name);
}

/* how this song uses a found plugin (by its id), or that it doesn't */
static void plug_found_where(const char *id, char *buf, size_t n)
{
    int used = 0;
    for (int i = 0; i < P.nplugs && !used; i++)
        if (!strcmp(P.plugs[i].id, id)) {
            plug_ref_where(i, buf, n);
            used = 1;
        }
    if (!used) snprintf(buf, n, "not in this song");
    else if (!buf[0]) snprintf(buf, n, "in this song (no slot now)");
}

/* The plugin at scanned index pi on a track: its Project.plugs ref, or -1. An instrument
 * sound wins over a rack slot when the same plugin is both. */
static int plugins_track_ref(int pi, int track)
{
    const PlugInfo *pl = plug_info(pi);
    if (!pl || track < 0 || track >= P.ntracks) return -1;
    Track *t = &P.tracks[track];
    if (t->instrument > 0 && t->instrument <= P.nplugs && !strcmp(P.plugs[t->instrument - 1].id, pl->id))
        return t->instrument - 1;
    for (int s = 0; s < t->rack.n; s++)
        if (t->rack.fx[s].kind == FXR_PLUGIN && (int)lroundf(t->rack.fx[s].p[0]) >= 0 &&
            (int)lroundf(t->rack.fx[s].p[0]) < P.nplugs &&
            !strcmp(P.plugs[(int)lroundf(t->rack.fx[s].p[0])].id, pl->id))
            return (int)lroundf(t->rack.fx[s].p[0]);
    return -1;
}

static void plugins_open_ref(int ref)
{
    PlugInst *pi = ref >= 0 ? mixer_plugin(MX, ref) : NULL;
    if (!pi) {
        status("That plugin isn't loaded here");
        return;
    }
    if (!plug_has_gui(pi)) {
        status("%s has no window of its own: its settings are in the rack", P.plugs[ref].name);
        return;
    }
    plugin_window_toggle(ref);
}

int plugins_add_effect(int pi, int track)
{
    const PlugInfo *pl = plug_info(pi);
    if (!pl || !pl->effect || track < 0 || track >= P.ntracks) return 0;
    Track *t = &P.tracks[track];
    if (t->rack.n >= RACK_SLOTS) {
        status("%s's rack is full (%d effects)", t->name, RACK_SLOTS);
        return 0;
    }
    LOCK();
    int ref = plugref_add(&P, pl->id, pl->name);
    if (ref >= 0) t->rack.fx[t->rack.n++] = (RackFx){FXR_PLUGIN, 1, {(float)ref}};
    UNLOCK();
    if (ref < 0) {
        status("This song has as many plugins as it can (%d)", MAX_PLUGS);
        return 0;
    }
    status("Added \"%s\" to %s's rack. Ctrl+Z takes it back", pl->name, t->name);
    history_check();
    return 1;
}

int plugins_use_on_track(int pi, int track)
{
    const PlugInfo *pl = plug_info(pi);
    if (!pl || track < 0 || track >= P.ntracks) return 0;
    if (pl->instrument) {
        track_instrument_choose(track, pi);       /* the same one-step assignment as the menu */
        return 1;
    }
    if (pl->effect) return plugins_add_effect(pi, track);
    status("\"%s\" is neither an instrument nor an effect", pl->name);
    return 0;
}

int plugins_remove_from_track(int pi, int track)
{
    const PlugInfo *pl = plug_info(pi);
    if (!pl || track < 0 || track >= P.ntracks) return 0;
    Track *t = &P.tracks[track];
    int removed = 0, inst = t->instrument > 0 ? t->instrument - 1 : -1, prev = t->synth_prev_instrument - 1;
    LOCK();
    if (inst >= 0 && inst < P.nplugs && !strcmp(P.plugs[inst].id, pl->id)) {
        t->instrument = 0;
        if (prev == inst) t->synth_prev_instrument = 0;
        removed = 1;
    }
    for (int s = 0; s < t->rack.n; s++) {
        int ref = t->rack.fx[s].kind == FXR_PLUGIN ? (int)lroundf(t->rack.fx[s].p[0]) : -1;
        if (ref >= 0 && ref < P.nplugs && !strcmp(P.plugs[ref].id, pl->id)) {
            memmove(&t->rack.fx[s], &t->rack.fx[s + 1], (size_t)(t->rack.n - s - 1) * sizeof(RackFx));
            t->rack.n--;
            s--;
            removed = 1;
        }
    }
    UNLOCK();
    if (!removed) {
        status("\"%s\" isn't on %s", pl->name, t->name);
        return 0;
    }
    status("Took \"%s\" off %s. Ctrl+Z puts it back", pl->name, t->name);
    history_check();
    return 1;
}

static int plugins_contains_ci(const char *hay, const char *needle)
{
    if (!needle[0]) return 1;
    size_t n = strlen(needle);
    for (; *hay; hay++)
        if (!strncasecmp(hay, needle, n)) return 1;
    return 0;
}

static int plugins_matches(const PlugInfo *pi)
{
    if (!pi) return 0;
    if (plugins_filter == 1 && !pi->instrument) return 0;
    if (plugins_filter == 2 && !pi->effect) return 0;
    if (!plugins_q[0]) return 1;
    return plugins_contains_ci(pi->name, plugins_q) || plugins_contains_ci(pi->vendor, plugins_q) ||
           plugins_contains_ci(PLUG_FORMAT_NAMES[pi->format], plugins_q);
}

/* A maker's fold: closed groups keep their title and count, and their rows cost nothing. */
typedef struct { char maker[64]; int closed; } PlugFold;
static PlugFold pfold[256];
static int npfold;
static int *plugins_fold_for(const char *maker)
{
    for (int i = 0; i < npfold; i++)
        if (!strcmp(pfold[i].maker, maker)) return &pfold[i].closed;
    if (npfold >= 256) return NULL;
    snprintf(pfold[npfold].maker, sizeof pfold[0].maker, "%.63s", maker);
    return &pfold[npfold++].closed;
}

/* The self-test needs every maker open before it counts rows: a long maker starts folded. */
void plugins_open_all(void)
{
    for (int i = 0; i < npfold; i++) pfold[i].closed = 0;
}

static void plugins_kind(const PlugInfo *pi, char *buf, size_t n)
{
    if (pi->instrument && pi->effect) snprintf(buf, n, "instrument + effect");
    else if (pi->instrument) snprintf(buf, n, "instrument");
    else if (pi->effect) snprintf(buf, n, "effect");
    else snprintf(buf, n, "plugin");
}

int plugins_content(int x, int y, int w)
{
    char buf[300], where[200];
    int y0 = y;
    plugins_row0[0] = 0;
    plugins_found_n = plugins_group_n = 0;
    if (strcmp(plugins_q, plugins_seen_q) || plugins_filter != plugins_seen_filter) {
        snprintf(plugins_seen_q, sizeof plugins_seen_q, "%s", plugins_q);
        plugins_seen_filter = plugins_filter;
        plugins_reveal = 1;
    }
    text(x, y, "Plugins", HEAD);
    y += font_h + 6;
    y = wrapped(x, y, w - 8, "Click a plugin and press Use, or drag it onto a track: an instrument plays the track, "
                "an effect joins its rack.", DIM) + 8;

    int half = (w - 8 - 6) / 2;                 /* two buttons that share the width, or one row each */
    plugins_scan_r = (SDL_Rect){x, y, w < 380 ? w : half, 30};
    if (button(plugins_scan_r, "Scan for plugins", 0)) {
        plugins_sel = -1;
        plugins_reveal = 1;
        int n = plug_scan_again();
        status(n ? "Found %d plugin%s" : "No plugins found in the usual folders", n, n == 1 ? "" : "s");
    }
    tip(plugins_scan_r, "Look again in ~/.clap, ~/.vst3, /usr/lib/clap, /usr/lib/vst3, and any folders in "
                        "CLAP_PATH or VST3_PATH");
    if (w < 380) {
        y += 36;
        if (button((SDL_Rect){x, y, w, 30}, "How to install", 0))
            status("Put .clap files in ~/.clap, or .vst3 bundles in ~/.vst3 (or add a folder to CLAP_PATH / VST3_PATH), "
                   "then Scan for plugins");
        y += 40;
    } else {
        if (button((SDL_Rect){x + half + 6, y, half, 30}, "How to install", 0))
            status("Put .clap files in ~/.clap, or .vst3 bundles in ~/.vst3 (or add a folder to CLAP_PATH / VST3_PATH), "
                   "then Scan for plugins");
        y += 40;
    }

    plug_scan(NULL);                            /* the lazy first scan: the same path the mixer uses */
    {   /* the selected track's instrument, in one step */
        static const char *names[160];
        static char pn[160][128];
        static int acts[160];
        int nn = 0, pick = 0, t = sel_track >= 0 && sel_track < P.ntracks ? sel_track : 0;
        names[nn] = "Library sound"; acts[nn++] = TI_LIBRARY;
        names[nn] = "Synth"; acts[nn++] = TI_SYNTH;
        for (int i = 0; i < plug_count() && nn < 160; i++)
            if (plug_info(i)->instrument) {
                snprintf(pn[nn], sizeof pn[0], "%s (%s)", plug_info(i)->name, PLUG_FORMAT_NAMES[plug_info(i)->format]);
                names[nn] = pn[nn];
                acts[nn++] = i;
            }
        for (int i = 2; i < nn; i++)
            if (P.tracks[t].instrument > 0 && acts[i] >= 0 && acts[i] < plug_count() &&
                !strcmp(plug_info(acts[i])->id, P.plugs[P.tracks[t].instrument - 1].id)) pick = i;
        if (P.tracks[t].synth) pick = 1;
        text(x, y, "Use", DIM);
        y += font_h + 2;
        if (dropdown((SDL_Rect){x, y, w, 28}, "", names, nn, &pick, 0))
            track_instrument_choose(t, acts[pick]);
        y += 36;
    }
    int n = plug_count(), ni = 0, ne = 0;
    for (int i = 0; i < n; i++) {
        ni += plug_info(i)->instrument != 0;
        ne += plug_info(i)->effect != 0;
    }
    snprintf(buf, sizeof buf, "%d found: %d instrument%s, %d effect%s", n, ni, ni == 1 ? "" : "s", ne, ne == 1 ? "" : "s");
    y = wrapped(x, y, w - 8, buf, n ? TEXT : DIM) + 8;

    /* Search and filter, then what the picked row is and what can be done with it. */
    {
        static const char *const FILTERS[] = {"All", "Instruments", "Effects"};
        int row = y, tab = plugins_filter, tabw = w < 270 ? w : 270;
        y = subtabs(x, y, tabw, FILTERS, 3, &tab);
        for (int i = 0; i < 3; i++) tip(subtab_rect(x, row, tabw, 3, i), "Show %s plugins", i == 0 ? "all" : FILTERS[i]);
        if (tab != plugins_filter) {
            plugins_filter = tab;
            tf_end(1);
        }
        SDL_Rect sr;
        if (w >= 560) {
            sr = (SDL_Rect){x + 280, row + 2, w - 280, 28};
            textfield(sr, plugins_q, sizeof plugins_q, 0, "search by name or maker");
        } else {
            sr = (SDL_Rect){x, y, w, 28};
            textfield(sr, plugins_q, sizeof plugins_q, 0, "search by name or maker");
            y += 36;
        }
        tip(sr, "Search by plugin name, maker or format");
        if (lpress && !hit(sr)) tf_end(1);             /* clicking the list finishes a search */
        int shown = 0;
        for (int i = 0; i < n; i++) shown += plugins_matches(plug_info(i));
        snprintf(buf, sizeof buf, "%d shown%s", shown, plugins_q[0] || plugins_filter ? " by that search and filter" : "");
        text(x, y, buf, DIM);
        y += font_h + 8;
    }
    plugins_sel = plugins_sel >= 0 && plugins_sel < plug_count() ? plugins_sel : -1;
    {   /* a fixed detail box: choosing a row must not move the row under the second click of a double-click */
        int detail_h = 3 * font_h + 52;
        SDL_Rect box = {x, y, w, detail_h};
        fill(box, PANEL2);
        outline(box, plugins_sel >= 0 ? ACCENT : LINE);
        if (plugins_sel >= 0) {
            const PlugInfo *pi = plug_info(plugins_sel);
            int tr = sel_track >= 0 && sel_track < P.ntracks ? sel_track : 0;
            int on = plugins_track_ref(plugins_sel, tr);
            char kind[48];
            plugins_kind(pi, kind, sizeof kind);
            text_clip((SDL_Rect){x + 8, y + 4, w - 16, font_h + 2}, x + 8, y + 4, pi->name, HEAD);
            snprintf(buf, sizeof buf, "%s  %s  %s", PLUG_FORMAT_NAMES[pi->format], kind,
                     pi->vendor[0] ? pi->vendor : "no maker");
            text_clip((SDL_Rect){x + 8, y + 6 + font_h, w - 16, font_h + 2}, x + 8, y + 6 + font_h, buf, DIM);
            int bh = 24, by = y + 10 + 2 * font_h;
            if (on >= 0) {
                snprintf(buf, sizeof buf, "On %s", P.tracks[tr].name);
                text_clip((SDL_Rect){x + 8, by, w - 190, bh}, x + 8, by + 4, buf, ACCENT);
                if (button((SDL_Rect){x + w - 126, by, 58, bh}, "Open", 0)) plugins_open_ref(on);
                if (button((SDL_Rect){x + w - 64, by, 60, bh}, "Remove", 0))
                    plugins_remove_from_track(plugins_sel, tr);
                int is_inst = pi->instrument && P.tracks[tr].instrument > 0 &&
                              P.tracks[tr].instrument <= P.nplugs &&
                              !strcmp(P.plugs[P.tracks[tr].instrument - 1].id, pi->id);
                if (is_inst && !(pi->effect && pi->instrument)) {
                    plugins_draw_notes_r = (SDL_Rect){x + 8, by + 28, 112, bh};
                    if (button(plugins_draw_notes_r, "Draw notes", 0)) roll_draw_notes(tr);
                    tip(plugins_draw_notes_r,
                        "Make or open a note clip on this track at the playhead's bar, and open the piano roll");
                } else plugins_draw_notes_r = (SDL_Rect){0};
                if (pi->effect && pi->instrument)
                    if (button((SDL_Rect){x + 8, by + 28, 150, bh}, "Add as an effect", 0))
                        plugins_add_effect(plugins_sel, tr);
            } else {
                int bw = (w - 20) / (pi->instrument && pi->effect ? 2 : 1);
                if (pi->instrument)
                    if (button((SDL_Rect){x + 8, by, bw, bh}, "Use", 0))
                        plugins_use_on_track(plugins_sel, tr);
                if (pi->effect)
                    if (button((SDL_Rect){x + 8 + (pi->instrument ? bw + 4 : 0), by, bw, bh},
                               "Add to the track's rack", 0))
                        plugins_add_effect(plugins_sel, tr);
            }
        } else {
            text(x + 8, y + 6, "Pick a plugin", DIM);
            wrapped(x + 8, y + 8 + font_h, w - 16, "Click one to see what it is. Double-click it, press Use, or drag it "
                    "onto a track.", DIM);
        }
        y += detail_h + 6;
    }

    /* what the song itself uses, including a plugin this computer doesn't have */
    if (section_begin(x, &y, w, "IN THIS SONG")) {
        plugins_loaded = P.nplugs;
        if (!P.nplugs) {
            y = wrapped(x, y, w - 8, "None yet: use a plugin from the list below.", DIM) + 8;
        }
        for (int i = 0; i < P.nplugs; i++) {
            int fi = plug_find(P.plugs[i].id);
            const PlugInfo *pi = fi >= 0 ? plug_info(fi) : NULL;
            plug_ref_where(i, where, sizeof where);
            snprintf(buf, sizeof buf, "%s%s", P.plugs[i].name, pi ? "" : "  (not installed)");
            SDL_Rect row = {x, y, w, font_h + 8};
            fill(row, i % 2 ? PANEL : tone(PANEL, 1.1f));
            text_clip((SDL_Rect){x + 4, y, w - 8, font_h + 2}, x + 4, y + 4, buf, pi ? TEXT : DIM);
            snprintf(buf, sizeof buf, "%s%s%s", pi ? PLUG_FORMAT_NAMES[pi->format] : "missing",
                     pi && pi->vendor[0] ? "  " : "", pi ? pi->vendor : "");
            text(x + w - 4 - text_w(buf), y + 4, buf, DIM);
            y += font_h + 8;
            text_clip((SDL_Rect){x + 4, y, w - 8, font_h + 2}, x + 4, y, where[0] ? where : "in this song (no slot now)",
                      DIM);
            y += font_h + 6;
            if (plugins_nrows < 512) plugins_list_r[plugins_nrows++] = row;
        }
        section_end(&y);
    }

    /* everything found */
    if (section_begin(x, &y, w, "FOUND ON THIS COMPUTER")) {
        plugins_listed = n;
        if (!n) {
            text(x, y, "Nothing yet. Install a CLAP or VST3 plugin, then Scan for plugins.", DIM);
            y += font_h + 12;
        }
        char makers[256][64];
        int nmakers = 0;
        for (int i = 0; i < n; i++) {
            const PlugInfo *pi = plug_info(i);
            if (!plugins_matches(pi)) continue;
            const char *maker = pi->vendor[0] ? pi->vendor : "No maker";
            int seen = 0;
            for (int k = 0; k < nmakers && !seen; k++) seen = !strcmp(makers[k], maker);
            if (!seen && nmakers < 256) snprintf(makers[nmakers++], sizeof makers[0], "%s", maker);
        }
        if (!nmakers) {
            text(x, y, "No plugin matches that search and filter.", DIM);
            y += font_h + 12;
        }
        for (int m = 0; m < nmakers; m++) {
            int count = 0;
            for (int i = 0; i < n; i++) {
                const PlugInfo *pi = plug_info(i);
                if (plugins_matches(pi) && !strcmp(pi->vendor[0] ? pi->vendor : "No maker", makers[m])) count++;
            }
            int known = npfold;
            int *fold = plugins_fold_for(makers[m]);
            if (fold && npfold > known && count > 12) *fold = 1;   /* a long list starts folded */
            int open = !fold || !*fold || plugins_q[0];           /* a search shows what it found */
            SDL_Rect hd = {x, y, w, font_h + 10};
            if (plugins_group_n < 256) plugins_group_r[plugins_group_n++] = hd;
            fill(hd, PANEL3);
            int tx = x + 16;
            if (fold) {
                int cx = x + 7, cy = y + 5 + font_h / 2;
                if (open) {
                    line(cx - 4, cy - 2, cx + 4, cy - 2, HEAD);
                    line(cx - 3, cy - 1, cx + 3, cy - 1, HEAD);
                    line(cx - 2, cy, cx + 2, cy, HEAD);
                    line(cx - 1, cy + 1, cx + 1, cy + 1, HEAD);
                } else {
                    line(cx - 2, cy - 4, cx - 2, cy + 4, HEAD);
                    line(cx - 1, cy - 3, cx - 1, cy + 3, HEAD);
                    line(cx, cy - 2, cx, cy + 2, HEAD);
                    line(cx + 1, cy - 1, cx + 1, cy + 1, HEAD);
                }
            }
            snprintf(buf, sizeof buf, "%.60s  (%d)", makers[m], count);
            text_clip((SDL_Rect){tx, y + 3, w - (tx - x) - 6, font_h + 4}, tx, y + 3, buf, HEAD);
            if (hit(hd) && lpress && drag.kind == D_NONE) {
                if (fold) *fold = !*fold;
                lpress = 0;
            }
            tip(hd, "Maker: %s. Click to fold or open all their plugins", makers[m]);
            y += font_h + 12;
            if (!open) continue;
            for (int i = 0; i < n; i++) {
                const PlugInfo *pi = plug_info(i);
                if (!plugins_matches(pi) || strcmp(pi->vendor[0] ? pi->vendor : "No maker", makers[m])) continue;
                int tr = sel_track >= 0 && sel_track < P.ntracks ? sel_track : 0;
                int on = plugins_track_ref(i, tr);
                char kind[48];
                plugins_kind(pi, kind, sizeof kind);
                plug_found_where(pi->id, where, sizeof where);
                if (!plugins_found_n && !plugins_row0[0])
                    snprintf(plugins_row0, sizeof plugins_row0, "%.70s|%.10s|%.40s|%.80s", pi->name,
                             PLUG_FORMAT_NAMES[pi->format], pi->vendor, where);
                SDL_Rect row = {x, y, w, 2 * font_h + 13};
                fill(row, plugins_sel == i ? tone(ACCENT, 0.28f) : (m + i) % 2 ? PANEL : tone(PANEL, 1.1f));
                if (on >= 0) fill((SDL_Rect){x, y, 3, row.h}, ACCENT);
                if (plugins_found_n < 512) {
                    plugins_found_i[plugins_found_n] = i;
                    plugins_found_r[plugins_found_n] = row;
                    plugins_found_n++;
                }
                if (plugins_nrows < 512) plugins_list_r[plugins_nrows++] = row;
                int bh = 22, by = y + 3;
                SDL_Rect use = {0}, op = {0}, rem = {0};
                if (on >= 0) {
                    rem = (SDL_Rect){x + w - 60, by, 56, bh};
                    op = (SDL_Rect){x + w - 114, by, 50, bh};
                } else {
                    use = (SDL_Rect){x + w - 52, by, 48, bh};
                }
                snprintf(buf, sizeof buf, "%s", pi->name);
                text_clip((SDL_Rect){x + 8, y + 3, w - (on >= 0 ? 124 : 64), font_h + 2}, x + 8, y + 3, buf, TEXT);
                if (on >= 0)
                    snprintf(buf, sizeof buf, "%s  %s  ·  on track", PLUG_FORMAT_NAMES[pi->format], kind);
                else
                    snprintf(buf, sizeof buf, "%s  %s%s%s", PLUG_FORMAT_NAMES[pi->format], kind,
                             pi->vendor[0] ? "  " : "", pi->vendor);
                text_clip((SDL_Rect){x + 8, y + 5 + font_h, w - 8, font_h + 2}, x + 8, y + 5 + font_h, buf,
                          on >= 0 ? ACCENT : DIM);
                if (on >= 0) {
                    if (button(op, "Open", 0)) {
                        plugins_sel = i;
                        plugins_open_ref(on);
                    }
                    if (button(rem, "Remove", 0)) {
                        plugins_sel = i;
                        plugins_remove_from_track(i, tr);
                    }
                    tip(op, "Open %s's own window", pi->name);
                    tip(rem, "Take %s off %s", pi->name, P.tracks[tr].name);
                } else {
                    if (button(use, "Use", 0)) {
                        plugins_sel = i;
                        plugins_use_on_track(i, tr);
                    }
                    tip(use, "Use %s on %s: an instrument becomes its instrument, an effect goes in its rack",
                        pi->name, P.tracks[tr].name);
                }
                if (!hit(use) && !hit(op) && !hit(rem))
                    tip(row, "%s, %s, %s. Click to pick it; double-click to use it; drag it onto a track",
                        pi->name, kind, pi->vendor[0] ? pi->vendor : "no maker");
                if (hit(row) && lpress && drag.kind == D_NONE && !hit(use) && !hit(op) && !hit(rem)) {
                    plugins_sel = i;
                    if (ldouble) {
                        if (on >= 0) plugins_open_ref(on);
                        else plugins_use_on_track(i, tr);
                    } else {
                        drag = (typeof(drag)){.kind = D_PLUGPEND, .sample = i, .sx = mx, .sy = my};
                    }
                    lpress = 0;
                }
                y += 2 * font_h + 13;
            }
        }
        if (plugins_reveal && plugins_found_n) {
            SDL_Rect pr = plugins_pane_r;
            int top = pr.y + 40, bot = pr.y + pr.h - 8;
            if (plugins_found_r[0].y < top) plugins_scroll -= top - plugins_found_r[0].y;
            else if (plugins_found_r[0].y + plugins_found_r[0].h > bot)
                plugins_scroll += plugins_found_r[0].y + plugins_found_r[0].h - bot;
            plugins_reveal = 0;
        }
        if (plug_blocked_count()) {
            snprintf(buf, sizeof buf, "%d file%s crashed or hung while scanned, so they're left out:",
                     plug_blocked_count(), plug_blocked_count() == 1 ? "" : "s");
            text(x, y + 4, buf, DIM);
            y += font_h + 8;
            for (int i = 0; i < plug_blocked_count() && i < 6; i++) {
                text_clip((SDL_Rect){x + 8, y, w - 8, font_h + 2}, x + 8, y, plug_blocked(i), DIM);
                y += font_h + 4;
            }
        }
        section_end(&y);
    }

    /* what to do with what's here */
    if (section_begin(x, &y, w, "USING THEM")) {
        y = wrapped(x, y, w, "Instrument sound: pick a row and Use (or Mixer > Track > Instrument sound). "
                    "It plays the track's notes, not your keyboard.", DIM) + 4;
        y = wrapped(x, y, w, "Effect: pick a row and Use, or drag it onto a track; it goes at the end of its rack.",
                    DIM) + 4;
        y = wrapped(x, y, w, "MIDI input (your keyboard) is picked in Settings > Input.", DIM) + 8;
        section_end(&y);
    }
    plugins_content_h = y - y0 + 12;
    return y;
}

/* Arrow keys walk the found rows, Enter uses the picked one, as in the library and other lists. */
int plugins_key(SDL_Keysym k)
{
    if (!plugins_open || plugins_found_n <= 0 || !hit(plugins_pane_r)) return 0;
    int pos = -1, n = plugins_found_n;
    for (int i = 0; i < n; i++)
        if (plugins_found_i[i] == plugins_sel) pos = i;
    if (k.sym == SDLK_UP || k.sym == SDLK_DOWN) {
        if (pos < 0) pos = k.sym == SDLK_UP ? n - 1 : 0;
        else pos += k.sym == SDLK_UP ? -1 : 1;
        pos = pos < 0 ? 0 : pos >= n ? n - 1 : pos;
        plugins_sel = plugins_found_i[pos];
        SDL_Rect pr = plugins_pane_r;
        SDL_Rect rr = plugins_found_r[pos];
        int top = pr.y + 40, bottom = pr.y + pr.h - 30;
        if (rr.y < top) plugins_scroll -= top - rr.y;
        else if (rr.y + rr.h > bottom) plugins_scroll += rr.y + rr.h - bottom;
        return 1;
    }
    if (k.sym == SDLK_RETURN || k.sym == SDLK_KP_ENTER) {
        if (plugins_sel < 0 || plugins_sel >= plug_count()) return 1;
        int tr = sel_track >= 0 && sel_track < P.ntracks ? sel_track : 0;
        int on = plugins_track_ref(plugins_sel, tr);
        if (on >= 0) plugins_open_ref(on);
        else plugins_use_on_track(plugins_sel, tr);
        return 1;
    }
    if (k.sym == SDLK_ESCAPE && plugins_sel >= 0) {
        plugins_sel = -1;
        return 1;
    }
    return 0;
}

void plugins_pane(void)
{
    SDL_Rect pane = panel_rect();
    int saved, inside = panel_begin(pane, &plugins_scroll, plugins_content_h, &saved);
    plugins_nrows = 0;
    plugins_found_n = 0;
    plugins_pane_r = pane;
    int x = pane.x + 14, w = pane.w - 28, y0 = pane.y + 10 - plugins_scroll;
    int y = plugins_content(x, y0, w - 14);
    plugins_content_h = y - y0 + 10;
    panel_end(pane, &plugins_scroll, plugins_content_h, inside, saved);
}

/* What a song wants that this computer doesn't have, in plain words; 0 when all is well. */
int plugins_missing_message(char *buf, size_t n)
{
    if (P.nplugs <= 0) return 0;
    plug_scan(NULL);
    buf[0] = 0;
    size_t at = 0;
    int told = 0;
    for (int i = 0; i < P.nplugs && told < 3; i++) {
        if (plug_find(P.plugs[i].id) >= 0) continue;
        int first = 1, nt = 0;
        if (at < n)
            at += (size_t)snprintf(buf + at, n - at, "%s\"%s\" isn't installed", at ? "; " : "", P.plugs[i].name);
        for (int t = 0; t < P.ntracks && at < n; t++)
            if (P.tracks[t].instrument == i + 1) {
                at += (size_t)snprintf(buf + at, n - at, "%s%s", first ? ": " : ", ", P.tracks[t].name);
                first = 0;
                nt++;
            }
        if (at < n && nt)
            at += (size_t)snprintf(buf + at, n - at, " play%s %s library sound%s", nt == 1 ? "s" : "",
                                   nt == 1 ? "its" : "their", nt == 1 ? "" : "s");
        told++;
    }
    return told != 0;
}

/* ---- "Keep as sounds": offline notes across the keyboard, as one library entry ---- */

int set_lo = 36, set_hi = 84, set_step = 3;   /* C2..C6, every third semitone */
double set_secs = 1.5;

static void set_note_name(int note, char *buf, size_t n)
{
    note_name(note, buf, n);
}

/* One library number per set: the first note is the header (it plays on its own and in the library),
 * the rest are hidden members. A note picks the nearest member by MIDI key. */
void keep_sounds(int track)
{
    if (track < 0 || track >= P.ntracks) return;
    Track *tr = &P.tracks[track];
    int is_synth = tr->synth;
    if (!is_synth && tr->instrument <= 0) {
        status("%s has no instrument: choose one before keeping sounds", tr->name);
        return;
    }
    if (is_synth && !tr->synth_sound.seconds) synth_plain(&tr->synth_sound);
    int notes[64], n = 0;
    int lo = set_lo < 0 ? 0 : set_lo > 127 ? 127 : set_lo;
    int hi = set_hi < 0 ? 0 : set_hi > 127 ? 127 : set_hi;
    int step = set_step < 1 ? 1 : set_step > 24 ? 24 : set_step;
    if (hi < lo) { int k = lo; lo = hi; hi = k; }
    for (int note = lo; note <= hi && n < 64; note += step) notes[n++] = note;
    if (n < 1) {
        status("That range has no notes");
        return;
    }
    if (!is_synth) plugins_capture();
    long length = (long)((set_secs < 0.1 ? 0.1 : set_secs > 10 ? 10 : set_secs) * SR);
    char dir[700], base[96], name[128];
    user_dir("music", dir, sizeof dir);
    snprintf(name, sizeof name, "%s", tr->name);
    snprintf(base, sizeof base, "%.40s", tr->name);
    for (char *c = base; *c; c++)               /* it becomes part of a file name: nothing that could leave the folder */
        if (!isalnum((unsigned char)*c) && *c != '-' && *c != '_') *c = '_';
    int unsaved = 0;
    char setdir[900] = "";
    if (!is_synth) {
        snprintf(setdir, sizeof setdir, "%s/tinydaw/Sets", dir);
        make_dirs(setdir);
    }
    int made = 0;
    int idx[64], mnote[64];
    for (int i = 0; i < n; i++) {
        char nn[16], sn[128];
        set_note_name(notes[i], nn, sizeof nn);
        float *d = NULL;
        long len = 0;
        if (is_synth) {
            SynthSound q = tr->synth_sound;
            q.note = notes[i];
            q.seconds = (double)length / SR + (q.patch.release > 0 ? q.patch.release : 0.02);
            d = render_synth(&q, &len);
            if (!d) continue;
            snprintf(sn, sizeof sn, "%.90s %s", name, nn);
            int si = sample_add(&P, sn, d, len);
            if (si < 0) { free(d); continue; }
            P.samples[si].synth = 1;
            P.samples[si].syn = q;
            mnote[made] = notes[i];
            idx[made++] = si;
        } else {
            d = render_track_note(&P, track, notes[i], length, &len);
            if (!d) continue;
            snprintf(sn, sizeof sn, "%.90s %s", name, nn);
            int si = sample_add(&P, sn, d, len);
            if (si < 0) { free(d); continue; }
            char path[1024], err[200];
            snprintf(path, sizeof path, "%s/%.20s-%s-%u.wav", setdir, base, nn, (unsigned)(SDL_GetTicks() + i));
            if (sample_write_wav(&P.samples[si], path, err, sizeof err) == 0)
                snprintf(P.samples[si].path, sizeof P.samples[si].path, "%s", path);
            else unsaved++;

            mnote[made] = notes[i];
            idx[made++] = si;
        }
    }
    if (!made) {
        status("Couldn't render the set");
        return;
    }
    int head = idx[0];
    for (int i = 0; i < made; i++)
        if (i) P.samples[idx[i]].hidden = 1;
    char nlo[16], nhi[16];
    set_note_name(lo, nlo, sizeof nlo);
    set_note_name(hi, nhi, sizeof nhi);
    snprintf(P.samples[head].name, sizeof P.samples[head].name, "Set: %.45s %s-%s/%d", name, nlo, nhi, step);
    P.samples[head].set = 1;
    P.samples[head].nset = made;
    for (int i = 0; i < made; i++) {
        P.samples[head].setnote[i] = mnote[i];
        P.samples[head].setchild[i] = i ? idx[i] : -1;
    }
    P.samples[head].hidden = 0;
    lib_flash = head;
    lib_flash_at = SDL_GetTicks();
    history_check();
    if (unsaved) status("Kept %d notes, but %d couldn't be saved in %s: the set lasts until you close the song", made, unsaved, setdir);
    else status("Kept \"%s\" in the library: %d notes", P.samples[head].name, made);
}

/* ---- a track's instrument in one step: a scanned plugin, the Synth, or its library sound ---- */

void track_instrument_label(const Track *t, char *buf, size_t n)
{
    if (!t) { snprintf(buf, n, "Library sound"); return; }
    if (t->sf_path[0]) {
        const char *b = strrchr(t->sf_path, '/');
        b = b ? b + 1 : t->sf_path;
        const char *nm = t->sf ? sf_name((const SfInstrument *)t->sf) : b;
        snprintf(buf, n, "%s: %.48s%s", t->sf_kind == 2 ? "SFZ" : "SF2", nm, t->sf ? "" : " (missing)");
        return;
    }
    if (t->midi_out[0]) {
        snprintf(buf, n, "MIDI: %.42s, ch %d%s", t->midi_out, t->midi_ch ? t->midi_ch : 1,
                 midi_out_has_port(t->midi_out) ? "" : " (missing)");
        return;
    }
    if (t->synth) { snprintf(buf, n, "Synth"); return; }
    if (t->instrument > 0 && t->instrument <= P.nplugs) {
        snprintf(buf, n, "%s", P.plugs[t->instrument - 1].name);
        return;
    }
    snprintf(buf, n, "Library sound");
}

/* act: a scanned plugin index, or TI_*. Undoable in one step, as choosing an instrument should be. */
void track_instrument_choose(int track, int act)
{
    if (track < 0 || track >= P.ntracks) return;
    Track *t = &P.tracks[track];
    if (act == TI_LIBRARY) {
        LOCK();
        t->synth = 0;
        t->instrument = 0;
        t->synth_prev_instrument = 0;
        t->sf = NULL; t->sf_path[0] = 0; t->sf_kind = 0; t->sf_bank = t->sf_program = 0;
        UNLOCK();
        status("%s plays its library sound again", t->name);
        history_check();
        return;
    }
    if (act == TI_MIDI) {
        track_midi_picker(track);
        return;
    }
    if (act == TI_SF) {
        sf_file_dialog(track);
        return;
    }
    if (act == TI_SYNTH) {
        LOCK();
        t->sf = NULL; t->sf_path[0] = 0; t->sf_kind = 0; t->sf_bank = t->sf_program = 0;
        track_synth_on(&P, track);
        UNLOCK();
        status("%s plays the Synth: its note clips and live keys use it", t->name);
        history_check();
        return;
    }
    if (act == TI_WINDOW) {
        if (t->synth) ws_show(RI_SYNTH);
        else if (t->instrument > 0) plugin_window_toggle(t->instrument - 1);
        return;
    }
    if (act == TI_MORE) { show_panel(RI_PLUGINS); return; }
    plug_scan(NULL);
    if (act < 0 || act >= plug_count() || !plug_info(act)->instrument) return;
    const PlugInfo *pl = plug_info(act);
    LOCK();
    int ref = plugref_add(&P, pl->id, pl->name);
    UNLOCK();
    if (ref < 0) { status("This song has as many plugins as it can (%d)", MAX_PLUGS); return; }
    LOCK();
    t->synth = 0;
    t->instrument = ref + 1;
    t->synth_prev_instrument = 0;
    t->sf = NULL; t->sf_path[0] = 0; t->sf_kind = 0; t->sf_bank = t->sf_program = 0;
    UNLOCK();
    status("%s plays %s now: its note clips and live keys use it", t->name, pl->name);
    history_check();
}

/* The right-click / Inspector list. "Play this track with..." in one click, and the way back. */
void track_instrument_menu(int track)
{
    enum { MAXM = 10 };
    static char tick[10][128];
    const char *labels[MAXM];
    int acts[MAXM], en[MAXM], n = 0;
    plug_scan(NULL);
    int cur_ref = track >= 0 && track < P.ntracks ? P.tracks[track].instrument - 1 : -1;
    int synth_on = track >= 0 && track < P.ntracks && P.tracks[track].synth;
    int library_on = track >= 0 && track < P.ntracks && !synth_on && cur_ref < 0;
    snprintf(tick[n], sizeof tick[n], "%sLibrary sound", library_on ? "\xE2\x9C\x93 " : "");
    labels[n] = tick[n]; acts[n] = TI_LIBRARY; en[n++] = 1;
    snprintf(tick[n], sizeof tick[n], "%sSynth", synth_on ? "\xE2\x9C\x93 " : "");
    labels[n] = tick[n]; acts[n] = TI_SYNTH; en[n++] = 1;
    if (track >= 0 && track < P.ntracks && P.tracks[track].sf_path[0]) {
        const char *b = strrchr(P.tracks[track].sf_path, '/'); b = b ? b + 1 : P.tracks[track].sf_path;
        snprintf(tick[n], sizeof tick[n], "\xE2\x9C\x93 %.96s", b);
    } else snprintf(tick[n], sizeof tick[n], "SoundFont / SFZ...");
    labels[n] = tick[n]; acts[n] = TI_SF; en[n++] = 1;
    if (track >= 0 && track < P.ntracks && P.tracks[track].midi_out[0]) {
        snprintf(tick[n], sizeof tick[n], "\xE2\x9C\x93 MIDI: %.76s, ch %d", P.tracks[track].midi_out,
                 P.tracks[track].midi_ch ? P.tracks[track].midi_ch : 1);
    } else snprintf(tick[n], sizeof tick[n], "MIDI out...");
    labels[n] = tick[n]; acts[n] = TI_MIDI; en[n++] = 1;
    int ni = 0;
    for (int i = 0; i < plug_count(); i++) ni += plug_info(i)->instrument != 0;
    int shown = 0;
    for (int i = 0; i < plug_count() && n < MAXM - 2; i++)
        if (plug_info(i)->instrument) {
            int here = cur_ref >= 0 && cur_ref < P.nplugs && !strcmp(P.plugs[cur_ref].id, plug_info(i)->id);
            snprintf(tick[n], sizeof tick[n], "%s%.88s", here ? "\xE2\x9C\x93 " : "", plug_info(i)->name);
            labels[n] = tick[n]; acts[n] = i; en[n++] = 1;
            shown++;
        }
    if (cur_ref >= 0 && cur_ref < P.nplugs && n < MAXM) {
        int found = plug_find(P.plugs[cur_ref].id) >= 0;
        if (!found) {                            /* the song's instrument is not installed here */
            snprintf(tick[n], sizeof tick[n], "\xE2\x9C\x93 %.80s (not installed)", P.plugs[cur_ref].name);
            labels[n] = tick[n]; acts[n] = TI_WINDOW; en[n++] = 0;
        }
    }
    if (ni > shown) {
        labels[n] = "More instruments in Plugins...";
        acts[n] = TI_MORE;
        en[n++] = 1;
    }
    if (cur_ref >= 0 && cur_ref < P.nplugs && plug_find(P.plugs[cur_ref].id) >= 0 && n < MAXM) {
        labels[n] = "Open its window";
        acts[n] = TI_WINDOW;
        en[n++] = 1;
    }
    cm_open_list(CM_TRACKINST, track, labels, acts, en, n);
}

/* F: the track menu. The instrument submenu keeps the long list; these three are the track's own
 * actions, and Delete asks first. */
void track_menu(int track)
{
    char inst[96];
    if (track < 0 || track >= P.ntracks) return;
    track_instrument_label(&P.tracks[track], inst, sizeof inst);
    static char lab[5][160];
    snprintf(lab[0], sizeof lab[0], "\xE2\x9C\x93 Instrument: %.80s", inst);
    char rl[48];
    snprintf(lab[1], sizeof lab[1], "Record from: %s", track_rec_label(&P.tracks[track], rl, sizeof rl));
    const char *labels[5] = {lab[0], lab[1], "Rename track", "Duplicate track", "Delete track..."};
    const int acts[5] = {TRA_INSTRUMENT, TRA_RECINPUT, TRA_RENAME, TRA_DUPLICATE, TRA_DELETE};
    const int en[5] = {1, 1, 1, P.ntracks < MAX_TRACKS, P.ntracks > 1};
    cm_open_list(CM_TRACKMENU, track, labels, acts, en, 5);
}

/* a track's instrument: a plugin that plays its note clips (and the keyboard, on the instrument track) */
int instrument_section(int x, int y, int w, Track *t)
{
    enum { MAXP = 128 };
    static const char *names[MAXP + 1];
    static char pn[MAXP][110];
    static int pidx[MAXP];
    int n = 0, cur = 0, ref = t->instrument - 1;
    names[n++] = "None: note clips play a sound";
    plug_scan(NULL);
    for (int i = 0; i < plug_count() && n <= MAXP; i++)
        if (plug_info(i)->instrument) {
            snprintf(pn[n - 1], sizeof pn[0], "%s (%s)", plug_info(i)->name, PLUG_FORMAT_NAMES[plug_info(i)->format]);
            pidx[n - 1] = i;
            if (ref >= 0 && ref < P.nplugs && !strcmp(plug_info(i)->id, P.plugs[ref].id)) cur = n;
            names[n] = pn[n - 1];
            n++;
        }
    int ww = w - 78, pick = cur, found = n - 1;      /* entries 1..found are the plugins */
    if (ref >= 0 && ref < P.nplugs && !cur) {        /* the song's instrument isn't installed here */
        static char missing[140];
        snprintf(missing, sizeof missing, "%s (not installed)", P.plugs[ref].name);
        names[n] = missing;
        pick = cur = n++;
    }
    if (dropdown((SDL_Rect){x, y, ww, 26}, "Instrument sound: ", names, n, &pick, 0) && pick != cur && pick <= found) {
        int nr = 0;
        if (pick > 0) {
            const PlugInfo *pl = plug_info(pidx[pick - 1]);
            LOCK();
            nr = plugref_add(&P, pl->id, pl->name) + 1;
            UNLOCK();
            if (nr <= 0) status("This song has as many plugins as it can (%d)", MAX_PLUGS);
            else status("%s is this track's instrument sound now: it plays its note clips", pl->name);
        }
        if (pick == 0 || nr > 0) {
            LOCK();
            t->instrument = nr;
            UNLOCK();
        }
    }
    tip((SDL_Rect){x, y, ww, 26}, "The instrument sound (a virtual instrument): a plugin that plays this track's "
                                  "note clips, and on the instrument track your MIDI input, instead of pitching a sound");
    PlugInst *pi = t->instrument > 0 ? mixer_plugin(MX, t->instrument - 1) : NULL;
    if (pi && plug_has_gui(pi)) {
        SDL_Rect wb = {x + ww + 6, y, 72, 26};
        if (button(wb, "Window", plugin_window_open(t->instrument - 1) || plug_gui_is_open(pi))) plugin_window_toggle(t->instrument - 1);
        tip(wb, "Its own window, with all its controls");
    }
    y += 32;
    if (t->instrument > 0) {
        RackFx as_slot = {FXR_PLUGIN, 1, {(float)(t->instrument - 1)}};
        y = plugin_params(x - 16, y, w + 16, &as_slot, MAX_TRACKS + MAX_BUSES, 0);
    }
    if (t->synth || t->instrument > 0) {         /* sets: notes across the keyboard, kept offline */
        int ti = (int)(t - P.tracks);
        text(x, y + 4, "KEEP AS SOUNDS", DIM);
        y += font_h + 10;
        double low = set_lo, high = set_hi, every = set_step, secs = set_secs;
        int hw = (w - 8) / 2;
        number((SDL_Rect){x, y, hw, 26}, "Low note", &low, 0, 127, 1, "%.0f");
        number((SDL_Rect){x + hw + 8, y, hw, 26}, "High note", &high, 0, 127, 1, "%.0f");
        y += 30;
        number((SDL_Rect){x, y, hw, 26}, "Every", &every, 1, 24, 1, "%.0f st");
        number((SDL_Rect){x + hw + 8, y, hw, 26}, "Length", &secs, 0.1, 10, 0.1, "%.2f s");
        set_lo = (int)lround(low);
        set_hi = (int)lround(high);
        set_step = (int)lround(every);
        set_secs = secs;
        y += 32;
        if (button((SDL_Rect){x, y, w, 28}, "Keep as sounds", 0)) keep_sounds(ti);
        tip((SDL_Rect){x, y, w, 28}, "Render the notes in this range through the instrument, offline, into the "
            "library as one set. It plays without the plugin installed, picking the nearest sampled note");
        y += 34;
    }
    {
        int ti = (int)(t - P.tracks);
        char rl[48], label[96];
        snprintf(label, sizeof label, "Record input: %s", track_rec_label(t, rl, sizeof rl));
        if (button((SDL_Rect){x, y, w, 28}, label, 0)) track_rec_picker(ti);
        tip((SDL_Rect){x, y, w, 28}, "Which input(s) an armed track records; several tracks can share one");
        y += 34;
    }
    return y + 4;
}

/* ---- the effect rack: up to eight effects in order, each with on/off, its knobs, up/down and remove */

/* The Mixer page's own + Add effect: on every tab, not only under Track, because adding one is a
 * common task and should not be hidden behind a tab or a scroll. It adds to the same target the
 * Track page's rack does (the selection, or the selected track). */
SDL_Rect mixer_add_r;

static int mixer_add_effect_row(int x, int y, int w)
{
    static const char *names[FXR_KINDS + 1];
    static int pick;
    names[0] = "+ Add effect";
    for (int k = 0; k < FXR_KINDS; k++) names[k + 1] = RACK_KINDS[k].name;
    mixer_add_r = (SDL_Rect){x, y, w, 26};
    if (dropdown(mixer_add_r, "", names, FXR_KINDS + 1, &pick, 0) && pick > 0) {
        int added = mixer_add_effect(pick - 1);
        if (added == 1) status("Added a %s to the rack. Its controls are on Mixer > Track", RACK_KINDS[pick - 1].name);
        else if (added > 1) status("Added a %s to %d tracks' racks", RACK_KINDS[pick - 1].name, added);
        else status("Those racks are full (%d effects)", RACK_SLOTS);
        pick = 0;
    }
    tip(mixer_add_r, "Add an effect to the target track(s), at the end of the rack (up to %d)", RACK_SLOTS);
    return y + 30;
}

int rack_editor(int x, int y, int w, Rack *rk, int key)
{
    char buf[96];
    for (int s = 0; s < rk->n; s++) {
        RackFx *f = &rk->fx[s];
        const RackKind *kd = RACK_KIND(f->kind);
        SDL_Rect hd = {x, y, w, 26};
        fill(hd, f->on ? tone(PANEL2, 1.1f) : PANEL2);
        if (button((SDL_Rect){x, y, 44, 26}, f->on ? "On" : "Off", f->on)) {
            LOCK();
            f->on = !f->on;
            UNLOCK();
        }
        tip((SDL_Rect){x, y, 44, 26}, "Turn it off to hear the sound without it");
        int ref = f->kind == FXR_PLUGIN ? (int)f->p[0] : -1;
        snprintf(buf, sizeof buf, "%d  %s", s + 1, ref >= 0 && ref < P.nplugs ? P.plugs[ref].name : kd->name);
        int win_w = ref >= 0 && plug_has_gui(mixer_plugin(MX, ref)) ? 70 : 0;
        if (win_w) {
            SDL_Rect wb = {x + w - 3 * 28 - win_w - 2, y, win_w, 26};
            if (button(wb, "Window", plugin_window_open(ref) || plug_gui_is_open(mixer_plugin(MX, ref)))) plugin_window_toggle(ref);
            tip(wb, "Its own window, with all its controls");
        }
        text_clip((SDL_Rect){x + 50, y, w - 50 - 3 * 28 - win_w, 26}, x + 52, y + 6, buf, f->on ? HEAD : DIM);
        tip((SDL_Rect){x + 50, y, w - 50 - 3 * 28, 26}, "%s", ref >= 0 ? "A plugin (CLAP)" : kd->about);
        int bx = x + w - 3 * 28;
        if (button2((SDL_Rect){bx, y, 26, 26}, "^", 0, s > 0)) {          /* earlier */
            LOCK();
            RackFx t = rk->fx[s - 1];
            rk->fx[s - 1] = rk->fx[s];
            rk->fx[s] = t;
            UNLOCK();
        }
        tip((SDL_Rect){bx, y, 26, 26}, "Earlier in the rack (the order matters: drive then filter isn't filter then drive)");
        if (button2((SDL_Rect){bx + 28, y, 26, 26}, "v", 0, s + 1 < rk->n)) {   /* later */
            LOCK();
            RackFx t = rk->fx[s + 1];
            rk->fx[s + 1] = rk->fx[s];
            rk->fx[s] = t;
            UNLOCK();
        }
        tip((SDL_Rect){bx + 28, y, 26, 26}, "Later in the rack");
        if (button((SDL_Rect){bx + 56, y, 26, 26}, "x", 0)) {
            LOCK();
            memmove(&rk->fx[s], &rk->fx[s + 1], (size_t)(rk->n - s - 1) * sizeof(RackFx));
            rk->n--;
            UNLOCK();
            status("Took the %s out of the rack. Ctrl+Z puts it back", kd->name);
            break;
        }
        tip((SDL_Rect){bx + 56, y, 26, 26}, "Take it out of the rack");
        y += 30;
        if (f->kind == FXR_PLUGIN) {
            y = plugin_params(x, y, w, f, key, s);
            continue;
        }
        int per = 3, kw = (w - 16 - (per - 1) * 6) / per;
        for (int k = 0; k < kd->np; k++) {
            SDL_Rect kr = {x + 16 + (k % per) * (kw + 6), y + (k / per) * 30, kw, 26};
            if (kd->choices[k]) {                  /* a choice: click to go round them */
                int nchoice = 0;
                while (kd->choices[k][nchoice]) nchoice++;
                int cur = (int)lroundf(f->p[k]);
                cur = cur < 0 ? 0 : cur >= nchoice ? nchoice - 1 : cur;
                snprintf(buf, sizeof buf, "%s: %s", kd->pname[k], kd->choices[k][cur]);
                if (button(kr, buf, 0)) {
                    LOCK();
                    f->p[k] = (float)((cur + 1) % nchoice);
                    UNLOCK();
                }
            } else if (kd->log[k]) {               /* dragged on a log scale */
                static double lpos[MAX_TRACKS + MAX_BUSES + 1][RACK_SLOTS][FXR_PARAMS];
                double *lp = &lpos[key][s][k];
                if (!(drag.kind == D_NUM && drag.num == lp)) *lp = log(f->p[k] / kd->lo[k]) / log(kd->hi[k] / kd->lo[k]);
                double val = kd->lo[k] * pow(kd->hi[k] / kd->lo[k], *lp);
                char shown[32];
                snprintf(shown, sizeof shown, kd->fmt[k], val);
                number_text(kr, kd->pname[k], lp, 0, 1, 0.002, shown);
                float nv = (float)(kd->lo[k] * pow(kd->hi[k] / kd->lo[k], *lp));
                if (fabsf(nv - f->p[k]) > 1e-4f * fabsf(nv) + 1e-6f) {
                    LOCK();
                    f->p[k] = nv;
                    UNLOCK();
                }
            } else {
                fnumber(kr, kd->pname[k], &f->p[k], kd->lo[k], kd->hi[k], (kd->hi[k] - kd->lo[k]) / 400, kd->fmt[k]);
            }
        }
        y += ((kd->np + per - 1) / per) * 30 + 6;
    }
    if (rk->n < RACK_SLOTS) {                      /* + an effect: the built-in ones, then the plugins found */
        enum { MAXP = 128 };
        static const char *knames[FXR_KINDS + 1 + MAXP];
        static char pnames[MAXP][110];
        static int pidx[MAXP];
        int n = 0, np = 0;
        knames[n++] = "+ Add an effect...";
        for (int k = 0; k < FXR_KINDS; k++) knames[n++] = RACK_KINDS[k].name;
        plug_scan(NULL);
        for (int i = 0; i < plug_count() && np < MAXP; i++)
            if (plug_info(i)->effect) {
                snprintf(pnames[np], sizeof pnames[np], "Plugin: %s (%s)", plug_info(i)->name, PLUG_FORMAT_NAMES[plug_info(i)->format]);
                pidx[np] = i;
                knames[n++] = pnames[np++];
            }
        static int pick[MAX_TRACKS + MAX_BUSES + 1];
        pick[key] = 0;
        if (dropdown((SDL_Rect){x, y, w < 260 ? w : 260, 26}, "", knames, n, &pick[key], 0) && pick[key] > 0) {
            if (pick[key] <= FXR_KINDS) {
                LOCK();
                rack_fx_init(&rk->fx[rk->n++], pick[key] - 1);
                UNLOCK();
                status("Added a %s to the rack, after what's there. Its arrows move it", RACK_KINDS[pick[key] - 1].name);
            } else {
                const PlugInfo *pl = plug_info(pidx[pick[key] - 1 - FXR_KINDS]);
                LOCK();
                int ref = plugref_add(&P, pl->id, pl->name);
                if (ref >= 0) rk->fx[rk->n++] = (RackFx){FXR_PLUGIN, 1, {(float)ref}};
                UNLOCK();
                if (ref < 0) status("This song has as many plugins as it can (%d)", MAX_PLUGS);
                else status("Added %s to the rack. Its settings are below it", pl->name);
            }
        }
        tip((SDL_Rect){x, y, w < 260 ? w : 260, 26}, "Add an effect at the end of the rack (up to %d)", RACK_SLOTS);
        y += 34;
    } else {
        text(x, y + 4, "The rack is full (8 effects)", DIM);
        y += font_h + 12;
    }
    return y;
}

/* where a track plays (the master or a bus), and its sends to the buses beyond the delay and reverb */
int output_section(int x, int y, int w, Track *t)
{
    static char names[MAX_BUSES + 1][48];
    static const char *ptr[MAX_BUSES + 1];
    snprintf(names[0], sizeof names[0], "Master");
    ptr[0] = names[0];
    for (int b = 0; b < P.nbuses; b++) {
        snprintf(names[b + 1], sizeof names[0], "Bus: %s", P.buses[b].name);
        ptr[b + 1] = names[b + 1];
    }
    static int pick;
    pick = t->out <= P.nbuses ? t->out : 0;
    int hw = (w - 8) / 2;
    if (dropdown((SDL_Rect){x, y, hw, 26}, "Output: ", ptr, P.nbuses + 1, &pick, 0)) {
        LOCK();
        t->out = pick;
        UNLOCK();
        status(pick ? "This track now plays into the %s bus (its fader, pan and rack), not straight to the master"
                    : "This track plays straight to the master", pick ? P.buses[pick - 1].name : "");
    }
    tip((SDL_Rect){x, y, hw, 26}, "Where the track plays: the master, or a bus that sums several tracks (Mixer > Buses)");
    y += 32;
    int k = 0, sw = (w - 8) / 2;
    for (int b = 2; b < P.nbuses; b++, k++) {
        char lab[48];
        snprintf(lab, sizeof lab, "To %.20s", P.buses[b].name);
        fnumber((SDL_Rect){x + (k % 2) * (sw + 8), y + (k / 2) * 30, sw, 26}, lab, &t->send[b], 0, 1, 0.004, "%.2f");
    }
    if (k) y += ((k + 1) / 2) * 30;
    return y + 6;
}

/* Mixer > Buses: the delay and reverb returns and your own buses, each with a fader, pan, mute and rack */
int sel_bus;                                    /* the bus the Buses tab shows */

int bus_add(const char *name)                   /* a new bus (index), or -1 when there are MAX_BUSES */
{
    if (P.nbuses >= MAX_BUSES) return -1;
    LOCK();
    Bus *nb = &P.buses[P.nbuses];
    memset(nb, 0, sizeof *nb);
    nb->volume = 1;
    if (name) snprintf(nb->name, sizeof nb->name, "%.31s", name);
    else snprintf(nb->name, sizeof nb->name, "Bus %d", P.nbuses - 1);
    int b = P.nbuses++;
    UNLOCK();
    return b;
}

int buses_tab(int x, int y, int w)
{
    char buf[120];
    if (sel_bus >= P.nbuses) sel_bus = P.nbuses - 1;
    if (section_begin(x, &y, w, "BUSES")) {
    mix_controls |= 1u << MIXCTL_BUS_LIST;
    for (int b = 0; b < P.nbuses; b++) {
        Bus *bs = &P.buses[b];
        SDL_Rect row = {x, y, w, 28};
        int on = b == sel_bus;
        fill(row, on ? PANEL3 : PANEL2);
        if (on) outline(row, ACCENT);
        int users = 0;
        for (int t = 0; t < P.ntracks; t++)
            users += P.tracks[t].out == b + 1 || (b == BUS_DELAY ? P.tracks[t].delay_send > 0 : b == BUS_REVERB ? P.tracks[t].reverb_send > 0 : P.tracks[t].send[b] > 0);
        snprintf(buf, sizeof buf, "%s%s", bs->name, b < 2 ? " (the shared effect)" : "");
        text_clip((SDL_Rect){x + 8, y, w / 2, 28}, x + 8, y + 7, buf, on ? HEAD : TEXT);
        snprintf(buf, sizeof buf, "%d track%s, %d effect%s%s", users, users == 1 ? "" : "s", bs->rack.n, bs->rack.n == 1 ? "" : "s",
                 bs->mute ? ", muted" : "");
        text_clip((SDL_Rect){x + w / 2, y, w / 2 - 8, 28}, x + w / 2, y + 7, buf, DIM);
        if (hit(row) && lpress && drag.kind == D_NONE) {
            lpress = 0;
            sel_bus = b;
        }
        y += 30;
    }
    if (button2((SDL_Rect){x, y + 2, 140, 28}, "+ New bus", 0, P.nbuses < MAX_BUSES)) {
        int nb = bus_add(NULL);
        if (nb >= 0) sel_bus = nb;
        status("A new bus: set a track's Output to it (Mixer > Track) to group tracks, or send to it");
    }
    tip((SDL_Rect){x, y + 2, 140, 28}, "A bus sums the tracks played into it (a group) or sent to it, through its own rack");
    y += 40;
    section_end(&y);
    }
    Bus *bs = &P.buses[sel_bus];
    snprintf(buf, sizeof buf, "%s", sel_bus == BUS_DELAY ? "THE DELAY BUS" : sel_bus == BUS_REVERB ? "THE REVERB BUS" : "THIS BUS");
    if (section_begin(x, &y, w, buf)) {
    mix_controls |= 1u << MIXCTL_BUS_DETAIL;
    if (sel_bus >= 2) {
        textfield((SDL_Rect){x, y, w - 120, 26}, bs->name, sizeof bs->name, 0, "name");
        if (button((SDL_Rect){x + w - 110, y, 110, 26}, "Remove bus", 0)) {
            int gone = sel_bus;
            LOCK();
            for (int t = 0; t < MAX_TRACKS; t++) {      /* its tracks go to the master; sends move down with the buses */
                Track *tr = &P.tracks[t];
                if (tr->out == gone + 1) tr->out = 0;
                else if (tr->out > gone + 1) tr->out--;
                memmove(&tr->send[gone], &tr->send[gone + 1], (size_t)(MAX_BUSES - gone - 1) * sizeof(float));
                tr->send[MAX_BUSES - 1] = 0;
            }
            memmove(&P.buses[gone], &P.buses[gone + 1], (size_t)(P.nbuses - gone - 1) * sizeof(Bus));
            P.nbuses--;
            UNLOCK();
            sel_bus = gone - 1;
            status("Removed the bus: its tracks play to the master again. Ctrl+Z brings it back");
            return y + 30;
        }
        y += 32;
    } else {
        y = wrapped(x, y, w, sel_bus == BUS_DELAY
                              ? "The delay every track's Delay send feeds. Its echoes are set under Effects; anything in its rack "
                                "comes after them."
                              : "The reverb every track's Reverb send feeds. Its room is set under Effects; anything in its rack "
                                "comes after it.", DIM) + 6;
    }
    int tw = (w - 16) / 3;
    fnumber((SDL_Rect){x, y, tw, 26}, "Level", &bs->volume, 0, 1.5, 0.004, "%.2f");
    double *pd = fproxy(&bs->pan);
    char pb[24];
    pan_text((float)*pd, pb, sizeof pb);
    number_text((SDL_Rect){x + tw + 8, y, tw, 26}, "Pan", pd, -1, 1, 0.005, pb);
    fcommit(&bs->pan, pd);
    if (button((SDL_Rect){x + 2 * (tw + 8), y, tw, 26}, bs->mute ? "Muted" : "Mute", bs->mute)) {
        LOCK();
        bs->mute = !bs->mute;
        UNLOCK();
    }
    y += 32;
    if (sel_bus >= 2) {
        int hw = (w - 8) / 2;
        fnumber((SDL_Rect){x, y, hw, 26}, "To the delay", &bs->send_d, 0, 1, 0.004, "%.2f");
        fnumber((SDL_Rect){x + hw + 8, y, hw, 26}, "To the reverb", &bs->send_r, 0, 1, 0.004, "%.2f");
        y += 32;
    }
    section_end(&y);
    }
    y += 4;
    if (section_begin(x, &y, w, "ITS EFFECT RACK")) {
    y = rack_editor(x, y, w, &bs->rack, MAX_TRACKS + sel_bus);
    mix_controls |= 1u << MIXCTL_BUS_RACK;
    section_end(&y);
    }
    return y;
}

/* ---- smart track: mirror an edit onto the other tracks of a multi-track selection ----
 *
 * Effects live on tracks in the engine, so a selection that spans tracks is a set of targets. The
 * page shows the primary track; after it has been drawn, what changed on its strip and rack is
 * copied to the other targets. A rack takes a whole-copy edit when its shape (and plugin refs)
 * matches; when the tracks' racks differ, the matching slots get the same knobs and an added effect
 * is appended. Instruments and macro links are per-track identities, so they stay with the shown
 * track; the rack values a macro turns are mirrored with the rest of the rack. */

static int rack_shape_matches(const Rack *a, const Rack *b)
{
    if (a->n != b->n) return 0;
    for (int i = 0; i < a->n; i++) {
        if (a->fx[i].kind != b->fx[i].kind) return 0;
        if (a->fx[i].kind == FXR_PLUGIN && a->fx[i].p[0] != b->fx[i].p[0]) return 0;
    }
    return 1;
}

static void rack_mirror(const Rack *before, const Rack *after, Rack *other)
{
    if (rack_shape_matches(before, other)) {    /* the same rack: take the edit whole */
        *other = *after;
        return;
    }
    int n = before->n < after->n ? before->n : after->n;
    for (int i = 0; i < n && i < other->n; i++) {
        if (other->fx[i].kind != before->fx[i].kind) continue;
        if (other->fx[i].kind == FXR_PLUGIN && other->fx[i].p[0] != before->fx[i].p[0]) continue;
        if (after->fx[i].on != before->fx[i].on) other->fx[i].on = after->fx[i].on;
        if (after->fx[i].kind != FXR_PLUGIN) {
            const RackKind *kd = RACK_KIND(after->fx[i].kind);
            for (int k = 0; k < kd->np && k < FXR_PARAMS; k++)
                if (after->fx[i].p[k] != before->fx[i].p[k]) other->fx[i].p[k] = after->fx[i].p[k];
        }
    }
    for (int i = before->n; i < after->n && other->n < RACK_SLOTS; i++) other->fx[other->n++] = after->fx[i];
}

void mixer_track_mirror(const Track *before, const Track *after, Track *other)
{
#define MIR(f) do { if (after->f != before->f) other->f = after->f; } while (0)
    MIR(volume); MIR(pan); MIR(filter); MIR(cutoff); MIR(reso);
    MIR(drive); MIR(delay_send); MIR(reverb_send); MIR(duck); MIR(width);
    MIR(comp_on); MIR(comp_thresh); MIR(comp_ratio); MIR(comp_attack); MIR(comp_release); MIR(comp_makeup);
    MIR(out);
    for (int i = 0; i < 3; i++)
        if (after->eq[i] != before->eq[i]) other->eq[i] = after->eq[i];
    for (int i = 0; i < MAX_BUSES; i++)
        if (after->send[i] != before->send[i]) other->send[i] = after->send[i];
    rack_mirror(&before->rack, &after->rack, &other->rack);
#undef MIR
}

/* Mixer > Clips: the selected clips (the one clicked last shows its values; a change applies to all) */
int clips_page(int x, int y, int w)
{
    char buf[160];
    int hw = (w - 8) / 2, tw = (w - 16) / 3, rh = 34;
    if (section_begin(x, &y, w, "CLIP")) {
    if (selected >= 0 && selected < P.nclips) {
        Clip *c = &P.clips[selected];
        int many = sel_count();
        if (many > 1) snprintf(buf, sizeof buf, "%d clips selected: changes apply to all", many);
        else snprintf(buf, sizeof buf, "%s", P.samples[sample_base(&P, c->sample)].name);
        text_clip((SDL_Rect){x, y, w, font_h + 2}, x, y, buf, many > 1 ? HEAD : TEXT);
        y += font_h + 8;
        float g0 = c->gain_db;
        fnumber((SDL_Rect){x, y, hw, 26}, "Gain", &c->gain_db, -36, 12, 0.05, "%+.1f dB");
        if (c->gain_db != g0 && many > 1) {     /* move every selected clip's gain by the same amount */
            float d = c->gain_db - g0;
            LOCK();
            for (int i = 0; i < P.nclips; i++)
                if (csel[i] && i != selected) {
                    float v = P.clips[i].gain_db + d;
                    P.clips[i].gain_db = v < -36 ? -36 : v > 12 ? 12 : v;
                }
            UNLOCK();
        }
        mix_controls |= 1u << MIXCTL_CLIP_GAIN;
        static double semis;
        if (!(drag.kind == D_NUM && drag.num == &semis)) semis = clip_semis(c);
        number((SDL_Rect){x + hw + 8, y, hw, 26}, "Pitch", &semis, -24, 24, 0.08, "%+.0f st");
        if (drag.kind != D_NUM && (int)lround(semis) != clip_semis(c))
            for (int i = 0; i < P.nclips; i++)
                if (csel[i]) clip_variant(i, (int)lround(semis), clip_rev(&P.clips[i]));
        mix_controls |= 1u << MIXCTL_CLIP_PITCH;
        y += rh;
        c = &P.clips[selected];
        double fin = (double)c->fade_in / SR * 1000, fout = (double)c->fade_out / SR * 1000;
        double maxms = (double)c->length / SR * 1000;
        static double din, dout;
        if (!(drag.kind == D_NUM && drag.num == &din)) din = fin;
        if (!(drag.kind == D_NUM && drag.num == &dout)) dout = fout;
        number((SDL_Rect){x, y, tw, 26}, "In", &din, 0, maxms, 2, "%.0f ms");
        number((SDL_Rect){x + tw + 8, y, tw, 26}, "Out", &dout, 0, maxms, 2, "%.0f ms");
        if (din != fin || dout != fout) {
            LOCK();
            for (int i = 0; i < P.nclips; i++) {
                if (!csel[i]) continue;
                Clip *ci = &P.clips[i];
                long a = (long)llround(din / 1000 * SR), b = (long)llround(dout / 1000 * SR);
                if (a > ci->length) a = ci->length;
                if (a + b > ci->length) b = ci->length - a;
                if (din != fin) ci->fade_in = a;
                if (dout != fout) ci->fade_out = b < 0 ? 0 : b;
            }
            UNLOCK();
        }
        mix_controls |= 1u << MIXCTL_CLIP_FADES;
        if (button((SDL_Rect){x + 2 * (tw + 8), y, tw, 26}, "Reverse", clip_rev(c))) {
            int rev = !clip_rev(c);
            for (int i = 0; i < P.nclips; i++)
                if (csel[i]) clip_variant(i, clip_semis(&P.clips[i]), rev);
        }
        mix_controls |= 1u << MIXCTL_CLIP_REVERSE;
        y += rh;
        text(x, y, "Drag the squares on a clip's top corners to fade it", DIM);
        y += font_h + 14;
        section_end(&y);
        if (section_begin(x, &y, w, "PITCH BEND")) {
        y = clip_bend_editor(x, y, w);
        mix_controls |= 1u << MIXCTL_CLIP_BEND;
        section_end(&y);
        }
    } else {
        text(x, y, "Click a clip, or drag a box around several", DIM);
        y += font_h + 14;
        section_end(&y);
    }
    }
    return y;
}

/* Mixer > Track, and the console's Racks page: the target track's whole channel. */
int track_page(int x, int y, int w)
{
    char buf[160], b2[48];
    int hw = (w - 8) / 2, tw = (w - 16) / 3, rh = 34;
    if (P.ntracks <= 0) return y;
    if (sel_track < 0 || sel_track >= P.ntracks) sel_track = 0;
    MixTarget tg;
    mix_target(&tg);
    if (tg.track < 0 || tg.track >= P.ntracks) tg.track = 0;
    int pt = tg.track;
    int multi = tg.from_selection && tg.ntracks > 1;
    static Track before[MAX_TRACKS];
    if (multi)
        for (int i = 0; i < tg.ntracks; i++)
            if (tg.tracks[i] >= 0 && tg.tracks[i] < P.ntracks) before[tg.tracks[i]] = P.tracks[tg.tracks[i]];
    Track *t = &P.tracks[pt];

    y = mixer_target_bar(x, y, w);
    if (multi) {                                 /* say what is not mirrored */
        char note[160];
        snprintf(note, sizeof note, "The strip and rack edits above go to all %d tracks; instrument and macro links stay on %s.",
                 tg.ntracks, P.tracks[pt].name);
        y = wrapped(x, y, w, note, DIM) + 4;
    }
    if (section_begin(x, &y, w, "TRACK")) {
    fill((SDL_Rect){x, y + 4, 4, 18}, TRACK_COL[pt % MAX_TRACKS]);
    int pick = pt;
    if (track_dropdown((SDL_Rect){x + 10, y, w - 10, 26}, "Track ", &pick)) {
        sel_track = pick;
        if (tg.from_selection) {
            mixer_smart = 0;
            status("Effects aim at %s now; the selection is left alone", P.tracks[sel_track].name);
        }
        pt = sel_track;
        t = &P.tracks[pt];
        multi = 0;
    }
    mix_controls |= 1u << MIXCTL_TRACK_SELECT;
    y += rh;
    y = preset_row(x, y, w, PK_TRACK, t);
    mix_controls |= 1u << MIXCTL_TRACK_PRESET;
    fnumber((SDL_Rect){x, y, hw, 26}, "Volume", &t->volume, 0, 1.5, 0.004, "%.2f");
    double *pd = fproxy(&t->pan);
    pan_text((float)*pd, b2, sizeof b2);
    number_text((SDL_Rect){x + hw + 8, y, hw, 26}, "Pan", pd, -1, 1, 0.005, b2);
    fcommit(&t->pan, pd);
    mix_controls |= 1u << MIXCTL_TRACK_LEVELPAN;
    y += rh;
    {                                           /* automation overrides these while it has points */
        char au[120] = "";
        for (int p = 0; p < AUTO_PARAMS; p++)
            if (auto_lane(&P, pt, p, NULL)) {
                if (au[0]) strncat(au, ", ", sizeof au - strlen(au) - 1);
                strncat(au, AUTO_NAMES[p], sizeof au - strlen(au) - 1);
            }
        if (au[0]) {
            char line_[200];
            snprintf(line_, sizeof line_, "Automated: %s (the track's A lane sets them)", au);
            text_clip((SDL_Rect){x, y, w, font_h + 4}, x, y, line_, ACCENT);
            y += font_h + 10;
        }
    }
    static const char *FNAMES[FILT_TYPES] = {"Off", "Low-pass", "High-pass", "Band-pass"};
    text(x, y + 6, "Filter", DIM);
    int fcols = w < 420 ? 2 : 4;                /* two rows in a narrow dock, so no label overlaps */
    int fw = (w - 60 - (fcols - 1) * 4) / fcols;
    for (int k = 0; k < FILT_TYPES; k++)
        if (button((SDL_Rect){x + 60 + (k % fcols) * (fw + 4), y + (k / fcols) * 30, fw, 26}, FNAMES[k],
                   t->filter == k)) {
            LOCK();
            t->filter = k;
            UNLOCK();
        }
    mix_controls |= 1u << MIXCTL_TRACK_FILTER;
    y += ((FILT_TYPES + fcols - 1) / fcols - 1) * 30 + rh;
    double *cp = fproxy(&t->cutoff);
    static double cpos;                         /* cutoff is dragged on a log scale */
    if (!(drag.kind == D_NUM && drag.num == &cpos)) cpos = log(*cp / 20.0) / log(1000.0);
    double hz = 20 * pow(1000.0, cpos);
    if (hz >= 1000) snprintf(b2, sizeof b2, "%.2f kHz", hz / 1000);
    else snprintf(b2, sizeof b2, "%.0f Hz", hz);
    number_text((SDL_Rect){x, y, hw, 26}, "Cutoff", &cpos, 0, 1, 0.002, b2);
    *cp = 20 * pow(1000.0, cpos);
    fcommit(&t->cutoff, cp);
    fnumber((SDL_Rect){x + hw + 8, y, hw, 26}, "Resonance", &t->reso, 0, 1, 0.004, "%.2f");
    y += rh;
    static const char *EQN[3] = {"Low", "Mid", "High"};
    for (int k = 0; k < 3; k++)
        fnumber((SDL_Rect){x + k * (tw + 8), y, tw, 26}, EQN[k], &t->eq[k], -15, 15, 0.05, "%+.1f dB");
    mix_controls |= 1u << MIXCTL_TRACK_EQ;
    y += rh;
    fnumber((SDL_Rect){x, y, hw, 26}, "Drive", &t->drive, 0, 1, 0.004, "%.2f");
    snprintf(buf, sizeof buf, P.fx.sc_source >= 0 ? "Duck (by %d)" : "Duck", P.fx.sc_source + 1);
    double before_duck = t->duck;
    fnumber((SDL_Rect){x + hw + 8, y, hw, 26}, buf, &t->duck, 0, 1, 0.004, "%.2f");
    if (before_duck == 0 && t->duck > 0 && P.fx.sc_source < 0) {     /* pick a sidechain source: the kick */
        int src = pt == 0 ? 1 : 0;
        for (int k = 0; k < P.ntracks; k++)
            if (k != pt && (strstr(P.tracks[k].name, "Kick") || strstr(P.tracks[k].name, "kick"))) src = k;
        LOCK();
        P.fx.sc_source = src < P.ntracks ? src : -1;
        UNLOCK();
        status("Track %d now ducks this one: change it under Master effects", P.fx.sc_source + 1);
    }
    mix_controls |= 1u << MIXCTL_TRACK_DRIVE_DUCK;
    y += rh;
    fnumber((SDL_Rect){x, y, hw, 26}, "Delay send", &t->delay_send, 0, 1, 0.004, "%.2f");
    fnumber((SDL_Rect){x + hw + 8, y, hw, 26}, "Reverb send", &t->reverb_send, 0, 1, 0.004, "%.2f");
    mix_controls |= 1u << MIXCTL_TRACK_SENDS;
    y += rh + 8;
    section_end(&y);
    }
    if (section_begin(x, &y, w, "WIDTH AND COMPRESSOR")) {
    fnumber((SDL_Rect){x, y, hw, 26}, "Stereo width", &t->width, 0, 2, 0.004, "%.2f");
    if (button((SDL_Rect){x + hw + 8, y, hw, 26}, t->comp_on ? "Compressor: on" : "Compressor: off", t->comp_on)) {
        LOCK();
        t->comp_on = !t->comp_on;
        UNLOCK();
    }
    y += rh;
    fnumber((SDL_Rect){x, y, tw, 26}, "Threshold", &t->comp_thresh, -48, 0, 0.1, "%.0f dB");
    fnumber((SDL_Rect){x + tw + 8, y, tw, 26}, "Ratio", &t->comp_ratio, 1, 20, 0.02, "%.1f:1");
    fnumber((SDL_Rect){x + 2 * (tw + 8), y, tw, 26}, "Makeup", &t->comp_makeup, 0, 24, 0.05, "%+.1f dB");
    y += rh;
    fnumber((SDL_Rect){x, y, tw, 26}, "Attack", &t->comp_attack, 0.5, 200, 0.2, "%.0f ms");
    fnumber((SDL_Rect){x + tw + 8, y, tw, 26}, "Release", &t->comp_release, 20, 2000, 2, "%.0f ms");
    {
        LOCK();
        float gr = mixer_track_gr(MX, pt);
        UNLOCK();
        snprintf(buf, sizeof buf, "-%.1f dB", gr);
        text(x + 2 * (tw + 8) + 6, y + 6, t->comp_on ? buf : "", gr > 0.1f ? HEAD : DIM);
    }
    mix_controls |= 1u << MIXCTL_TRACK_WIDTH_COMP;
    y += rh;
    text(x, y, "Width 0 is mono, 1 as it is, 2 twice as wide.", DIM);
    y += font_h + 14;
    section_end(&y);
    }
    if (section_begin(x, &y, w, "INSTRUMENT SOUND")) {
    y = instrument_section(x, y, w, t);
    mix_controls |= 1u << MIXCTL_TRACK_INSTRUMENT;
    section_end(&y);
    }

    MasterFx *fx = &P.fx;
    if (section_begin(x, &y, w, "PLAY IT LIVE")) {
    fnumber((SDL_Rect){x, y, hw, 26}, "Bend range", &fx->bend_range, 1, 24, 0.05, "%.0f st");
    SDL_Rect meter = {x + hw + 8, y + 4, hw, 18};
    fill(meter, PANEL2);
    int mid = meter.x + meter.w / 2;
    int bx = mid + (int)(P.bend * meter.w / 2);
    fill((SDL_Rect){bx < mid ? bx : mid, meter.y, abs(bx - mid) + 1, meter.h}, ACCENT);
    snprintf(buf, sizeof buf, "bend %+.1f st", P.bend * fx->bend_range);
    text_center(meter, buf, TEXT);
    line(mid, meter.y - 3, mid, meter.y, DIM);
    line(mid, meter.y + meter.h, mid, meter.y + meter.h + 3, DIM);
    y += rh;
    SDL_Rect mw = {x + hw + 8, y + 4, hw, 18};
    fill(mw, PANEL2);
    fill((SDL_Rect){mw.x, mw.y, (int)(mw.w * P.modwheel), mw.h}, TRACK_COL[3]);
    text_center(mw, "mod wheel", TEXT);
    snprintf(buf, sizeof buf, "opens track %d's filter", P.inst_track + 1);
    text(x, y + 6, buf, DIM);
    y += rh;
    text(x, y, "The pitch wheel (or a controller stick: Settings > Input)", DIM);
    text(x, y + font_h + 2, "bends pads and the instrument sound live.", DIM);
    y += font_h + 2;
    text(x, y + font_h + 2, "Set the instrument sound's track (Pads pane) to a filter,", DIM);
    text(x, y + 2 * font_h + 4, "then push the mod wheel up to open it.", DIM);
    y += 3 * font_h + 12;
    mix_controls |= 1u << MIXCTL_TRACK_LIVE;
    section_end(&y);
    }

    if (section_begin(x, &y, w, "OUTPUT AND SENDS")) {
    y = output_section(x, y, w, t);
    mix_controls |= 1u << MIXCTL_TRACK_OUTPUT;
    section_end(&y);
    }
    if (section_begin(x, &y, w, "EFFECT RACK")) {
    y = wrapped(x, y, w, "Effects after the strip above, in order: add, turn off, reorder or take out. Macros can "
                         "turn their knobs.", DIM) + 4;
    y = rack_editor(x, y, w, &t->rack, pt);
    mix_controls |= 1u << MIXCTL_TRACK_RACK;
    y += 4;
    section_end(&y);
    }
    if (section_begin(x, &y, w, "MACROS")) {
    y = macros_section(x, y, w, t, pt);
    mix_controls |= 1u << MIXCTL_TRACK_MACROS;
    y += 8;
    section_end(&y);
    }

    if (multi) {                                /* the same changes on every selected track */
        LOCK();
        for (int i = 0; i < tg.ntracks; i++) {
            int tr = tg.tracks[i];
            if (tr == pt || tr < 0 || tr >= P.ntracks) continue;
            mixer_track_mirror(&before[pt], &P.tracks[pt], &P.tracks[tr]);
        }
        UNLOCK();
    }
    return y;
}

/* Mixer > Effects, and the console's Effects page: the effects shared by every track. */
int effects_page(int x, int y, int w)
{
    char buf[160];
    int hw = (w - 8) / 2, tw = (w - 16) / 3, rh = 34;
    MasterFx *fx = &P.fx;
    if (section_begin(x, &y, w, "DELAY")) {
    y = preset_row(x, y, w, PK_DELAY, NULL);
    int dw = (w - 7 * 4) / 8;
    for (int k = 0; k < DELAY_DIVS; k++)
        if (button((SDL_Rect){x + k * (dw + 4), y, dw, 26}, DELAY_NAMES[k], fx->delay_div == k)) {
            LOCK();
            fx->delay_div = k;
            UNLOCK();
        }
    y += rh;
    fnumber((SDL_Rect){x, y, tw, 26}, "Feedback", &fx->delay_feedback, 0, 0.95, 0.004, "%.2f");
    fnumber((SDL_Rect){x + tw + 8, y, tw, 26}, "Tone", &fx->delay_tone, 0, 1, 0.004, "%.2f");
    fnumber((SDL_Rect){x + 2 * (tw + 8), y, tw, 26}, "Level", &fx->delay_level, 0, 1.5, 0.004, "%.2f");
    y += rh;
    if (button((SDL_Rect){x, y, 120, 26}, "Ping-pong", fx->pingpong)) {
        LOCK();
        fx->pingpong = !fx->pingpong;
        UNLOCK();
    }
    snprintf(buf, sizeof buf, "%.0f ms at %.0f BPM", DELAY_BEATS[fx->delay_div] * 60000.0 / P.bpm, P.bpm);
    text(x + 132, y + 6, buf, DIM);
    y += rh + 8;
    mix_controls |= 1u << MIXCTL_FX_DELAY;

    section_end(&y);
    }
    if (section_begin(x, &y, w, "REVERB")) {
    y = preset_row(x, y, w, PK_REVERB, NULL);
    fnumber((SDL_Rect){x, y, tw, 26}, "Size", &fx->reverb_size, 0, 1, 0.004, "%.2f");
    fnumber((SDL_Rect){x + tw + 8, y, tw, 26}, "Damping", &fx->reverb_damp, 0, 1, 0.004, "%.2f");
    fnumber((SDL_Rect){x + 2 * (tw + 8), y, tw, 26}, "Level", &fx->reverb_level, 0, 1.5, 0.004, "%.2f");
    y += rh + 8;
    mix_controls |= 1u << MIXCTL_FX_REVERB;

    section_end(&y);
    }
    if (section_begin(x, &y, w, "SIDECHAIN")) {
    {                                           /* off, or which track ducks the others */
        static char names[MAX_TRACKS + 1][48];
        static const char *ptrs[MAX_TRACKS + 1];
        static int pick;
        snprintf(names[0], sizeof names[0], "off");
        ptrs[0] = names[0];
        for (int k = 0; k < P.ntracks; k++) {
            snprintf(names[k + 1], sizeof names[k + 1], "%d  %s", k + 1, P.tracks[k].name);
            ptrs[k + 1] = names[k + 1];
        }
        if (!(dd.open && dd.sel == &pick)) pick = fx->sc_source + 1;
        if (dropdown((SDL_Rect){x, y, hw, 26}, "Source: ", ptrs, P.ntracks + 1, &pick, 0)) {
            LOCK();
            fx->sc_source = pick - 1;
            UNLOCK();
        }
    }
    fnumber((SDL_Rect){x + hw + 8, y, hw, 26}, "Release", &fx->sc_release, 20, 1000, 1, "%.0f ms");
    y += rh;
    text(x, y, "Tracks with Duck above 0 dip whenever the source hits", DIM);
    y += font_h + 16;
    mix_controls |= 1u << MIXCTL_FX_SIDECHAIN;

    section_end(&y);
    }
    if (section_begin(x, &y, w, "MASTER: LOUDNESS AND PEAKS")) {
    {                                           /* one click to a finished sound, then the details */
        static const char *const PRE[3] = {"Off", "Glue", "Loud"};
        int cur = !fx->comp_on && !fx->limit_on ? 0 : fx->comp_on && fx->comp_ratio <= 2.6f && fx->comp_thresh >= -19 ? 1
                : fx->comp_on ? 2 : -1;
        int bw = (w - 8) / 3;
        for (int i = 0; i < 3; i++)
            if (button((SDL_Rect){x + i * (bw + 4), y, bw, 28}, PRE[i], cur == i)) {
                LOCK();
                if (i == 0) fx->comp_on = fx->limit_on = 0;
                else if (i == 1) {                /* gentle: holds the mix together, catches peaks */
                    fx->comp_on = fx->limit_on = 1;
                    fx->comp_thresh = -18, fx->comp_ratio = 2.5f, fx->comp_attack = 15, fx->comp_release = 180;
                    fx->comp_makeup = 3, fx->limit_ceiling = -1;
                } else {                          /* loud: pushes it up hard against the limiter */
                    fx->comp_on = fx->limit_on = 1;
                    fx->comp_thresh = -24, fx->comp_ratio = 4, fx->comp_attack = 8, fx->comp_release = 120;
                    fx->comp_makeup = 8, fx->limit_ceiling = -1;
                }
                UNLOCK();
            }
        y += 34;
        static const char *const ABOUT[3] = {"Off: the mix as it is", "Glue: gentle compression, peaks held under -1 dB",
                                             "Loud: hard compression into the limiter, like a release"};
        text(x, y, cur >= 0 ? ABOUT[cur] : "Your own settings", DIM);
        y += font_h + 10;
        if (button((SDL_Rect){x, y, hw, 26}, fx->comp_on ? "Compressor: on" : "Compressor: off", fx->comp_on)) {
            LOCK();
            fx->comp_on = !fx->comp_on;
            UNLOCK();
        }
        if (button((SDL_Rect){x + hw + 8, y, hw, 26}, fx->limit_on ? "Limiter: on" : "Limiter: off", fx->limit_on)) {
            LOCK();
            fx->limit_on = !fx->limit_on;
            UNLOCK();
        }
        y += rh;
        fnumber((SDL_Rect){x, y, tw, 26}, "Threshold", &fx->comp_thresh, -48, 0, 0.1, "%.0f dB");
        fnumber((SDL_Rect){x + tw + 8, y, tw, 26}, "Ratio", &fx->comp_ratio, 1, 20, 0.02, "%.1f:1");
        fnumber((SDL_Rect){x + 2 * (tw + 8), y, tw, 26}, "Makeup", &fx->comp_makeup, 0, 24, 0.05, "%+.1f dB");
        y += rh;
        fnumber((SDL_Rect){x, y, tw, 26}, "Attack", &fx->comp_attack, 0.5, 200, 0.2, "%.0f ms");
        fnumber((SDL_Rect){x + tw + 8, y, tw, 26}, "Release", &fx->comp_release, 20, 2000, 2, "%.0f ms");
        fnumber((SDL_Rect){x + 2 * (tw + 8), y, tw, 26}, "Ceiling", &fx->limit_ceiling, -12, 0, 0.02, "%.1f dB");
        y += rh;
        float cgr, lgr;                           /* how hard they're working */
        LOCK();
        mixer_dynamics_meter(MX, &cgr, &lgr);
        UNLOCK();
        snprintf(buf, sizeof buf, "Turning down: compressor %.1f dB, limiter %.1f dB", cgr, lgr);
        text(x, y, buf, cgr > 0.1f || lgr > 0.1f ? HEAD : DIM);
        y += font_h + 8;
        y = loudness_readout(x, y, w);
        y += 8;
        mix_controls |= 1u << MIXCTL_FX_MASTER;
    }
    section_end(&y);
    }
    return y;
}

int mixer_content(int x, int y, int w)
{
    static const char *const SUBS[MIXPAGE_COUNT] = {"Levels", "Track", "Clips", "Effects", "Buses"};
    if (mixer_sub == 5) mixer_sub = MIXPAGE_TRACK;   /* 0.10.0's Live page moved into Track */
    if (mixer_sub < 0 || mixer_sub >= MIXPAGE_COUNT) mixer_sub = MIXPAGE_LEVELS;
    /* A sub-tab double-clicked opens the Mixer page in a window, on that tab: Effects, say, on its
     * own. The window draws the page, so it can still be moved to another tab from there. */
    y = subtabs_pop(RI_MIXER, x, y, w, SUBS, MIXPAGE_COUNT, &mixer_sub);
    y = wrapped(x, y, w, mixer_page_about(mixer_sub), DIM) + 2;
    y = mixer_add_effect_row(x, y + 2, w);
    if (mixer_sub == MIXPAGE_LEVELS) y = levels_tab(x, y, w);
    else if (mixer_sub == MIXPAGE_TRACK) y = track_page(x, y, w);
    else if (mixer_sub == MIXPAGE_CLIPS) y = clips_page(x, y, w);
    else if (mixer_sub == MIXPAGE_EFFECTS) y = effects_page(x, y, w);
    else if (mixer_sub == MIXPAGE_BUSES) y = buses_tab(x, y, w);
    return y;
}

void mixer_pane(void)
{
    SDL_Rect pane = {L.pane_x, L.top, L.pane_w, H - L.top - L.status};
    fill(pane, PANEL);
    line(pane.x + pane.w - 1, pane.y, pane.x + pane.w - 1, pane.y + pane.h, LINE);
    int inside = hit(pane), saved_press = lpress;
    if (!inside) lpress = 0;
    int max_scroll = mixer_content_h - pane.h > 0 ? mixer_content_h - pane.h : 0;
    mixer_scroll = mixer_scroll < 0 ? 0 : mixer_scroll > max_scroll ? max_scroll : mixer_scroll;
    SDL_RenderSetClipRect(ren, &pane);
    int y0 = pane.y + 12 - mixer_scroll;
    int y = mixer_content(pane.x + 14, y0, pane.w - 28);
    mixer_content_h = y - y0 + 12;
    (void)max_scroll;
    scrollbar(pane, &mixer_scroll, mixer_content_h);
    SDL_RenderSetClipRect(ren, NULL);
    if (!inside) lpress = saved_press;
}
