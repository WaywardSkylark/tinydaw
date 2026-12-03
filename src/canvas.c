/* SPDX-License-Identifier: MIT */
/* tinydaw: the drawing canvas: a freehand stroke that becomes music. */
#include "ui.h"

/* Two ways to draw music, chosen by the buttons at the top:
 *
 *  - Piano roll: x is time (the next two bars) and y is pitch. Letting go quantizes the stroke to
 *    the Snap grid and makes a NEW note clip of those notes on the selected track at the playhead
 *    (bar 1 when the playhead is at the start), then opens it in the roll.
 *  - Waveform: x is the phase of one cycle and y is its amplitude. Letting go turns the stroke into
 *    one period of a new sound, played with the Generator's settings (pitch, length, envelope and
 *    volume) and added to the library, where a pad or the instrument can use it.
 *
 * The window draws with the same immediate-mode code as everything else: for its pass pop_pass
 * swaps in its renderer, size and mouse. A stroke is this module's own state, not the timeline's
 * drag: press, drag, let go. */

#define CV_MAX 512                    /* points a stroke may hold */
#define CV_CYCLE DRAWN_POINTS         /* points of the one cycle a waveform stroke makes */

int cv_mode = CANVAS_ROLL;
int cv_n;                             /* points in the stroke on the canvas */
SDL_Rect cv_area, cv_mode_r[2], cv_clear_r, cv_undo_r;

static float cv_u[CV_MAX], cv_v[CV_MAX];   /* the stroke, 0..1 across the canvas, top to bottom */
static int cv_drawing;                     /* the mouse is down on it */
static float cv_cycle[CV_CYCLE];           /* one period, -1..1 */

/* What the last stroke made, for Undo last stroke (one of each kind is kept). */
static int cv_last_clip = -1, cv_last_pattern;
static int cv_last_sample = -1;

/* The notes the last piano-roll stroke quantized to, and where the clip should go. The clip is made
 * after the window's pass, so the roll opens with the main window's size and layout in place. */
static struct { int note; long start, len; } cv_notes[CV_MAX];
static int cv_nnotes, cv_pending_roll, cv_pending_wave;
static long cv_at;
static int cv_track;

static SDL_Rect cv_rect(int x, int y, int w, int h)
{
    SDL_Rect r = {x, y, w, h};
    return r;
}

static int cv_x(float u) { return cv_area.x + (int)lroundf(u * (cv_area.w - 1)); }
static int cv_y(float v) { return cv_area.y + (int)lroundf(v * (cv_area.h - 1)); }

static int cv_black(int note)
{
    static const unsigned char B[12] = {0, 1, 0, 1, 0, 0, 1, 0, 1, 0, 1, 0};
    return B[((note % 12) + 12) % 12];
}

/* The instrument's root note is the middle of the canvas: three octaves of sensible pitches. */
static void cv_pitches(int *lo, int *hi)
{
    int root = P.inst_root;
    if (root < 0 || root > 127) root = 60;
    *lo = root - 12;
    *hi = root + 23;
    if (*lo < 0) *lo = 0;
    if (*hi > 127) *hi = 127;
}

/* The clip starts on the bar the playhead is in (bar 1 at the song's start) and is two bars long
 * on the canvas; notes that reach past its first bar grow the clip when it is made. */
static long cv_bar0(void)
{
    int bar = (int)floor(meter_bars(&P, P.playhead) + 1e-9);
    if (bar < 0) bar = 0;
    return meter_bar_frame(&P, bar);
}

static long cv_span(long at)
{
    int bar = (int)floor(meter_bars(&P, at) + 1e-9);
    long span = meter_bar_frame(&P, bar + 2) - at;
    if (span < SR / 8) span = 2 * bar_len_at(at);
    if (span < SR / 8) span = SR / 8;
    return span;
}

static void cv_forget(void)
{
    cv_n = 0;
    cv_drawing = 0;
}

/* A waveform stroke into one period: every step of the stroke is a line across the cycle, drawn in
 * order so a stroke that crosses itself keeps the last height it had at each phase. */
