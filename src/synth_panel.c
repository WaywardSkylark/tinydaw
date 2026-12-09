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
#define SYNTH_CELL_H 96
#define SYNTH_GAP 4

int synth_scroll, synth_content_h;
int synth_knob_focus = -1;
int synth_knob_count;
SDL_Rect synth_knob_cells[SYNTH_KNOBS];
SDL_Rect synth_enable_r, synth_start_r, synth_keep_r, synth_simple_r, synth_full_r, synth_genre_r, synth_preset_r,
         synth_note_r, synth_len_r, synth_keep_go_r, synth_play_r, synth_stop_r, synth_loop_r, synth_hear_r,
         synth_mini_r, synth_open_roll_r, synth_draw_notes_r, synth_draw_top_r, synth_mini_key_r[24];
int synth_notes_open = 1;
static int synth_mini_key = -1;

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
    int cx = cell.x + cell.w / 2, cy = cell.y + 46, r = 20, focused = synth_knob_focus == index;
    char val[32];
    knob_text(k, val, sizeof val);
    text_center((SDL_Rect){cell.x - 2, cell.y, cell.w + 4, font_h + 2}, k->name, focused ? ACCENT : DIM);
    double t = knob_t(k);
    double a0 = -2.356194490192345, a1 = 2.356194490192345;   /* -135 .. +135 degrees */
    double t0 = k->lo < 0 && !k->log && k->kind != KV_CHOICE ? -k->lo / (k->hi - k->lo) : 0;   /* where zero is */
    double lit0 = t < t0 ? t : t0, lit1 = t < t0 ? t0 : t;
    for (int i = 0; i < 28; i++) {
        double a = a0 + (a1 - a0) * i / 28.0, b = a0 + (a1 - a0) * (i + 1) / 28.0, m = (i + 0.5) / 28.0;
        Col c = m >= lit0 && m <= lit1 ? ACCENT : PANEL3;
        for (int rr = r + 4; rr <= r + 5; rr++)
            line(cx + (int)lround(cos(a) * rr), cy + (int)lround(sin(a) * rr),
                 cx + (int)lround(cos(b) * rr), cy + (int)lround(sin(b) * rr), c);
    }
    disc(cx, cy, r, focused ? tone(ACCENT, 1.25f) : PANEL3);
    ring(cx, cy, r, focused ? HEAD : LINE);
    double a = a0 + (a1 - a0) * t;
    line(cx, cy, cx + (int)lround(cos(a) * (r - 3)), cy + (int)lround(sin(a) * (r - 3)), HEAD);
    disc(cx, cy, 2, HEAD);
    {   int tx = cx - text_w(val) / 2;
        text_clip((SDL_Rect){cell.x, cell.y + 74, cell.w, font_h + 2}, tx, cell.y + 74, val, TEXT); }
    if (hit(body_area)) tip(cell, "%s: %s. Drag up/down to turn, Shift for fine, double-click for the default", k->name, val);
    knob_register(k, cell);
}

