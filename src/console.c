/* SPDX-License-Identifier: MIT */
/* tinydaw: mixing: faders, strips and the console. */
#include "ui.h"
#include "recovery.h"
#include "workspace_presets.h"

/* ---- smart track: who the next track/rack change edits
 *
 * The Mixer's Track page (and the console's Racks page) edit one track at a time. A selection of
 * notes or clips names the track: the objects are what the user is working on, so an effect added
 * there belongs after that material, on the track that plays it. With nothing selected it is the
 * selected track, as before. The choice is always shown (mixer_target_bar) so it is never a guess.
 *
 * Effects are per track in the engine, so a selection that touches several tracks is a target set:
 * the page shows the primary one (the clip clicked last), additions go to every track in the set,
 * and an edit is mirrored onto the matching slots of the others. Instruments and macros stay with
 * the shown track, because they are not track-strip effects.
 */

int mixer_smart = 1;
unsigned mix_controls;          /* the bits set by the groups each page drew: the self-test's inventory */

void mix_selection(MixTarget *t)
{
    memset(t, 0, sizeof *t);
    int base = sel_track;
    if (base < 0 || base >= P.ntracks) base = P.ntracks > 0 ? 0 : -1;
    t->track = base;
    /* Notes being edited in the roll are the most precise selection there is. */
    if (roll_clip >= 0 && roll_clip < P.nclips && nsel_count() > 0) {
        t->nnotes = nsel_count();
        t->nclips = sel_count();                 /* the roll selects the clip it edits */
        t->track = P.clips[roll_clip].track;
        t->tracks[t->ntracks++] = t->track;
        t->from_selection = 1;
    } else if (sel_count() > 0) {
        t->nclips = sel_count();
        for (int c = 0; c < P.nclips; c++) {
            if (!csel[c]) continue;
            int tr = P.clips[c].track;
            if (tr < 0 || tr >= P.ntracks) continue;
            int seen = 0;
            for (int k = 0; k < t->ntracks; k++) seen |= t->tracks[k] == tr;
            if (!seen && t->ntracks < MAX_TRACKS) t->tracks[t->ntracks++] = tr;
        }
        if (t->ntracks) {
            t->track = selected >= 0 && selected < P.nclips ? P.clips[selected].track : t->tracks[0];
            t->from_selection = 1;
        }
    }
    /* A track that was taken out under the selection leaves the fallback, not a dangling target. */
    if (t->track < 0 || t->track >= P.ntracks) {
        t->from_selection = 0;
        t->ntracks = 0;
        t->track = base;
    }
    if (t->track >= 0 && t->track < P.ntracks && t->ntracks == 0) t->tracks[t->ntracks++] = t->track;
}

void mix_target(MixTarget *t)
{
    mix_selection(t);
    int base = sel_track;
    if (base < 0 || base >= P.ntracks) base = P.ntracks > 0 ? 0 : -1;
    if (!t->from_selection || !mixer_smart || t->track < 0 || t->track >= P.ntracks) {
        t->from_selection = 0;
        t->ntracks = 0;
        t->track = base;
    }
    if (t->track >= 0 && t->track < P.ntracks && t->ntracks == 0) t->tracks[t->ntracks++] = t->track;
}

/* Add an effect to the target track, or to each track of a multi-track selection. The Track page's
 * rack editor does this through its normal Edit path; this is the same routing for actions and for
 * the self-test. Returns how many racks had room. */
int mixer_add_effect(int kind)
{
    MixTarget t;
    mix_target(&t);
    int n = t.from_selection && t.ntracks > 1 ? t.ntracks : 1, added = 0;
    LOCK();
    for (int i = 0; i < n; i++) {
        int tr = n > 1 ? t.tracks[i] : t.track;
        if (tr < 0 || tr >= P.ntracks) continue;
        Rack *r = &P.tracks[tr].rack;
        if (r->n < RACK_SLOTS) {
            rack_fx_init(&r->fx[r->n++], kind);
            added++;
        }
    }
    UNLOCK();
    return added;
}

const char *mixer_page_about(int page)
{
    switch (page) {
    case MIXPAGE_LEVELS: return "Faders, meters and mute/solo for every track, bus and the master.";
    case MIXPAGE_TRACK: return "The track the next effect goes to: its sound, effect rack and macros.";
    case MIXPAGE_CLIPS: return "The selected clips: gain, pitch, fades, reverse and pitch bend.";
    case MIXPAGE_EFFECTS: return "The delay, reverb, sidechain and master, shared by every track.";
    case MIXPAGE_BUSES: return "The delay and reverb returns and your own buses, each with a rack.";
    }
    return "";
}

/* The line under the tabs: what the next track or rack change will hit, and a way to switch between
 * the selection and the selected track. It is drawn on the pages that make those changes, so the
 * answer is in front of the user whenever it matters. */
int mixer_target_bar(int x, int y, int w)
{
    MixTarget t;
    char name[96], why[160];
    mix_target(&t);
    Col tc = t.track >= 0 && t.track < P.ntracks ? TRACK_COL[t.track % MAX_TRACKS] : DIM;
    SDL_Rect box = {x, y, w, 3 * font_h + 22};
    fill(box, tone(PANEL2, t.from_selection ? 1.18f : 1.05f));
    fill((SDL_Rect){x, y, 4, box.h}, tc);
    outline(box, t.from_selection ? tc : LINE);
    int bw = 96, tw = w - 20;
    text(x + 10, y + 6, "EFFECTS GO TO", DIM);
    snprintf(name, sizeof name, "%s", t.track >= 0 && t.track < P.ntracks ? P.tracks[t.track].name : "(no track)");
    text_clip((SDL_Rect){x + 10, y + 6 + font_h + 2, tw, font_h + 4}, x + 10, y + 6 + font_h + 2, name, HEAD);
    int count = t.nnotes ? t.nnotes : t.nclips;
    const char *noun = t.nnotes ? (count == 1 ? "note" : "notes") : (count == 1 ? "clip" : "clips");
    if (t.from_selection) {
        if (t.ntracks > 1) {
            char list[128] = "";
            for (int i = 0; i < t.ntracks && i < 3; i++) {
                if (list[0]) strncat(list, ", ", sizeof list - strlen(list) - 1);
                strncat(list, P.tracks[t.tracks[i]].name, sizeof list - strlen(list) - 1);
            }
            snprintf(why, sizeof why, "%d %s on %d tracks: %s%s", count, noun, t.ntracks, list,
                     t.ntracks > 3 ? ", ..." : "");
        } else {
            snprintf(why, sizeof why, "from %d selected %s", count, noun);
        }
    } else if (count) {
        snprintf(why, sizeof why, "the selected track; the selected %s %s not used", noun, count == 1 ? "is" : "are");
    } else {
        snprintf(why, sizeof why, "the selected track; select clips or notes to aim at them");
    }
    text_clip((SDL_Rect){x + 10, y + 6 + 2 * (font_h + 2), tw, font_h + 4}, x + 10, y + 6 + 2 * (font_h + 2), why, DIM);
    tip((SDL_Rect){x + 10, y, tw, box.h}, "A selection (clips, or notes in the roll) aims the Track page and its rack at "
                                          "the track(s) that hold them; with nothing selected it uses the selected track");
    if (t.nclips || t.nnotes) {
        SDL_Rect br = {x + w - bw - 8, y + 5, bw, 22};
        if (button(br, mixer_smart ? "Aim: track" : "Aim: selection", 0)) {
            mixer_smart = !mixer_smart;
            status(mixer_smart ? "Effects follow the selection again: the Track page edits the track that holds it"
                               : "Effects aim at the selected track now: the selection is left alone");
        }
        tip(br, mixer_smart ? "Use the selected track instead of the selection" : "Aim the next change back at the selection");
    }
    return y + box.h + 8;
}

