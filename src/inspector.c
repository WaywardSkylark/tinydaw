/* SPDX-License-Identifier: MIT */
/* tinydaw: the Inspector pane: what is selected, and the few things worth changing here.
 *
 * The pane is a dock body, not a rail page: it reads L (pane_x, top, pane_w, H - top - status) like
 * every other pane, so the dock can put it in a cell without the pane knowing. It has no selection
 * rule of its own: mix_selection() is the selection half of mix_target() (console.c), so notes in
 * the roll win, then selected clips, then the selected track, exactly as the Mixer's Track page and
 * its rack aim. The Inspector only presents that target.
 *
 * Read-only is deliberate for things that are not a single number with a setter (the instrument
 * plugin, the MIDI device, the rack count, the output bus, the fades). Simple numbers use the same
 * widgets and the same setters/paths the Mixer uses: fnumber() for a clip's gain and a track's
 * volume, number_text()/fproxy()/fcommit() for pan, number() plus clip_variant() for a clip's pitch
 * and reverse. Editing a field therefore changes the one model the rest of the app edits.
 */
#include "ui.h"

int inspector_scroll, inspector_content_h;
InspectorInfo inspector_info;

/* a field row with no widget: the label over the value, a rule under it. The two line shape keeps
 * long names (a plugin, a bus, a track) inside a narrow dock column. */
static int insp_row(int x, int y, int w, const char *label, const char *value, Col c)
{
    text(x, y + 4, label, DIM);
    text_clip((SDL_Rect){x, y + 4 + font_h + 2, w, font_h + 4}, x, y + 4 + font_h + 2, value, c);
    line(x, y + 2 * font_h + 10, x + w, y + 2 * font_h + 10, LINE);
    return y + 2 * font_h + 18;
}

static const char *insp_track_name(int t)
{
    return t >= 0 && t < P.ntracks ? P.tracks[t].name : "(no track)";
}

/* How many clips the selection holds, and which one the fields show (the primary: the clip clicked
 * last, the same one mix_target() shows). 0 when there is no clip to show. */
static int insp_clip_index(void)
{
    /* notes in the roll belong to the clip being edited: show that clip's fields */
    if (roll_clip >= 0 && roll_clip < P.nclips && nsel_count() > 0) return roll_clip;
    if (selected >= 0 && selected < P.nclips && csel[selected]) return selected;
    for (int i = P.nclips - 1; i >= 0; i--)
        if (csel[i]) return i;
    return -1;
}

/* the beat the clip starts on, numbered from 1 like pos_text's beat: "Clip · beat 1" */
static double insp_clip_beat(const Clip *c)
{
    long bf = beat_at(c->start);
    if (bf < 1) bf = 1;
    return (double)c->start / (double)bf + 1.0;
}

static void insp_header(int kind, const MixTarget *t, char *buf, size_t n)
{
    int clips = t->nclips;
    switch (kind) {
    case INSP_CLIP: {
        int ci = insp_clip_index();
        if (ci >= 0) snprintf(buf, n, "Clip · beat %.0f", insp_clip_beat(&P.clips[ci]));
        else snprintf(buf, n, "Clip");
        break;
    }
    case INSP_CLIPS:
        if (t->ntracks == 1) snprintf(buf, n, "%d clips · %s", clips, insp_track_name(t->track));
        else snprintf(buf, n, "%d clips · %d tracks", clips, t->ntracks);
        break;
    case INSP_NOTES:
        snprintf(buf, n, "%d notes · %s", t->nnotes, insp_track_name(t->track));
        break;
    case INSP_TRACK:
        snprintf(buf, n, "Track · %s", insp_track_name(t->track));
        break;
    default:
        snprintf(buf, n, "Nothing selected — showing the track");
        break;
    }
}

/* What kind of selection the Inspector is showing. The decision is mix_selection's (notes, clips,
 * then the selected track); this only names which of those it was. */
static int insp_selection_kind(const MixTarget *t)
{
    if (t->nnotes > 0) return INSP_NOTES;
    if (t->nclips == 1) return INSP_CLIP;
    if (t->nclips > 1) return INSP_CLIPS;
    if (t->track >= 0 && t->track < P.ntracks) return INSP_TRACK;
    return INSP_NONE;
}

/* The track's virtual instrument: a plugin that plays the track's note clips (and the keyboard,
 * on the instrument track). "Instrument sound" is a sound, not the MIDI device, so it gets its own
 * row; MIDI input is the device and is shown next to it. Read-only here: choosing a plugin is the
 * Mixer's dropdown, and the Inspector must not become a second place that owns that choice. */
static void insp_instrument_value(const Track *t, char *buf, size_t n)
{
    if (t->instrument > 0 && t->instrument <= P.nplugs) snprintf(buf, n, "%s", P.plugs[t->instrument - 1].name);
    else snprintf(buf, n, "None: note clips play a sound");
}