static void cv_build_cycle(void)
{
    memset(cv_cycle, 0, sizeof cv_cycle);
    for (int i = 1; i < cv_n; i++) {
        float x0 = cv_u[i - 1] * (CV_CYCLE - 1), x1 = cv_u[i] * (CV_CYCLE - 1);
        float a0 = 1 - 2 * cv_v[i - 1], a1 = 1 - 2 * cv_v[i];
        int k0 = (int)floorf(fminf(x0, x1)), k1 = (int)ceilf(fmaxf(x0, x1));
        if (k1 <= k0) {                          /* a vertical step: the phase it lands on */
            int k = (int)lroundf(x1);
            if (k < 0) k = 0;
            if (k >= CV_CYCLE) k = CV_CYCLE - 1;
            cv_cycle[k] = a1;
            continue;
        }
        for (int k = k0; k <= k1; k++) {
            int kk = k < 0 ? 0 : k >= CV_CYCLE ? CV_CYCLE - 1 : k;
            float t = (k - x0) / (x1 - x0);
            if (t < 0) t = 0;
            if (t > 1) t = 1;
            cv_cycle[kk] = a0 + (a1 - a0) * t;
        }
    }
}

/* The stroke quantized onto the Snap grid and the pitch rows: what the new clip will hold. */
static void cv_make_notes(void)
{
    cv_nnotes = 0;
    cv_at = cv_bar0();
    cv_track = sel_track >= 0 && sel_track < P.ntracks ? sel_track : 0;
    long span = cv_span(cv_at);
    int lo, hi;
    cv_pitches(&lo, &hi);
    double g = quant_grid();
    long step = g > 0 ? (long)llround(g * beat_frames()) : bar_len_at(cv_at);
    if (step < SR / 100) step = SR / 100;
    for (int i = 0; i < cv_n && cv_nnotes < CV_MAX; i++) {
        long f = cv_at + (long)llround(cv_u[i] * span);
        if (f >= cv_at + span) f = cv_at + span - 1;
        long q = grid_snap(f, g);
        if (q + step > cv_at + span) q = cv_at + span - step;   /* the last note keeps the clip at two bars */
        if (q < cv_at) q = cv_at;
        int note = lo + (int)floorf((1 - cv_v[i]) * (hi - lo + 1));
        if (note < lo) note = lo;
        if (note > hi) note = hi;
        int dup = 0;
        for (int k = 0; k < cv_nnotes && !dup; k++)
            dup = cv_notes[k].note == note && cv_notes[k].start == q - cv_at;
        if (dup) continue;
        cv_notes[cv_nnotes].note = note;
        cv_notes[cv_nnotes].start = q - cv_at;
        cv_notes[cv_nnotes].len = step;
        cv_nnotes++;
    }
    cv_pending_roll = cv_nnotes > 0;
}

/* After the pass: a new note clip with the stroke's notes, open in the piano roll. */
static void cv_commit_roll(void)
{
    int c = new_note_clip(cv_track, cv_at);
    if (c < 0) {
        status("Couldn't make a note clip here");
        return;
    }
    int pat = P.clips[c].pattern, added = 0;
    for (int i = 0; i < cv_nnotes; i++)
        if (note_add(pat, cv_notes[i].note, cv_notes[i].start, cv_notes[i].len, 0.75f) >= 0) added++;
    if (!added) {
        clip_delete(c);
        status("Couldn't add the notes: the song has reached its note limit");
        return;
    }
    roll_fit_clip();                             /* one bar, or two when the stroke reaches into it */
    cv_last_clip = c;
    cv_last_pattern = pat;
    status("Drew %d note%s: a new clip on track %d, open in the piano roll", added, added == 1 ? "" : "s",
           cv_track + 1);
}