/* ---------------------------------------------------------------- levels, strips, console
 *
 * The same controls in two layouts: rows in the Mixer panel's Levels tab, and channel strips side by
 * side in the pop-out console. Faders show dB; their travel is the square root of the gain, so 0 dB
 * sits about four fifths up and the quiet end has room. Double-click puts a fader back to 0 dB. */

/* what a fader moves: track t, the master (-1), or bus b (-2 - b) */
float *fader_target(int t) { return t <= -2 ? &P.buses[-2 - t].volume : t < 0 ? &P.master : &P.tracks[t].volume; }

/* A fader for track t (-1: master), across `r` (or up it, when vertical). Returns its value. */
float fader(SDL_Rect r, int t, int vertical)
{
    float *v = fader_target(t);
    int first, automated = t >= 0 && auto_lane(&P, t, AUTO_VOLUME, &first) > 0;
    float shown = *v;
    if (automated) {                            /* automation decides: show what it says now */
        int has;
        shown = auto_to_value(AUTO_VOLUME, auto_at(&P, t, AUTO_VOLUME, P.playhead, &has));
    }
    float p = sqrtf(shown / 1.5f);
    p = p < 0 ? 0 : p > 1 ? 1 : p;
    {
        char db[24];
        db_text(shown, db, sizeof db);
        tip(r, automated ? "%s: %s, set by its automation lane" : "%s: %s. Drag, or the wheel for half a dB (Shift: a tenth); double-click for 0 dB",
            t <= -2 ? P.buses[-2 - t].name : t < 0 ? "Master" : P.tracks[t].name, db);
    }
    int active = drag.kind == D_FADER && drag.track == t, hov = hit(r);
    fill(r, tone(PANEL, 0.72f));
    Col col = automated ? ACCENT : t >= 0 ? TRACK_COL[t % MAX_TRACKS] : t <= -2 ? tone(ACCENT, 0.8f) : HEAD;
    float unity = sqrtf(1 / 1.5f);              /* a mark at 0 dB */
    if (vertical) {
        int h = (int)(r.h * p);
        fill((SDL_Rect){r.x + r.w / 2 - 2, r.y, 4, r.h}, tone(PANEL3, 0.9f));
        fill((SDL_Rect){r.x + r.w / 2 - 2, r.y + r.h - h, 4, h}, col);
        int uy = r.y + r.h - (int)(r.h * unity);
        line(r.x, uy, r.x + r.w, uy, DIM);
        SDL_Rect cap = {r.x + 2, r.y + r.h - h - 7, r.w - 4, 14};
        fill(cap, active ? HEAD : hov ? tone(col, 1.25f) : col);
        outline(cap, DARK);
    } else {
        int w = (int)(r.w * p);
        fill((SDL_Rect){r.x, r.y + r.h / 2 - 2, r.w, 4}, tone(PANEL3, 0.9f));
        fill((SDL_Rect){r.x, r.y + r.h / 2 - 2, w, 4}, col);
        int ux = r.x + (int)(r.w * unity);
        line(ux, r.y, ux, r.y + r.h, DIM);
        SDL_Rect cap = {r.x + w - 6, r.y + 2, 12, r.h - 4};
        fill(cap, active ? HEAD : hov ? tone(col, 1.25f) : col);
        outline(cap, DARK);
    }
    if (drag.kind == D_NONE && hov) {
        if (automated && (lpress || wheel_y)) {
            status("This track's volume is automated: edit its lane (A on the track), or clear it to use the fader");
            lpress = 0;
            wheel_y = 0;
        } else if (lpress && ldouble) {
            lpress = 0;
            LOCK();
            *v = 1.0f;
            UNLOCK();
            status("%s back to 0 dB", t <= -2 ? P.buses[-2 - t].name : t < 0 ? "Master" : P.tracks[t].name);
        } else if (lpress) {
            lpress = 0;
            drag = (typeof(drag)){.kind = D_FADER, .track = t, .sample = vertical, .sx = r.x, .sy = r.y, .a = r.w, .b = r.h};
            double q = vertical ? 1.0 - (double)(my - r.y) / r.h : (double)(mx - r.x) / r.w;
            q = q < 0 ? 0 : q > 1 ? 1 : q;
            LOCK();
            *v = (float)(1.5 * q * q);
            UNLOCK();
        } else if (wheel_y) {                   /* half a dB a notch (Shift: a tenth) */
            float db = *v > 0.0005f ? 20 * log10f(*v) : -60;
            db += wheel_y * ((mods & KMOD_SHIFT) ? 0.1f : 0.5f);
            float nv = db <= -60 ? 0 : powf(10, db / 20);
            LOCK();
            *v = nv > 1.5f ? 1.5f : nv;
            UNLOCK();
            wheel_y = 0;
        }
    }
    return shown;
}

void mute_solo(SDL_Rect m, SDL_Rect so, int t)
{
    Track *tr = &P.tracks[t];
    if (button(m, "M", tr->mute)) {
        LOCK();
        tr->mute = !tr->mute;
        UNLOCK();
    }
    if (button(so, "S", tr->solo)) {
        LOCK();
        tr->solo = !tr->solo;
        UNLOCK();
    }
}

void pan_box(SDL_Rect r, const char *label, int t)
{
    Track *tr = &P.tracks[t];
    double *d = fproxy(&tr->pan);
    char buf[24];
    pan_text((float)*d, buf, sizeof buf);
    number_text(r, label, d, -1, 1, 0.005, buf);
    fcommit(&tr->pan, d);
}

/* The dB value sits inside the fader in a narrow dock, on its own dark patch so the
 * fader line does not run through it. Wide rows keep the value beside the fader. */