static void insp_midi_value(char *buf, size_t n)
{
    char names[MIDI_MAX_DEVICES][64];
    int nm = midi_ok ? midi_devices(names, MIDI_MAX_DEVICES) : 0;
    if (!midi_ok) snprintf(buf, n, "off (Settings > Input)");
    else if (nm <= 0) snprintf(buf, n, "no device (Settings > Input)");
    else if (nm == 1) snprintf(buf, n, "%s", names[0]);
    else snprintf(buf, n, "%s +%d more", names[0], nm - 1);
}

static int insp_clip_fields(int x, int y, int w)
{
    int ci = insp_clip_index();
    if (ci < 0 || ci >= P.nclips) return y;
    Clip *c = &P.clips[ci];
    int multi = sel_count() > 1;
    char val[200];
    if (!section_begin(x, &y, w, "CLIP FIELDS")) return y;

    snprintf(val, sizeof val, "%s", insp_track_name(c->track));
    inspector_info.rows++;
    y = insp_row(x, y, w, "Track", val, TEXT);

    /* Gain: fnumber is the Mixer's clip-gain path. With several clips selected the Mixer moves
     * every selected clip by the same amount; do the same, so the two editors agree. */
    inspector_info.gain = (SDL_Rect){x, y, w, 26};
    float g0 = c->gain_db;
    fnumber(inspector_info.gain, "Gain", &c->gain_db, -36, 12, 0.05, "%+.1f dB");
    if (c->gain_db != g0 && multi) {
        float d = c->gain_db - g0;
        LOCK();
        for (int i = 0; i < P.nclips; i++) {
            if (!csel[i] || i == ci) continue;
            float v = P.clips[i].gain_db + d;
            P.clips[i].gain_db = v < -36 ? -36 : v > 12 ? 12 : v;
        }
        UNLOCK();
    }
    inspector_info.rows++;
    y += 34;

    /* Pitch: number() edits the same derived semitones the Mixer shows, and clip_variant() is the
     * setter that makes the pitched copy. */
    static double semis;
    if (!(drag.kind == D_NUM && drag.num == &semis)) semis = clip_semis(c);
    inspector_info.pitch = (SDL_Rect){x, y, w, 26};
    number(inspector_info.pitch, "Pitch", &semis, -24, 24, 0.08, "%+.0f st");
    if (drag.kind != D_NUM && (int)lround(semis) != clip_semis(c)) {
        int any = 0;
        for (int i = 0; i < P.nclips; i++)
            if (csel[i]) {
                clip_variant(i, (int)lround(semis), clip_rev(&P.clips[i]));
                any = 1;
            }
        if (!any) clip_variant(ci, (int)lround(semis), clip_rev(c));
    }
    inspector_info.rows++;
    y += 34;

    /* The clip fades stay read-only here: the Mixer's clips page clamps them against the clip's
     * length for every selected clip in one block, and that edit has no setter to share. Showing
     * them is honest; editing them here would be a second implementation of that clamp. */
    snprintf(val, sizeof val, "%.0f ms", (double)c->fade_in / SR * 1000);
    inspector_info.fade_in = (SDL_Rect){x, y, w, 26};
    inspector_info.rows++;
    y = insp_row(x, y, w, "Fade in", val, c->fade_in > 0 ? TEXT : DIM);
    snprintf(val, sizeof val, "%.0f ms", (double)c->fade_out / SR * 1000);
    inspector_info.fade_out = (SDL_Rect){x, y, w, 26};
    inspector_info.rows++;
    y = insp_row(x, y, w, "Fade out", val, c->fade_out > 0 ? TEXT : DIM);

    /* Reverse: the Mixer's own setter (clip_variant) makes the reversed copy; all selected clips
     * follow, as they do in the clips page. */
    inspector_info.reverse = (SDL_Rect){x, y, w, 26};
    if (button(inspector_info.reverse, clip_rev(c) ? "Reverse: on" : "Reverse: off", clip_rev(c))) {
        int rev = !clip_rev(c), any = 0;
        for (int i = 0; i < P.nclips; i++)
            if (csel[i]) {
                clip_variant(i, clip_semis(&P.clips[i]), rev);
                any = 1;
            }
        if (!any) clip_variant(ci, clip_semis(c), rev);
    }
    inspector_info.rows++;
    y += 34;
    section_end(&y);
    return y;
}