/* After the pass: one cycle of the stroke as a new sound, with the Generator's settings. */
static void cv_commit_wave(void)
{
    cv_build_cycle();
    double mean = 0;
    for (int k = 0; k < CV_CYCLE; k++) mean += cv_cycle[k];
    mean /= CV_CYCLE;
    float peak = 0;
    for (int k = 0; k < CV_CYCLE; k++) peak = fmaxf(peak, (float)fabs(cv_cycle[k] - mean));
    if (peak < 0.01f) {
        status("That stroke is a flat line: draw up and down across the canvas to make a sound");
        return;
    }
    GenParams g = G;
    g.a4 = P.a4;
    char nn[16], name[96];
    note_name(g.note, nn, sizeof nn);
    snprintf(name, sizeof name, "Drawn %s %gb", nn, g.beats);
    int idx = sample_generate_wave(&P, &g, cv_cycle, CV_CYCLE, name);
    if (idx < 0) {
        status("The library is full");
        return;
    }
    cv_last_sample = idx;
    library_added(idx, 0);                       /* the badge, and the library says it arrived */
    status("Drew \"%s\": it's in the library (Create > Sounds), ready for a pad or the instrument",
           P.samples[idx].name);
}

/* Undo last stroke: take back what the last stroke of this mode made. */
static void cv_undo(void)
{
    if (cv_mode == CANVAS_ROLL) {
        if (cv_last_clip < 0 || cv_last_clip >= P.nclips || P.clips[cv_last_clip].pattern != cv_last_pattern) {
            status("Nothing to take back: draw a stroke first");
            return;
        }
        int c = cv_last_clip, pat = cv_last_pattern;
        for (int i = P.nnotes - 1; i >= 0; i--)
            if (P.notes[i].pattern == pat) note_delete(i);
        if (roll_clip == c) roll_close();
        clip_delete(c);
        cv_last_clip = -1;
        cv_forget();
        status("Took back the drawn clip");
    } else {
        if (cv_last_sample < 0 || cv_last_sample >= P.nsamples || P.samples[cv_last_sample].removed) {
            status("Nothing to take back: draw a stroke first");
            return;
        }
        int s = cv_last_sample;
        cv_last_sample = -1;
        remove_sound(s);
        cv_forget();
    }
}

/* ---- drawing the two grids */

static void cv_draw_roll(void)
{
    char buf[64];
    int lo, hi;
    cv_pitches(&lo, &hi);
    int rows = hi - lo + 1;
    long at = cv_bar0(), span = cv_span(at);
    fill(cv_area, PANEL2);
    for (int r = 0; r < rows; r++) {
        int note = hi - r, y0 = cv_area.y + r * cv_area.h / rows, y1 = cv_area.y + (r + 1) * cv_area.h / rows;
        if (cv_black(note)) fill(cv_rect(cv_area.x, y0, cv_area.w, y1 - y0), tone(BG, theme_light ? 0.9f : 0.82f));
        if (note % 12 == 0) {
            line(cv_area.x, y1, cv_area.x + cv_area.w, y1, LINE);
            note_name(note, buf, sizeof buf);
            text(cv_area.x + 3, y0 + 1, buf, tone(DIM, 0.9f));
        }
    }
    double px = (double)cv_area.w / span;
    double g = quant_grid();
    long step = g > 0 ? (long)llround(g * beat_frames()) : bar_len_at(at);
    if (step > 0 && step * px < 6) step *= 2;
    if (step > 0 && step * px >= 4)
        for (long f = at; f < at + span; f += step) {
            int x = cv_area.x + (int)((f - at) * px);
            line(x, cv_area.y, x, cv_area.y + cv_area.h, tone(LINE, 0.55f));
        }
    int bar = (int)floor(meter_bars(&P, at) + 1e-9);
    for (int b = 0; b <= 2; b++) {
        long bf = meter_bar_frame(&P, bar + b);
        if (bf < at || bf >= at + span) continue;
        int x = cv_area.x + (int)((bf - at) * px), num, den;
        long bl;
        meter_at(&P, bf, NULL, &num, &den, NULL, NULL, &bl);
        line(x, cv_area.y, x, cv_area.y + cv_area.h, LINE);
        snprintf(buf, sizeof buf, "bar %d", bar + b + 1);
        text(x + 3, cv_area.y + 2, buf, DIM);
        for (int k = 1; k < num && bl > 0; k++) {
            long f = bf + (long)llround((double)k * bl / num);
            if (f >= at + span) break;
            x = cv_area.x + (int)((f - at) * px);
            line(x, cv_area.y, x, cv_area.y + cv_area.h, tone(LINE, 0.8f));
        }
    }
    outline(cv_area, LINE);
    for (int i = 1; i < cv_n; i++)
        line(cv_x(cv_u[i - 1]), cv_y(cv_v[i - 1]), cv_x(cv_u[i]), cv_y(cv_v[i]), ACCENT);
    for (int i = 0; i < cv_n; i += 4) fill(cv_rect(cv_x(cv_u[i]) - 1, cv_y(cv_v[i]) - 1, 3, 3), HEAD);
}