static void levels_db(int x, int fw, int y, const char *buf, int narrow)
{
    if (!narrow) {
        text(x + fw + 8, y + 3, buf, TEXT);
        return;
    }
    int tw = text_w(buf);
    fill((SDL_Rect){x + 5, y + 1, tw + 6, 16}, PANEL);
    text(x + 8, y + 3, buf, TEXT);
}

/* The Levels tab: a row a track (fader, meter, pan, mute, solo), then the buses and the master. */
int levels_tab(int x, int y, int w)
{
    char buf[48];
    mix_controls |= 1u << MIXCTL_LEVELS_CONSOLE;
    if (button((SDL_Rect){x, y, w, 28}, pops[POP_MIXER].win ? "Console window is open" : "Open console window", 0))
        mixwin_open();
    tip((SDL_Rect){x, y, w, 28}, "The mixing console: wide strips for every track and bus, in its own window");
    y += 38;
    int narrow = w < 420;                      /* a dock can be narrower than the old fixed pane */
    int nw = narrow ? 70 : 92, panw = narrow ? 0 : 104;
    int fx0 = x + nw + 58, fw = w - (fx0 - x) - (panw ? 120 : 20);
    if (fw < 40) fw = 40;
    for (int t = 0; t < P.ntracks; t++) {
        Track *tr = &P.tracks[t];
        fill((SDL_Rect){x, y + 2, 4, 30}, TRACK_COL[t]);
        text_clip((SDL_Rect){x + 8, y, nw - 14, 18}, x + 8, y, tr->name, sel_track == t ? HEAD : TEXT);
        if (hit((SDL_Rect){x, y, nw, 34}) && lpress) {   /* a click on the name: its Track settings */
            lpress = 0;
            sel_track = t;
            mixer_sub = MIXPAGE_TRACK;
        }
        float gr = mixer_track_gr(MX, t);
        snprintf(buf, sizeof buf, "%s%s", tr->comp_on ? "comp " : "", fabsf(tr->width - 1) > 0.01f ? "width" : "");
        text_clip((SDL_Rect){x + 8, y + 17, nw - 14, 16}, x + 8, y + 17, gr > 0.1f ? "comp working" : buf, DIM);
        mute_solo((SDL_Rect){x + nw, y + 4, 24, 24}, (SDL_Rect){x + nw + 26, y + 4, 24, 24}, t);
        lv_fader[t] = (SDL_Rect){fx0, y + 2, fw, 18};
        float v = fader(lv_fader[t], t, 0);
        meter_draw((SDL_Rect){fx0, y + 23, fw, 6}, &track_meter[t], 0);
        db_text(v, buf, sizeof buf);
        levels_db(fx0, fw, y, buf, narrow);
        if (panw) pan_box((SDL_Rect){fx0 + fw + 8, y + 20, panw, 14}, "", t);
        y += 40;
    }
    mix_controls |= 1u << MIXCTL_LEVELS_TRACKS;
    for (int b = 0; b < P.nbuses; b++) {      /* the buses: a click on the name opens it under Buses */
        Bus *bs = &P.buses[b];
        fill((SDL_Rect){x, y + 2, 4, 30}, tone(ACCENT, 0.8f));
        text_clip((SDL_Rect){x + 8, y, nw - 14, 18}, x + 8, y, bs->name, TEXT);
        snprintf(buf, sizeof buf, "bus%s", bs->rack.n ? ", rack" : "");
        text_clip((SDL_Rect){x + 8, y + 17, nw - 14, 16}, x + 8, y + 17, buf, DIM);
        if (hit((SDL_Rect){x, y, nw, 34}) && lpress) {
            lpress = 0;
            sel_bus = b;
            mixer_sub = MIXPAGE_BUSES;
        }
        if (button((SDL_Rect){x + nw, y + 4, 50, 24}, "M", bs->mute)) {
            LOCK();
            bs->mute = !bs->mute;
            UNLOCK();
        }
        float bv = fader((SDL_Rect){fx0, y + 2, fw, 18}, -2 - b, 0);
        meter_draw((SDL_Rect){fx0, y + 23, fw, 6}, &bus_meter[b], 0);
        db_text(bv, buf, sizeof buf);
        levels_db(fx0, fw, y, buf, narrow);
        y += 40;
    }
    if (P.nbuses) mix_controls |= 1u << MIXCTL_LEVELS_BUSES;
    line(x, y, x + w, y, LINE);
    y += 8;
    text(x + 8, y + 2, "Master", HEAD);
    float v = fader((SDL_Rect){fx0, y + 2, fw, 18}, -1, 0);
    meter_draw((SDL_Rect){fx0, y + 23, fw, 3}, &master_meter[0], 0);
    meter_draw((SDL_Rect){fx0, y + 27, fw, 3}, &master_meter[1], 0);
    db_text(v, buf, sizeof buf);
    levels_db(fx0, fw, y, buf, narrow);
    mix_controls |= 1u << MIXCTL_LEVELS_MASTER;
    y += 42;
    y = loudness_readout(x, y, w);
    mix_controls |= 1u << MIXCTL_LEVELS_LOUDNESS;
    y += 6;
    text(x, y, "Drag a fader, or use the wheel over it (half a dB a", DIM);
    text(x, y + font_h + 2, "notch); double-click puts it back to 0 dB. Click a", DIM);
    text(x, y + 2 * (font_h + 2), "name for its track, or a bus for its controls.", DIM);
    return y + 3 * (font_h + 2) + 10;
}

/* ---- the pop-out console: wide strips, buses, racks, shared effects; the master always there
 *
 * The console has its own page set (independent of the pane's) because it is a different canvas:
 * strips side by side, not a scrolling form. It shares what is being edited (the track, the bus,
 * the smart target), so a change made in either view is the same change. `mixwin_open` seeds the
 * page from the pane's page the first time, so it opens where the user was. */

int console_page = CONSOLE_CHANNELS;
int console_strip_w = 136;              /* a strip is wide enough for labels and long names */
int console_content_h;
SDL_Rect console_master_r;
int console_scroll;                    /* channels page: horizontal */
int console_scroll_max;
static int console_last_sel = -2;
SDL_Rect console_scrollbar_r, console_scroll_thumb_r;
SDL_Rect console_track_r[MAX_TRACKS], console_bus_r[MAX_BUSES];
static int console_page_scroll[CONSOLE_PAGES];

/* One channel strip: name and its Rack button, EQ, compressor, width and sends, pan, a tall fader
 * and meter, mute and solo. `target` is the track the Mixer's next effect goes to, marked. */
