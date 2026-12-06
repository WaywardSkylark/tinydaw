/* SPDX-License-Identifier: MIT */
/* tinydaw: the Synth dock page. A traditional subtractive panel for the selected track's own
 * instrument: OSC 1, OSC 2, SUB + NOISE, FM, FILTER, AMP ENVELOPE, LFO, PITCH, TONE and OUT,
 * laid out left to right and wrapped when the dock is narrow. Simple shows the five friendly
 * macros. Every knob drags, takes Shift for fine, double-clicks for its default, and Tab/arrow
 * keys reach it. The top strip picks a Generator preset, starts plain, enables the Synth on the
 * track, and keeps the sound in the library. */
#include "ui.h"

#include <math.h>

#define SYNTH_KNOBS SYNTH_PANEL_KNOBS
#define SYNTH_CELL_W 60
#define SYNTH_CELL_H 88
#define SYNTH_GAP 4

int synth_scroll, synth_content_h;
int synth_knob_focus = -1;
int synth_knob_count;
SDL_Rect synth_knob_cells[SYNTH_KNOBS];
SDL_Rect synth_enable_r, synth_start_r, synth_keep_r, synth_simple_r, synth_full_r, synth_genre_r, synth_preset_r,
         synth_note_r, synth_len_r, synth_keep_go_r;

enum { KV_HZ, KV_MS, KV_PCT, KV_SEMI, KV_CENTS, KV_RATIO, KV_OCT, KV_INT, KV_NUM, KV_CHOICE };

typedef struct {
    const char *name;
    double *dv;
    int *iv;
    double lo, hi, def;
    int log, kind;
    const char *const *choices;
    const int *vals;             /* choice values, when they are not 0..n-1 */
    int nchoices;
    SDL_Rect cell;
} Knob;

static Knob knobs[SYNTH_KNOBS];
static int nknobs;
static int knob_drag = -1, knob_drag_y, knob_drag_fine;
static double knob_drag_t;
static SDL_Rect body_area, synth_rect;
int synth_simple_view;
static int sel_genre, sel_preset, sel_preset_flat, last_track = -1, keep_open;

void synth_panel_select_preset(int preset)
{
    last_track = sel_track;
    sel_genre = 0;
    sel_preset = preset + 1;
    sel_preset_flat = preset + 1;
}

static const char *const WAVES[] = {"Saw", "Square", "Triangle", "Sine"};
static const char *const FILTERS[] = {"Low", "High", "Band", "Off"};
static const int FILTER_VALS[] = {SF_LOW, SF_HIGH, SF_BAND, SF_NONE};