static void cv_draw_wave(void)
{
    fill(cv_area, PANEL2);
    for (int k = 0; k <= 4; k++) {               /* +1, +1/2, the middle, -1/2, -1 */
        int y = cv_area.y + k * cv_area.h / 4;
        line(cv_area.x, y, cv_area.x + cv_area.w, y, k == 2 ? LINE : tone(LINE, 0.7f));
    }
    static const char *const PHASE[5] = {"0", "1/4", "1/2", "3/4", "1"};
    for (int k = 0; k <= 4; k++) {
        int x = cv_area.x + k * cv_area.w / 4;
        line(x, cv_area.y, x, cv_area.y + cv_area.h, tone(LINE, 0.7f));
        text(x + 2, cv_area.y + 2, PHASE[k], tone(DIM, 0.9f));
    }
    outline(cv_area, LINE);
    if (cv_n > 1) {                              /* what the cycle will be */
        cv_build_cycle();
        int mid = cv_area.y + cv_area.h / 2, half = cv_area.h / 2 - 4;
        int prev = 0, py = mid;
        for (int k = 0; k < CV_CYCLE; k++) {
            int x = cv_area.x + k * (cv_area.w - 1) / (CV_CYCLE - 1);
            int y = mid - (int)lroundf(cv_cycle[k] * half);
            if (k) line(prev, py, x, y, ACCENT);
            prev = x;
            py = y;
        }
    }
    for (int i = 1; i < cv_n; i++)
        line(cv_x(cv_u[i - 1]), cv_y(cv_v[i - 1]), cv_x(cv_u[i]), cv_y(cv_v[i]), HEAD);
}

/* ---- the mouse: press, drag, let go */

static void cv_add_point(void)
{
    float u = (float)(mx - cv_area.x) / (cv_area.w - 1), v = (float)(my - cv_area.y) / (cv_area.h - 1);
    if (u < 0) u = 0;
    if (u > 1) u = 1;
    if (v < 0) v = 0;
    if (v > 1) v = 1;
    if (cv_n > 0 && abs(cv_x(u) - cv_x(cv_u[cv_n - 1])) < 2 && abs(cv_y(v) - cv_y(cv_v[cv_n - 1])) < 2) return;
    if (cv_n >= CV_MAX) return;
    cv_u[cv_n] = u;
    cv_v[cv_n] = v;
    cv_n++;
}

static void cv_mouse(void)
{
    if (!cv_drawing) {
        if (lpress && drag.kind == D_NONE && hit(cv_area)) {
            lpress = 0;
            cv_drawing = 1;
            cv_n = 0;
            cv_add_point();
        }
        return;
    }
    if (ldown || lrel) cv_add_point();
    if (lrel) {
        cv_drawing = 0;
        if (cv_n < 1) return;
        if (cv_mode == CANVAS_ROLL) cv_make_notes();
        else if (cv_n < 2) status("Draw a stroke across the canvas: it becomes one cycle of the sound");
        else cv_pending_wave = 1;
    }
}

/* ---- the window */

void canvas_open(void)
{
    if (pop_open(POP_CANVAS, "Draw your music - tinydaw", 760, 620, 520, 460))
        status("Draw your music: press and drag on the canvas, Esc closes the window");
}

void canvas_close(void)
{
    cv_forget();
    cv_pending_roll = cv_pending_wave = 0;
    pop_close(POP_CANVAS);
}