void mix_strip(SDL_Rect r, int t, int target)
{
    Track *tr = &P.tracks[t];
    char buf[48];
    int is_target = t == target;
    fill(r, sel_track == t ? tone(PANEL2, 1.12f) : PANEL2);
    outline(r, is_target ? ACCENT : LINE);
    fill((SDL_Rect){r.x, r.y, r.w, 4}, TRACK_COL[t]);
    int fxw = 38;                           /* leave room for the track number beside FX */
    SDL_Rect name = {r.x + 4, r.y + 6, r.w - 8 - fxw - 4, font_h + 6};
    text_clip(name, r.x + 6, r.y + 7, tr->name, sel_track == t || is_target ? HEAD : TEXT);
    if (is_target) text(r.x + 6, r.y + 7 + font_h + 2, "target", ACCENT);
    if (hit(name) && lpress) {
        lpress = 0;
        sel_track = t;
        if (mixer_smart && (sel_count() || nsel_count())) mixer_smart = 0;
        status("Track %d: %s (its details are in the Mixer panel's Track tab)", t + 1, tr->name);
    }
    snprintf(buf, sizeof buf, "FX %d", tr->rack.n);
    SDL_Rect fxr = {r.x + r.w - fxw - 4, r.y + 5, fxw, 22};
    if (button(fxr, buf, tr->rack.n > 0)) {
        sel_track = t;
        if (mixer_smart && (sel_count() || nsel_count())) mixer_smart = 0;
        console_page = CONSOLE_RACKS;
        console_page_scroll[CONSOLE_RACKS] = 0;
        status("Track %d: %s. Its whole channel is on the Racks page", t + 1, tr->name);
    }
    tip(fxr, "This track's whole channel, roomy, on the console's Racks page");
    int x = r.x + 4, w = r.w - 8, y = r.y + font_h + 26, rh = 22;
    text(x + 2, y, "EQ", DIM);
    y += font_h + 2;
    fnumber((SDL_Rect){x, y, w, 20}, "Lo", &tr->eq[0], -12, 12, 0.05, "%+.0f");
    y += rh;
    fnumber((SDL_Rect){x, y, w, 20}, "Mid", &tr->eq[1], -12, 12, 0.05, "%+.0f");
    y += rh;
    fnumber((SDL_Rect){x, y, w, 20}, "Hi", &tr->eq[2], -12, 12, 0.05, "%+.0f");
    y += rh + 2;
    text(x + 2, y, "COMPRESSOR", DIM);
    y += font_h + 2;
    float gr = mixer_track_gr(MX, t);
    if (button((SDL_Rect){x, y, w, 20}, tr->comp_on ? (gr > 0.1f ? (snprintf(buf, sizeof buf, "Comp -%.0f", gr), buf) : "Comp on")
                                                     : "Comp", tr->comp_on)) {
        LOCK();
        tr->comp_on = !tr->comp_on;
        UNLOCK();
    }
    y += rh;
    fnumber((SDL_Rect){x, y, w, 20}, "Thr", &tr->comp_thresh, -48, 0, 0.1, "%.0f");
    y += rh;
    fnumber((SDL_Rect){x, y, w, 20}, "Rat", &tr->comp_ratio, 1, 20, 0.02, "%.1f");
    y += rh + 2;
    text(x + 2, y, "WIDTH AND SENDS", DIM);
    y += font_h + 2;
    fnumber((SDL_Rect){x, y, w, 20}, "Wid", &tr->width, 0, 2, 0.004, "%.2f");
    y += rh;
    fnumber((SDL_Rect){x, y, w, 20}, "Dly", &tr->delay_send, 0, 1, 0.004, "%.2f");
    y += rh;
    fnumber((SDL_Rect){x, y, w, 20}, "Rev", &tr->reverb_send, 0, 1, 0.004, "%.2f");
    y += rh;
    pan_box((SDL_Rect){x, y, w, 20}, "", t);
    y += rh + 4;
    int bottom = r.y + r.h - 56, fh = bottom - y;
    if (fh > 40) {
        cs_fader[t] = (SDL_Rect){x, y, w - 16, fh};
        float v = fader(cs_fader[t], t, 1);
        meter_draw((SDL_Rect){x + w - 12, y, 12, fh}, &track_meter[t], 1);
        db_text(v, buf, sizeof buf);
        text_center((SDL_Rect){r.x, bottom + 4, r.w, font_h + 2}, buf, TEXT);
    }
    int bw = (w - 4) / 2;
    cs_mute[t] = (SDL_Rect){x, r.y + r.h - 28, bw, 24};
    mute_solo(cs_mute[t], (SDL_Rect){x + bw + 4, r.y + r.h - 28, bw, 24}, t);
}

/* a bus's strip: its name, what it is and what's in its rack, pan, mute, a tall fader and meter */
void bus_strip(SDL_Rect r, int b)
{
    Bus *bs = &P.buses[b];
    char buf[48];
    fill(r, tone(PANEL2, 0.95f));
    outline(r, LINE);
    fill((SDL_Rect){r.x, r.y, r.w, 4}, tone(ACCENT, 0.8f));
    SDL_Rect name = {r.x + 4, r.y + 6, r.w - 8, font_h + 4};
    text_clip(name, r.x + 6, r.y + 7, bs->name, TEXT);
    if (hit(name) && lpress) {
        lpress = 0;
        if (sel_bus != b) sel_bus = b;
        console_page = CONSOLE_BUSES;
        console_page_scroll[CONSOLE_BUSES] = 0;
        status("%s: a bus. Its level, pan, sends and rack are on the Buses page", bs->name);
    }
    tip(name, "%s: a bus. Its rack, sends and the tracks playing into it are on the console's Buses page", bs->name);
    int x = r.x + 4, w = r.w - 8, y = r.y + font_h + 14;
    snprintf(buf, sizeof buf, "%d effect%s", bs->rack.n, bs->rack.n == 1 ? "" : "s");
    text_clip((SDL_Rect){x, y, w, font_h + 2}, x + 2, y, b < 2 ? (b == BUS_DELAY ? "the shared delay" : "the shared reverb") : "bus", DIM);
    text_clip((SDL_Rect){x, y + font_h + 4, w, font_h + 2}, x + 2, y + font_h + 4, buf, DIM);
    y += 2 * font_h + 16;
    double *pd = fproxy(&bs->pan);
    char pb[24];
    pan_text((float)*pd, pb, sizeof pb);
    number_text((SDL_Rect){x, y, w, 20}, "Pan", pd, -1, 1, 0.005, pb);
    fcommit(&bs->pan, pd);
    y += 26;
    int bottom = r.y + r.h - 56, fh = bottom - y;
    if (fh > 40) {
        float v = fader((SDL_Rect){x, y, w - 16, fh}, -2 - b, 1);
        meter_draw((SDL_Rect){x + w - 12, y, 12, fh}, &bus_meter[b], 1);
        db_text(v, buf, sizeof buf);
        text_center((SDL_Rect){r.x, bottom + 4, r.w, font_h + 2}, buf, TEXT);
    }
    if (button((SDL_Rect){x, r.y + r.h - 28, w, 24}, bs->mute ? "Muted" : "Mute", bs->mute)) {
        LOCK();
        bs->mute = !bs->mute;
        UNLOCK();
    }
}