static double clampd(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

static double knob_value(const Knob *k)
{
    if (k->iv) return *k->iv;
    if (k->dv && !strcmp(k->name, "Pulse") && *k->dv <= 0) return 0.5;   /* (0 means a square) */
    if (k->dv && !strcmp(k->name, "Ratio") && *k->dv <= 0) return 1;     /* the voice uses 1 when unset */
    return k->dv ? *k->dv : 0;
}

static void knob_set(Knob *k, double v)
{
    v = clampd(v, k->lo, k->hi);
    LOCK();
    if (k->iv) *k->iv = (int)lround(v);
    else if (k->dv) *k->dv = v;
    UNLOCK();
}

/* the knob's position along its travel: a log knob is even in octaves, not in Hz */
static double knob_t(const Knob *k)
{
    double v = clampd(knob_value(k), k->lo, k->hi);
    if (k->kind == KV_CHOICE) {
        int at = 0;
        if (k->vals) {
            for (int i = 0; i < k->nchoices; i++)
                if (k->vals[i] == (int)lround(v)) at = i;
        } else at = (int)lround(v);
        return k->nchoices > 1 ? (double)at / (k->nchoices - 1) : 0;
    }
    if (k->log && k->lo > 0) return log(v / k->lo) / log(k->hi / k->lo);
    return (v - k->lo) / (k->hi - k->lo);
}

static double knob_from_t(const Knob *k, double t)
{
    t = clampd(t, 0, 1);
    double v;
    if (k->log && k->lo > 0) v = k->lo * pow(k->hi / k->lo, t);
    else v = k->lo + (k->hi - k->lo) * t;
    if (k->kind == KV_CHOICE) {
        int at = (int)lround(t * (k->nchoices - 1));
        if (at < 0) at = 0;
        if (at >= k->nchoices) at = k->nchoices - 1;
        return k->vals ? k->vals[at] : at;
    }
    if (k->iv) return lround(v);
    return v;
}

static void knob_text(const Knob *k, char *buf, size_t n)
{
    if (k->kind == KV_CHOICE) {
        int v = (int)lround(knob_value(k)), at = 0;
        if (k->vals) {
            at = k->nchoices - 1;
            for (int i = 0; i < k->nchoices; i++)
                if (k->vals[i] == v) at = i;
        } else at = v < 0 ? 0 : v >= k->nchoices ? k->nchoices - 1 : v;
        snprintf(buf, n, "%s", k->choices[at]);
        return;
    }
    double v = knob_value(k);
    switch (k->kind) {
    case KV_HZ: snprintf(buf, n, v >= 1000 ? "%.1f kHz" : "%.0f Hz", v >= 1000 ? v / 1000 : v); break;
    case KV_MS:
        if (v < 0.995) snprintf(buf, n, "%.0f ms", v * 1000);
        else snprintf(buf, n, "%.2f s", v);
        break;
    case KV_PCT: snprintf(buf, n, "%.0f%%", v * 100); break;
    case KV_CENTS: snprintf(buf, n, "%.0f ct", v); break;
    case KV_SEMI: snprintf(buf, n, "%+.1f st", v); break;
    case KV_RATIO: snprintf(buf, n, "%.2f:1", v); break;
    case KV_OCT: snprintf(buf, n, "%+.1f oct", v); break;
    case KV_INT: snprintf(buf, n, "%.0f", v); break;
    case KV_NUM: snprintf(buf, n, "%.1f", v); break;
    default: snprintf(buf, n, "%.2f", v); break;
    }
}

static void knob_register(const Knob *k, SDL_Rect cell)
{
    if (nknobs >= SYNTH_KNOBS) return;
    Knob *d = &knobs[nknobs];
    *d = *k;
    d->cell = cell;
    synth_knob_cells[nknobs] = cell;
    nknobs++;
}

/* The knob: an arc for its travel, the pointer, its name above and its value in real units below.
 * A tip names it. The registry is what Tab and the arrow keys walk. */
static void knob_draw(const Knob *k, SDL_Rect cell, int index)
{
    int cx = cell.x + cell.w / 2, cy = cell.y + 40, r = 20, focused = synth_knob_focus == index;
    char val[32];
    knob_text(k, val, sizeof val);
    text_center((SDL_Rect){cell.x - 2, cell.y + 2, cell.w + 4, font_h + 2}, k->name, focused ? ACCENT : DIM);
    double t = knob_t(k);
    double a0 = -2.356194490192345, a1 = 2.356194490192345;   /* -135 .. +135 degrees */
    for (int i = 0; i < 28; i++) {
        double a = a0 + (a1 - a0) * i / 27.0, b = a0 + (a1 - a0) * (i + 1) / 27.0;
        Col c = (double)i / 27.0 <= t ? ACCENT : PANEL3;
        line(cx + (int)lround(cos(a) * (r + 4)), cy + (int)lround(sin(a) * (r + 4)),
             cx + (int)lround(cos(b) * (r + 4)), cy + (int)lround(sin(b) * (r + 4)), c);
    }
    disc(cx, cy, r, focused ? tone(ACCENT, 1.25f) : PANEL3);
    ring(cx, cy, r, focused ? HEAD : LINE);
    double a = a0 + (a1 - a0) * t;
    line(cx, cy, cx + (int)lround(cos(a) * (r - 3)), cy + (int)lround(sin(a) * (r - 3)), HEAD);
    disc(cx, cy, 2, HEAD);
    {   int tx = cx - text_w(val) / 2;
        text_clip((SDL_Rect){cell.x, cell.y + 66, cell.w, font_h + 2}, tx, cell.y + 66, val, TEXT); }
    tip(cell, "%s: %s. Drag up/down to turn, Shift for fine, double-click for the default", k->name, val);
    knob_register(k, cell);
}

static void knob_input(int index, const Knob *k, SDL_Rect cell)
{
    int hov = drag.kind == D_NONE && hit(cell);
    if (hov && wheel_y) {
        double t = knob_t(k) + wheel_y * (k->kind == KV_CHOICE || k->iv ? 0.12 : 0.01);
        knob_set((Knob *)k, knob_from_t(k, t));
        wheel_y = 0;
    }
    if (hov && lpress) {
        lpress = 0;
        synth_knob_focus = index;
        if (ldouble) {
            knob_set((Knob *)k, k->def);
            knob_drag = -1;
            history_check();
        } else {
            knob_drag = index;
            knob_drag_y = my;
            knob_drag_fine = (mods & KMOD_SHIFT) != 0;
            knob_drag_t = knob_t(k);
        }
    }
}

static void knob_drag_run(void)
{
    if (knob_drag < 0) return;
    if (!ldown) {
        knob_drag = -1;
        history_check();                    /* the drag is one undo step */
        return;
    }
    if (knob_drag >= nknobs) {
        knob_drag = -1;
        return;
    }
    Knob *k = &knobs[knob_drag];
    int dy = knob_drag_y - my;
    if (!dy) return;
    knob_drag_y = my;
    if (k->kind == KV_CHOICE) {
        int dir = dy > 0 ? 1 : -1;
        int at = (int)lround((knob_value(k) - k->lo));
        if (k->vals) {
            at = 0;
            for (int i = 0; i < k->nchoices; i++)
                if (k->vals[i] == (int)lround(knob_value(k))) at = i;
        }
        at = (at + dir + k->nchoices) % k->nchoices;
        knob_set(k, k->vals ? k->vals[at] : at);
        return;
    }
    double step = (mods & KMOD_SHIFT || knob_drag_fine ? 0.002 : 0.012);
    double t = knob_t(k) + dy * step;
    double v = knob_from_t(k, t);
    if (k->iv) v = lround(v);
    knob_set(k, v);
}

/* ---- the sections */

typedef struct { const char *title; int n, adsr; Knob k[6]; } SynthSection;
#define KN(name, field, lo, hi, def, kind, log) \
    {name, &p->field, NULL, lo, hi, def, log, kind, NULL, NULL, 0, {0, 0, 0, 0}}
#define KNI(name, field, lo, hi, def, kind, log) \
    {name, NULL, &p->field, lo, hi, def, log, kind, NULL, NULL, 0, {0, 0, 0, 0}}
#define KNC(name, field, lo, hi, def, choices, nch, vals) \
    {name, NULL, &p->field, lo, hi, def, 0, KV_CHOICE, choices, vals, nch, {0, 0, 0, 0}}

/* The filter types in the order the panel shows them: low, high, band, off. */
static int filter_at(int v)
{
    for (int i = 0; i < 4; i++)
        if (FILTER_VALS[i] == v) return i;
    return 3;
}

static void sections_build(SynthSection *s, SynthPatch *p, SynthSound *sound)
{
    memset(s, 0, sizeof(SynthSection) * 10);
    s[0].title = "OSC 1";
    s[0].n = 5;
    s[0].k[0] = (Knob)KNC("Wave", wave, 0, 3, SW_SAW, WAVES, 4, NULL);
    s[0].k[1] = (Knob)KN("Pulse", pw, 0.02, 0.98, 0.5, KV_PCT, 0);
    s[0].k[2] = (Knob)KNI("Voices", voices, 1, 7, 2, KV_INT, 0);
    s[0].k[3] = (Knob)KN("Detune", detune, 0, 50, 8, KV_CENTS, 0);
    s[0].k[4] = (Knob)KN("Width", width, 0, 1, 0.6, KV_PCT, 0);
    s[1].title = "OSC 2";
    s[1].n = 3;
    s[1].k[0] = (Knob)KNC("Wave", wave2, 0, 3, SW_SAW, WAVES, 4, NULL);
    s[1].k[1] = (Knob)KN("Semi", semi2, -24, 24, 0, KV_SEMI, 0);
    s[1].k[2] = (Knob)KN("Mix", mix2, 0, 1, 0, KV_PCT, 0);
    s[2].title = "SUB + NOISE";
    s[2].n = 3;
    s[2].k[0] = (Knob)KN("Sub", sub, 0, 1, 0, KV_PCT, 0);
    s[2].k[1] = (Knob)KN("Noise", noise, 0, 1, 0, KV_PCT, 0);
    s[2].k[2] = (Knob)KN("N. dec", noise_decay, 0, 2, 0.01, KV_MS, 0);
    s[3].title = "FM";
    s[3].n = 3;
    s[3].k[0] = (Knob)KN("Amount", fm, 0, 10, 0, KV_NUM, 0);
    s[3].k[1] = (Knob)KN("Ratio", fm_ratio, 0.25, 8, 1, KV_RATIO, 1);
    s[3].k[2] = (Knob)KN("Decay", fm_decay, 0, 5, 0.3, KV_MS, 0);
    s[4].title = "FILTER";
    s[4].n = 5;
    s[4].k[0] = (Knob){.name = "Type", .iv = &p->filter, .lo = 0, .hi = 3, .def = SF_LOW, .kind = KV_CHOICE,
                       .choices = FILTERS, .vals = FILTER_VALS, .nchoices = 4};
    s[4].k[1] = (Knob)KN("Cutoff", cutoff, 20, 20000, 3000, KV_HZ, 1);
    s[4].k[2] = (Knob)KN("Reso", reso, 0, 1, 0.2, KV_PCT, 0);
    s[4].k[3] = (Knob)KN("Env A", fenv, -8, 8, 0, KV_OCT, 0);
    s[4].k[4] = (Knob)KN("Env D", fdecay, 0, 5, 0.2, KV_MS, 0);
    s[5].title = "AMP ENVELOPE";
    s[5].n = 4;
    s[5].adsr = 1;
    s[5].k[0] = (Knob)KN("Attack", attack, 0, 5, 0.005, KV_MS, 0);
    s[5].k[1] = (Knob)KN("Decay", decay, 0, 5, 0.4, KV_MS, 0);
    s[5].k[2] = (Knob)KN("Sustain", sustain, 0, 1, 0.7, KV_PCT, 0);
    s[5].k[3] = (Knob)KN("Release", release, 0, 5, 0.25, KV_MS, 0);
    s[6].title = "LFO";
    s[6].n = 3;
    s[6].k[0] = (Knob)KN("Rate", lfo_hz, 0.05, 20, 4, KV_HZ, 1);
    s[6].k[1] = (Knob)KN("Vibrato", vibrato, 0, 100, 0, KV_CENTS, 0);
    s[6].k[2] = (Knob)KN("Wobble", wobble, 0, 8, 0, KV_OCT, 0);
    s[7].title = "PITCH";
    s[7].n = 2;
    s[7].k[0] = (Knob)KN("Drop", pitch_drop, -48, 48, 0, KV_SEMI, 0);
    s[7].k[1] = (Knob)KN("Drop t.", pitch_time, 0, 2, 0.05, KV_MS, 0);
    s[8].title = "TONE";
    s[8].n = 2;
    s[8].k[0] = (Knob)KN("Drive", drive, 0, 1, 0, KV_PCT, 0);
    s[8].k[1] = (Knob)KN("Crush", crush, 0, 1, 0, KV_PCT, 0);
    s[9].title = "OUT";
    s[9].n = 1;
    s[9].k[0] = (Knob){.name = "Volume", .dv = &sound->volume, .lo = 0, .hi = 1, .def = 0.8, .kind = KV_PCT};
}

static void draw_adsr(SDL_Rect r, const SynthPatch *p)
{
    double a = clampd(p->attack, 0, 5), d = clampd(p->decay, 0, 5), rel = clampd(p->release, 0, 5);
    double sus = clampd(p->sustain, 0, 1);
    double hold = 0.6;
    double total = log1p(a) + log1p(d) + hold + log1p(rel);
    if (total < 1e-6) total = 1;
    double x0 = r.x + 2, x1 = r.x + r.w - 2, y0 = r.y + r.h - 3, y1 = r.y + 3;
    double xa = x0 + (x1 - x0) * log1p(a) / total;
    double xd = xa + (x1 - x0) * log1p(d) / total;
    double xs = xd + (x1 - x0) * hold / total;
    double ys = y0 + (y1 - y0) * (1 - sus);
    fill((SDL_Rect){r.x, r.y, r.w, r.h}, PANEL3);
    line((int)x0, (int)y0, (int)xa, (int)y1, ACCENT);
    line((int)xa, (int)y1, (int)xd, (int)ys, ACCENT);
    line((int)xd, (int)ys, (int)xs, (int)ys, ACCENT);
    line((int)xs, (int)ys, (int)x1, (int)y0, ACCENT);
    line((int)x0, (int)y0, (int)x1, (int)y0, LINE);
}

static int section_width(const SynthSection *s)
{
    int cols = s->n < 3 ? s->n : 3;
    int w = 8 + cols * SYNTH_CELL_W;
    if (w < 96) w = 96;
    return w;
}

static int section_height(const SynthSection *s)
{
    int cols = s->n < 3 ? s->n : 3;
    int rows = (s->n + cols - 1) / cols;
    return 24 + rows * SYNTH_CELL_H + (s->adsr ? 56 : 0) + 6;
}

static void section_draw(SynthSection *s, SDL_Rect r, SynthPatch *patch)
{
    fill(r, PANEL2);
    outline(r, LINE);
    text(r.x + 8, r.y + 6, s->title, ACCENT);
    int cols = s->n < 3 ? s->n : 3;
    for (int i = 0; i < s->n; i++) {
        int col = i % cols, row = i / cols;
        SDL_Rect cell = {r.x + 4 + col * SYNTH_CELL_W, r.y + 24 + row * SYNTH_CELL_H, SYNTH_CELL_W, SYNTH_CELL_H};
        knob_input(nknobs, &s->k[i], cell);
        knob_draw(&s->k[i], cell, nknobs);
    }
    if (s->adsr) {
        SDL_Rect ar = {r.x + 6, r.y + 24 + ((s->n + cols - 1) / cols) * SYNTH_CELL_H + 2, r.w - 12, 48};
        draw_adsr(ar, patch);
    }
}

/* ---- the page */

static void keep_library(SynthSound *snd, const char *track_name)
{
    SynthSound copy;
    LOCK();
    copy = *snd;
    UNLOCK();
    char nm[96];
    snprintf(nm, sizeof nm, "Synth %.31s", track_name);
    int idx = sample_generate_synth(&P, &copy, nm);
    if (idx >= 0) history_check();
    if (idx < 0) status("Couldn't keep it: the library is full");
    else status("Kept \"%s\" in the library (%.2f s)", nm, copy.seconds);
}

static void track_synth_button(Track *tr, int t, SDL_Rect r)
{
    synth_enable_r = r;
    if (!tr->synth) {
        if (button(r, "Play this track with the Synth", 0)) {
            LOCK();
            track_synth_on(&P, t);
            UNLOCK();
            history_check();
            status("Track %d now plays its notes with the Synth", t + 1);
        }
        tip(r, "One step, undoable: the track's note clips and live keys play the Synth, through its mixer strip");
    } else {
        if (button(r, "Use the library sound again", 0)) {
            LOCK();
            synth_track_silence(MX, &P, t);
            track_synth_off(&P, t);
            UNLOCK();
            history_check();
            status("Track %d is back on its library sound (or plugin instrument)", t + 1);
        }
        tip(r, "Back to what the track played before; the Synth's knobs are kept for next time");
    }
}

void synth_pane(void)
{
    SDL_Rect pane = panel_rect();
    if (pane.w < 80 || pane.h < 80) return;
    synth_rect = pane;
    int press_out = lpress && !hit(pane);
    int saved, dummy = 0, inside = panel_begin(pane, &dummy, 0, &saved);
    if (press_out) {
        synth_knob_focus = -1;
        knob_drag = -1;
    } else if (inside && lpress) last_panel = RI_SYNTH;
    int t = sel_track >= 0 && sel_track < P.ntracks ? sel_track : 0;
    if (t != last_track) {
        last_track = t;
        sel_preset = 0;
        synth_knob_focus = -1;
        knob_drag = -1;
    }
    Track *tr = &P.tracks[t];
    SynthSound *snd = &tr->synth_sound;
    int x = pane.x + 12, w = pane.w - 32;       /* room for the scrollbar */
    int y = pane.y + 10;
    char buf[160];

    knob_drag_run();
    nknobs = 0;

    snprintf(buf, sizeof buf, "Track %d  ·  %.31s", t + 1, tr->name);
    text_clip((SDL_Rect){x, y, w - (w < 520 ? 84 : 132), font_h + 2}, x, y, buf, TEXT);
    meter_draw((SDL_Rect){x + w - (w < 520 ? 78 : 124), y - 2, w < 520 ? 74 : 120, 13}, &track_meter[t], 0);
    y += font_h + 8;
    if (!tr->synth) {
        text_clip((SDL_Rect){x, y, w, font_h + 2}, x, y, "This track plays its library sound (or plugin) now.", DIM);
        y += font_h + 6;
    }

    int wide = w >= 720;
    if (wide) {
        int bw = 232, kw = text_w("Keep as a library sound") + 20;
        if (kw < 160) kw = 160;
        track_synth_button(tr, t, (SDL_Rect){x, y, bw, 26});
        int bx = x + bw + 6;
        synth_start_r = (SDL_Rect){bx, y, 100, 26};
        if (button(synth_start_r, "Start plain", 0)) {
            LOCK();
            synth_plain(snd);
            UNLOCK();
            history_check();
        }
        bx += 106;
        synth_simple_r = (SDL_Rect){bx, y, 68, 26};
        if (button(synth_simple_r, "Simple", synth_simple_view == 1)) {
            synth_simple_view = 1;
            synth_knob_focus = -1;
            knob_drag = -1;
            settings_save();
        }
        synth_full_r = (SDL_Rect){bx + 72, y, 56, 26};
        if (button(synth_full_r, "Full", synth_simple_view == 0)) {
            synth_simple_view = 0;
            synth_knob_focus = -1;
            knob_drag = -1;
            settings_save();
        }
        bx += 134;
        synth_keep_r = (SDL_Rect){bx, y, kw, 26};
        if (bx + kw <= x + w && button(synth_keep_r, "Keep as a library sound", 0)) keep_library(snd, tr->name);
        y += 32;
    } else {
        track_synth_button(tr, t, (SDL_Rect){x, y, w, 26});
        y += 32;
        int sw = 84, tw = 56, fw = 46, gap = 6;
        synth_start_r = (SDL_Rect){x, y, sw, 26};
        if (button(synth_start_r, "Start", 0)) {
            LOCK();
            synth_plain(snd);
            UNLOCK();
            history_check();
        }
        tip(synth_start_r, "Start plain: a simple saw");
        synth_simple_r = (SDL_Rect){x + sw + gap, y, tw, 26};
        if (button(synth_simple_r, "Simple", synth_simple_view == 1)) {
            synth_simple_view = 1;
            synth_knob_focus = -1;
            knob_drag = -1;
            settings_save();
        }
        synth_full_r = (SDL_Rect){x + sw + gap + tw + 4, y, fw, 26};
        if (button(synth_full_r, "Full", synth_simple_view == 0)) {
            synth_simple_view = 0;
            synth_knob_focus = -1;
            knob_drag = -1;
            settings_save();
        }
        int kx = x + sw + gap + tw + 4 + fw + gap;
        synth_keep_r = (SDL_Rect){kx, y, x + w - kx, 26};
        if (button(synth_keep_r, "Keep", 0)) keep_open = !keep_open;
        tip(synth_keep_r, "Keep as a library sound: renders this patch at the note and length below");
        y += 32;
    }

    /* the preset picker: the Generator's presets, filtered by genre */
    {
        static const char *genres[64];
        genres[0] = "All genres";
        for (int i = 0; i < NSYNTH_GENRES && i < 63; i++) genres[i + 1] = SYNTH_GENRES[i];
        static const char *presets[128];
        static int pmap[128];
        int np = 0;
        presets[np] = "Choose a preset";
        pmap[np++] = -1;
        int want_genre = sel_genre - 1;
        for (int i = 0; i < NSYNTH_PRESETS && np < 128; i++)
            if (want_genre < 0 || want_genre >= NSYNTH_GENRES || !strcmp(SYNTH_PRESETS[i].genre, SYNTH_GENRES[want_genre])) {
                presets[np] = SYNTH_PRESETS[i].name;
                pmap[np++] = i;
            }
        if (sel_preset >= np) sel_preset = 0;
        if (wide) {
            int gw = 170, pw2 = 250;
            synth_genre_r = (SDL_Rect){x, y, gw, 26};
            if (dropdown(synth_genre_r, "Genre: ", genres, NSYNTH_GENRES + 1, &sel_genre, 1)) {
                sel_preset = 0;
            }
            synth_preset_r = (SDL_Rect){x + gw + 8, y, pw2, 26};
            int before = sel_preset;
            if (dropdown(synth_preset_r, "Preset: ", presets, np, &sel_preset, 0)) {
                (void)before;
                if (pmap[sel_preset] >= 0) {
                    LOCK();
                    synth_from_preset(snd, pmap[sel_preset]);
                    UNLOCK();
                    history_check();
                    status("Loaded the Generator preset \"%s\"", SYNTH_PRESETS[pmap[sel_preset]].name);
                }
            }
            int bx = x + gw + pw2 + 20;
            if (bx + 240 <= x + w) {
                double secs = snd->seconds;
                int note = snd->note;
                synth_len_r = (SDL_Rect){bx, y, 112, 26};
                number(synth_len_r, "Length", &secs, 0.1, 30, 0.1, "%.2f s");
                if (secs != snd->seconds) {
                    LOCK();
                    snd->seconds = secs;
                    UNLOCK();
                }
                synth_note_r = (SDL_Rect){bx + 120, y, 112, 26};
                note_number(synth_note_r, "Note", &note);
                if (note != snd->note) {
                    LOCK();
                    snd->note = note;
                    UNLOCK();
                }
            }
            y += 32;
        } else {                             /* one flat list: "Genre: Preset" */
            static const char *flat[128];
            static int fmap[128];
            static char flatbuf[128][64];
            int fn = 0;
            flat[fn] = "Choose a preset";
            fmap[fn++] = -1;
            for (int i = 0; i < NSYNTH_PRESETS && fn < 128; i++) {
                snprintf(flatbuf[fn], sizeof flatbuf[fn], "%s: %s", SYNTH_PRESETS[i].genre, SYNTH_PRESETS[i].name);
                flat[fn] = flatbuf[fn];
                fmap[fn++] = i;
            }
            if (sel_preset_flat >= fn) sel_preset_flat = 0;
            synth_preset_r = (SDL_Rect){x, y, w, 26};
            if (dropdown(synth_preset_r, "Preset: ", flat, fn, &sel_preset_flat, 0) && fmap[sel_preset_flat] >= 0) {
                LOCK();
                synth_from_preset(snd, fmap[sel_preset_flat]);
                UNLOCK();
                history_check();
                status("Loaded the Generator preset \"%s\"", SYNTH_PRESETS[fmap[sel_preset_flat]].name);
            }
            y += 32;
            if (keep_open) {
                double secs = snd->seconds;
                int note = snd->note;
                int nw = (w - 12) / 3;
                synth_note_r = (SDL_Rect){x, y, nw, 26};
                note_number(synth_note_r, "Note", &note);
                if (note != snd->note) {
                    LOCK();
                    snd->note = note;
                    UNLOCK();
                }
                synth_len_r = (SDL_Rect){x + nw + 4, y, nw, 26};
                number(synth_len_r, "Len", &secs, 0.1, 30, 0.1, "%.2f s");
                if (secs != snd->seconds) {
                    LOCK();
                    snd->seconds = secs;
                    UNLOCK();
                }
                synth_keep_go_r = (SDL_Rect){x + 2 * (nw + 4), y, w - 2 * (nw + 4), 26};
                if (button(synth_keep_go_r, "Keep it", 0)) {
                    keep_library(snd, tr->name);
                    keep_open = 0;
                }
                y += 32;
            }
        }
    }
    int body_top = y + 6;
    int view_h = pane.y + pane.h - body_top - 4;
    if (view_h < 40) view_h = 40;
    body_area = (SDL_Rect){pane.x + 2, body_top, pane.w - 18, view_h};
    synth_content_h = 0;
    if (synth_simple_view) {
        int sy = body_top - synth_scroll;
        int row = 52;
        for (int i = 0; i < MACROS; i++) {
            SDL_Rect r = {x, sy + i * row, w - 8, row - 10};
            if (r.y + r.h >= body_top && r.y < body_top + view_h) {
                char nm[48];
                snprintf(nm, sizeof nm, "%s  (%s .. %s)", MACRO_NAMES[i][0], MACRO_NAMES[i][1], MACRO_NAMES[i][2]);
                text(r.x, r.y, nm, TEXT);
                double v = snd->macro[i];
                int macro_done = slider((SDL_Rect){r.x, r.y + font_h + 8, r.w - 60, 24}, &v);
                if (macro_done) history_check();
                if (v != snd->macro[i]) {
                    LOCK();
                    snd->macro[i] = v;
                    UNLOCK();
                }
                char pc[16];
                snprintf(pc, sizeof pc, "%.0f%%", v * 100);
                text(r.x + r.w - 48, r.y + font_h + 13, pc, DIM);
                tip(r, "%s: %.0f%%. The friendly view of the same sound: 50%% is the preset as designed", MACRO_NAMES[i][0], v * 100);
            }
        }
        synth_content_h = MACROS * row + 4;
    } else {
        SynthSection sec[10];
        SynthPatch *pat = &snd->patch;
        sections_build(sec, pat, snd);
        (void)filter_at;
        int sy = body_top - synth_scroll, sx = x, row_h = 0;
        int avail = pane.w - 40;
        for (int i = 0; i < 10; i++) {
            int sw = section_width(&sec[i]), sh = section_height(&sec[i]);
            if (sx > x && sx + sw > x + avail) {
                sx = x;
                sy += row_h + SYNTH_GAP;
                row_h = 0;
            }
            SDL_Rect sr = {sx, sy, sw, sh};
            section_draw(&sec[i], sr, pat);
            sx += sw + SYNTH_GAP;
            if (sh > row_h) row_h = sh;
        }
        synth_content_h = sy + row_h - (body_top - synth_scroll) + 8;
    }
    if (synth_content_h > view_h) {
        SDL_Rect br = {pane.x + pane.w - 16, body_top, 14, view_h};
        scrollbar(br, &synth_scroll, synth_content_h);
    } else synth_scroll = 0;
    if (hit(pane) && wheel_y) {
        synth_scroll -= wheel_y * 40;
        wheel_y = 0;
    }
    if (synth_scroll < 0) synth_scroll = 0;
    if (synth_scroll > synth_content_h - view_h) synth_scroll = synth_content_h > view_h ? synth_content_h - view_h : 0;
    synth_knob_count = nknobs;
    panel_end(pane, &dummy, 0, inside, saved);
}

/* Tab walks the knobs (Shift+Tab back); the arrows turn the focused one, Shift for fine, Home for
 * its default, Esc to leave the keyboard. Only while the Synth page is the one in hand, so the
 * timeline's own Tab and arrows keep working everywhere else. */
int synth_key(SDL_Keysym k)
{
    if (!synth_open) return 0;
    if (synth_knob_focus < 0 && !(last_panel == RI_SYNTH && hit(synth_rect))) return 0;
    if (k.sym == SDLK_TAB) {
        int n = nknobs;
        if (n <= 0) return 0;
        int d = (k.mod & KMOD_SHIFT) ? -1 : 1;
        synth_knob_focus = synth_knob_focus < 0 ? 0 : (synth_knob_focus + d + n) % n;
        if (synth_knob_focus < n && knobs[synth_knob_focus].cell.w) {
            SDL_Rect r = knobs[synth_knob_focus].cell;
            if (r.y < body_area.y) synth_scroll += r.y - body_area.y - 4;
            else if (r.y + r.h > body_area.y + body_area.h) synth_scroll += r.y + r.h - (body_area.y + body_area.h) + 4;
            if (synth_scroll < 0) synth_scroll = 0;
        }
        return 1;
    }
    if (synth_knob_focus < 0) return 0;
    if (k.sym == SDLK_ESCAPE) {
        synth_knob_focus = -1;
        return 1;
    }
    if (synth_knob_focus >= nknobs) {
        synth_knob_focus = nknobs - 1;
        return 1;
    }
    Knob *kn = &knobs[synth_knob_focus];
    int fine = (k.mod & KMOD_SHIFT) != 0;
    if (k.sym == SDLK_LEFT || k.sym == SDLK_DOWN || k.sym == SDLK_RIGHT || k.sym == SDLK_UP) {
        int d = (k.sym == SDLK_RIGHT || k.sym == SDLK_UP) ? 1 : -1;
        if (kn->kind == KV_CHOICE) {
            int at = 0;
            if (kn->vals) {
                for (int i = 0; i < kn->nchoices; i++)
                    if (kn->vals[i] == (int)lround(knob_value(kn))) at = i;
            } else at = (int)lround(knob_value(kn));
            at = (at + d + kn->nchoices) % kn->nchoices;
            knob_set(kn, kn->vals ? kn->vals[at] : at);
        } else {
            double t = knob_t(kn) + d * (fine ? 0.002 : 0.02);
            double v = knob_from_t(kn, t);
            if (kn->iv) v = lround(v);
            knob_set(kn, v);
        }
        return 1;
    }
    if (k.sym == SDLK_HOME) {
        knob_set(kn, kn->def);
        return 1;
    }
    return 0;
}