void canvas_draw(void)
{
    char buf[200];
    fill(cv_rect(0, 0, W, H), PANEL);
    text(16, 14, "Draw your music", HEAD);
    if (button(cv_rect(W - 16 - 90, 8, 90, 30), "Close", 0)) {
        canvas_close();
        return;
    }
    cv_mode_r[0] = cv_rect(16, 48, 120, 30);
    cv_mode_r[1] = cv_rect(16 + 128, 48, 120, 30);
    tip(cv_mode_r[0], "x is time, y is pitch: the stroke becomes a new note clip");
    tip(cv_mode_r[1], "x is one cycle of the wave, y is its height: the stroke becomes a new sound");
    if (button(cv_mode_r[0], "Piano roll", cv_mode == CANVAS_ROLL) && cv_mode != CANVAS_ROLL) {
        cv_mode = CANVAS_ROLL;
        cv_forget();
        status("Piano-roll mode: left to right is time, up and down is pitch");
    }
    if (button(cv_mode_r[1], "Waveform", cv_mode == CANVAS_WAVE) && cv_mode != CANVAS_WAVE) {
        cv_mode = CANVAS_WAVE;
        cv_forget();
        status("Waveform mode: left to right is one cycle, up and down is the height");
    }
    cv_undo_r = cv_rect(W - 16 - 150 - 8 - 76, 48, 150, 30);
    cv_clear_r = cv_rect(W - 16 - 76, 48, 76, 30);
    tip(cv_undo_r, "Take back the clip or sound the last stroke made");
    if (button(cv_undo_r, "Undo last stroke", 0)) cv_undo();
    if (button(cv_clear_r, "Clear", 0)) {
        cv_forget();
        status("Canvas cleared");
    }

    int hint_h = 3 * (font_h + 2) + 8, top = 88;
    cv_area = cv_rect(16, top, W - 32, H - top - 16 - hint_h);
    if (cv_area.w < 60) cv_area.w = 60;
    if (cv_area.h < 80) cv_area.h = 80;
    if (cv_mode == CANVAS_ROLL) cv_draw_roll();
    else cv_draw_wave();
    cv_mouse();

    int hy = cv_area.y + cv_area.h + 8, ny;
    if (cv_mode == CANVAS_ROLL) {
        int lo, hi;
        cv_pitches(&lo, &hi);
        char a[16], b[16];
        note_name(lo, a, sizeof a);
        note_name(hi, b, sizeof b);
        ny = wrapped(16, hy, W - 32,
                     "Draw a line: left to right is time, up and down is pitch. Let go to make a note clip.", TEXT);
        snprintf(buf, sizeof buf, "Snap: %s   Instrument sound: %s   Pitches: %s to %s",
                 SNAP_NAMES[snap_i], P.inst_sample >= 0 && P.inst_sample < P.nsamples
                     ? P.samples[sample_base(&P, P.inst_sample)].name : "a plain saw", a, b);
        text_clip(cv_rect(16, ny + 2, W - 32, font_h + 4), 16, ny + 2, buf, DIM);
    } else {
        char nn[16];
        note_name(G.note, nn, sizeof nn);
        ny = wrapped(16, hy, W - 32,
                     "Draw one cycle: left to right is the phase, up and down is the height.", TEXT);
        snprintf(buf, sizeof buf, "Its settings: %s, %g beats, %g ms attack, volume %.2f (Create > New sound)",
                 nn, G.beats, G.attack_ms, G.volume);
        text_clip(cv_rect(16, ny + 2, W - 32, font_h + 4), 16, ny + 2, buf, DIM);
    }
}

void canvas_frame(void)
{
    if (!pops[POP_CANVAS].win) return;
    pop_pass(POP_CANVAS, canvas_draw);
    if (!pops[POP_CANVAS].win) return;
    if (cv_pending_roll) {                       /* after the pass: the roll opens with the main layout */
        cv_pending_roll = 0;
        cv_commit_roll();
    }
    if (cv_pending_wave) {
        cv_pending_wave = 0;
        cv_commit_wave();
    }
}