void master_strip(SDL_Rect r)
{
    char buf[48];
    MasterFx *fx = &P.fx;
    fill(r, tone(PANEL2, 1.08f));
    outline(r, ACCENT);
    text_center((SDL_Rect){r.x, r.y + 6, r.w, font_h + 4}, "Master", HEAD);
    int x = r.x + 6, w = r.w - 12, y = r.y + font_h + 16;
    static const char *const PRE[3] = {"Off", "Glue", "Loud"};
    int cur = !fx->comp_on && !fx->limit_on ? 0 : fx->comp_on && fx->comp_ratio <= 2.6f && fx->comp_thresh >= -19 ? 1
            : fx->comp_on ? 2 : -1;
    for (int i = 0; i < 3; i++)
        if (button((SDL_Rect){x, y + i * 24, w, 20}, PRE[i], cur == i)) {
            LOCK();
            if (i == 0) fx->comp_on = fx->limit_on = 0;
            else if (i == 1) {
                fx->comp_on = fx->limit_on = 1;
                fx->comp_thresh = -18, fx->comp_ratio = 2.5f, fx->comp_attack = 15, fx->comp_release = 180;
                fx->comp_makeup = 3, fx->limit_ceiling = -1;
            } else {
                fx->comp_on = fx->limit_on = 1;
                fx->comp_thresh = -24, fx->comp_ratio = 4, fx->comp_attack = 8, fx->comp_release = 120;
                fx->comp_makeup = 8, fx->limit_ceiling = -1;
            }
            UNLOCK();
        }
    y += 3 * 24 + 6;
    float cgr, lgr;
    mixer_dynamics_meter(MX, &cgr, &lgr);
    snprintf(buf, sizeof buf, "comp -%.1f", cgr);
    text(x, y, buf, cgr > 0.1f ? HEAD : DIM);
    snprintf(buf, sizeof buf, "limit -%.1f", lgr);
    text(x, y + font_h + 2, buf, lgr > 0.1f ? HEAD : DIM);
    y += 2 * font_h + 10;
    double lu[3] = {loud_momentary(&live_loud), loud_short(&live_loud), loud_integrated(&live_loud)};
    static const char *const LN[3] = {"now", "3 s", "song"};
    for (int i = 0; i < 3; i++) {
        if (isfinite(lu[i])) snprintf(buf, sizeof buf, "%s %.1f", LN[i], lu[i]);
        else snprintf(buf, sizeof buf, "%s --", LN[i]);
        text(x, y + i * (font_h + 2), buf, i == 2 ? TEXT : DIM);
    }
    text(x, y + 3 * (font_h + 2), "LUFS", DIM);
    y += 4 * (font_h + 2) + 8;
    int bottom = r.y + r.h - 56, fh = bottom - y;
    if (fh > 40) {
        float v = fader((SDL_Rect){x, y, w - 24, fh}, -1, 1);
        meter_draw((SDL_Rect){x + w - 20, y, 9, fh}, &master_meter[0], 1);
        meter_draw((SDL_Rect){x + w - 9, y, 9, fh}, &master_meter[1], 1);
        db_text(v, buf, sizeof buf);
        text_center((SDL_Rect){r.x, bottom + 4, r.w, font_h + 2}, buf, TEXT);
    }
}

static const char *console_about(int page)
{
    switch (page) {
    case CONSOLE_CHANNELS: return "A strip for every track and bus, with the master on the right. Scroll for the rest.";
    case CONSOLE_BUSES: return "Every bus, and the selected bus's level, pan, sends and rack, with room to read.";
    case CONSOLE_RACKS: return "The target track in full: strip, instrument, output, rack and macros.";
    case CONSOLE_EFFECTS: return "The delay, reverb, sidechain and master, shared by every track.";
    }
    return "";
}

/* the console's page bar and the line saying what the open page is for; returns the top of the body */
static int console_header(void)
{
    static const char *const PAGES[CONSOLE_PAGES] = {"Channels", "Buses", "Racks", "Effects"};
    text(14, 10, "MIXING CONSOLE", HEAD);
    text_clip((SDL_Rect){190, 10, W - 204, font_h + 4}, 190, 12,
              "the expanded mixer: wide strips, full racks and buses, master always on the right", DIM);
    int bw = 104, gap = 6;
    for (int i = 0; i < CONSOLE_PAGES; i++)
        if (button((SDL_Rect){14 + i * (bw + gap), 30, bw, 28}, PAGES[i], console_page == i)) {
            console_page = i;
            console_page_scroll[i] = 0;
        }
    text_clip((SDL_Rect){14, 64, W - 28, font_h + 4}, 16, 66, console_about(console_page), DIM);
    return 92;
}