static void knob_input(int index, const Knob *k, SDL_Rect cell)
{
    int hov = drag.kind == D_NONE && hit(cell) && hit(body_area);
    if (hov && wheel_y && synth_content_h <= body_area.h) {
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
    int fine = (mods & KMOD_SHIFT) != 0;
    if (fine != knob_drag_fine) {           /* Shift pressed or let go mid-drag: carry on from here, no jump */
        knob_drag_fine = fine;
        knob_drag_y = my;
        knob_drag_t = knob_t(k);
    }
    int dy = knob_drag_y - my;
    if (k->kind == KV_CHOICE) {
        int at = (int)lround(knob_drag_t * (k->nchoices - 1)) + dy / 16;
        at = at < 0 ? 0 : at >= k->nchoices ? k->nchoices - 1 : at;
        knob_set(k, k->vals ? k->vals[at] : at);
        return;
    }
    knob_set(k, knob_from_t(k, knob_drag_t + dy * (fine ? 0.001 : 0.005)));
}

/* ---- the sections */

enum { SG_NONE, SG_WAVE, SG_FILTER, SG_ADSR, SG_LFO };
typedef struct { const char *title; int n, cols, graph, mod, midx; Knob k[6]; } SynthSection;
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
    memset(s, 0, sizeof(SynthSection) * 13);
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
    s[5].k[0] = (Knob)KN("Attack", attack, 0, 5, 0.005, KV_MS, 0);
    s[5].k[1] = (Knob)KN("Decay", decay, 0, 5, 0.4, KV_MS, 0);
    s[5].k[2] = (Knob)KN("Sustain", sustain, 0, 1, 0.7, KV_PCT, 0);
    s[5].k[3] = (Knob)KN("Release", release, 0, 5, 0.25, KV_MS, 0);
    s[6].title = "VIB / WOBBLE";
    s[6].n = 3;
    s[6].k[0] = (Knob)KN("Rate", lfo_hz, 0.05, 20, 4, KV_HZ, 1);
    s[6].k[1] = (Knob)KN("Vibrato", vibrato, 0, 100, 0, KV_CENTS, 0);
    s[6].k[2] = (Knob)KN("Wobble", wobble, 0, 8, 0, KV_OCT, 0);
    s[10].title = "LFO 1";
    s[10].n = 3;
    s[10].mod = 1;
    s[10].midx = 0;
    s[10].k[0] = (Knob){.name = "Rate", .dv = &p->lfo[0].rate, .lo = 0.05, .hi = 20, .def = 4, .kind = KV_HZ, .log = 1};
    s[10].k[1] = (Knob)KN("Depth", lfo[0].depth, 0, 1, 0, KV_PCT, 0);
    s[10].k[2] = (Knob)KN("Fade", lfo[0].fade, 0, 5, 0, KV_MS, 0);
    s[11].title = "LFO 2";
    s[11].n = 3;
    s[11].mod = 1;
    s[11].midx = 1;
    s[11].k[0] = (Knob){.name = "Rate", .dv = &p->lfo[1].rate, .lo = 0.05, .hi = 20, .def = 4, .kind = KV_HZ, .log = 1};
    s[11].k[1] = (Knob)KN("Depth", lfo[1].depth, 0, 1, 0, KV_PCT, 0);
    s[11].k[2] = (Knob)KN("Fade", lfo[1].fade, 0, 5, 0, KV_MS, 0);
    s[12].title = "MOD ENV";
    s[12].n = 5;
    s[12].mod = 2;
    s[12].k[0] = (Knob)KN("Attack", modenv.attack, 0, 5, 0.01, KV_MS, 0);
    s[12].k[1] = (Knob)KN("Decay", modenv.decay, 0, 5, 0.3, KV_MS, 0);
    s[12].k[2] = (Knob)KN("Sustain", modenv.sustain, 0, 1, 0.5, KV_PCT, 0);
    s[12].k[3] = (Knob)KN("Release", modenv.release, 0, 5, 0.3, KV_MS, 0);
    s[12].k[4] = (Knob)KN("Amount", modenv.amount, -8, 8, 0, KV_NUM, 0);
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
    /* every section is two rows of cells, so a row of sections is one even strip like a hardware panel */
    static const int COLS[13] = {3, 2, 2, 2, 3, 3, 2, 1, 1, 1, 3, 3, 3};
    for (int i = 0; i < 13; i++) s[i].cols = COLS[i];
    s[10].graph = s[11].graph = SG_LFO;
    s[0].graph = SG_WAVE;
    s[4].graph = SG_FILTER;
    s[5].graph = SG_ADSR;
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

/* One and a half cycles of oscillator 1, so the wave and the pulse width can be seen. */
static void draw_wave(SDL_Rect r, const SynthPatch *p)
{
    fill(r, PANEL3);
    double pw = p->pw > 0.02 && p->pw < 0.98 ? p->pw : 0.5;
    int px = 0, py = 0;
    for (int i = 0; i <= r.w - 4; i++) {
        double ph = fmod(1.5 * i / (r.w - 4), 1.0), v;
        switch (p->wave) {
        case SW_SAW: v = 2 * ph - 1; break;
        case SW_SQUARE: v = ph < pw ? 1 : -1; break;
        case SW_TRI: v = ph < 0.5 ? 4 * ph - 1 : 3 - 4 * ph; break;
        default: v = sin(2 * 3.141592653589793 * ph); break;
        }
        int x = r.x + 2 + i, y = r.y + r.h / 2 - (int)lround(v * (r.h / 2 - 4));
        if (i) line(px, py, x, y, ACCENT);
        px = x;
        py = y;
    }
}

/* The filter's response from 20 Hz to 20 kHz: where it cuts and how hard the resonance peaks. */
static void draw_filter(SDL_Rect r, const SynthPatch *p)
{
    fill(r, PANEL3);
    double fc = clampd(p->cutoff, 20, 20000), k = 2 - 1.96 * clampd(p->reso, 0, 1);
    int px = 0, py = 0;
    for (int i = 0; i <= r.w - 4; i++) {
        double f = 20 * pow(1000, (double)i / (r.w - 4)), q = f / fc;
        double den = sqrt((1 - q * q) * (1 - q * q) + k * k * q * q), g = 1;
        if (den < 1e-9) den = 1e-9;
        if (p->filter == SF_LOW) g = 1 / den;
        else if (p->filter == SF_HIGH) g = q * q / den;
        else if (p->filter == SF_BAND) g = k * q / den;
        double db = clampd(20 * log10(g > 1e-6 ? g : 1e-6), -36, 24);   /* 0 dB sits at 40% of the height */
        int x = r.x + 2 + i, y = r.y + 3 + (int)lround((24 - db) / 60 * (r.h - 6));
        if (i) line(px, py, x, y, ACCENT);
        px = x;
        py = y;
    }
}

static const char *const MOD_TARGET_NAMES[] = {"Off", "Pitch", "Cutoff", "Pulse width", "Volume", "Pan", "FM amount"};
static const char *const LFO_SHAPE_NAMES[] = {"Sine", "Triangle", "Saw", "Square", "S & H"};

static double lfo_shape_value(int shape, double ph)
{
    switch (shape) {
    case LFO_SHAPE_TRI: return 1 - 4 * fabs(ph - 0.5);
    case LFO_SHAPE_SAW: return 2 * ph - 1;
    case LFO_SHAPE_SQUARE: return ph < 0.5 ? 1 : -1;
    case LFO_SHAPE_SH: return 0;
    default: return sin(2 * 3.14159265358979323846 * ph);
    }
}

static void draw_lfo_shape(SDL_Rect r, const SynthLfo *l)
{
    fill(r, PANEL3);
    int px = r.x, py = r.y + r.h / 2;
    for (int i = 0; i <= r.w - 2; i++) {
        double ph = (double)i / (r.w - 2);
        double y = lfo_shape_value(l->shape, ph);
        int yy = r.y + 2 + (int)lround((1 - y) * 0.5 * (r.h - 4));
        if (i) line(px, py, r.x + i, yy, ACCENT);
        px = r.x + i;
        py = yy;
    }
    outline(r, LINE);
}

static void mod_dropdown(SDL_Rect r, const char *prefix, const char *const *names, int n, int *v)
{
    int tmp = *v;
    if (dropdown(r, prefix, names, n, &tmp, 0)) {
        LOCK();
        *v = tmp;
        UNLOCK();
    }
}
static void mod_target_dropdown(SDL_Rect r, SynthLfo *l)
{
    int tmp = l->target;
    if (dropdown(r, "Target: ", MOD_TARGET_NAMES, LFO_TARGETS, &tmp, 0)) {
        LOCK();
        int was = l->target;
        l->target = tmp;
        if (was == LFO_TARGET_OFF && tmp != LFO_TARGET_OFF) {
            if (l->rate <= 0) l->rate = 4;
            if (l->depth <= 0) l->depth = 1;
        }
        UNLOCK();
    }
}

static void mod_env_target_dropdown(SDL_Rect r, SynthModEnv *m)
{
    int tmp = m->target;
    if (dropdown(r, "Target: ", MOD_TARGET_NAMES, LFO_TARGETS, &tmp, 0)) {
        LOCK();
        int was = m->target;
        m->target = tmp;
        if (was == LFO_TARGET_OFF && tmp != LFO_TARGET_OFF) {
            if (m->amount == 0) m->amount = 1;
            if (m->attack <= 0) m->attack = 0.01;
            if (m->decay <= 0) m->decay = 0.3;
            if (m->sustain <= 0) m->sustain = 0.5;
            if (m->release <= 0) m->release = 0.3;
        }
        UNLOCK();
    }
}

static void draw_mod_section(SynthSection *s, SDL_Rect r, SynthPatch *p)
{
    int x = r.x + 4, w = r.w - 8, y = r.y + 26;
    if (s->mod == 1) {
        SynthLfo *l = &p->lfo[s->midx];
        mod_target_dropdown((SDL_Rect){x, y, w, 24}, l);
        y += 28;
        int hw = (w - 4) / 2;
        mod_dropdown((SDL_Rect){x, y, hw, 24}, "", LFO_SHAPE_NAMES, LFO_SHAPES, &l->shape);
        if (button((SDL_Rect){x + hw + 4, y, w - hw - 4, 24}, l->sync ? "Sync: on" : "Sync: free", l->sync)) {
            LOCK();
            l->sync = !l->sync;
            UNLOCK();
        }
        y += 28;
        mod_dropdown((SDL_Rect){x, y, hw, 24}, "", SYNTH_LFO_DIV_NAMES, LFO_DIVS, &l->div);
        if (button((SDL_Rect){x + hw + 4, y, w - hw - 4, 24},
                   l->retrigger ? "Retrig: on" : "Retrig: off", l->retrigger)) {
            LOCK();
            l->retrigger = !l->retrigger;
            UNLOCK();
        }
        tip((SDL_Rect){x + hw + 4, y, w - hw - 4, 24}, "Retrigger: on starts the LFO from the top at every note");
        y += 30;
    } else {
        SynthModEnv *m = &p->modenv;
        mod_env_target_dropdown((SDL_Rect){x, y, w, 24}, m);
        y += 28;
        if (button((SDL_Rect){x, y, w, 24}, m->bipolar ? "Bipolar: on" : "Bipolar: off", m->bipolar)) {
            LOCK();
            m->bipolar = !m->bipolar;
            UNLOCK();
        }
        y += 30;
    }
    int cols = s->cols, x0 = r.x + (r.w - cols * SYNTH_CELL_W) / 2;
    for (int i = 0; i < s->n; i++) {
        int col = i % cols, row = i / cols;
        SDL_Rect cell = {x0 + col * SYNTH_CELL_W, y + row * SYNTH_CELL_H, SYNTH_CELL_W, SYNTH_CELL_H};
        knob_input(nknobs, &s->k[i], cell);
        knob_draw(&s->k[i], cell, nknobs);
    }
    if (s->mod == 1) draw_lfo_shape((SDL_Rect){r.x + r.w - 52, r.y + 3, 46, 16}, &p->lfo[s->midx]);
}

static int section_width(const SynthSection *s)
{
    int w = 12 + s->cols * SYNTH_CELL_W;
    return w < 96 ? 96 : w;
}

static int section_height(const SynthSection *s)
{
    if (s->mod == 1) return 26 + 82 + SYNTH_CELL_H + 8;
    if (s->mod == 2) return 26 + 58 + 2 * SYNTH_CELL_H + 8;
    return 24 + 2 * SYNTH_CELL_H + 6;
}

static void section_draw(SynthSection *s, SDL_Rect r, SynthPatch *patch)
{
    fill(r, PANEL2);
    fill((SDL_Rect){r.x, r.y, r.w, 22}, PANEL3);     /* a title band, as on a hardware panel */
    outline(r, LINE);
    text(r.x + 8, r.y + 4, s->title, ACCENT);
    if (s->mod) { draw_mod_section(s, r, patch); return; }
    int cols = s->cols, x0 = r.x + (r.w - cols * SYNTH_CELL_W) / 2;
    for (int i = 0; i < s->n; i++) {
        int col = i % cols, row = i / cols;
        SDL_Rect cell = {x0 + col * SYNTH_CELL_W, r.y + 24 + row * SYNTH_CELL_H, SYNTH_CELL_W, SYNTH_CELL_H};
        knob_input(nknobs, &s->k[i], cell);
        knob_draw(&s->k[i], cell, nknobs);
    }
    if (s->graph) {                                  /* the cells the knobs leave free in the second row */
        int col = s->n % cols;
        SDL_Rect g = {x0 + col * SYNTH_CELL_W + 4, r.y + 24 + SYNTH_CELL_H + 14, (cols - col) * SYNTH_CELL_W - 8,
                      SYNTH_CELL_H - 30};
        if (s->graph == SG_WAVE) draw_wave(g, patch);
        else if (s->graph == SG_FILTER) draw_filter(g, patch);
        else draw_adsr(g, patch);
        outline(g, LINE);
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

/* Hold to hear the sound at its Note. shortcut: if the page closes while it is held the note rings on
 * until the track's next note-off; upgrade if anyone meets it. */
static int play_note = -1, play_track;

void synth_track_removed(int t)
{
    if (last_track == t) last_track = -1;
    else if (last_track > t) last_track--;
    if (play_track == t) play_note = play_track = -1;
    else if (play_track > t) play_track--;
}
static void hear_button(Track *tr, int t, SDL_Rect r)
{
    if (play_note >= 0 && !ldown) {
        LOCK();
        synth_live_note(MX, &P, play_track, play_note, 0, 0);
        UNLOCK();
        play_note = -1;
    }
    if (lpress && hit(r) && play_note < 0) {
        if (!tr->synth) status("Press \"Play this track with the Synth\" first: the track still plays its library sound");
        else {
            play_note = tr->synth_sound.note;
            play_track = t;
            LOCK();
            synth_live_note(MX, &P, t, play_note, 0.8f, 1);
            UNLOCK();
        }
    }
    char hn[32], nn[16];
    int shown_note = tr->synth_sound.note;
    if (!tr->synth && (shown_note < 12 || shown_note > 108)) shown_note = 60;
    note_name(shown_note, nn, sizeof nn);
    snprintf(hn, sizeof hn, "Hear %s", nn);
    button(r, hn, play_note >= 0);
    tip(r, "Hold to hear the patch at its Note. Notes in the track's clips, MIDI and the piano roll play it too");
}

/* The real transport for the song, the same state as the top bar: Play track starts it, Stop
 * stops it, Loop turns the loop region on or off. */
static void transport_row(int x, int y, int w, int t)
{
    int one = w >= 560;
    int pw = 96, sw = 56, lw = 56, gap = 4;
    if (one) {
        synth_play_r = (SDL_Rect){x, y, pw, 26};
        synth_stop_r = (SDL_Rect){x + pw + gap, y, sw, 26};
        synth_loop_r = (SDL_Rect){x + pw + gap + sw + gap, y, lw, 26};
    } else {
        synth_play_r = (SDL_Rect){x, y, 88, 26};
        synth_stop_r = (SDL_Rect){x + 92, y, 52, 26};
        synth_loop_r = (SDL_Rect){x + 148, y, 52, 26};
    }
    if (button(synth_play_r, P.playing ? "Playing" : "Play track", P.playing)) {
        if (!P.playing) toggle_play();
    }
    tip(synth_play_r, "Start the song's transport at the playhead (the top bar's Play)");
    if (button(synth_stop_r, "Stop", P.playing)) {
        if (P.playing) toggle_play();
    }
    tip(synth_stop_r, "Stop the song's transport (the top bar's Stop)");
    if (button(synth_loop_r, "Loop", P.loop)) toggle_loop();
    tip(synth_loop_r, "Loop the song's loop region (the top bar's Loop)");
    if (one) {
        int nx = synth_loop_r.x + lw + 16;
        synth_note_r = (SDL_Rect){nx, y, 112, 26};
        int note = P.tracks[t].synth_sound.note;
        if (!P.tracks[t].synth_sound.seconds && (note < 12 || note > 108)) note = 60;
        note_number(synth_note_r, "Note", &note);
        if (note != P.tracks[t].synth_sound.note) {
            LOCK();
            P.tracks[t].synth_sound.note = note;
            UNLOCK();
        }
        synth_hear_r = (SDL_Rect){nx + 118, y, 92, 26};
    } else {
        synth_note_r = (SDL_Rect){x, y + 32, 92, 26};
        int note = P.tracks[t].synth_sound.note;
        if (!P.tracks[t].synth_sound.seconds && (note < 12 || note > 108)) note = 60;
        note_number(synth_note_r, "Note", &note);
        if (note != P.tracks[t].synth_sound.note) {
            LOCK();
            P.tracks[t].synth_sound.note = note;
            UNLOCK();
        }
        synth_hear_r = (SDL_Rect){x + 96, y + 32, 78, 26};
    }
    hear_button(&P.tracks[t], t, synth_hear_r);
    if (one) {
        synth_draw_top_r = (SDL_Rect){synth_hear_r.x + 98, y, 104, 26};
    } else {
        synth_draw_top_r = (SDL_Rect){x + 178, y + 32, w - 178, 26};
    }
    if (button(synth_draw_top_r, "Draw notes", 0)) roll_draw_notes(t);
    tip(synth_draw_top_r, "Make or open a note clip on this track at the playhead's bar, and open the piano roll");
}


/* The clip the mini roll follows: the one in the roll if it belongs to this track, else the one
 * under the playhead, else the track's first note clip. */
static int synth_mini_clip(int t)
{
    if (roll_clip >= 0 && roll_clip < P.nclips && P.clips[roll_clip].track == t && P.clips[roll_clip].pattern > 0)
        return roll_clip;
    for (int c = 0; c < P.nclips; c++)
        if (P.clips[c].track == t && P.clips[c].pattern > 0 &&
            P.playhead >= P.clips[c].start && P.playhead < P.clips[c].start + P.clips[c].length)
            return c;
    for (int c = 0; c < P.nclips; c++)
        if (P.clips[c].track == t && P.clips[c].pattern > 0) return c;
    return -1;
}

static int synth_pattern_notes(int pat)
{
    if (pat <= 0) return 0;
    int n = 0;
    for (int i = 0; i < P.nnotes; i++) n += P.notes[i].pattern == pat;
    return n;
}

static int synth_track_notes(int t)
{
    for (int c = 0; c < P.nclips; c++)
        if (P.clips[c].track == t && P.clips[c].pattern > 0 && synth_pattern_notes(P.clips[c].pattern) > 0) return 1;
    return 0;
}

/* The mini piano roll: read-only, straight from the project's clips/notes and the real playhead.
 * It is deliberately not a second note model: edits in the full roll and the transport show here
 * on the next frame. */
static void synth_mini_draw(int x, int y, int w, int h, int t, int pop)
{
    (void)pop;
    SDL_Rect box = {x, y, w, h};
    synth_mini_r = box;
    fill(box, tone(PANEL, 0.9f));
    outline(box, LINE);
    text(x + 8, y + 5, "NOTES", DIM);
    int c = synth_mini_clip(t);
    int has = synth_track_notes(t);
    if (!has) {
        text(x + 8, y + 12 + font_h, "No notes on this track", DIM);
        synth_open_roll_r = (SDL_Rect){0, 0, 0, 0};
        synth_draw_notes_r = (SDL_Rect){x + 8, y + h - 36, 120, 26};
        if (button(synth_draw_notes_r, "Draw notes", 0)) roll_draw_notes(t);
        return;
    }
    synth_draw_notes_r = (SDL_Rect){0, 0, 0, 0};
    synth_open_roll_r = (SDL_Rect){x + w - 100, y + 4, 92, 24};
    if (button(synth_open_roll_r, "Open roll", 0) && c >= 0) roll_open(c);
    int top = y + 30, rh = h - 38;
    if (rh < 20) rh = 20;
    SDL_Rect rr = {x + 8, top, w - 16, rh};
    fill(rr, tone(BG, 1.12f));
    long ws = bar_floor(P.clips[c >= 0 ? c : 0].start), we = ws + 4 * bar_len_at(ws);
    if (we <= ws) we = ws + 4 * beat_frames();
    int lo = 127, hi = 0;
    for (int k = 0; k < P.nclips; k++) {
        const Clip *cl = &P.clips[k];
        if (cl->track != t || cl->pattern <= 0 || cl->start + cl->length <= ws || cl->start >= we) continue;
        for (int i = 0; i < P.nnotes; i++)
            if (P.notes[i].pattern == cl->pattern) {
                if (P.notes[i].note < lo) lo = P.notes[i].note;
                if (P.notes[i].note > hi) hi = P.notes[i].note;
            }
    }
    if (hi < lo) { lo = 48; hi = 72; }
    lo -= 2; hi += 2;
    if (hi - lo < 8) { lo -= 4; hi += 4; }
    for (int b = 1; b < 4; b++) {
        int bx = rr.x + (int)((double)(b * (we - ws) / 4) * rr.w / (we - ws));
        line(bx, rr.y, bx, rr.y + rr.h - 1, tone(LINE, 0.8f));
    }
    for (int k = 0; k < P.nclips; k++) {
        const Clip *cl = &P.clips[k];
        if (cl->track != t || cl->pattern <= 0 || cl->start + cl->length <= ws || cl->start >= we) continue;
        fill((SDL_Rect){rr.x + (int)((double)(cl->start - ws) * rr.w / (we - ws)), rr.y,
                        (int)((double)cl->length * rr.w / (we - ws)) + 1, rr.h}, alpha(TRACK_COL[t], 20));
        for (int i = 0; i < P.nnotes; i++) {
            const Note *n = &P.notes[i];
            if (n->pattern != cl->pattern) continue;
            long a = cl->start + n->start - cl->offset;
            if (a + n->length <= ws || a >= we) continue;
            int nx = rr.x + (int)((double)(a - ws) * rr.w / (we - ws));
            int nw2 = (int)((double)n->length * rr.w / (we - ws));
            if (nw2 < 2) nw2 = 2;
            int ny = rr.y + (int)((double)(hi - n->note) * (rr.h - 4) / (hi - lo));
            int nh = (rr.h - 4) / (hi - lo + 1);
            if (nh < 2) nh = 2;
            fill((SDL_Rect){nx, ny, nw2, nh}, TRACK_COL[t]);
            outline((SDL_Rect){nx, ny, nw2, nh}, tone(TRACK_COL[t], 1.3f));
        }
    }
    if (P.playhead >= ws && P.playhead < we) {
        int px = rr.x + (int)((double)(P.playhead - ws) * rr.w / (we - ws));
        line(px, rr.y, px, rr.y + rr.h - 1, HEAD);
        fill((SDL_Rect){px, rr.y, 2, 4}, HEAD);
    }
}

/* Two octaves, C3-B4, hold to play through the same synth_live_note path as MIDI and the roll. */
static void synth_mini_keyboard(int x, int y, int w, int t)
{
    int kw = w / 24;
    if (kw < 6) kw = 6;
    if (synth_mini_key >= 0 && !ldown) {
        LOCK();
        synth_live_note(MX, &P, t, synth_mini_key, 0, 0);
        UNLOCK();
        synth_mini_key = -1;
    }
    for (int i = 0; i < 24; i++) {
        int note = 48 + i;
        SDL_Rect r = {x + i * kw, y, kw, 40};
        synth_mini_key_r[i] = r;
        int black = note % 12 == 1 || note % 12 == 3 || note % 12 == 6 || note % 12 == 8 || note % 12 == 10;
        fill(r, black ? tone(BG, 0.7f) : TEXT);   /* read as piano keys in every theme */
        outline(r, LINE);
        if (note % 12 == 0) {
            char nn[8];
            note_name(note, nn, sizeof nn);
            text_center((SDL_Rect){r.x, r.y + 24, r.w, 14}, nn, black ? DIM : BG);
        }
        if (lpress && hit(r)) {
            if (synth_mini_key >= 0) {
                LOCK();
                synth_live_note(MX, &P, t, synth_mini_key, 0, 0);
                UNLOCK();
            }
            if (!P.tracks[t].synth) status("Press \"Play this track with the Synth\" first: the keyboard plays that Synth");
            else {
                synth_mini_key = note;
                LOCK();
                synth_live_note(MX, &P, t, note, 0.8f, 1);
                UNLOCK();
            }
            lpress = 0;
        }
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

    int wide = w >= 720;
    snprintf(buf, sizeof buf, "Track %d  ·  %.31s", t + 1, tr->name);
    if (wide) {                              /* one row: which track, Synth on or off, which view, its level */
        text_clip((SDL_Rect){x, y + 5, 220, font_h + 2}, x, y + 5, buf, TEXT);
        int bx = x + 232;
        track_synth_button(tr, t, (SDL_Rect){bx, y, 232, 26});
        bx += 244;
        synth_simple_r = (SDL_Rect){bx, y, 68, 26};
        if (button(synth_simple_r, "Simple", synth_simple_view == 1)) {
            synth_simple_view = 1;
            synth_knob_focus = -1;
            knob_drag = -1;
            settings_save();
        }
        synth_full_r = (SDL_Rect){bx + 70, y, 56, 26};
        if (button(synth_full_r, "Full", synth_simple_view == 0)) {
            synth_simple_view = 0;
            synth_knob_focus = -1;
            knob_drag = -1;
            settings_save();
        }
        tip(synth_simple_r, "Five friendly sliders for the same sound");
        tip(synth_full_r, "Every knob of the synthesizer");
        meter_draw((SDL_Rect){x + w - 124, y + 6, 120, 13}, &track_meter[t], 0);
        y += 34;
    } else {
        text_clip((SDL_Rect){x, y + 5, w - 140, font_h + 2}, x, y + 5, buf, TEXT);
        meter_draw((SDL_Rect){x + w - 74, y + 6, 70, 13}, &track_meter[t], 0);
        y += 32;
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
    transport_row(x, y, w, t);
    y += w >= 560 ? 34 : 66;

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
            int bx = x + gw + pw2 + 16;
            synth_start_r = (SDL_Rect){bx, y, 100, 26};
            if (button(synth_start_r, "Start plain", 0)) {
                LOCK();
                synth_plain(snd);
                UNLOCK();
                history_check();
            }
            tip(synth_start_r, "Forget the preset: a simple saw to build a sound from");
            int kw = text_w("Keep as a library sound") + 20, need = 130 + 6 + kw;
            bx += 100 + 28;
            if (bx + need > x + w) {             /* no room beside the presets: the Keep group takes its own row */
                bx = x;
                y += 32;
            } else bx = x + w - need;            /* at the right edge, apart from the presets */
            double secs = snd->seconds;
            synth_len_r = (SDL_Rect){bx, y, 130, 26};
            number(synth_len_r, "Length", &secs, 0.1, 30, 0.1, "%.2f s");
            if (secs != snd->seconds) {
                LOCK();
                snd->seconds = secs;
                UNLOCK();
            }
            synth_keep_r = (SDL_Rect){bx + 136, y, kw, 26};
            if (button(synth_keep_r, "Keep as a library sound", 0)) keep_library(snd, tr->name);
            tip(synth_keep_r, "Renders this sound at that note and length into the library, for pads and clips");
            if (synth_keep_r.x + synth_keep_r.w + 8 + 132 <= x + w)
                if (button((SDL_Rect){synth_keep_r.x + synth_keep_r.w + 8, y, 132, 26}, "Keep as sounds", 0))
                    keep_sounds(t);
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
                int lw = (w - 8) / 2;
                synth_len_r = (SDL_Rect){x, y, lw, 26};
                number(synth_len_r, "Len", &secs, 0.1, 30, 0.1, "%.2f s");
                if (secs != snd->seconds) {
                    LOCK();
                    snd->seconds = secs;
                    UNLOCK();
                }
                synth_keep_go_r = (SDL_Rect){x + lw + 8, y, w - lw - 8, 26};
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
    /* In the pop-out the notes and keyboard stay put under the knobs: playing must not need a scroll. */
    int pop = pass_pop == POP_SYNTH, pinned = pop && view_h > 420;
    if (pinned) view_h -= 196;
    if (view_h < 40) view_h = 40;
    body_area = (SDL_Rect){pane.x + 2, body_top, pane.w - 18, view_h};
    synth_content_h = 0;
    SDL_Rect body_clip = {pane.x, body_top, pane.w, view_h + 4};
    SDL_RenderSetClipRect(ren, &body_clip);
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
        SynthSection sec[13];
        SynthPatch *pat = &snd->patch;
        sections_build(sec, pat, snd);
        (void)filter_at;
        int sy = body_top - synth_scroll, sx = x, row_h = 0;
        int avail = pane.w - 40;
        for (int i = 0; i < 13; i++) {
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

    /* The mini roll lives under the sections: always open in the pop-out, foldable in the dock.
     * It reads the project's note clips and playhead; it never owns a second copy of either. */
    int notes_y = body_top - synth_scroll + synth_content_h + 4;
    if (pinned) {
        SDL_RenderSetClipRect(ren, NULL);
        notes_y = body_top + view_h + 8;
    }
    if (!pop) {
        SDL_Rect nh = {x, notes_y, w - 8, 26};
        fill(nh, tone(PANEL2, 1.05f));
        outline(nh, LINE);
        if (button(nh, synth_notes_open ? "Notes  v" : "Notes  >", synth_notes_open)) synth_notes_open = !synth_notes_open;
        tip(nh, "The selected track's note clips, with the playhead; Open roll edits them");
        notes_y += 28;
        synth_content_h += 28;
    }
    if (pop || synth_notes_open) {
        int mh = 140;
        synth_mini_draw(x, notes_y, w - 8, mh, t, pop);
        if (!pinned) synth_content_h += mh + 6;
        if (pop) {
            synth_mini_keyboard(x, notes_y + mh + 4, w - 8, t);
            if (!pinned) synth_content_h += 50;
        }
    }
    SDL_RenderSetClipRect(ren, NULL);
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