static int insp_track_fields(int x, int y, int w, int ti)
{
    if (ti < 0 || ti >= P.ntracks) return y;
    Track *t = &P.tracks[ti];
    char val[200];
    if (!section_begin(x, &y, w, "TRACK FIELDS")) return y;

    /* These two rows belong together and their wording is deliberate: a virtual instrument is not
     * a MIDI device. Keep them adjacent; do not rename one to match the other. */
    inspector_info.instrument_row = ++inspector_info.rows;
    snprintf(inspector_info.instrument_label, sizeof inspector_info.instrument_label, "Instrument sound");
    insp_instrument_value(t, val, sizeof val);
    y = insp_row(x, y, w, "Instrument sound", val, t->instrument > 0 ? TEXT : DIM);

    inspector_info.midi_row = ++inspector_info.rows;
    snprintf(inspector_info.midi_label, sizeof inspector_info.midi_label, "MIDI input");
    insp_midi_value(val, sizeof val);
    y = insp_row(x, y, w, "MIDI input", val, TEXT);

    snprintf(val, sizeof val, "%d effect%s", t->rack.n, t->rack.n == 1 ? "" : "s");
    if (t->rack.n == 0) snprintf(val, sizeof val, "empty");
    inspector_info.rows++;
    y = insp_row(x, y, w, "Rack", val, t->rack.n ? TEXT : DIM);

    if (t->out > 0 && t->out <= P.nbuses) snprintf(val, sizeof val, "Bus: %s", P.buses[t->out - 1].name);
    else snprintf(val, sizeof val, "Master");
    inspector_info.rows++;
    y = insp_row(x, y, w, "Output", val, TEXT);

    /* Volume and pan: the Mixer's Track page paths exactly (fnumber; fproxy/fcommit for pan). */
    inspector_info.volume = (SDL_Rect){x, y, w, 26};
    fnumber(inspector_info.volume, "Volume", &t->volume, 0, 1.5, 0.004, "%.2f");
    inspector_info.rows++;
    y += 34;

    char b2[48];
    double *pd = fproxy(&t->pan);
    pan_text((float)*pd, b2, sizeof b2);
    inspector_info.pan = (SDL_Rect){x, y, w, 26};
    number_text(inspector_info.pan, "Pan", pd, -1, 1, 0.005, b2);
    fcommit(&t->pan, pd);
    inspector_info.rows++;
    y += 34;
    section_end(&y);
    return y;
}

static int insp_content(int x, int y, int w)
{
    MixTarget t;
    mix_selection(&t);
    int kind = insp_selection_kind(&t);
    int y0 = y;

    /* feat-docks' fallback self-test still reads these two, with its own numbering (0 nothing,
     * 1 notes, 2 clips, 3 track). Keep it fed while inspector_info carries the finer kinds. */
    insp_kind = kind == INSP_NOTES ? 1 : (kind == INSP_CLIP || kind == INSP_CLIPS) ? 2 : kind == INSP_TRACK ? 3 : 0;
    insp_track = t.track;

    memset(&inspector_info, 0, sizeof inspector_info);
    inspector_info.kind = kind;
    inspector_info.track = t.track;
    inspector_info.clips = t.nclips;
    inspector_info.notes = t.nnotes;
    inspector_info.instrument_row = inspector_info.midi_row = -1;

    char header[128];
    insp_header(kind, &t, header, sizeof header);
    snprintf(inspector_info.header, sizeof inspector_info.header, "%s", header);
    y = wrapped(x, y + 2, w, header, kind == INSP_NONE ? DIM : HEAD) + 2;
    if (kind == INSP_TRACK) {                    /* a track is shown because nothing else is selected */
        snprintf(inspector_info.note, sizeof inspector_info.note, "Nothing selected — showing the track");
        y = wrapped(x, y, w, inspector_info.note, DIM) + 2;
    }
    y += 6;

    if (kind == INSP_CLIP || kind == INSP_CLIPS || kind == INSP_NOTES) y = insp_clip_fields(x, y, w);
    else if (kind == INSP_TRACK) y = insp_track_fields(x, y, w, t.track);
    else {
        y += 2;
        text(x, y, "Select a clip, notes in the roll, or a track,", DIM);
        y += font_h + 4;
        text(x, y, "and the Inspector follows it.", DIM);
        y += font_h + 12;
    }
    inspector_info.drawn = 1;
    return y > y0 ? y : y0 + 1;
}

void inspector_pane(void)
{
    SDL_Rect pane = panel_rect();
    int w = pane.w - 28;
    if (pane.w < 70 || w < 40) {
        inspector_info.drawn = 0;
        return;
    }
    int saved, inside = panel_begin(pane, &inspector_scroll, inspector_content_h, &saved);
    int y0 = pane.y + 10 - inspector_scroll;
    int y = insp_content(pane.x + 14, y0, w);
    inspector_content_h = y - y0 + 12;
    panel_end(pane, &inspector_scroll, inspector_content_h, inside, saved);
}