void console_draw(void)
{
    fill((SDL_Rect){0, 0, W, H}, PANEL);
    int top = console_header();
    int mw = console_strip_w + 18, h = H - top - 12;
    console_master_r = (SDL_Rect){W - mw - 10, top, mw, h};
    if (console_page == CONSOLE_CHANNELS) {
        int gap = 8, n = P.ntracks + P.nbuses;
        int sw = console_strip_w;
        if (n > 0) {                             /* shrink a little before scrolling; under 128 px the rows clip */
            int room = (W - 42 - 3 * gap - n * gap) / (n + 1);
            if (room > 136) room = 136;
            if (room < 128) room = 128;
            sw = room;
        }
        console_strip_w = sw;
        mw = sw + 18;
        console_master_r = (SDL_Rect){W - mw - 10, top, mw, h};
        int avail = W - mw - 3 * gap - 24, total = n * (sw + gap);
        int maxs = total > avail ? total - avail : 0;
        if ((wheel_y || wheel_x) && my > top && my < H - 12) {   /* wheel anywhere over the strips */
            int d = wheel_y ? wheel_y : wheel_x;
            console_scroll -= d * (sw + gap);
            wheel_y = wheel_x = 0;
        }
        console_scroll = console_scroll < 0 ? 0 : console_scroll > maxs ? maxs : console_scroll;
        if (sel_track >= 0 && sel_track < P.ntracks && sel_track != console_last_sel) {
            int sx = 14 + sel_track * (sw + gap);               /* a new selection scrolls into view */
            if (sx - console_scroll < 14) console_scroll = sx - 14;
            if (sx + sw - console_scroll > 14 + avail) console_scroll = sx + sw - 14 - avail;
            console_scroll = console_scroll < 0 ? 0 : console_scroll > maxs ? maxs : console_scroll;
            console_last_sel = sel_track;
        }
        console_scroll_max = maxs;
        SDL_Rect area = {14, top, avail, h};
        MixTarget tg;
        mix_target(&tg);
        SDL_RenderSetClipRect(ren, &area);
        for (int t = 0; t < P.ntracks; t++) {
            SDL_Rect r = {14 + t * (sw + gap) - console_scroll, top, sw, h};
            console_track_r[t] = r;
            if (r.x + r.w < area.x || r.x > area.x + area.w) continue;
            int savedp = lpress;                 /* strips scrolled out of view take no clicks */
            if (mx < area.x || mx >= area.x + area.w) lpress = 0;
            mix_strip(r, t, tg.track);
            if (mx < area.x || mx >= area.x + area.w) lpress = savedp;
        }
        for (int b = 0; b < P.nbuses; b++) {     /* the buses, after the tracks */
            SDL_Rect r = {14 + (P.ntracks + b) * (sw + gap) - console_scroll, top, sw, h};
            console_bus_r[b] = r;
            if (r.x + r.w < area.x || r.x > area.x + area.w) continue;
            int savedp = lpress;
            if (mx < area.x || mx >= area.x + area.w) lpress = 0;
            bus_strip(r, b);
            if (mx < area.x || mx >= area.x + area.w) lpress = savedp;
        }
        SDL_RenderSetClipRect(ren, NULL);
        console_scrollbar_r = (SDL_Rect){area.x, H - 14, area.w, 8};
        console_scroll_thumb_r = (SDL_Rect){0, 0, 0, 0};
        if (maxs > 0 && total > 0) {             /* a visible horizontal scrollbar */
            int bw = (int)((long)area.w * area.w / total);
            if (bw < 24) bw = 24;
            int bx = area.x + (int)((long)(area.w - bw) * console_scroll / maxs);
            static int bar_drag;                 /* a scrollbar you can see is one you can drag */
            SDL_Rect grab = {console_scrollbar_r.x, console_scrollbar_r.y - 4, console_scrollbar_r.w, console_scrollbar_r.h + 8};
            if (lpress && hit(grab)) bar_drag = 1, lpress = 0;
            if (!ldown) bar_drag = 0;
            if (bar_drag && area.w > bw) {
                long s2 = (long)(mx - area.x - bw / 2) * maxs / (area.w - bw);
                console_scroll = s2 < 0 ? 0 : s2 > maxs ? maxs : (int)s2;
                bx = area.x + (int)((long)(area.w - bw) * console_scroll / maxs);
            }
            fill(console_scrollbar_r, PANEL3);
            console_scroll_thumb_r = (SDL_Rect){bx, H - 14, bw, 8};
            fill(console_scroll_thumb_r, ACCENT);
        }
        console_content_h = h;
    } else {
        /* Buses, Racks and Effects are tall forms: one column, scrolled with the wheel, the master
         * pinned beside it. The wheel goes to the page only when no box or list took it. */
        SDL_Rect area = {14, top, W - mw - 34, h};
        int *sc = &console_page_scroll[console_page];
        int y0 = area.y - *sc, y;
        SDL_RenderSetClipRect(ren, &area);
        if (console_page == CONSOLE_BUSES) y = buses_tab(area.x + 6, y0, area.w - 22);
        else if (console_page == CONSOLE_RACKS) y = track_page(area.x + 6, y0, area.w - 22);
        else y = effects_page(area.x + 6, y0, area.w - 22);
        console_content_h = y - y0 + 14;
        SDL_RenderSetClipRect(ren, NULL);
        if (wheel_y && drag.kind == D_NONE && hit(area)) {
            *sc -= wheel_y * 48;
            wheel_y = 0;
        }
        int max = console_content_h - area.h;
        *sc = *sc < 0 ? 0 : *sc > max ? (max > 0 ? max : 0) : *sc;
        scrollbar(area, sc, console_content_h);
    }
    master_strip(console_master_r);
}

void mixwin_open(void)
{
    int was = pops[POP_MIXER].win != NULL;
    if (pop_open(POP_MIXER, "Mixing console - tinydaw", 1080, 680, 520, 560)) {
        if (!was) {                              /* open on the page the Mixer pane was showing */
            console_page = mixer_sub == MIXPAGE_TRACK ? CONSOLE_RACKS
                    : mixer_sub == MIXPAGE_BUSES ? CONSOLE_BUSES
                    : mixer_sub == MIXPAGE_EFFECTS ? CONSOLE_EFFECTS : CONSOLE_CHANNELS;
            console_page_scroll[console_page] = 0;
        }
        status("The mixing console is in its own window: drag it anywhere, Esc closes it");
    }
}

void mixwin_frame(void)
{
    if (pops[POP_MIXER].win) pop_pass(POP_MIXER, console_draw);
}

void editor_post(void)              /* remember the clip, to find it again next frame */
{
    editor_draw();
    if (ewin && ed_clip >= 0 && ed_clip < P.nclips) {   /* (a library sound has nothing to find again) */
        ed_last = P.clips[ed_clip];
        ed_nclips = P.nclips;
    }
}

void editor_frame(void)
{
    if (!ewin) return;
    if (!editor_find()) {
        editor_close();
        return;
    }
    pop_pass(POP_EDITOR, editor_post);
}

void frame(void)
{
    recovery_main_heartbeat();
    recovery_set_activity(status_msg);
    static int min_for = -1;            /* the docks need a wider window (or the size changed) */
    if (ws.ver != WORKSPACE_VER) ws_default(&ws);
    ws_sync();                          /* the rail flags follow the model every frame */
    int need = ws_min_width();          /* the rail, the docks and a usable arrangement */
    if (min_for != need + (int)(ui_user * 1000) * 10000) {
        min_for = need + (int)(ui_user * 1000) * 10000;
        SDL_SetWindowMinimumSize(win, (int)(need * ui_user), (int)(560 * ui_user));
        int ww, wh;
        SDL_GetWindowSize(win, &ww, &wh);
        if (ww < need * ui_user) SDL_SetWindowSize(win, (int)(need * ui_user), wh);
    }
    if (fabsf(window_density(win) * ui_user - ui_px) > 0.01f) ui_apply();   /* moved to a screen with another density */
    SDL_RenderSetScale(ren, ui_px, ui_px);       /* every frame: a resize can put the renderer back to 1 */
    theme_poll();
    plugins_tick();
    layout();
    wsp_check_current();                 /* a hand edit is no longer the preset: drop its tick */
    if (P.playing && follow_playhead) {  /* keep the playhead inside a margin of the timeline */
        double at = (double)P.playhead / SR, margin = L.tl_w / 10.0;
        if (margin < 24) margin = 24;
        if (at < view_start + margin / pps) view_start = at - margin / pps;
        else if (at > view_start + (L.tl_w - margin) / pps) view_start = at - (L.tl_w - margin) / pps;
        if (view_start < 0) view_start = 0;
    }
    SDL_SetRenderDrawColor(ren, BG.r, BG.g, BG.b, 255);
    SDL_RenderClear(ren);
    vis_update();
    tempo_check();
    tempo_capture_if_idle();
    tuning_set_current(P.tuning.kind ? &P.tuning : NULL, P.key_root);
    key_sync();
    sess_track();
    if (drag.kind == D_NONE) bends_update();   /* (a curve being drawn is heard once let go) */
    if (dd_pop < 0) dd_input();              /* a list opened in a pop-out is that window's */
    if ((lpress || rpress) && dd.open && dd_pop >= 0) {   /* a click in the main window puts it away */
        dd.open = 0;
        dd.changed_for = NULL;
        dd_pop = -1;
    }
    if ((lpress || rpress) && cm.open && cm_pop >= 0) {
        cm.open = 0;
        cm_pop = -1;
    }
    if (numedit.active && (lpress || rpress) && !hit(numedit.r)) numedit_end(1);
    if (tf.buf && (((lpress || rpress) && !hit(tf.r)) || !tf_drawn)) tf_end(1);   /* clicked away, or it's gone */
    tf_drawn = 0;

    /* while the export dialog is open, the rest of the window gets no input */
    int smx = mx, smy = my, slp = lpress, srp = rpress, swx = wheel_x, swy = wheel_y;
    int picking = SDL_AtomicGet(&fd_state) != 0;
    int modal = export_open || export_pending || menu_open || met_open || confirm_act || track_delete_pending >= 0 ||
                midi_picker_track >= 0 || sf_picker_track >= 0 || rec_picker_track >= 0 || picking ||
                (cm.open && cm_pop < 0) || chp_open || browse_open || wsp_chooser_is_open();
    if (modal) {
        mx = my = -10000;
        lpress = rpress = wheel_x = wheel_y = 0;
    }
    if (show_open) {                    /* the show covers everything */
        lpress = rpress = wheel_x = wheel_y = 0;
        show_draw();
    } else {
            top_bar();
        roll_check();
        ws_center_tabs();
        if (roll_clip >= 0) {
            piano_roll();
        } else {
            track_headers();
            if (session_view) session_grid();
            else {
                timeline();
                session_lane_marks();
            }
        }
        ws_docks();                     /* the left, right and bottom docks (and the splitters) */
        rail();
        if (drag.kind == D_MOVE && over_library()) {   /* say what a drop here does */
            int sd = ws_dock_of(RI_SOUNDS);
            SDL_Rect pr = sd >= 0 && ws_body[sd].w > 0 ? ws_body[sd] : ws_body[WS_LEFT];
            fill(pr, alpha(ACCENT, 60));
            outline(pr, ACCENT);
            SDL_Rect b = {pr.x + 12, pr.y + pr.h / 2 - 30, pr.w - 24, 2 * font_h + 24};
            fill(b, PANEL);
            outline(b, ACCENT);
            text_center((SDL_Rect){b.x, b.y + 6, b.w, font_h + 4}, sel_count() > 1 && csel[drag.clip]
                        ? "Drop: one new sound of the selected clips" : "Drop: a new sound of this clip", HEAD);
            text_center((SDL_Rect){b.x, b.y + 12 + font_h, b.w, font_h + 4}, "with its track's effects", TEXT);
        }
        status_bar();
    }
    if (modal) {
        mx = smx;
        my = smy;
        lpress = slp;
        rpress = srp;
        wheel_x = swx;
        wheel_y = swy;
    }
    if (export_open) {
        if (picking) lpress = rpress = 0;  /* the system file dialog has the mouse */
        export_dialog();
    }
    if (browse_open && !picking && !confirm_act) browse_draw();   /* over everything else */
    if (cm.open && cm_pop < 0 && !picking) cm_draw();
    if (menu_open && !picking) file_menu();
    if (met_open && !picking) metronome_menu();
    if (chp_open && !picking) chord_picker();
    if (dd_pop < 0) dd_draw();
    if (confirm_act && !picking) confirm_dialog();
    if (track_delete_pending >= 0 && !picking) track_delete_dialog();
    if (midi_picker_track >= 0 && !picking) track_midi_dialog();
    if (sf_picker_track >= 0 && !picking) sf_picker_dialog();
    if (rec_picker_track >= 0 && !picking) track_rec_dialog();
    if (wsp_chooser_is_open() && !picking && !show_open) wsp_chooser_draw();
    if (picking) {
        lpress = rpress = 0;
        waiting_overlay("Choose a file in the file dialog...");
    }
    if (!picking && !show_open && !wsp_chooser_is_open()) tip_draw(-1);   /* the tooltip, on top of everything */
    else tipc.have = 0;

    if (drag.kind != D_NONE && ldown && !drag_in_editor) update_drag();   /* the editor runs its own */
    if (lrel && drag.kind != D_NONE && !drag_in_editor) end_drag();
    if (lrel) roll_quiet();
    if (lrel && mouse_pad >= 0) {       /* a clicked pad is let go */
        input_event(SRC_MOUSE, mouse_pad, 0, 0, -1);
        mouse_pad = -1;
    }
    if (drag.kind == D_LIB || drag.kind == D_BEAT || drag.kind == D_PART || drag.kind == D_TH || drag.kind == D_PLUG) {   /* label following the pointer */
        static const char *const PART_LABEL[] = {"Chord part", "Bassline", "Melody", "Fills"};
        char beat_label[96];
        if (drag.kind == D_TH)
            snprintf(beat_label, sizeof beat_label, "%s", th_drag.label);
        else if (drag.kind == D_PART && drag.sample < PART_KINDS)
            snprintf(beat_label, sizeof beat_label, "%s (%s)", PART_LABEL[drag.sample], PART_STYLES[drag.sample][pt_style[drag.sample]]);
        else if (drag.kind == D_PART)
            snprintf(beat_label, sizeof beat_label, "%s", PART_LABEL[3]);
        else if (drag.kind == D_BEAT && drag.sample >= 0 && drag.sample < NGENRES)
            snprintf(beat_label, sizeof beat_label, "%s beat", GENRES[drag.sample].name);
        else
            beat_label[0] = 0;   /* a library sample: its index is not a genre (38 of 30 read past GENRES and crashed) */
        const char *name = drag.kind == D_LIB ? P.samples[drag.sample].name
                         : drag.kind == D_PLUG && drag.sample >= 0 && drag.sample < plug_count() ? plug_info(drag.sample)->name
                         : beat_label;
        SDL_Rect r = {mx + 14, my + 10, text_w(name) + 12, font_h + 6};
        fill(r, alpha(PANEL3, 230));
        text(r.x + 6, r.y + 3, name, TEXT);
    }

    /* show "Exporting" for one frame, then do the (blocking) export on the next */
    if (export_pending == 1) {
        fill((SDL_Rect){0, 0, W, H}, alpha(DARK, 150));
        SDL_Rect r = {(W - 260) / 2, (H - 60) / 2, 260, 60};
        fill(r, PANEL);
        outline(r, ACCENT);
        text_center(r, "Exporting...", TEXT);
        export_pending = 2;
    } else if (export_pending == 2) {
        export_pending = 0;
        do_export_now();
    }

    if (dd.changed_for == &recent_pick) {    /* a recent project was picked from the list */
        dd.changed_for = NULL;
        if (recent_pick >= 0 && recent_pick < nrecent) request(ACT_OPEN_PATH, recent[recent_map_[recent_pick]]);
    }
    if (dd.changed_for == &example_pick) {   /* an example was picked from the list */
        dd.changed_for = NULL;
        if (example_pick >= 0 && example_pick < nexamples) request(ACT_OPEN_EXAMPLE, example_path[example_pick]);
    }
    input_update();
    take_check();
    rec_drain();
    if (drag.kind == D_NONE && !(pads_rec && P.playing) && !tempo_from && !tempo_pending)   /* a take, or a tempo change */
        history_check();                                                    /* with its clips: one step */
    file_dialog_poll();
    if (learned >= 0) {
        status("Pad %d: input learned", learned + 1);
        learned = -1;
    }
    if (!headless) {
        if (binds_changed) binds_save();
        update_title();
        autosave_tick();
    }
    binds_changed = 0;
    tcheck_report("main window");
}

/* ---- the command line's --part and --fills: parts written into a project without a window, e.g.
 *   --part "bass,style=Walking,busy=0.5,octave=0,seed=3,sound=Upright bass,bars=4-12,track=Bass,gain=-3"
 *   --fills "style=Build,len=0.6,where=sections,track=Drums,seed=2"
 * (sound is a Generator preset's name, bars are 1-based and the end is exclusive, track a track's name) */

int cli_track(const char *name)
{
    for (int t = 0; t < P.ntracks; t++)
        if (!strcasecmp(P.tracks[t].name, name)) return t;
    return -1;
}

int cli_spec(const char *spec, int fills)
{
    char buf[512];
    snprintf(buf, sizeof buf, "%s", spec);
    int kind = -1, style = -1;
    double busy = 0.5, gain = 0;
    int octave = 0, where = 0, track = -1, bend = -1;
    unsigned seed = 1;
    pt_force_preset = pt_force_track = -1;
    pt_from = pt_to = -1;
    for (char *tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
        char *eq = strchr(tok, '=');
        if (!eq) {
            for (int k = 0; k < PART_KINDS; k++)
                if (!strcasecmp(tok, (const char *[]){"chords", "bass", "melody"}[k])) kind = k;
            if (kind < 0 && !fills) {
                fprintf(stderr, "tinydaw: unknown part %s (chords, bass or melody)\n", tok);
                return -1;
            }
            continue;
        }
        *eq = 0;
        const char *k = tok, *v = eq + 1;
        if (!strcmp(k, "style")) {
            int n = fills ? FILL_KINDS : kind >= 0 ? PART_NSTYLES[kind] : 0;
            for (int i = 0; i < n; i++)
                if (!strcasecmp(v, fills ? FILL_STYLES[i] : PART_STYLES[kind][i])) style = i;
            if (style < 0) {
                fprintf(stderr, "tinydaw: unknown style %s\n", v);
                return -1;
            }
        } else if (!strcmp(k, "busy") || !strcmp(k, "len")) busy = atof(v);
        else if (!strcmp(k, "octave")) octave = atoi(v);
        else if (!strcmp(k, "seed")) seed = (unsigned)atol(v);
        else if (!strcmp(k, "gain")) gain = atof(v);
        else if (!strcmp(k, "bend")) {
            static const char *const BN[CBP_COUNT] = {"flat", "scoops", "fall-offs", "vibrato", "rise", "dive"};
            for (int i = 0; i < CBP_COUNT; i++)
                if (!strcasecmp(v, BN[i])) bend = i;
            if (bend < 0) {
                fprintf(stderr, "tinydaw: bend=%s: scoops, fall-offs, vibrato, rise or dive\n", v);
                return -1;
            }
        }
        else if (!strcmp(k, "where")) where = !strcmp(v, "4") ? 1 : !strcmp(v, "8") ? 2 : 0;
        else if (!strcmp(k, "bars")) {
            int a = 0, b = 0;
            if (sscanf(v, "%d-%d", &a, &b) != 2 || a < 1 || b <= a) {
                fprintf(stderr, "tinydaw: bars=%s: give them as first-end, like 5-13\n", v);
                return -1;
            }
            pt_from = meter_beats(&P, meter_bar_frame(&P, a - 1));
            pt_to = meter_beats(&P, meter_bar_frame(&P, b - 1));
        } else if (!strcmp(k, "sound")) {
            for (int i = 0; i < NSYNTH_PRESETS && pt_force_preset < 0; i++)
                if (!strcasecmp(SYNTH_PRESETS[i].name, v)) pt_force_preset = i;
            if (pt_force_preset < 0) {
                fprintf(stderr, "tinydaw: no Generator sound called %s\n", v);
                return -1;
            }
        } else if (!strcmp(k, "track")) {
            track = cli_track(v);
            if (track < 0) {
                fprintf(stderr, "tinydaw: no track called %s\n", v);
                return -1;
            }
        } else {
            fprintf(stderr, "tinydaw: unknown setting %s\n", k);
            return -1;
        }
    }
    int rc = 0;
    if (fills) {
        fl_style = style >= 0 ? style : 0;
        fl_busy = busy;
        fl_where = where;
        fl_track = track;
        fl_seed = seed;
        fl_n = 0;
        rc = fills_make(0) > 0 ? 0 : -1;
    } else {
        if (kind < 0) {
            fprintf(stderr, "tinydaw: --part needs chords, bass or melody first\n");
            return -1;
        }
        pt_style[kind] = style >= 0 ? style : 0;
        pt_busy[kind] = busy;
        pt_octave[kind] = octave;
        pt_seed[kind] = seed;
        pt_where = 0;
        pt_force_track = track;
        int c = part_make(kind, 0);
        if (c >= 0) P.clips[c].gain_db = (float)gain;
        if (c >= 0 && bend > 0) {               /* a pitch bend preset on the part (part_make selected it) */
            char keep[sizeof status_msg];
            snprintf(keep, sizeof keep, "%s", status_msg);
            cb_preset(bend);
            snprintf(status_msg, sizeof status_msg, "%s", keep);
        }
        rc = c >= 0 ? 0 : -1;
    }
    pt_force_preset = pt_force_track = -1;
    pt_from = pt_to = -1;
    fprintf(rc ? stderr : stdout, "%s\n", status_msg);
    return rc;
}
