/* SPDX-License-Identifier: MIT */
#include "tuning.h"
/* tinydaw mixer: clips and live voices, through each track's effects, into the shared delay
 * and reverb. Playback and export both run through here, so an exported file sounds exactly
 * like what you heard.
 *
 * Per track, in order: drive (tanh saturation), 3-band EQ (RBJ shelf/peak biquads), filter
 * (a state-variable filter: low/high/band-pass with resonance), volume, pan (equal power) and
 * sidechain ducking. After the fader each track sends to a tempo-synced delay (optionally
 * ping-pong) and a Freeverb-style reverb, which return into the mix. */
#include "daw.h"
#include "plugin.h"
#include "midi_out.h"
#include "sf.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const double DELAY_BEATS[DELAY_DIVS] = {0.25, 1.0 / 3, 0.5, 2.0 / 3, 0.75, 1, 1.5, 2};
const char *DELAY_NAMES[DELAY_DIVS + 1] = {"1/16", "1/8T", "1/8", "1/4T", "1/8.", "1/4", "1/4.", "1/2", NULL};

#define BLOCK 256               /* the default mixer block */
#define BLOCK_MAX 1024          /* the largest a test render may ask for (TINYDAW_MIX_BLOCK) */
#define CLIP_EDGE 64            /* frames of fade at clip edges, so cuts don't click */
#define NCOMB 8
#define NAP 4
#define DELAY_SECONDS 4
#define PI_F 3.14159265358979323846

typedef struct { double b0, b1, b2, a1, a2, z1[2], z2[2]; } Biquad;
typedef struct { float *buf; int len, pos; float lp; } Comb;
typedef struct { float *buf; int len, pos; } Allpass;

/* A track's built-in Synth: 16 voices and the note events of one block. The events are placed at
 * their exact frame in the block, so a note starts where it is written, not at the block's edge. */
#define SYNTH_EV 512
typedef struct { int frame, note; float vel; unsigned char on; } SynthEv;
typedef struct {
    SynthVoice v[SYNTH_VOICES];
    SynthEv ev[SYNTH_EV];
    int nev;
    long next;                  /* where this track's clip notes left off (-1: not playing) */
    unsigned age;
    SynthVoice tail;            /* a stolen voice's last 64 frames, so the steal doesn't click */
} SynthTrack;

struct Mixer {
    int rate;
    int block;                                          /* frames per DSP block (256; a test hook can change it) */
    float trk[MAX_TRACKS][2 * BLOCK_MAX];
    float duck[BLOCK_MAX];
    double ic1[MAX_TRACKS][2], ic2[MAX_TRACKS][2];      /* filter state */
    Biquad eq[MAX_TRACKS][3];
    float eq_set[MAX_TRACKS][3];
    int eq_ready[MAX_TRACKS];
    float gl[MAX_TRACKS], gr[MAX_TRACKS];               /* last fader gains, for smooth changes */
    int g_ready[MAX_TRACKS];
    float *dl[2];
    long dlen, dpos;
    float dlp[2];
    Comb comb[2][NCOMB];
    Allpass ap[2][NAP];
    long tail_left;                                     /* frames the sends keep ringing */
    float peak[MAX_TRACKS][2];                          /* loudest sample per track since last read */
    float env;                                          /* sidechain envelope */
    double comp_env, lim_gain, comp_gr, lim_gr;         /* master dynamics */
    double tcomp_env[MAX_TRACKS], tcomp_gr[MAX_TRACKS];  /* each track's compressor */
    float lim_buf[2 * 2048], lim_req[2048];             /* the limiter's look-ahead: sound, and gain it needs */
    int lim_pos;
    struct RackState *rst[MAX_TRACKS + MAX_BUSES][RACK_SLOTS];   /* each rack effect's state (made when first used) */
    struct PlugInst *plug[MAX_PLUGS];                   /* the project's plugins, running (mixer_plugins_sync) */
    unsigned plug_serial[MAX_PLUGS], plug_failed[MAX_PLUGS];
    long inst_next[MAX_TRACKS];                         /* where an instrument track's notes left off (-1: stopped) */
    float *pdc[MAX_TRACKS];                             /* delay compensation: each track's recent output, a ring */
    int pdc_cap, pdc_pos[MAX_TRACKS];
    float *preroll;                                     /* a start's pre-roll goes here (pdc_cap frames), unheard */
    int prerolling;
    int lat_max;                                        /* how far ahead it reads: the slowest track's plugins */
    long next_song;                                     /* the song frame the last block ended at (unshifted): a start
                                                         * or a jump is anything else (-1: wasn't playing) */
    long next_start;                                    /* where the last block ended: anything else is a jump (-1: the
                                                         * timeline isn't rolling; plugins are told it's stopped) */
    long inst_back[MAX_TRACKS];                         /* after a jump: notes this far back still start (read-ahead) */
    float inst_buf[2 * BLOCK_MAX];
    float bus_in[MAX_BUSES][2 * BLOCK_MAX];
    float bgl[MAX_BUSES], bgr[MAX_BUSES];
    int bg_ready[MAX_BUSES];
    float bus_peak[MAX_BUSES][2];
    SynthTrack *synth[MAX_TRACKS];             /* the track Synths (made once, never in the callback) */
    SfTrack *sf[MAX_TRACKS];                  /* SoundFont/SFZ voices, one pool a track */
};

static const int COMB_TUNING[NCOMB] = {1116, 1188, 1277, 1356, 1422, 1491, 1557, 1617};
static const int AP_TUNING[NAP] = {556, 441, 341, 225};

Mixer *mixer_new(void)
{
    synth_init();
    Mixer *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    m->rate = SR;
    m->block = BLOCK;
    {   /* a test hook: render the same song with 128/256/512/1024-frame DSP blocks. The default is 256. */
        const char *bf = getenv("TINYDAW_MIX_BLOCK");
        if (bf) {
            int v = atoi(bf);
            if (v >= 64 && v <= BLOCK_MAX) m->block = v;
        }
    }
    m->next_song = m->next_start = -1;          /* (not playing yet: the first block is a start) */
    m->dlen = (long)DELAY_SECONDS * SR;
    int ok = 1;
    for (int t = 0; t < MAX_TRACKS; t++) {
        m->synth[t] = calloc(1, sizeof *m->synth[t]);
        m->sf[t] = calloc(1, sizeof *m->sf[t]);
        if (m->sf[t]) sf_track_init(m->sf[t]);
        ok &= m->synth[t] != NULL && m->sf[t] != NULL;
    }
    for (int c = 0; c < 2; c++) {
        m->dl[c] = calloc((size_t)m->dlen, sizeof(float));
        ok &= m->dl[c] != NULL;
        double scale = SR / 44100.0;
        for (int i = 0; i < NCOMB; i++) {
            m->comb[c][i].len = (int)((COMB_TUNING[i] + 23 * c) * scale);
            m->comb[c][i].buf = calloc((size_t)m->comb[c][i].len, sizeof(float));
            ok &= m->comb[c][i].buf != NULL;
        }
        for (int i = 0; i < NAP; i++) {
            m->ap[c][i].len = (int)((AP_TUNING[i] + 23 * c) * scale);
            m->ap[c][i].buf = calloc((size_t)m->ap[c][i].len, sizeof(float));
            ok &= m->ap[c][i].buf != NULL;
        }
    }
    if (!ok) {
        mixer_free(m);
        return NULL;
    }
    return m;
}

static void rack_state_free(struct RackState *r);
void mixer_racks_sync(Mixer *m, const Project *p, void (*lock)(int on));

void mixer_free(Mixer *m)
{
    if (!m) return;
    for (int o = 0; o < MAX_TRACKS + MAX_BUSES; o++)
        for (int s = 0; s < RACK_SLOTS; s++) rack_state_free(m->rst[o][s]);
    for (int i = 0; i < MAX_PLUGS; i++) plug_close(m->plug[i]);
    for (int t = 0; t < MAX_TRACKS; t++) {
        free(m->pdc[t]);
        free(m->synth[t]);
        free(m->sf[t]);
    }
    free(m->preroll);
    for (int c = 0; c < 2; c++) {
        free(m->dl[c]);
        for (int i = 0; i < NCOMB; i++) free(m->comb[c][i].buf);
        for (int i = 0; i < NAP; i++) free(m->ap[c][i].buf);
    }
    free(m);
}

int mixer_rate(const Mixer *m) { return m ? m->rate : 0; }

void mixer_plugins_sync(Mixer *m, const Project *p, void (*lock)(int on))
{
    if (!m) return;
    mixer_racks_sync(m, p, lock);                /* (the built-in rack effects' state, made here too) */
    for (int i = 0; i < MAX_PLUGS; i++) {
        if (m->plug[i] && plug_starting(m->plug[i]) && plug_protected_start_ready(m->plug[i])) {
            struct PlugInst *pi = m->plug[i];
            if (lock) lock(1);                   /* out of the mixer before its arrays are replaced */
            m->plug[i] = NULL;
            if (lock) lock(0);
            plug_protected_publish(pi);
            if (lock) lock(1);
            m->plug[i] = pi;
            if (lock) lock(0);
        }
        if (m->plug[i] && plug_wants_restart(m->plug[i])) {   /* out of the mixer while it restarts, then back */
            struct PlugInst *pi = m->plug[i];
            if (lock) lock(1);
            m->plug[i] = NULL;
            if (lock) lock(0);
            plug_restart(pi);
            if (lock) lock(1);
            m->plug[i] = pi;
            if (lock) lock(0);
        }
        unsigned want = i < p->nplugs ? p->plugs[i].serial : 0;
        if (m->plug[i] && m->plug_serial[i] != want) {          /* another project's, or gone */
            struct PlugInst *old = m->plug[i];
            if (lock) lock(1);
            m->plug[i] = NULL;
            if (lock) lock(0);
            plug_close(old);
        }
        if (!want || m->plug[i] || m->plug_failed[i] == want) continue;
        char err[256];
        /* (no lock: an export's or a bounce's own mixer, opened in the formats' offline modes) */
        struct PlugInst *pi = plug_open_ex(p->plugs[i].id, m->rate, p->plugs[i].state, p->plugs[i].nstate,
                                           lock == NULL, p->plugs[i].protected, err, sizeof err);
        if (!pi) {
            m->plug_failed[i] = want;                           /* not installed: its slot lets the sound through */
            plug_ref_set_error(i, err);
            continue;
        }
        plug_ref_set_error(i, "");
        if (lock) lock(1);
        m->plug[i] = pi;
        m->plug_serial[i] = want;
        if (lock) lock(0);
    }
    int total = 0;                              /* delay compensation never needs more than every latency added up */
    for (int i = 0; i < MAX_PLUGS; i++) total += plug_latency(m->plug[i]);
    if (total > 0 && total + 1 > m->pdc_cap) {
        int cap = total * 2 + 1024;
        float *nb[MAX_TRACKS], *pr = calloc((size_t)cap * 2, sizeof(float));
        for (int t = 0; t < MAX_TRACKS; t++) nb[t] = calloc((size_t)cap * 2, sizeof(float));
        if (lock) lock(1);
        float *old_pr = m->preroll;
        m->preroll = pr;
        pr = old_pr;
        for (int t = 0; t < MAX_TRACKS; t++) {
            float *old = m->pdc[t];
            m->pdc[t] = nb[t];
            nb[t] = old;
            m->pdc_pos[t] = 0;
        }
        m->pdc_cap = cap;
        for (int t = 0; t < MAX_TRACKS; t++) m->pdc_cap = m->pdc[t] && m->preroll ? m->pdc_cap : 0;   /* (out of memory: none) */
        if (lock) lock(0);
        for (int t = 0; t < MAX_TRACKS; t++) free(nb[t]);
        free(pr);
    }
}

/* ---- delay compensation: what plugins hold a track's sound back by, on its way to the master */

static int rack_latency(const Mixer *m, const Rack *rk)
{
    int l = 0;
    for (int s = 0; s < rk->n && s < RACK_SLOTS; s++)
        if (rk->fx[s].on && rk->fx[s].kind == FXR_PLUGIN) l += plug_latency(mixer_plugin(m, (int)rk->fx[s].p[0]));
    return l;
}

static int track_latency(const Mixer *m, const Project *p, int t)
{
    const Track *tr = &p->tracks[t];
    int l = rack_latency(m, &tr->rack) + (tr->instrument > 0 ? plug_latency(mixer_plugin(m, tr->instrument - 1)) : 0);
    if (tr->out > 0 && tr->out - 1 < p->nbuses) l += rack_latency(m, &p->buses[tr->out - 1].rack);
    return l;
}

/* Delays a block by d frames through the track's ring (always written, so a change of d has history). */
static void pdc_run(Mixer *m, int t, float *b, int n, int d)
{
    float *r = m->pdc[t];
    int cap = m->pdc_cap, pos = m->pdc_pos[t];
    if (!r || cap <= 0) return;
    if (d > cap - 1) d = cap - 1;
    for (int i = 0; i < n; i++) {
        r[2 * pos] = b[2 * i];
        r[2 * pos + 1] = b[2 * i + 1];
        int rd = (pos - d + cap) % cap;
        b[2 * i] = r[2 * rd];
        b[2 * i + 1] = r[2 * rd + 1];
        pos = (pos + 1) % cap;
    }
    m->pdc_pos[t] = pos;
}

struct PlugInst *mixer_plugin(const Mixer *m, int ref) { return m && ref >= 0 && ref < MAX_PLUGS ? m->plug[ref] : NULL; }

long mixer_plugins_tail(Mixer *m)
{
    long tail = 0;
    for (int i = 0; m && i < MAX_PLUGS; i++)
        if (m->plug[i]) {
            long t = plug_tail(m->plug[i]);
            t = t >= PLUG_TAIL_INFINITE ? PLUG_TAIL_INFINITE : t + plug_latency(m->plug[i]);
            if (t > tail) tail = t;
        }
    return tail;
}

int plugref_add(Project *p, const char *id, const char *name)
{
    static unsigned serial;
    if (p->nplugs >= MAX_PLUGS) return -1;
    PlugRef *r = &p->plugs[p->nplugs];
    memset(r, 0, sizeof *r);
    r->serial = ++serial;
    snprintf(r->id, sizeof r->id, "%s", id);
    snprintf(r->name, sizeof r->name, "%s", name);
    return p->nplugs++;
}

void mixer_levels(Mixer *m, float out[][2])
{
    for (int t = 0; t < MAX_TRACKS; t++) {
        out[t][0] = m ? m->peak[t][0] : 0;
        out[t][1] = m ? m->peak[t][1] : 0;
        if (m) m->peak[t][0] = m->peak[t][1] = 0;
    }
}

int project_has_tails(const Project *p)
{
    for (int b = 0; b < p->nbuses; b++)          /* echoes or a room in a rack, or a bus feeding the delay or reverb */
        for (int s = 0; s < p->buses[b].rack.n; s++)
            if (p->buses[b].rack.fx[s].kind == FXR_DELAY || p->buses[b].rack.fx[s].kind == FXR_REVERB) return 1;
    for (int t = 0; t < p->ntracks; t++)
        for (int s = 0; s < p->tracks[t].rack.n; s++)
            if (p->tracks[t].rack.fx[s].kind == FXR_DELAY || p->tracks[t].rack.fx[s].kind == FXR_REVERB) return 1;
    for (int t = 0; t < p->ntracks; t++) {
        if (p->tracks[t].delay_send > 0 && p->fx.delay_level > 0) return 1;
        if (p->tracks[t].reverb_send > 0 && p->fx.reverb_level > 0) return 1;
    }
    return 0;
}

/* ---------------------------------------------------------------- automation */

const char *AUTO_NAMES[AUTO_PARAMS] = {"Volume", "Pan", "Cutoff", "Delay send", "Reverb send",
                                       "Macro 1", "Macro 2", "Macro 3", "Macro 4"};

const TrackParamInfo TRACK_PARAMS[TP_COUNT] = {
    [TP_VOLUME] = {"Volume", 0, 1.5f, 0, "%.2f"},   [TP_PAN] = {"Pan", -1, 1, 0, "%+.2f"},
    [TP_CUTOFF] = {"Cutoff", 20, 20000, 1, "%.0f Hz"}, [TP_RESO] = {"Resonance", 0, 1, 0, "%.2f"},
    [TP_EQ_LOW] = {"Low EQ", -12, 12, 0, "%+.1f dB"}, [TP_EQ_MID] = {"Mid EQ", -12, 12, 0, "%+.1f dB"},
    [TP_EQ_HIGH] = {"High EQ", -12, 12, 0, "%+.1f dB"}, [TP_DRIVE] = {"Drive", 0, 1, 0, "%.2f"},
    [TP_DELAY] = {"Delay send", 0, 1, 0, "%.2f"},    [TP_REVERB] = {"Reverb send", 0, 1, 0, "%.2f"},
    [TP_DUCK] = {"Duck", 0, 1, 0, "%.2f"},           [TP_WIDTH] = {"Width", 0, 2, 0, "%.2f"},
    [TP_COMP] = {"Compressor", -40, 0, 0, "%.0f dB"},
};

float *track_param(Track *t, int tp)
{
    switch (tp) {
    case TP_VOLUME: return &t->volume;
    case TP_PAN: return &t->pan;
    case TP_CUTOFF: return &t->cutoff;
    case TP_RESO: return &t->reso;
    case TP_EQ_LOW: return &t->eq[0];
    case TP_EQ_MID: return &t->eq[1];
    case TP_EQ_HIGH: return &t->eq[2];
    case TP_DRIVE: return &t->drive;
    case TP_DELAY: return &t->delay_send;
    case TP_REVERB: return &t->reverb_send;
    case TP_DUCK: return &t->duck;
    case TP_WIDTH: return &t->width;
    case TP_COMP: return &t->comp_thresh;
    }
    if (tp >= TP_RACK && tp < TP_RACK + RACK_SLOTS * FXR_PARAMS) {   /* a knob in the rack */
        int slot = (tp - TP_RACK) / FXR_PARAMS;
        return slot < t->rack.n ? &t->rack.fx[slot].p[(tp - TP_RACK) % FXR_PARAMS] : NULL;
    }
    return NULL;
}

void macros_apply(Track *t, const float *values)
{
    for (int m = 0; m < TRACK_MACROS; m++) {
        const Macro *mc = &t->macro[m];
        float v = values ? values[m] : mc->value;
        v = v < 0 ? 0 : v > 1 ? 1 : v;
        for (int k = 0; k < mc->nlinks && k < MACRO_LINKS; k++) {
            const MacroLink *l = &mc->link[k];
            float *dst = track_param_valid(l->param) ? track_param(t, l->param) : NULL;
            float lo, hi;
            int lg;
            if (!dst || !track_param_info(t, l->param, NULL, 0, &lo, &hi, &lg, NULL)) continue;
            if (lg && l->lo > 0 && l->hi > 0) *dst = l->lo * powf(l->hi / l->lo, v);
            else *dst = l->lo + (l->hi - l->lo) * v;
            if (l->param == TP_CUTOFF && t->filter == FILT_OFF) t->filter = FILT_LOW;   /* as automating it does */
            if (l->param == TP_COMP) t->comp_on = 1;
        }
    }
}

float auto_to_value(int param, float v)
{
    v = v < 0 ? 0 : v > 1 ? 1 : v;
    switch (param) {
    case AUTO_VOLUME: return 1.5f * v;          /* the fader's range: 1.0 sits two thirds up */
    case AUTO_PAN: return 2 * v - 1;
    case AUTO_CUTOFF: return 20.0f * powf(1000.0f, v);       /* 20 Hz .. 20 kHz, evenly by ear */
    default: return v;
    }
}

float value_to_auto(int param, float value)
{
    float v = param == AUTO_VOLUME ? value / 1.5f : param == AUTO_PAN ? (value + 1) / 2 : param == AUTO_CUTOFF ? logf(fmaxf(value, 20) / 20) / logf(1000) : value;
    return v < 0 ? 0 : v > 1 ? 1 : v;
}

static int auto_cmp(const void *a, const void *b)
{
    const AutoPoint *x = a, *y = b;
    if (x->track != y->track) return x->track - y->track;
    if (x->param != y->param) return x->param - y->param;
    return x->at < y->at ? -1 : x->at > y->at;
}

void auto_sort(Project *p) { qsort(p->autos, (size_t)p->nautos, sizeof(AutoPoint), auto_cmp); }

int auto_lane(const Project *p, int track, int param, int *first)
{
    int lo = 0, hi = p->nautos;                  /* the first point at or after (track, param) */
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        const AutoPoint *q = &p->autos[mid];
        if (q->track < track || (q->track == track && q->param < param)) lo = mid + 1;
        else hi = mid;
    }
    int n = 0;
    while (lo + n < p->nautos && p->autos[lo + n].track == track && p->autos[lo + n].param == param) n++;
    if (first) *first = lo;
    return n;
}

float auto_at(const Project *p, int track, int param, long at, int *has)
{
    int first, n = auto_lane(p, track, param, &first);
    if (has) *has = n > 0;
    if (!n) return 0;
    const AutoPoint *a = &p->autos[first];
    if (at <= a[0].at) return a[0].v;
    if (at >= a[n - 1].at) return a[n - 1].v;
    int lo = 0, hi = n - 1;                      /* a[lo].at <= at < a[hi].at */
    while (hi - lo > 1) {
        int mid = (lo + hi) / 2;
        if (a[mid].at <= at) lo = mid;
        else hi = mid;
    }
    double k = (double)(at - a[lo].at) / (double)(a[hi].at - a[lo].at);
    return (float)(a[lo].v + (a[hi].v - a[lo].v) * k);
}

void auto_apply(const Project *p, int track, long at, Track *out)
{
    *out = p->tracks[track];
    float mv[TRACK_MACROS];
    int any = 0;
    for (int m = 0; m < TRACK_MACROS; m++) {
        int has = 0;
        float v = p->nautos ? auto_at(p, track, AUTO_MACRO1 + m, at, &has) : 0;
        mv[m] = has ? v : out->macro[m].value;
        out->macro[m].value = mv[m];             /* (plugin parameters follow it in the mixer) */
        any |= out->macro[m].nlinks > 0;
    }
    if (!p->nautos) {
        if (any) macros_apply(out, mv);
        return;
    }
    int has;
    float v = auto_at(p, track, AUTO_VOLUME, at, &has);
    if (has) out->volume = auto_to_value(AUTO_VOLUME, v);
    v = auto_at(p, track, AUTO_PAN, at, &has);
    if (has) out->pan = auto_to_value(AUTO_PAN, v);
    v = auto_at(p, track, AUTO_CUTOFF, at, &has);
    if (has) {
        out->cutoff = auto_to_value(AUTO_CUTOFF, v);
        if (out->filter == FILT_OFF) out->filter = FILT_LOW;   /* automating the cutoff turns the filter on */
    }
    v = auto_at(p, track, AUTO_DELAY, at, &has);
    if (has) out->delay_send = auto_to_value(AUTO_DELAY, v);
    v = auto_at(p, track, AUTO_REVERB, at, &has);
    if (has) out->reverb_send = auto_to_value(AUTO_REVERB, v);
    if (any) macros_apply(out, mv);              /* last: a macro takes over what it's linked to */
}

/* ---------------------------------------------------------------- note clips */

int sample_root(const Sample *s)
{
    if (s->set && s->nset > 0) return s->setnote[0];
    if (s->synth) return s->syn.note;
    if (s->drawn) return s->gen.note;
    if (s->generated && !s->is_beat) return s->nchord ? s->chord[0] : s->gen.note;
    return 60;                                   /* drums and imported sounds: as is at middle C */
}

long pattern_end(const Project *p, int pattern)
{
    long end = 0;
    for (int i = 0; i < p->nnotes; i++)
        if (p->notes[i].pattern == pattern && p->notes[i].start + p->notes[i].length > end)
            end = p->notes[i].start + p->notes[i].length;
    return end;
}

int pattern_new_id(const Project *p)
{
    int id = 0;
    for (int i = 0; i < p->nclips; i++) id = p->clips[i].pattern > id ? p->clips[i].pattern : id;
    for (int i = 0; i < p->nnotes; i++) id = p->notes[i].pattern > id ? p->notes[i].pattern : id;
    return id + 1;
}

DrumPat *drum_find(Project *p, int id)
{
    for (int i = 0; i < p->ndrums; i++)
        if (p->drums[i].id == id) return &p->drums[i];
    return NULL;
}

const DrumPat *drum_find_c(const Project *p, int id) { return drum_find((Project *)p, id); }

int drum_plays(const DrumPat *d, int r, long k, long seed)
{
    int st = (int)(k % d->steps), pr = d->prob[r][st];
    if (!d->vel[r][st]) return 0;
    if (pr <= 0 || pr >= 100) return 1;
    unsigned long h = (unsigned long)seed * 2654435761u ^ (unsigned long)k * 2246822519u ^ (unsigned long)(r + 1) * 3266489917u;
    h ^= h >> 15;
    h *= 2246822519u;
    h ^= h >> 13;
    return (int)(h % 100) < pr;
}

double drum_step_beat(const DrumPat *d, long k) { return k * 0.25 + ((k & 1) ? d->swing * 0.25 : 0); }

/* ---------------------------------------------------------------- sources */

#define NOTE_ATTACK 32                  /* frames: no click where a note starts mid-sound */
#define NOTE_RELEASE (SR / 33)          /* the fade after a note's end */

static void add_pattern(Mixer *m, const Project *p, const Clip *cl, long start, int n)
{
    if (!p->samples[cl->sample].data || p->samples[cl->sample].frames < 2) return;
    long ca = start > cl->start ? start : cl->start;
    long cb = start + n < cl->start + cl->length ? start + n : cl->start + cl->length;
    if (ca >= cb) return;
    long origin = cl->start - cl->offset, rel_f = NOTE_RELEASE;
    float gain = cl->gain_db == 0 ? 1.0f : powf(10.0f, cl->gain_db / 20.0f);
    float *out = m->trk[cl->track];
    const BendMap *bm = cl->bend ? bend_map(p, cl->bend) : NULL;   /* a pitch curve: notes read through its warp */
    for (int k = 0; k < p->nnotes; k++) {
        const Note *nt = &p->notes[k];
        if (nt->pattern != cl->pattern) continue;
        int sidx = cl->sample, root = cl->root;
        if (sidx >= 0 && sidx < p->nsamples && p->samples[sidx].set)
            sidx = sample_for_note(p, sidx, nt->note, &root);
        const Sample *s = &p->samples[sample_pick(p, sidx, nt->vel, (unsigned)(nt->start / 997 + nt->note * 7))];
        if (!s->data || s->frames < 2) continue;
        long ns = origin + nt->start, ne = ns + nt->length;
        long a = ca > ns ? ca : ns, b = cb < ne + rel_f ? cb : ne + rel_f;
        if (a >= b) continue;
        double step = tuning_ratio(p, nt->note, root);
        if (!(step > 0)) continue;                   /* a key the tuning leaves unmapped: silent */
        long last = ns + (long)((s->frames - 1) / step);     /* where the sound runs out */
        if (b > last && !bm) b = last;
        double w0 = bm ? bend_warp(bm, (double)(ns - origin)) : 0;
        for (long f = a; f < b; f++) {
            double pos = bm ? (bend_warp(bm, (double)(f - origin)) - w0) * step : (f - ns) * step;
            long i = (long)pos;
            if (i < 0 || i >= s->frames - 1) {
                if (i < 0) continue;
                break;
            }
            float fr = (float)(pos - i), g = gain * nt->vel;
            long rel = f - cl->start, right = cl->length - 1 - rel, into = f - ns;
            if (rel < CLIP_EDGE) g *= (float)rel / CLIP_EDGE;
            if (right < CLIP_EDGE) g *= (float)right / CLIP_EDGE;
            if (cl->fade_in > 0 && rel < cl->fade_in) g *= (float)rel / cl->fade_in;
            if (cl->fade_out > 0 && right < cl->fade_out) g *= (float)right / cl->fade_out;
            if (into < NOTE_ATTACK) g *= (float)into / NOTE_ATTACK;
            if (nt->fade_in > 0 && into < nt->fade_in) g *= (float)into / nt->fade_in;   /* the note's own fades */
            if (nt->fade_out > 0 && f < ne && ne - f < nt->fade_out) g *= (float)(ne - f) / nt->fade_out;
            if (f >= ne) g *= 1 - (float)(f - ne) / rel_f;
            const float *d = s->data + 2 * i;
            out[2 * (f - start)] += (d[0] + (d[2] - d[0]) * fr) * g;
            out[2 * (f - start) + 1] += (d[1] + (d[3] - d[1]) * fr) * g;
        }
    }
}

static void add_drums(Mixer *m, const Project *p, const Clip *cl, long start, int n)
{
    const DrumPat *d = drum_find_c(p, -cl->pattern);
    if (!d || d->steps < 1) return;
    long maxlen = 0;
    int per[DRUM_ROWS], before[DRUM_ROWS][DRUM_STEPS];   /* hits per pass, and before each step: round-robins */
    for (int r = 0; r < d->nrows; r++) {
        if (d->sample[r] >= 0 && d->sample[r] < p->nsamples && p->samples[d->sample[r]].frames > maxlen)
            maxlen = p->samples[d->sample[r]].frames;
        per[r] = 0;
        for (int k = 0; k < d->steps; k++) {
            before[r][k] = per[r];
            per[r] += d->vel[r][k] != 0;
        }
    }
    maxlen += maxlen / 50 + 64;                  /* a round-robin a few cents down is a touch longer */
    if (cl->bend) maxlen *= 4;                   /* bent down, a hit lasts longer (two octaves: four times) */
    long cend = cl->start + cl->length;
    if (start >= cend + maxlen || start + n <= cl->start || !maxlen) return;
    long origin = cl->start - cl->offset, from = start - maxlen;
    if (from < cl->start) from = cl->start;
    double b0 = meter_beats(p, origin);
    long k0 = (long)floor((meter_beats(p, from) - b0) * 4) - 1, k1 = (long)ceil((meter_beats(p, start + n) - b0) * 4);
    if (k0 < 0) k0 = 0;
    float gain = cl->gain_db == 0 ? 1.0f : powf(10.0f, cl->gain_db / 20.0f);
    float *out = m->trk[cl->track];
    const BendMap *bm = cl->bend ? bend_map(p, cl->bend) : NULL;   /* a pitch curve: each hit follows it */
    for (long k = k0; k <= k1; k++) {
        long hf = meter_beats_frame(p, b0 + drum_step_beat(d, k));
        if (hf < cl->start || hf >= cend) continue;
        int st = (int)(k % d->steps);
        for (int r = 0; r < d->nrows; r++) {
            int si = d->sample[r];
            if (si < 0 || si >= p->nsamples || !drum_plays(d, r, k, origin)) continue;
            si = sample_pick(p, si, d->vel[r][st] / 127.0f, (unsigned)((k / d->steps) * per[r] + before[r][st]));
            const Sample *s = &p->samples[si];
            if (!s->data) continue;
            float g = gain * d->row_vol[r] * d->vel[r][st] / 127.0f;
            if (bm) {                            /* bent: read through the warp, as long as the sound lasts */
                double w0 = bend_warp(bm, (double)(hf - origin));
                long a = start > hf ? start : hf;
                for (long f = a; f < start + n; f++) {
                    double pos = bend_warp(bm, (double)(f - origin)) - w0;
                    long i = (long)pos;
                    if (i < 0) continue;
                    if (i >= s->frames - 1) break;
                    float fr = (float)(pos - i);
                    out[2 * (f - start)] += (s->data[2 * i] + (s->data[2 * i + 2] - s->data[2 * i]) * fr) * g;
                    out[2 * (f - start) + 1] += (s->data[2 * i + 1] + (s->data[2 * i + 3] - s->data[2 * i + 1]) * fr) * g;
                }
                continue;
            }
            long a = start > hf ? start : hf, b = start + n < hf + s->frames ? start + n : hf + s->frames;
            for (long f = a; f < b; f++) {
                long i = f - hf;
                out[2 * (f - start)] += s->data[2 * i] * g;
                out[2 * (f - start) + 1] += s->data[2 * i + 1] * g;
            }
        }
    }
}

/* A note clip on a track with an instrument plugin: its notes go to the plugin, at their frames. */
static void pattern_events(struct PlugInst *pi, const Project *p, const Clip *cl, long start, int n, long back)
{
    long cend = cl->start + cl->length, origin = cl->start - cl->offset;
    if (start >= cend + 1 || start + n <= cl->start) return;
    for (int k = 0; k < p->nnotes; k++) {
        const Note *nt = &p->notes[k];
        if (nt->pattern != cl->pattern) continue;
        long ns = origin + nt->start, ne = ns + nt->length;
        if (ns < cl->start || ns >= cend) continue;          /* (cut off by the clip's start or end) */
        if (ne > cend) ne = cend;
        if (ns >= start && ns < start + n) plug_note_audio(pi, (int)(ns - start), nt->note, nt->vel, 1);
        else if (back && ns >= start - back && ns < start && ne > start) plug_note_audio(pi, 0, nt->note, nt->vel, 1);   /* (read ahead past it) */
        if (ne >= start && ne < start + n) plug_note_audio(pi, (int)(ne - start), nt->note, 0, 0);
    }
}

/* ---- the track Synth: its notes are placed on the exact frame they start in a block ---- */

static double sclamp(double v, double lo, double hi) { return v < lo ? lo : v > hi ? hi : v; }

/* Put an event in frame order; a note-off before a note-on at the same frame, so a repeated note
 * is released and started cleanly. There is no allocation: a block has room for SYNTH_EV. */
static void synth_ev_add(SynthTrack *st, int frame, int note, float vel, int on)
{
    if (!st || frame < 0 || st->nev >= SYNTH_EV) return;
    int k = st->nev++;
    while (k > 0 && (st->ev[k - 1].frame > frame || (st->ev[k - 1].frame == frame && on && !st->ev[k - 1].on))) {
        st->ev[k] = st->ev[k - 1];
        k--;
    }
    st->ev[k] = (SynthEv){frame, note, vel, (unsigned char)on};
}

/* A note clip's notes on a track with a SoundFont/SFZ: queued at their frame. */
static void sf_clip_events(Mixer *m, const Project *p, const Clip *cl, long start, int n)
{
    if (cl->track < 0 || cl->track >= p->ntracks || !p->tracks[cl->track].sf || !m->sf[cl->track]) return;
    SfTrack *st = m->sf[cl->track];
    long cend = cl->start + cl->length, origin = cl->start - cl->offset;
    if (start >= cend + 1 || start + n <= cl->start) return;
    for (int k = 0; k < p->nnotes; k++) {
        const Note *nt = &p->notes[k];
        if (nt->pattern != cl->pattern) continue;
        long ns = origin + nt->start, ne = ns + nt->length;
        if (ns < cl->start || ns >= cend) continue;
        if (ne > cend) ne = cend;
        if (ns >= start && ns < start + n) sf_track_event(st, (int)(ns - start), nt->note, (int)lroundf(nt->vel * 127), 1);
        if (ne >= start && ne < start + n) sf_track_event(st, (int)(ne - start), nt->note, 0, 0);
    }
}

/* A track's MIDI-out copy of a note clip. The sample frame gives the event's time; the sender
 * thread does the actual MIDI call. */
static _Thread_local int midi_send;     /* this thread's mixer_run is the live one */

static void midi_clip_events(const Project *p, const Clip *cl, long start, int n)
{
    if (!midi_send) return;
    if (cl->track < 0 || cl->track >= p->ntracks || !p->tracks[cl->track].midi_out[0]) return;
    const Track *tr = &p->tracks[cl->track];
    long cend = cl->start + cl->length, origin = cl->start - cl->offset;
    if (start >= cend + 1 || start + n <= cl->start) return;
    for (int k = 0; k < p->nnotes; k++) {
        const Note *nt = &p->notes[k];
        if (nt->pattern != cl->pattern) continue;
        long ns = origin + nt->start, ne = ns + nt->length;
        if (ns < cl->start || ns >= cend) continue;
        if (ne > cend) ne = cend;
        if (ns >= start && ns < start + n) {
            midi_out_note_frame(tr->midi_out, tr->midi_ch ? tr->midi_ch : 1, nt->note, (int)lroundf(nt->vel * 127), 1, ns);
        }
        if (ne >= start && ne < start + n) {
            midi_out_note_frame(tr->midi_out, tr->midi_ch ? tr->midi_ch : 1, nt->note, 0, 0, ne);
        }
    }
}

/* A note clip's notes on a track with the Synth: the same notes and trimming a plugin instrument
 * gets (pattern_events), sent at their frame in this block. */
static void synth_clip_events(Mixer *m, const Project *p, const Clip *cl, long start, int n)
{
    SynthTrack *st = cl->track >= 0 && cl->track < MAX_TRACKS ? m->synth[cl->track] : NULL;
    if (!st) return;
    long cend = cl->start + cl->length, origin = cl->start - cl->offset;
    if (start >= cend + 1 || start + n <= cl->start) return;
    for (int k = 0; k < p->nnotes; k++) {
        const Note *nt = &p->notes[k];
        if (nt->pattern != cl->pattern) continue;
        long ns = origin + nt->start, ne = ns + nt->length;
        if (ns < cl->start || ns >= cend) continue;
        if (ne > cend) ne = cend;
        if (ns >= start && ns < start + n) synth_ev_add(st, (int)(ns - start), nt->note, nt->vel, 1);
        if (ne >= start && ne < start + n) synth_ev_add(st, (int)(ne - start), nt->note, nt->vel, 0);
    }
}

/* Starts a note, stealing the oldest voice when all 16 are in use (with a short fade, not a click). */
static int synth_start(Mixer *m, Project *p, int t, int note, float vel, int live, const SynthPatch *q, double gain)
{
    if (t < 0 || t >= MAX_TRACKS || !m->synth[t]) return -1;
    SynthTrack *st = m->synth[t];
    const SynthSound *y = &p->tracks[t].synth_sound;
    int best = -1;
    for (int i = 0; i < SYNTH_VOICES; i++)
        if (!st->v[i].active) {
            best = i;
            break;
        }
    int stolen = 0;
    if (best < 0) {
        best = 0;
        for (int i = 1; i < SYNTH_VOICES; i++)
            if (st->v[i].age < st->v[best].age) best = i;
        st->tail = st->v[best];              /* its sound continues for the fade, so the steal is silent */
        st->tail.fade_out = 64;
        st->tail.declick = 0;
        stolen = 1;
    }
    SynthVoice *v = &st->v[best];
    double a4 = y->a4 > 0 ? y->a4 : 440.0;
    double freq = tuning_hz_a4(p, a4, note);
    if (!(freq > 0)) return -1;                  /* unmapped in the tuning: no voice */
    synth_voice_init(v, q, freq, sclamp(y->seconds, 0.05, 30), note, vel, live);
    v->age = ++st->age;
    v->gain0 = v->gain1 = gain;
    v->gain_step = 0;
    v->gain_left = 0;
    if (stolen) v->declick = 64;
    return best;
}

static void synth_note_off(SynthTrack *st, int note, int live)
{
    if (!st) return;
    SynthVoice *v = NULL;
    for (int i = 0; i < SYNTH_VOICES; i++) {
        SynthVoice *w = &st->v[i];
        if (w->active && !w->releasing && w->live == live && w->note == note && (!v || w->age > v->age)) v = w;
    }
    if (v) synth_voice_note_off(v);
}

/* A jump or a stop lets go of the clip's notes; live notes (the keyboard, MIDI) keep sounding. */
static void synth_release_clips(SynthTrack *st)
{
    if (!st) return;
    for (int i = 0; i < SYNTH_VOICES; i++)
        if (st->v[i].active && !st->v[i].live && !st->v[i].releasing) synth_voice_note_off(&st->v[i]);
}

/* Plays one block of a track's Synth: the note events at their frames, then the voices. `live` says
 * this is playback (the knobs follow; an export keeps each note as it was written). */
static void synth_bank_block(Mixer *m, Project *p, int t, int n, int live)
{
    if (t < 0 || t >= p->ntracks || !p->tracks[t].synth || !m->synth[t]) return;
    SynthTrack *st = m->synth[t];
    SynthPatch q;
    synth_sound_patch(&p->tracks[t].synth_sound, &q);
    double gain = 0.5 * sclamp(p->tracks[t].synth_sound.volume, 0, 1) * synth_output_trim(&q);
    double bend = pow(2.0, p->bend * p->fx.bend_range / 12.0);
    if (live)
        for (int i = 0; i < SYNTH_VOICES; i++)
            if (st->v[i].active) {
                synth_voice_update(&st->v[i], &q, gain);
                st->v[i].bend = st->v[i].live ? bend : 1;
            }
    int ev = 0, pos = 0;
    while (pos < n) {
        while (ev < st->nev && st->ev[ev].frame <= pos) {
            SynthEv *e = &st->ev[ev++];
            if (e->frame < 0) continue;
            if (e->on) synth_start(m, p, t, e->note, e->vel, 0, &q, gain);
            else synth_note_off(st, e->note, 0);
        }
        int next = n;
        if (ev < st->nev && st->ev[ev].frame < next) next = st->ev[ev].frame;
        if (next <= pos) break;
        for (int i = 0; i < SYNTH_VOICES; i++)
            if (st->v[i].active) synth_voice_render(&st->v[i], m->trk[t] + 2 * pos, next - pos, 1);
        if (st->tail.active) synth_voice_render(&st->tail, m->trk[t] + 2 * pos, next - pos, 1);
        pos = next;
    }
    st->nev = 0;
}

void synth_track_silence(Mixer *m, Project *p, int track)
{
    (void)p;
    if (!m || track < 0 || track >= MAX_TRACKS || !m->synth[track]) return;
    for (int i = 0; i < SYNTH_VOICES; i++)
        if (m->synth[track]->v[i].active && !m->synth[track]->v[i].releasing)
            synth_voice_note_off(&m->synth[track]->v[i]);
}

/* A track is gone: take its per-track mixer state out of the arrays, so the tracks above it keep
 * their filters, compressors, racks, delay compensation and Synth voices. The main thread, holding
 * the audio lock. */
void mixer_track_delete(Mixer *m, int track)
{
    if (!m || track < 0 || track >= MAX_TRACKS) return;
    synth_track_silence(m, NULL, track);
    SynthTrack *synth = m->synth[track];
    float *pdc = m->pdc[track];
    for (int s = 0; s < RACK_SLOTS; s++) {
        rack_state_free(m->rst[track][s]);
        m->rst[track][s] = NULL;
    }
    for (int row = track; row < MAX_TRACKS - 1; row++) {
        memcpy(m->trk[row], m->trk[row + 1], sizeof m->trk[row]);
        memcpy(m->ic1[row], m->ic1[row + 1], sizeof m->ic1[row]);
        memcpy(m->ic2[row], m->ic2[row + 1], sizeof m->ic2[row]);
        memcpy(m->eq[row], m->eq[row + 1], sizeof m->eq[row]);
        memcpy(m->eq_set[row], m->eq_set[row + 1], sizeof m->eq_set[row]);
        m->eq_ready[row] = m->eq_ready[row + 1];
        m->gl[row] = m->gl[row + 1];
        m->gr[row] = m->gr[row + 1];
        m->g_ready[row] = m->g_ready[row + 1];
        memcpy(m->peak[row], m->peak[row + 1], sizeof m->peak[row]);
        m->tcomp_env[row] = m->tcomp_env[row + 1];
        m->tcomp_gr[row] = m->tcomp_gr[row + 1];
        memcpy(m->rst[row], m->rst[row + 1], sizeof m->rst[row]);
        m->inst_next[row] = m->inst_next[row + 1];
        m->inst_back[row] = m->inst_back[row + 1];
        m->pdc[row] = m->pdc[row + 1];
        m->pdc_pos[row] = m->pdc_pos[row + 1];
        m->synth[row] = m->synth[row + 1];
    }
    m->synth[MAX_TRACKS - 1] = synth;
    memset(synth, 0, sizeof *synth);
    m->pdc[MAX_TRACKS - 1] = pdc;
    if (pdc && m->pdc_cap > 0) memset(pdc, 0, sizeof(float) * 2 * (size_t)m->pdc_cap);
    m->pdc_pos[MAX_TRACKS - 1] = 0;
    memset(m->trk[MAX_TRACKS - 1], 0, sizeof m->trk[MAX_TRACKS - 1]);
    memset(m->ic1[MAX_TRACKS - 1], 0, sizeof m->ic1[MAX_TRACKS - 1]);
    memset(m->ic2[MAX_TRACKS - 1], 0, sizeof m->ic2[MAX_TRACKS - 1]);
    memset(m->eq[MAX_TRACKS - 1], 0, sizeof m->eq[MAX_TRACKS - 1]);
    memset(m->eq_set[MAX_TRACKS - 1], 0, sizeof m->eq_set[MAX_TRACKS - 1]);
    m->eq_ready[MAX_TRACKS - 1] = 0;
    m->gl[MAX_TRACKS - 1] = m->gr[MAX_TRACKS - 1] = 0;
    m->g_ready[MAX_TRACKS - 1] = 0;
    memset(m->peak[MAX_TRACKS - 1], 0, sizeof m->peak[MAX_TRACKS - 1]);
    m->tcomp_env[MAX_TRACKS - 1] = m->tcomp_gr[MAX_TRACKS - 1] = 0;
    memset(m->rst[MAX_TRACKS - 1], 0, sizeof m->rst[MAX_TRACKS - 1]);
    m->inst_next[MAX_TRACKS - 1] = -1;
    m->inst_back[MAX_TRACKS - 1] = 0;
}

int mixer_synth_active(const Mixer *m, int track)
{
    if (!m || track < 0 || track >= MAX_TRACKS || !m->synth[track]) return 0;
    int n = 0;
    for (int i = 0; i < SYNTH_VOICES; i++) n += m->synth[track]->v[i].active;
    return n;
}

/* A live note from the keyboard, MIDI or the piano roll. Call holding the audio device lock. */
void sf_live_note(Mixer *m, Project *p, int t, int note, float vel, int on)
{
    if (!m || !p || t < 0 || t >= p->ntracks || !m->sf[t]) return;
    const SfInstrument *s = (const SfInstrument *)p->tracks[t].sf;
    if (!s) return;
    m->sf[t]->inst = s;
    m->sf[t]->p = p;
    sf_track_note(m->sf[t], s, note, on ? (int)lroundf(vel * 127) : 0, on);
}

void synth_live_note(Mixer *m, Project *p, int t, int note, float vel, int on)
{
    if (!m || !p || t < 0 || t >= p->ntracks || !p->tracks[t].synth || !m->synth[t]) return;
    if (note < 0 || note > 127) return;
    if (p->tracks[t].midi_out[0])
        midi_out_note(p->tracks[t].midi_out, p->tracks[t].midi_ch ? p->tracks[t].midi_ch : 1,
                      note, on ? (int)lroundf(vel * 127) : 0, on, 0);
    SynthTrack *st = m->synth[t];
    if (!on) {
        synth_note_off(st, note, 1);
        return;
    }
    SynthPatch q;
    synth_sound_patch(&p->tracks[t].synth_sound, &q);
    double gain = 0.5 * sclamp(p->tracks[t].synth_sound.volume, 0, 1) * synth_output_trim(&q);
    int v = synth_start(m, p, t, note, vel, 1, &q, gain);
    if (v >= 0) st->v[v].bend = pow(2.0, p->bend * p->fx.bend_range / 12.0);   /* the wheel bends it now */
}

static struct PlugInst *track_instrument(const Mixer *m, const Project *p, int t)
{
    return t >= 0 && t < p->ntracks && p->tracks[t].instrument > 0 ? mixer_plugin(m, p->tracks[t].instrument - 1) : NULL;
}

/* The plugin a TP_PLUG parameter belongs to on a track (its rack slot's, or its instrument), or NULL. */
struct PlugInst *track_param_plugin(const Mixer *m, const Track *t, int tp, int *index)
{
    if (tp < TP_PLUG || tp >= TP_PLUG_END) return NULL;
    int slot = (tp - TP_PLUG) / 4096, ref = -1;
    *index = (tp - TP_PLUG) % 4096;
    if (slot == RACK_SLOTS) ref = t->instrument - 1;
    else if (slot < t->rack.n && t->rack.fx[slot].kind == FXR_PLUGIN) ref = (int)t->rack.fx[slot].p[0];
    return mixer_plugin(m, ref);
}

/* Macros linked to plugin parameters reach the plugin as parameter changes at their frames: at every point
 * of the macro's automation, and along a ramp at every song frame that's a multiple of PLUG_RAMP (VST3
 * plugins interpolate between them; CLAP's events are steps). The grid is the song's, not the block's, so
 * a plugin gets the same changes however the blocks fall (live and exported alike); at a block's start it's
 * sent only what it should already hold (the value at the last grid line or point), which after a jump is
 * new to it. `when` is where the track's automation is read from (the timeline, or a session slot's loop). */
#define PLUG_RAMP 16
static void plugin_automation(Mixer *m, const Project *p, int t, long when, int n)
{
    const Track *tr = &p->tracks[t];
    for (int k = 0; k < TRACK_MACROS; k++) {
        int any = 0;
        for (int j = 0; j < tr->macro[k].nlinks && j < MACRO_LINKS; j++)
            any |= tr->macro[k].link[j].param >= TP_PLUG && tr->macro[k].link[j].param < TP_PLUG_END;
        if (!any) continue;
        int first = 0, lane = p->nautos ? auto_lane(p, t, AUTO_MACRO1 + k, &first) : 0;
        enum { MAXF = 256 / PLUG_RAMP + 72 };
        int frames[MAXF], nf = 0;
        long at[MAXF];
        long held = when - ((when % PLUG_RAMP) + PLUG_RAMP) % PLUG_RAMP;   /* the grid line at or before `when` */
        int next = first;
        for (; lane && next < first + lane && p->autos[next].at <= when; next++)
            if (p->autos[next].at > held) held = p->autos[next].at;         /* or a point after it */
        frames[nf] = 0, at[nf++] = lane ? held : when;
        if (lane) {
            long g = when + (PLUG_RAMP - ((when % PLUG_RAMP) + PLUG_RAMP) % PLUG_RAMP) % PLUG_RAMP;
            if (g == when) g += PLUG_RAMP;
            for (; g < when + n && nf < MAXF; g += PLUG_RAMP) frames[nf] = (int)(g - when), at[nf++] = g;
            for (; next < first + lane && p->autos[next].at < when + n && nf < MAXF; next++)
                frames[nf] = (int)(p->autos[next].at - when), at[nf++] = p->autos[next].at;
            for (int a = 1; a < nf; a++)        /* in time order (a few: grid lines, then the points among them) */
                for (int b = a; b > 0 && frames[b - 1] > frames[b]; b--) {
                    int tf = frames[b];
                    long ta = at[b];
                    frames[b] = frames[b - 1], at[b] = at[b - 1];
                    frames[b - 1] = tf, at[b - 1] = ta;
                }
        }
        for (int fi = 0; fi < nf; fi++) {
            int f = frames[fi];
            float v = lane ? auto_at(p, t, AUTO_MACRO1 + k, at[fi], NULL) : tr->macro[k].value;
            v = v < 0 ? 0 : v > 1 ? 1 : v;
            for (int j = 0; j < tr->macro[k].nlinks && j < MACRO_LINKS; j++) {
                const MacroLink *l = &tr->macro[k].link[j];
                int i;
                struct PlugInst *pi = track_param_plugin(m, tr, l->param, &i);
                if (pi && l->has_pid) i = plug_param_index(pi, l->pid);   /* by its id, wherever it is in the list now */
                const PlugParam *q = plug_param(pi, i);
                if (!q) continue;
                double want = l->lo + (l->hi - l->lo) * v;
                if (q->stepped) want = round(want);
                if (fabs(want - plug_get_audio(pi, i)) > 1e-6 * (fabs(q->max - q->min) + 1e-9)) plug_set_audio_at(pi, i, want, f);
            }
        }
    }
}

/* Where track t's automation is read from at frame `at`: the timeline, or the stretch a session slot loops. */
static long automation_time(const Project *p, int t, long at, int clips, int voices)
{
    if (voices && clips && p->sess_mode != SESS_ONLY_TIMELINE && p->sess_play[t] >= 0 && p->sess_play[t] < p->nscenes &&
        p->slots[t][p->sess_play[t]].kind == SLOT_RANGE) {
        const Slot *sl = &p->slots[t][p->sess_play[t]];
        long L = slot_frames(p, sl, p->sess_at[t]), into = at - p->sess_at[t];
        if (L > 0 && into >= 0) return meter_bar_frame(p, sl->bar) + into % L;
    }
    return at;
}

static void add_clip(Mixer *m, const Project *p, const Clip *cl, long start, int n)
{
    if (cl->pattern > 0) {
        sf_clip_events(m, p, cl, start, n);
        midi_clip_events(p, cl, start, n);
        if (cl->track >= 0 && cl->track < p->ntracks && p->tracks[cl->track].synth) {
            synth_clip_events(m, p, cl, start, n);
            return;
        }
        struct PlugInst *pi = track_instrument(m, p, cl->track);
        if (pi) pattern_events(pi, p, cl, start, n, m->inst_back[cl->track]);
        else add_pattern(m, p, cl, start, n);
        return;
    }
    if (cl->pattern < 0) {
        add_drums(m, p, cl, start, n);
        return;
    }
    long a = start > cl->start ? start : cl->start;
    long b = start + n < cl->start + cl->length ? start + n : cl->start + cl->length;
    if (a >= b) return;
    const Sample *s = &p->samples[cl->sample];
    float *out = m->trk[cl->track];
    float gain = cl->gain_db == 0 ? 1.0f : powf(10.0f, cl->gain_db / 20.0f);
    const float *data = s->data;
    const BendMap *bm = NULL;
    if (cl->bend) {                          /* a pitch curve: a render that keeps the timing, or tape */
        const Bend *bd = bend_find_c(p, cl->bend);
        if (bd && bd->keep_time) {
            const float *sh = bend_shifted(p, cl->bend, cl->sample);
            if (sh) data = sh;
        } else if (bd) {
            bm = bend_map(p, cl->bend);
        }
    }
    for (long f = a; f < b; f++) {
        long rel = f - cl->start, src = cl->offset + rel;
        float fr = 0;
        if (bm) {
            double pos = bend_warp(bm, (double)(cl->offset + rel));
            src = (long)floor(pos);
            fr = (float)(pos - src);
            if (src >= s->frames - 1) continue;
        }
        if (src < 0 || src >= s->frames) continue;
        float g = gain;
        long right = cl->length - 1 - rel;
        if (rel < CLIP_EDGE) g *= (float)rel / CLIP_EDGE;
        if (right < CLIP_EDGE) g *= (float)right / CLIP_EDGE;
        if (cl->fade_in > 0 && rel < cl->fade_in) g *= (float)rel / cl->fade_in;
        if (cl->fade_out > 0 && right < cl->fade_out) g *= (float)right / cl->fade_out;
        if (fr > 0) {
            out[2 * (f - start)] += (data[2 * src] + (data[2 * src + 2] - data[2 * src]) * fr) * g;
            out[2 * (f - start) + 1] += (data[2 * src + 1] + (data[2 * src + 3] - data[2 * src + 1]) * fr) * g;
        } else {
            out[2 * (f - start)] += data[2 * src] * g;
            out[2 * (f - start) + 1] += data[2 * src + 1] * g;
        }
    }
}

long slot_frames(const Project *p, const Slot *s, long at)
{
    if (s->kind == SLOT_RANGE) {
        long a = meter_bar_frame(p, s->bar);
        return meter_beats_frame(p, meter_beats(p, a) + s->beats) - a;
    }
    return (long)(s->beats * 60.0 / meter_bpm_at(p, at) * SR);
}

void session_reset(Project *p)
{
    for (int t = 0; t < MAX_TRACKS; t++) {
        p->sess_play[t] = SESS_TIMELINE;
        p->sess_q[t] = SESS_NONE;
        p->sess_at[t] = p->sess_q_at[t] = 0;
        p->sess_q_wrap[t] = 0;
    }
}

/* A track's launched slot, as copies of clips placed pass after pass from when it was launched. */
static void add_session(Mixer *m, const Project *p, int t, long start, int n)
{
    int sc = p->sess_play[t];
    if (sc < 0 || sc >= p->nscenes) return;
    const Slot *sl = &p->slots[t][sc];
    long at = p->sess_at[t], L = slot_frames(p, sl, at);
    if (sl->kind == SLOT_EMPTY || L < 64) return;
    /* the passes this block touches (and the one before, ringing on); before the launch too, so moving
     * the playhead back keeps the loop going in step */
    long k0 = (long)floor((double)(start - at) / L) - 1, k1 = (long)floor((double)(start + n - at) / L);
    for (long k = k0; k <= k1; k++) {
        long pass = at + k * L;
        if (sl->kind == SLOT_CLIP) {
            Clip c = sl->clip;
            c.track = t;
            c.start = pass;
            long room = c.pattern ? L : p->samples[c.sample].frames - c.offset;
            c.length = room < L ? room : L;
            if (c.length > 0) add_clip(m, p, &c, start, n);
        } else {                                 /* the timeline's own clips between a and a + L, moved here */
            long a = meter_bar_frame(p, sl->bar), z = a + L;
            for (int ci = 0; ci < p->nclips; ci++) {
                Clip c = p->clips[ci];
                if (c.track != t || c.start >= z || c.start + c.length <= a) continue;
                if (c.start < a) {
                    long cut = a - c.start;
                    c.start = a;
                    c.offset += cut;
                    c.length -= cut;
                    c.fade_in = 0;
                }
                if (c.start + c.length > z) {
                    c.length = z - c.start;
                    c.fade_out = 0;
                }
                c.start += pass - a;
                add_clip(m, p, &c, start, n);
            }
        }
    }
}

static void add_clips(Mixer *m, const Project *p, long start, int n, int live)
{
    int session = live && p->sess_mode != SESS_ONLY_TIMELINE, timeline = !live || p->sess_mode != SESS_ONLY_SESSION;
    for (int c = 0; c < p->nclips && timeline; c++) {
        const Clip *cl = &p->clips[c];
        if (cl->track < 0 || cl->track >= p->ntracks) continue;
        if (session && p->sess_play[cl->track] != SESS_TIMELINE) continue;   /* the track is playing the session */
        add_clip(m, p, cl, start, n);
    }
    for (int t = 0; session && t < p->ntracks; t++)
        if (p->sess_play[t] >= 0) add_session(m, p, t, start, n);
}

#define VOICE_FADE (SR / 100)       /* matches voice_stop in audio.c */

static void add_voices(Mixer *m, Project *p, int frames)
{
    double bend = pow(2.0, p->bend * p->fx.bend_range / 12.0);
    for (int k = 0; k < MAX_VOICES; k++) {
        Voice *v = &p->voices[k];
        if (!v->active) continue;
        if (v->sample >= p->nsamples) {
            v->active = 0;
            continue;
        }
        const Sample *s = &p->samples[v->sample];
        int t = v->track >= 0 && v->track < p->ntracks ? v->track : 0;
        float *out = m->trk[t];
        float pl = v->pan <= 0 ? 1 : 1 - v->pan, pr = v->pan >= 0 ? 1 : 1 + v->pan;
        long n = s->frames;
        double step = v->step * bend;
        for (int i = 0; i < frames; i++) {
            if (v->pos >= n - 1) {
                if (!v->loop || n < 2) {
                    v->active = 0;
                    break;
                }
                v->pos -= n - 1;
            }
            long a = (long)v->pos;
            float tt = (float)(v->pos - a), g = v->gain;
            if (v->fade) {
                g *= (float)v->fade / VOICE_FADE;
                if (--v->fade == 0) {
                    v->active = 0;
                    break;
                }
            }
            float l = s->data[2 * a] + (s->data[2 * a + 2] - s->data[2 * a]) * tt;
            float r = s->data[2 * a + 1] + (s->data[2 * a + 3] - s->data[2 * a + 1]) * tt;
            out[2 * i] += l * g * pl;
            out[2 * i + 1] += r * g * pr;
            v->pos += step;
        }
    }
}

/* ---------------------------------------------------------------- per-track effects */

static void biquad_set(Biquad *q, int kind, double f, double gain_db, int rate)
{
    double A = pow(10.0, gain_db / 40.0), w = 2 * PI_F * f / rate, cs = cos(w), sn = sin(w);
    double b0, b1, b2, a0, a1, a2;
    if (kind == 1) {                             /* peak, Q 0.8 */
        double al = sn / (2 * 0.8);
        b0 = 1 + al * A; b1 = -2 * cs; b2 = 1 - al * A;
        a0 = 1 + al / A; a1 = -2 * cs; a2 = 1 - al / A;
    } else {                                     /* shelves, slope 1 */
        double al = sn / 2 * sqrt(2.0), sa = 2 * sqrt(A) * al;
        if (kind == 0) {
            b0 = A * ((A + 1) - (A - 1) * cs + sa); b1 = 2 * A * ((A - 1) - (A + 1) * cs);
            b2 = A * ((A + 1) - (A - 1) * cs - sa); a0 = (A + 1) + (A - 1) * cs + sa;
            a1 = -2 * ((A - 1) + (A + 1) * cs);     a2 = (A + 1) + (A - 1) * cs - sa;
        } else {
            b0 = A * ((A + 1) + (A - 1) * cs + sa); b1 = -2 * A * ((A - 1) + (A + 1) * cs);
            b2 = A * ((A + 1) + (A - 1) * cs - sa); a0 = (A + 1) - (A - 1) * cs + sa;
            a1 = 2 * ((A - 1) - (A + 1) * cs);      a2 = (A + 1) - (A - 1) * cs - sa;
        }
    }
    q->b0 = b0 / a0; q->b1 = b1 / a0; q->b2 = b2 / a0; q->a1 = a1 / a0; q->a2 = a2 / a0;
}

static void biquad_run(Biquad *q, float *buf, int n)
{
    for (int i = 0; i < n; i++)
        for (int c = 0; c < 2; c++) {
            double x = buf[2 * i + c], y = q->b0 * x + q->z1[c];
            q->z1[c] = q->b1 * x - q->a1 * y + q->z2[c];
            q->z2[c] = q->b2 * x - q->a2 * y;
            buf[2 * i + c] = (float)y;
        }
}

static void process_track(Mixer *m, const Project *p, int t, const Track *tr, float *b, int n)
{
    if (tr->drive > 0.001f) {                    /* soft saturation, level-matched at the top */
        float k = 1 + 9 * tr->drive * tr->drive, norm = 1.0f / tanhf(k), makeup = 1 / (1 + 0.6f * tr->drive);
        for (int i = 0; i < 2 * n; i++) b[i] = tanhf(k * b[i]) * norm * makeup;
    }
    if (fabsf(tr->eq[0]) > 0.05f || fabsf(tr->eq[1]) > 0.05f || fabsf(tr->eq[2]) > 0.05f) {
        static const double freq[3] = {150, 1000, 6000};
        for (int band = 0; band < 3; band++) {
            if (!m->eq_ready[t] || m->eq_set[t][band] != tr->eq[band]) {
                biquad_set(&m->eq[t][band], band, freq[band], tr->eq[band], m->rate);
                m->eq_set[t][band] = tr->eq[band];
            }
        }
        m->eq_ready[t] = 1;
        for (int band = 0; band < 3; band++)
            if (fabsf(tr->eq[band]) > 0.05f) biquad_run(&m->eq[t][band], b, n);
    }
    if (tr->filter != FILT_OFF) {
        double fc = tr->cutoff;
        if (t == p->inst_track && p->modwheel > 0) fc *= pow(2.0, 7.0 * p->modwheel);   /* mod wheel opens it */
        if (fc < 20) fc = 20;
        if (fc > 0.45 * m->rate) fc = 0.45 * m->rate;
        double g = tan(PI_F * fc / m->rate), k = 2 - 1.94 * tr->reso;
        double a1 = 1 / (1 + g * (g + k)), a2 = g * a1, a3 = g * a2;
        for (int c = 0; c < 2; c++) {
            double ic1 = m->ic1[t][c], ic2 = m->ic2[t][c];
            for (int i = 0; i < n; i++) {
                double v0 = b[2 * i + c], v3 = v0 - ic2;
                double v1 = a1 * ic1 + a2 * v3, v2 = ic2 + a2 * ic1 + a3 * v3;
                ic1 = 2 * v1 - ic1;
                ic2 = 2 * v2 - ic2;
                double y = tr->filter == FILT_LOW ? v2 : tr->filter == FILT_BAND ? v1 * k : v0 - k * v1 - v2;
                b[2 * i + c] = (float)y;
            }
            m->ic1[t][c] = ic1;
            m->ic2[t][c] = ic2;
        }
    }
    if (tr->comp_on) {                           /* the track's compressor: like the master's */
        double th = tr->comp_thresh, ratio = tr->comp_ratio > 1 ? tr->comp_ratio : 1;
        double att = exp(-1.0 / (fmax(0.1, tr->comp_attack) * 0.001 * m->rate));
        double rel = exp(-1.0 / (fmax(1, tr->comp_release) * 0.001 * m->rate));
        double makeup = pow(10, tr->comp_makeup / 20), gr = 0, env = m->tcomp_env[t];
        for (int i = 0; i < n; i++) {
            double x = fmax(fabs(b[2 * i]), fabs(b[2 * i + 1]));
            double db = x > 1e-9 ? 20 * log10(x) : -180, over = db - th, want = over > 0 ? over * (1 - 1 / ratio) : 0;
            env = want > env ? want + (env - want) * att : want + (env - want) * rel;
            double g = pow(10, -env / 20) * makeup;
            b[2 * i] *= (float)g;
            b[2 * i + 1] *= (float)g;
            gr = fmax(gr, env);
        }
        m->tcomp_env[t] = env;
        m->tcomp_gr[t] = gr;
    } else {
        m->tcomp_env[t] = m->tcomp_gr[t] = 0;
    }
    if (fabsf(tr->width - 1) > 0.001f) {          /* stereo width: the sides up or down against the middle */
        float w = tr->width < 0 ? 0 : tr->width > 2 ? 2 : tr->width;
        for (int i = 0; i < n; i++) {
            float mid = 0.5f * (b[2 * i] + b[2 * i + 1]), side = 0.5f * (b[2 * i] - b[2 * i + 1]) * w;
            b[2 * i] = mid + side;
            b[2 * i + 1] = mid - side;
        }
    }
}

float mixer_track_gr(const Mixer *m, int track)
{
    return m && track >= 0 && track < MAX_TRACKS ? (float)m->tcomp_gr[track] : 0;
}

/* ---------------------------------------------------------------- shared effects */

static void run_delay(Mixer *m, const Project *p, long at, const float *in, float *out, int n)
{
    const MasterFx *fx = &p->fx;
    long d = (long)(DELAY_BEATS[fx->delay_div % DELAY_DIVS] * 60.0 / meter_bpm_at(p, at) * m->rate);   /* in time where it is */
    if (d < 1) d = 1;
    if (d > m->dlen - 1) d = m->dlen - 1;
    float fb = fx->delay_feedback > 0.95f ? 0.95f : fx->delay_feedback;
    float tone = 0.05f + 0.95f * fx->delay_tone * fx->delay_tone;
    for (int i = 0; i < n; i++) {
        long rd = (m->dpos - d + m->dlen) % m->dlen;
        float yl = m->dl[0][rd], yr = m->dl[1][rd];
        m->dlp[0] += tone * (yl - m->dlp[0]);
        m->dlp[1] += tone * (yr - m->dlp[1]);
        if (fx->pingpong) {                      /* echoes bounce left, right, left... */
            m->dl[0][m->dpos] = 0.5f * (in[2 * i] + in[2 * i + 1]) + fb * m->dlp[1];
            m->dl[1][m->dpos] = fb * m->dlp[0];
        } else {
            m->dl[0][m->dpos] = in[2 * i] + fb * m->dlp[0];
            m->dl[1][m->dpos] = in[2 * i + 1] + fb * m->dlp[1];
        }
        m->dpos = (m->dpos + 1) % m->dlen;
        out[2 * i] += fx->delay_level * m->dlp[0];
        out[2 * i + 1] += fx->delay_level * m->dlp[1];
    }
}

static void run_reverb(Mixer *m, const Project *p, const float *in, float *out, int n)
{
    const MasterFx *fx = &p->fx;
    float feedback = 0.7f + 0.28f * fx->reverb_size, damp = 0.4f * fx->reverb_damp;
    for (int i = 0; i < n; i++) {
        float x = (in[2 * i] + in[2 * i + 1]) * 0.015f;
        for (int c = 0; c < 2; c++) {
            float acc = 0;
            for (int k = 0; k < NCOMB; k++) {
                Comb *cb = &m->comb[c][k];
                float y = cb->buf[cb->pos];
                cb->lp = y * (1 - damp) + cb->lp * damp;
                cb->buf[cb->pos] = x + cb->lp * feedback;
                if (++cb->pos >= cb->len) cb->pos = 0;
                acc += y;
            }
            for (int k = 0; k < NAP; k++) {
                Allpass *a = &m->ap[c][k];
                float bo = a->buf[a->pos];
                a->buf[a->pos] = acc + bo * 0.5f;
                acc = bo - acc;
                if (++a->pos >= a->len) a->pos = 0;
            }
            out[2 * i + c] += fx->reverb_level * acc * 3.0f;
        }
    }
}

/* ---------------------------------------------------------------- effect racks
 *
 * A track's rack runs after its strip; a bus's is all it has (the delay and reverb buses run their
 * built-in effect first). Each effect's state is made the first time it plays and made again if its
 * kind changes. */

static const char *const FILT_CHOICES[] = {"Low-pass", "High-pass", "Band-pass", NULL};
static const char *const ONOFF[] = {"Off", "On", NULL};

const RackKind RACK_KINDS[FXR_KINDS] = {
    [FXR_EQ] = {"EQ", "Three bands: low shelf, mid peak, high shelf", 3, {"Low", "Mid", "High"},
                {-15, -15, -15}, {15, 15, 15}, {0, 0, 0}, {"%+.1f dB", "%+.1f dB", "%+.1f dB"}, {0}, {NULL}},
    [FXR_FILTER] = {"Filter", "A resonant filter", 3, {"Type", "Cutoff", "Resonance"}, {0, 20, 0}, {2, 20000, 1},
                    {0, 1200, 0.3f}, {NULL, "%.0f Hz", "%.2f"}, {0, 1, 0}, {FILT_CHOICES}},
    [FXR_DRIVE] = {"Drive", "Saturation, with a tone control and a dry/wet mix", 3, {"Amount", "Tone", "Mix"},
                   {0, 0, 0}, {1, 1, 1}, {0.4f, 0.7f, 1}, {"%.2f", "%.2f", "%.2f"}, {0}, {NULL}},
    [FXR_COMP] = {"Compressor", "Evens out the level", 5, {"Threshold", "Ratio", "Attack", "Release", "Makeup"},
                  {-48, 1, 0.5f, 20, 0}, {0, 20, 200, 2000, 24}, {-18, 4, 10, 150, 0},
                  {"%.0f dB", "%.1f:1", "%.0f ms", "%.0f ms", "%+.1f dB"}, {0}, {NULL}},
    [FXR_DELAY] = {"Delay", "Echoes in time with the tempo", 5, {"Time", "Feedback", "Tone", "Mix", "Ping-pong"},
                   {0, 0, 0, 0, 0}, {DELAY_DIVS - 1, 0.95f, 1, 1, 1}, {2, 0.35f, 0.5f, 0.3f, 0},
                   {NULL, "%.2f", "%.2f", "%.2f", NULL}, {0}, {DELAY_NAMES, NULL, NULL, NULL, ONOFF}},
    [FXR_REVERB] = {"Reverb", "A room around it", 3, {"Size", "Damping", "Mix"}, {0, 0, 0}, {1, 1, 1},
                    {0.6f, 0.4f, 0.3f}, {"%.2f", "%.2f", "%.2f"}, {0}, {NULL}},
    [FXR_CHORUS] = {"Chorus", "Thickens it with slowly moving copies", 3, {"Rate", "Depth", "Mix"},
                    {0.05f, 0, 0}, {5, 1, 1}, {0.8f, 0.5f, 0.5f}, {"%.2f Hz", "%.2f", "%.2f"}, {1, 0, 0}, {NULL}},
    [FXR_PHASER] = {"Phaser", "Sweeping notches", 4, {"Rate", "Depth", "Feedback", "Mix"}, {0.05f, 0, 0, 0},
                    {5, 1, 0.9f, 1}, {0.4f, 0.7f, 0.5f, 0.5f}, {"%.2f Hz", "%.2f", "%.2f", "%.2f"}, {1, 0, 0, 0}, {NULL}},
    [FXR_CRUSH] = {"Bitcrusher", "Fewer bits and a lower sample rate: grit", 3, {"Bits", "Downsample", "Mix"},
                   {2, 1, 0}, {16, 32, 1}, {8, 4, 1}, {"%.0f bits", "x%.0f", "%.2f"}, {0}, {NULL}},
    [FXR_GATE] = {"Gate", "Silences it below a level", 3, {"Threshold", "Release", "Floor"}, {-80, 5, -80},
                  {0, 1000, 0}, {-40, 80, -80}, {"%.0f dB", "%.0f ms", "%.0f dB"}, {0}, {NULL}},
};

const RackKind RACK_PLUGIN_KIND = {"Plugin", "A CLAP plugin", 0, {NULL}, {0}, {0}, {0}, {NULL}, {0}, {NULL}};

void rack_fx_init(RackFx *f, int kind)
{
    memset(f, 0, sizeof *f);
    f->kind = kind < 0 || kind >= FXR_KINDS ? FXR_EQ : kind;
    f->on = 1;
    for (int k = 0; k < RACK_KINDS[f->kind].np; k++) f->p[k] = RACK_KINDS[f->kind].def[k];
}

void project_buses_default(Project *p)
{
    memset(p->buses, 0, sizeof p->buses);
    p->nbuses = 2;
    snprintf(p->buses[BUS_DELAY].name, sizeof p->buses[0].name, "Delay");
    snprintf(p->buses[BUS_REVERB].name, sizeof p->buses[0].name, "Reverb");
    for (int b = 0; b < MAX_BUSES; b++) p->buses[b].volume = 1;
}

int track_param_valid(int tp)
{
    return (tp >= 0 && tp < TP_COUNT) || (tp >= TP_RACK && tp < TP_RACK + RACK_SLOTS * FXR_PARAMS) ||
           (tp >= TP_PLUG && tp < TP_PLUG_END);
}

int track_param_info(const Track *t, int tp, char *name, size_t nlen, float *lo, float *hi, int *log, const char **fmt)
{
    if (tp >= 0 && tp < TP_COUNT) {
        const TrackParamInfo *pi = &TRACK_PARAMS[tp];
        if (name) snprintf(name, nlen, "%s", pi->name);
        *lo = pi->lo, *hi = pi->hi, *log = pi->log;
        if (fmt) *fmt = pi->fmt;
        return 1;
    }
    if (tp < TP_RACK || tp >= TP_RACK + RACK_SLOTS * FXR_PARAMS) return 0;
    int slot = (tp - TP_RACK) / FXR_PARAMS, k = (tp - TP_RACK) % FXR_PARAMS;
    int kind = t && slot < t->rack.n ? t->rack.fx[slot].kind : -1;
    if (kind < 0 || k >= RACK_KIND(kind)->np) {   /* (an effect taken out since: keep the link harmless) */
        if (name) snprintf(name, nlen, "Rack %d: (empty)", slot + 1);
        *lo = 0, *hi = 1, *log = 0;
        if (fmt) *fmt = "%.2f";
        return 1;
    }
    const RackKind *rk = RACK_KIND(kind);
    if (name) snprintf(name, nlen, "Rack %d: %s %s", slot + 1, rk->name, rk->pname[k]);
    *lo = rk->lo[k], *hi = rk->hi[k], *log = rk->log[k];
    if (fmt) *fmt = rk->fmt[k] ? rk->fmt[k] : "%.0f";
    return 1;
}

typedef struct RackState {
    int kind;
    Biquad eq[3];
    float eqset[3];
    int eq_ready;
    double ic1[2], ic2[2];                       /* filter */
    double env, gain;                            /* compressor, gate */
    float *buf[2];                               /* delay, chorus */
    long len, pos;
    float lp[2];
    Comb comb[2][NCOMB];                         /* reverb */
    Allpass ap[2][NAP];
    double ph;                                   /* LFO */
    double apz[2][6], fbv[2];                    /* phaser */
    float hold[2];                               /* bitcrusher */
    double cnt;
} RackState;

static void rack_state_free(RackState *r)
{
    if (!r) return;
    free(r->buf[0]);
    free(r->buf[1]);
    for (int c = 0; c < 2; c++) {
        for (int i = 0; i < NCOMB; i++) free(r->comb[c][i].buf);
        for (int i = 0; i < NAP; i++) free(r->ap[c][i].buf);
    }
    free(r);
}

/* A rack effect's state is made and freed on the main thread (mixer_racks_sync), never the audio thread:
 * rack_state only finds it. An effect added while playing lets the sound through until it's ready. */
static RackState *rack_state(Mixer *m, int owner, int slot, int kind)
{
    RackState *r = m->rst[owner][slot];
    return r && r->kind == kind ? r : NULL;
}

static RackState *rack_state_make(Mixer *m, int kind)
{
    RackState *r = calloc(1, sizeof *r);
    if (!r) return NULL;
    r->kind = kind;
    r->gain = 1;
    if (kind == FXR_DELAY || kind == FXR_CHORUS) {
        r->len = kind == FXR_DELAY ? (long)DELAY_SECONDS * m->rate : m->rate / 20;   /* 4 s, or 50 ms */
        for (int c = 0; c < 2; c++) r->buf[c] = calloc((size_t)r->len, sizeof(float));
        if (!r->buf[0] || !r->buf[1]) r->len = 0;
    } else if (kind == FXR_REVERB) {
        double scale = m->rate / 44100.0;
        for (int c = 0; c < 2; c++) {
            for (int i = 0; i < NCOMB; i++) {
                r->comb[c][i].len = (int)((COMB_TUNING[i] + 23 * c) * scale);
                r->comb[c][i].buf = calloc((size_t)r->comb[c][i].len, sizeof(float));
            }
            for (int i = 0; i < NAP; i++) {
                r->ap[c][i].len = (int)((AP_TUNING[i] + 23 * c) * scale);
                r->ap[c][i].buf = calloc((size_t)r->ap[c][i].len, sizeof(float));
            }
        }
    }
    return r;
}

void mixer_racks_sync(Mixer *m, const Project *p, void (*lock)(int on))
{
    for (int owner = 0; owner < MAX_TRACKS + MAX_BUSES; owner++) {
        const Rack *rk = owner < MAX_TRACKS ? (owner < p->ntracks ? &p->tracks[owner].rack : NULL)
                                            : (owner - MAX_TRACKS < p->nbuses ? &p->buses[owner - MAX_TRACKS].rack : NULL);
        for (int s = 0; s < RACK_SLOTS; s++) {
            int want = rk && s < rk->n && rk->fx[s].kind >= 0 && rk->fx[s].kind < FXR_KINDS ? rk->fx[s].kind : -1;
            RackState *cur = m->rst[owner][s];
            if ((cur ? cur->kind : -1) == want) continue;
            RackState *made = want >= 0 ? rack_state_make(m, want) : NULL;
            if (lock) lock(1);
            m->rst[owner][s] = made;
            if (lock) lock(0);
            rack_state_free(cur);
        }
    }
}

static void rack_run(Mixer *m, const Project *p, long at, int owner, const Rack *rk, float *b, int n)
{
    for (int s = 0; s < rk->n && s < RACK_SLOTS; s++) {
        const RackFx *f = &rk->fx[s];
        if (f->on && f->kind == FXR_PLUGIN) {
            plug_process(mixer_plugin(m, (int)f->p[0]), b, n, at, meter_beats(p, at), meter_bpm_at(p, at), m->next_start >= 0);
            continue;
        }
        if (!f->on || f->kind < 0 || f->kind >= FXR_KINDS) continue;
        RackState *r = rack_state(m, owner, s, f->kind);
        if (!r) continue;
        const float *q = f->p;
        switch (f->kind) {
        case FXR_EQ: {
            static const double freq[3] = {150, 1000, 6000};
            for (int band = 0; band < 3; band++)
                if (!r->eq_ready || r->eqset[band] != q[band]) {
                    biquad_set(&r->eq[band], band, freq[band], q[band], m->rate);
                    r->eqset[band] = q[band];
                }
            r->eq_ready = 1;
            for (int band = 0; band < 3; band++)
                if (fabsf(q[band]) > 0.05f) biquad_run(&r->eq[band], b, n);
            break;
        }
        case FXR_FILTER: {
            int type = (int)lroundf(q[0]);
            double fc = q[1] < 20 ? 20 : q[1] > 0.45 * m->rate ? 0.45 * m->rate : q[1];
            double g = tan(PI_F * fc / m->rate), k = 2 - 1.94 * q[2];
            double a1 = 1 / (1 + g * (g + k)), a2 = g * a1, a3 = g * a2;
            for (int c = 0; c < 2; c++)
                for (int i = 0; i < n; i++) {
                    double v0 = b[2 * i + c], v3 = v0 - r->ic2[c];
                    double v1 = a1 * r->ic1[c] + a2 * v3, v2 = r->ic2[c] + a2 * r->ic1[c] + a3 * v3;
                    r->ic1[c] = 2 * v1 - r->ic1[c];
                    r->ic2[c] = 2 * v2 - r->ic2[c];
                    b[2 * i + c] = (float)(type == 0 ? v2 : type == 2 ? v1 * k : v0 - k * v1 - v2);
                }
            break;
        }
        case FXR_DRIVE: {
            float kd = 1 + 9 * q[0] * q[0], norm = 1.0f / tanhf(kd), makeup = 1 / (1 + 0.6f * q[0]);
            float tone = 0.05f + 0.95f * q[1] * q[1];
            for (int i = 0; i < n; i++)
                for (int c = 0; c < 2; c++) {
                    float x = b[2 * i + c], y = tanhf(kd * x) * norm * makeup;
                    r->lp[c] += tone * (y - r->lp[c]);
                    b[2 * i + c] = x + q[2] * (r->lp[c] - x);
                }
            break;
        }
        case FXR_COMP: {
            double th = q[0], ratio = q[1] > 1 ? q[1] : 1;
            double att = exp(-1.0 / (fmax(0.1, q[2]) * 0.001 * m->rate)), rel = exp(-1.0 / (fmax(1, q[3]) * 0.001 * m->rate));
            double makeup = pow(10, q[4] / 20), env = r->env;
            for (int i = 0; i < n; i++) {
                double x = fmax(fabs(b[2 * i]), fabs(b[2 * i + 1]));
                double db = x > 1e-9 ? 20 * log10(x) : -180, over = db - th, want = over > 0 ? over * (1 - 1 / ratio) : 0;
                env = want > env ? want + (env - want) * att : want + (env - want) * rel;
                double g = pow(10, -env / 20) * makeup;
                b[2 * i] *= (float)g;
                b[2 * i + 1] *= (float)g;
            }
            r->env = env;
            break;
        }
        case FXR_DELAY: {
            if (!r->len) break;
            int div = (int)lroundf(q[0]);
            div = div < 0 ? 0 : div >= DELAY_DIVS ? DELAY_DIVS - 1 : div;
            long d = (long)(DELAY_BEATS[div] * 60.0 / meter_bpm_at(p, at) * m->rate);
            d = d < 1 ? 1 : d > r->len - 1 ? r->len - 1 : d;
            float fb = q[1] > 0.95f ? 0.95f : q[1], tone = 0.05f + 0.95f * q[2] * q[2];
            int ping = q[4] > 0.5f;
            for (int i = 0; i < n; i++) {
                long rd = (r->pos - d + r->len) % r->len;
                r->lp[0] += tone * (r->buf[0][rd] - r->lp[0]);
                r->lp[1] += tone * (r->buf[1][rd] - r->lp[1]);
                if (ping) {
                    r->buf[0][r->pos] = 0.5f * (b[2 * i] + b[2 * i + 1]) + fb * r->lp[1];
                    r->buf[1][r->pos] = fb * r->lp[0];
                } else {
                    r->buf[0][r->pos] = b[2 * i] + fb * r->lp[0];
                    r->buf[1][r->pos] = b[2 * i + 1] + fb * r->lp[1];
                }
                r->pos = (r->pos + 1) % r->len;
                b[2 * i] += q[3] * r->lp[0];
                b[2 * i + 1] += q[3] * r->lp[1];
            }
            break;
        }
        case FXR_REVERB: {
            if (!r->comb[0][0].buf) break;
            float feedback = 0.7f + 0.28f * q[0], damp = 0.4f * q[1];
            for (int i = 0; i < n; i++) {
                float x = (b[2 * i] + b[2 * i + 1]) * 0.015f;
                for (int c = 0; c < 2; c++) {
                    float acc = 0;
                    for (int k = 0; k < NCOMB; k++) {
                        Comb *cb = &r->comb[c][k];
                        float y = cb->buf[cb->pos];
                        cb->lp = y * (1 - damp) + cb->lp * damp;
                        cb->buf[cb->pos] = x + cb->lp * feedback;
                        if (++cb->pos >= cb->len) cb->pos = 0;
                        acc += y;
                    }
                    for (int k = 0; k < NAP; k++) {
                        Allpass *a = &r->ap[c][k];
                        float bo = a->buf[a->pos];
                        a->buf[a->pos] = acc + bo * 0.5f;
                        acc = bo - acc;
                        if (++a->pos >= a->len) a->pos = 0;
                    }
                    b[2 * i + c] = b[2 * i + c] * (1 - q[2]) + q[2] * acc * 3.0f;
                }
            }
            break;
        }
        case FXR_CHORUS: {
            if (!r->len) break;
            double inc = q[0] / m->rate;
            for (int i = 0; i < n; i++) {
                for (int c = 0; c < 2; c++) r->buf[c][r->pos] = b[2 * i + c];
                for (int c = 0; c < 2; c++) {
                    double lfo = sin(2 * PI_F * (r->ph + 0.25 * c));
                    double dly = (0.012 + 0.008 * q[1] * lfo) * m->rate;   /* 4..20 ms, a quarter turn apart */
                    double rp = r->pos - dly;
                    while (rp < 0) rp += r->len;
                    long i0 = (long)rp;
                    double fr = rp - i0;
                    float y = (float)(r->buf[c][i0 % r->len] * (1 - fr) + r->buf[c][(i0 + 1) % r->len] * fr);
                    b[2 * i + c] = b[2 * i + c] * (1 - q[2]) + y * q[2];
                }
                r->pos = (r->pos + 1) % r->len;
                r->ph += inc;
                if (r->ph >= 1) r->ph -= 1;
            }
            break;
        }
        case FXR_PHASER: {
            double inc = q[0] / m->rate;
            for (int i = 0; i < n; i++) {
                double lfo = 0.5 + 0.5 * sin(2 * PI_F * r->ph);
                double fc = 200 * pow(10.0, lfo * q[1]);              /* 200 Hz .. 2 kHz, swept */
                double t = tan(PI_F * fc / m->rate), a = (t - 1) / (t + 1);
                for (int c = 0; c < 2; c++) {
                    double x = b[2 * i + c] + q[2] * r->fbv[c], y = x;
                    for (int k = 0; k < 6; k++) {                     /* six first-order allpasses */
                        double z = a * y + r->apz[c][k];
                        r->apz[c][k] = y - a * z;
                        y = z;
                    }
                    r->fbv[c] = y;
                    b[2 * i + c] = (float)(b[2 * i + c] * (1 - q[3]) + y * q[3]);
                }
                r->ph += inc;
                if (r->ph >= 1) r->ph -= 1;
            }
            break;
        }
        case FXR_CRUSH: {
            float levels = powf(2, q[0] - 1);
            double step = q[1] < 1 ? 1 : q[1];
            for (int i = 0; i < n; i++) {
                r->cnt += 1;
                if (r->cnt >= step) {
                    r->cnt -= step;
                    for (int c = 0; c < 2; c++) r->hold[c] = roundf(b[2 * i + c] * levels) / levels;
                }
                for (int c = 0; c < 2; c++) b[2 * i + c] = b[2 * i + c] * (1 - q[2]) + r->hold[c] * q[2];
            }
            break;
        }
        case FXR_GATE: {
            double th = pow(10, q[0] / 20), floor_g = pow(10, q[2] / 20);
            double att = exp(-1.0 / (0.001 * m->rate)), rel = exp(-1.0 / (fmax(1, q[1]) * 0.001 * m->rate));
            for (int i = 0; i < n; i++) {
                double x = fmax(fabs(b[2 * i]), fabs(b[2 * i + 1]));
                r->env = x > r->env ? x : r->env * 0.9995;
                double want = r->env > th ? 1 : floor_g;
                r->gain = want > r->gain ? want + (r->gain - want) * att : want + (r->gain - want) * rel;
                b[2 * i] *= (float)r->gain;
                b[2 * i + 1] *= (float)r->gain;
            }
            break;
        }
        }
    }
}

void mixer_bus_levels(Mixer *m, float out[][2])
{
    for (int b = 0; b < MAX_BUSES; b++) {
        out[b][0] = m ? m->bus_peak[b][0] : 0;
        out[b][1] = m ? m->bus_peak[b][1] : 0;
        if (m) m->bus_peak[b][0] = m->bus_peak[b][1] = 0;
    }
}

/* a bus's output into the mix: its rack, then its fader and pan (the plain case adds as is, as before buses) */
static void bus_out(Mixer *m, const Project *p, long at, int b, float *in, float *o, int n)
{
    const Bus *bs = &p->buses[b];
    if (bs->rack.n) rack_run(m, p, at, MAX_TRACKS + b, &bs->rack, in, n);
    if (bs->mute) return;
    int plain = bs->volume == 1 && bs->pan == 0;
    double ang = (bs->pan + 1) * PI_F / 4;
    float gl = plain ? 1 : bs->volume * (float)(cos(ang) * 1.41421356), gr = plain ? 1 : bs->volume * (float)(sin(ang) * 1.41421356);
    if (!m->bg_ready[b]) {
        m->bgl[b] = gl;
        m->bgr[b] = gr;
        m->bg_ready[b] = 1;
    }
    for (int i = 0; i < n; i++) {
        float L, R;
        if (plain && m->bgl[b] == 1 && m->bgr[b] == 1) {
            L = in[2 * i];
            R = in[2 * i + 1];
        } else {
            float k = (float)(i + 1) / n;
            L = in[2 * i] * (m->bgl[b] + (gl - m->bgl[b]) * k);
            R = in[2 * i + 1] * (m->bgr[b] + (gr - m->bgr[b]) * k);
        }
        o[2 * i] += L;
        o[2 * i + 1] += R;
        if (fabsf(L) > m->bus_peak[b][0]) m->bus_peak[b][0] = fabsf(L);
        if (fabsf(R) > m->bus_peak[b][1]) m->bus_peak[b][1] = fabsf(R);
    }
    m->bgl[b] = gl;
    m->bgr[b] = gr;
}

/* ---------------------------------------------------------------- the mix */

void mixer_run(Mixer *m, Project *p, long start, int clips, float *out, int frames, int only_track, int voices)
{
    if (!m) return;
    /* Only the live mixer sends MIDI. An export or a render runs mixer_run on another thread at the
     * same time, so this is per thread (and saved round the pre-roll's nested call), not global. */
    int midi_was = midi_send;
    midi_send = voices && midi_out_live();
    if (midi_send) {
        midi_out_begin_block(start);
        midi_out_set_transport(clips);
    }
    if (m->rate != SR) {                          /* the rate changed: wait for a new mixer */
        midi_send = midi_was;
        return;
    }
    int any_solo = 0;
    for (int t = 0; t < p->ntracks; t++) any_solo |= p->tracks[t].solo;
    int sc = p->fx.sc_source;
    int lat[MAX_TRACKS], lmax = 0;
    for (int t = 0; t < p->ntracks; t++) {
        lat[t] = m->pdc_cap ? track_latency(m, p, t) : 0;
        if (lat[t] > lmax) lmax = lat[t];
    }
    if (lmax > m->pdc_cap - 1) lmax = m->pdc_cap > 0 ? m->pdc_cap - 1 : 0;
    m->lat_max = lmax;
    long song = start;
    if (clips) start += lmax;                    /* read ahead by the slowest track's plugins; the rest wait for it */
    if (clips && lmax > 0 && song != m->next_song && !m->prerolling) {
        /* A start (or a jump) to S: reading begins at S, not S + lmax. The first lmax frames are played
         * into the delay lines and thrown away, so the first frame heard is S's, every track in time. */
        m->prerolling = 1;
        memset(m->preroll, 0, sizeof(float) * 2 * (size_t)lmax);
        mixer_run(m, p, start - 2L * lmax, clips, m->preroll, lmax, only_track, 0);
        m->prerolling = 0;
    }
    /* (a change of latency while playing isn't a start: it's met as a jump in the reading, a seam, as
     * before; pre-rolling then would render the whole mix again inside one callback) */
    if (!m->prerolling) m->next_song = clips ? song + frames : -1;
    float rel = expf(-1.0f / (p->fx.sc_release * 0.001f * m->rate + 1));
    float att = expf(-1.0f / (0.002f * m->rate));

    for (int done = 0; done < frames; done += m->block) {
        int n = frames - done < m->block ? frames - done : m->block;
        float *sends_d = m->bus_in[BUS_DELAY], *sends_r = m->bus_in[BUS_REVERB];   /* (the buses' inputs) */
        for (int b = 0; b < MAX_BUSES; b++) memset(m->bus_in[b], 0, sizeof(float) * 2 * n);
        float *o = out + 2 * done;
        for (int t = 0; t < p->ntracks; t++) memset(m->trk[t], 0, sizeof(float) * 2 * n);
        if (clips && voices)                     /* live: queued launches switch on time */
            for (int t = 0; t < p->ntracks; t++) {
                if (p->sess_q[t] == SESS_NONE) continue;
                long q = p->sess_q_at[t], b0 = start + done, b1 = b0 + n;
                /* one waiting for the loop to come round switches only in the block that holds the loop's
                 * start (the blocks before the wrap are past it); any other switches once its time comes */
                int fire = p->sess_q_wrap[t] ? q >= b0 && q < b1 : q < b1;
                if (!fire) continue;
                p->sess_play[t] = p->sess_q[t];
                p->sess_at[t] = q;
                p->sess_q[t] = SESS_NONE;
                p->sess_q_wrap[t] = 0;
                int sc = p->sess_play[t];
                if (sc >= 0 && sc < p->nscenes && p->slots[t][sc].mode == LAUNCH_ONCE) {   /* one pass, then the timeline */
                    long end = q + slot_frames(p, &p->slots[t][sc], q);
                    int wrap = p->loop && p->loop_end > p->loop_start && q < p->loop_end && end >= p->loop_end;
                    if (wrap) end = p->loop_start + (end - p->loop_end) % (p->loop_end - p->loop_start);
                    p->sess_q[t] = SESS_TIMELINE;
                    p->sess_q_at[t] = end;
                    p->sess_q_wrap[t] = wrap;
                }
            }
        if ((!clips && m->next_start != -1) ||
            (clips && start + done != m->next_start && m->next_start != -1))
            if (midi_send) midi_out_all_notes_off();
        if (clips && start + done != m->next_start && m->pdc_cap)   /* a jump: nothing from before it is late now */
            for (int t = 0; t < MAX_TRACKS; t++)
                if (m->pdc[t]) memset(m->pdc[t], 0, sizeof(float) * 2 * (size_t)m->pdc_cap);
        m->next_start = clips ? start + done + n : -1;
        for (int t = 0; t < p->ntracks; t++)     /* plugins' automated parameters, at their frames, before anything plays */
            plugin_automation(m, p, t, automation_time(p, t, start + done, clips, voices), n);
        for (int t = 0; t < p->ntracks; t++) {   /* instruments: a jump (or a stop) lets go of every note first */
            struct PlugInst *pi = track_instrument(m, p, t);
            long here = clips ? start + done : -1;
            m->inst_back[t] = 0;
            if (pi && m->inst_next[t] != here) {
                plug_notes_release(pi);
                m->inst_back[t] = lmax;
            }
            m->inst_next[t] = clips ? start + done + n : -1;
        }
        for (int t = 0; t < p->ntracks; t++) {   /* the track Synths: a jump or a stop releases the clip's notes */
            if (!p->tracks[t].synth || !m->synth[t]) continue;
            SynthTrack *st = m->synth[t];
            st->nev = 0;
            long here = clips ? start + done : -1;
            if (st->next != here) synth_release_clips(st);
            st->next = clips ? start + done + n : -1;
        }
        for (int t = 0; t < p->ntracks; t++) {   /* SF2/SFZ voices: a jump or stop releases the clip notes */
            if (!m->sf[t]) continue;
            long here = clips ? start + done : -1;
            if (m->sf[t]->next != here) sf_track_clear(m->sf[t]);
            m->sf[t]->next = clips ? start + done + n : -1;
        }
        if (clips) add_clips(m, p, start + done, n, voices);
        if (voices) add_voices(m, p, n);
        synth_set_bpm(meter_bpm_at(p, clips ? start + done : p->playhead));   /* the tempo here, for synced LFOs */
        if (midi_send) midi_out_set_bpm(meter_bpm_at(p, clips ? start + done : p->playhead));
        for (int t = 0; t < p->ntracks; t++)
            if (p->tracks[t].synth && (clips || voices)) synth_bank_block(m, p, t, n, voices);
        for (int t = 0; t < p->ntracks; t++)
            if (p->tracks[t].sf && m->sf[t]) {
                m->sf[t]->inst = (const SfInstrument *)p->tracks[t].sf;
                m->sf[t]->p = p;
                sf_track_render(m->sf[t], m->trk[t], n, 0.5);
            }
        for (int t = 0; t < p->ntracks; t++) {   /* then each instrument plays into its track */
            struct PlugInst *pi = track_instrument(m, p, t);
            if (!pi) continue;
            memset(m->inst_buf, 0, sizeof(float) * 2 * n);
            plug_process(pi, m->inst_buf, n, start + done, meter_beats(p, start + done), meter_bpm_at(p, start + done), m->next_start >= 0);
            for (int i = 0; i < 2 * n; i++) m->trk[t][i] += m->inst_buf[i];
        }

        /* sidechain: follow the source track's level (before its effects) */
        int use_sc = sc >= 0 && sc < p->ntracks;
        for (int i = 0; i < n; i++) {
            if (use_sc) {
                float x = fmaxf(fabsf(m->trk[sc][2 * i]), fabsf(m->trk[sc][2 * i + 1]));
                m->env = x > m->env ? x + (m->env - x) * att : m->env * rel;
            } else {
                m->env *= rel;
            }
            m->duck[i] = m->env / 0.25f > 1 ? 1 : m->env / 0.25f;
        }

        int sending = 0;
        for (int t = 0; t < p->ntracks; t++) {
            Track eff;                           /* the track as its automation has it now */
            long when = automation_time(p, t, start + done, clips, voices);
            auto_apply(p, t, when, &eff);
            const Track *tr = &eff;
            if (only_track >= 0 ? t != only_track : (tr->mute || (any_solo && !tr->solo))) continue;
            float *b = m->trk[t];
            process_track(m, p, t, tr, b, n);
            if (tr->rack.n) rack_run(m, p, start + done, t, &tr->rack, b, n);
            if (m->pdc_cap) pdc_run(m, t, b, n, lmax - lat[t]);
            int ob = tr->out - 1;                /* to the master, or into a bus */
            float *dest = ob >= 0 && ob < p->nbuses ? m->bus_in[ob] : o;
            int other_sends = 0;
            for (int bb = 2; bb < p->nbuses; bb++) other_sends |= tr->send[bb] > 0;
            double ang = (tr->pan + 1) * PI_F / 4;
            float gl = tr->volume * (float)(cos(ang) * 1.41421356), gr = tr->volume * (float)(sin(ang) * 1.41421356);
            if (!m->g_ready[t]) {
                m->gl[t] = gl;
                m->gr[t] = gr;
                m->g_ready[t] = 1;
            }
            float duck = t == sc ? 0 : tr->duck;
            for (int i = 0; i < n; i++) {        /* fader moves glide over the block: no zipper noise */
                float k = (float)(i + 1) / n;
                float l = m->gl[t] + (gl - m->gl[t]) * k, r = m->gr[t] + (gr - m->gr[t]) * k;
                float dk = 1 - duck * m->duck[i];
                float L = b[2 * i] * l * dk, R = b[2 * i + 1] * r * dk;
                dest[2 * i] += L;
                dest[2 * i + 1] += R;
                if (other_sends)
                    for (int bb = 2; bb < p->nbuses; bb++) {
                        m->bus_in[bb][2 * i] += L * tr->send[bb];
                        m->bus_in[bb][2 * i + 1] += R * tr->send[bb];
                    }
                if (fabsf(L) > m->peak[t][0]) m->peak[t][0] = fabsf(L);
                if (fabsf(R) > m->peak[t][1]) m->peak[t][1] = fabsf(R);
                sends_d[2 * i] += L * tr->delay_send;
                sends_d[2 * i + 1] += R * tr->delay_send;
                sends_r[2 * i] += L * tr->reverb_send;
                sends_r[2 * i + 1] += R * tr->reverb_send;
            }
            m->gl[t] = gl;
            m->gr[t] = gr;
            sending |= tr->delay_send > 0 || tr->reverb_send > 0;
        }
        for (int bb = 2; bb < p->nbuses; bb++) {   /* the group buses: their racks, then into the mix */
            const Bus *bs = &p->buses[bb];
            float *bi = m->bus_in[bb];
            if (bs->send_d > 0 || bs->send_r > 0) sending = 1;
            float tmp[2 * BLOCK_MAX] = {0};
            bus_out(m, p, start + done, bb, bi, tmp, n);
            for (int i = 0; i < 2 * n; i++) o[i] += tmp[i];
            if (bs->send_d > 0 || bs->send_r > 0)    /* (post-fader, like a track's) */
                for (int i = 0; i < 2 * n; i++) {
                    sends_d[i] += tmp[i] * bs->send_d;
                    sends_r[i] += tmp[i] * bs->send_r;
                }
        }
        if (sending) m->tail_left = 8L * m->rate;   /* keep running until the echoes die away */
        int racked = p->buses[BUS_DELAY].rack.n || p->buses[BUS_REVERB].rack.n;
        if (m->tail_left > 0 || racked) {
            const Bus *bd = &p->buses[BUS_DELAY], *br = &p->buses[BUS_REVERB];
            if (!bd->rack.n && !bd->mute && bd->volume == 1 && bd->pan == 0) run_delay(m, p, start + done, sends_d, o, n);
            else {                               /* the delay bus's rack, fader and pan after its echoes */
                float wet[2 * BLOCK_MAX] = {0};
                run_delay(m, p, start + done, sends_d, wet, n);
                bus_out(m, p, start + done, BUS_DELAY, wet, o, n);
            }
            if (!br->rack.n && !br->mute && br->volume == 1 && br->pan == 0) run_reverb(m, p, sends_r, o, n);
            else {
                float wet[2 * BLOCK_MAX] = {0};
                run_reverb(m, p, sends_r, wet, n);
                bus_out(m, p, start + done, BUS_REVERB, wet, o, n);
            }
            if (m->tail_left > 0) m->tail_left -= n;
        }
    }
    midi_send = midi_was;
}

/* ---------------------------------------------------------------- the tempo map
 *
 * The song is cut into sections where tempo and time signature hold still: the start (bpm,
 * ts_num/ts_den) and then each change, from its bar. Within a section frames, beats and bars are
 * in proportion, so every conversion finds its section and scales. */

typedef struct { double frame, beat, bar, qf, barq; double bpm; int num, den; } Sect;

static int sections_of(const TempoMap *m, Sect *out)
{
    int n = 0;
    double frame = 0, beat = 0, bar = 0, bpm = m->bpm > 0 ? m->bpm : 120;
    int num = m->ts_num > 0 ? m->ts_num : 4, den = m->ts_den > 0 ? m->ts_den : 4;
    for (int i = -1; i < m->nchanges && n < MAX_METER + 1; i++) {
        if (i >= 0) {
            const MeterChange *c = &m->changes[i];
            if (c->bar <= bar) {                 /* out of order or at the same bar: it takes over */
                if (n) n--;
                bar = n ? out[n].bar : 0;
            }
            Sect *pv = n ? &out[n - 1] : NULL;
            if (pv && c->bar > pv->bar) {
                frame = pv->frame + (c->bar - pv->bar) * pv->barq * pv->qf;
                beat = pv->beat + (c->bar - pv->bar) * pv->barq;
            }
            bar = c->bar;
            if (c->bpm > 0) bpm = c->bpm;
            if (c->num > 0) num = c->num;
            if (c->den > 0) den = c->den;
        }
        out[n++] = (Sect){frame, beat, bar, 60.0 / bpm * g_rate, num * 4.0 / den, bpm, num, den};
    }
    return n;
}

static int sections(const Project *p, Sect *out)
{
    TempoMap m;
    tempo_map_of(p, &m);
    return sections_of(&m, out);
}

void tempo_map_of(const Project *p, TempoMap *m)
{
    m->bpm = p->bpm;
    m->ts_num = p->ts_num;
    m->ts_den = p->ts_den;
    m->nchanges = p->nchanges;
    memcpy(m->changes, p->changes, sizeof m->changes);
}

double tempo_map_beats(const TempoMap *m, long frame)
{
    Sect s[MAX_METER + 1];
    int n = sections_of(m, s), k = 0;
    while (k + 1 < n && frame >= s[k + 1].frame) k++;
    return s[k].beat + (frame - s[k].frame) / s[k].qf;
}

long tempo_map_frame(const TempoMap *m, double beats)
{
    Sect s[MAX_METER + 1];
    int n = sections_of(m, s), k = 0;
    while (k + 1 < n && beats >= s[k + 1].beat) k++;
    return (long)llround(s[k].frame + (beats - s[k].beat) * s[k].qf);
}

double meter_beats(const Project *p, long frame)
{
    Sect s[MAX_METER + 1];
    int n = sections(p, s), k = 0;
    while (k + 1 < n && frame >= s[k + 1].frame) k++;
    return s[k].beat + (frame - s[k].frame) / s[k].qf;
}

long meter_beats_frame(const Project *p, double beats)
{
    Sect s[MAX_METER + 1];
    int n = sections(p, s), k = 0;
    while (k + 1 < n && beats >= s[k + 1].beat) k++;
    return (long)llround(s[k].frame + (beats - s[k].beat) * s[k].qf);
}

double meter_bars(const Project *p, long frame)
{
    Sect s[MAX_METER + 1];
    int n = sections(p, s), k = 0;
    while (k + 1 < n && frame >= s[k + 1].frame) k++;
    return s[k].bar + (frame - s[k].frame) / (s[k].qf * s[k].barq);
}

long meter_bar_frame(const Project *p, double bar)
{
    Sect s[MAX_METER + 1];
    int n = sections(p, s), k = 0;
    while (k + 1 < n && bar >= s[k + 1].bar) k++;
    return (long)llround(s[k].frame + (bar - s[k].bar) * s[k].barq * s[k].qf);
}

void meter_at(const Project *p, long frame, double *bpm, int *num, int *den, int *bar, long *bar_start, long *bar_len)
{
    Sect s[MAX_METER + 1];
    int n = sections(p, s), k = 0;
    while (k + 1 < n && frame >= s[k + 1].frame) k++;
    double bl = s[k].qf * s[k].barq;
    double b = frame < s[k].frame ? 0 : floor((frame - s[k].frame) / bl + 1e-9);
    if (bpm) *bpm = s[k].bpm;
    if (num) *num = s[k].num;
    if (den) *den = s[k].den;
    if (bar) *bar = (int)(s[k].bar + b);
    if (bar_start) *bar_start = (long)llround(s[k].frame + b * bl);
    if (bar_len) *bar_len = (long)llround(bl);
}

double meter_bpm_at(const Project *p, long frame)
{
    double bpm;
    meter_at(p, frame, &bpm, NULL, NULL, NULL, NULL, NULL);
    return bpm;
}

/* ---------------------------------------------------------------- the master's dynamics
 *
 * The compressor follows the louder channel's level in dB (quick to catch, slow to let go) and
 * turns everything above the threshold down by the ratio, then makes the loss up. The limiter
 * looks 5 ms ahead: it hears a peak coming and has the gain down by the time it arrives, so
 * nothing passes the ceiling, and lets go over 80 ms. */
void master_dynamics(Mixer *m, const Project *p, float *buf, int n)
{
    const MasterFx *fx = &p->fx;
    if (!m) return;
    if (fx->comp_on) {
        double th = fx->comp_thresh, ratio = fx->comp_ratio > 1 ? fx->comp_ratio : 1;
        double att = exp(-1.0 / (fmax(0.1, fx->comp_attack) * 0.001 * m->rate));
        double rel = exp(-1.0 / (fmax(1, fx->comp_release) * 0.001 * m->rate));
        double makeup = pow(10, fx->comp_makeup / 20), gr = 0;
        for (int i = 0; i < n; i++) {
            double x = fmax(fabs(buf[2 * i]), fabs(buf[2 * i + 1]));
            double db = x > 1e-9 ? 20 * log10(x) : -180;
            double over = db - th, want = over > 0 ? over * (1 - 1 / ratio) : 0;   /* dB to take off */
            m->comp_env = want > m->comp_env ? want + (m->comp_env - want) * att : want + (m->comp_env - want) * rel;
            double g = pow(10, -m->comp_env / 20) * makeup;
            buf[2 * i] *= (float)g;
            buf[2 * i + 1] *= (float)g;
            gr = fmax(gr, m->comp_env);
        }
        m->comp_gr = gr;
    } else {
        m->comp_env = 0;
        m->comp_gr = 0;
    }
    if (fx->limit_on) {
        int look = (int)(0.005 * m->rate);
        if (look > 2047) look = 2047;
        if (look < 1) look = 1;
        double ceil_ = pow(10, fx->limit_ceiling / 20), rel = exp(-1.0 / (0.08 * m->rate)), gr = 0;
        if (m->lim_gain <= 0) m->lim_gain = 1;
        double att = 1 - exp(-5.0 / look);     /* down within the look-ahead */
        for (int i = 0; i < n; i++) {
            double x = fmax(fabs(buf[2 * i]), fabs(buf[2 * i + 1]));
            int k = m->lim_pos;                 /* out comes what went in `look` samples ago */
            float dl = m->lim_buf[2 * k], dr = m->lim_buf[2 * k + 1];
            m->lim_buf[2 * k] = buf[2 * i];
            m->lim_buf[2 * k + 1] = buf[2 * i + 1];
            m->lim_req[k] = x > ceil_ ? (float)(ceil_ / x) : 1.0f;
            m->lim_pos = (k + 1) % look;
            double target = 1;                  /* the lowest gain anything in the window needs */
            for (int j = 0; j < look; j++)
                if (m->lim_req[j] > 0 && m->lim_req[j] < target) target = m->lim_req[j];
            if (target < m->lim_gain) m->lim_gain += (target - m->lim_gain) * att;
            else m->lim_gain = target + (m->lim_gain - target) * rel;
            double g = m->lim_gain;
            float ol = (float)(dl * g), orr = (float)(dr * g);
            if (fabsf(ol) > ceil_) ol = ol > 0 ? (float)ceil_ : (float)-ceil_;   /* never over */
            if (fabsf(orr) > ceil_) orr = orr > 0 ? (float)ceil_ : (float)-ceil_;
            buf[2 * i] = ol;
            buf[2 * i + 1] = orr;
            gr = fmax(gr, -20 * log10(g));
        }
        m->lim_gr = gr;
    } else {
        m->lim_gain = 1;
        m->lim_gr = 0;
        if (m->lim_pos) {                       /* forget the look-ahead, so turning it on is clean */
            memset(m->lim_buf, 0, sizeof m->lim_buf);
            memset(m->lim_req, 0, sizeof m->lim_req);
            m->lim_pos = 0;
        }
    }
}

void mixer_dynamics_meter(const Mixer *m, float *comp_db, float *limit_db)
{
    *comp_db = m ? (float)m->comp_gr : 0;
    *limit_db = m ? (float)m->lim_gr : 0;
}

double loudness_match(float *buf, long n, double lufs, double ceiling_db)
{
    double now = loudness_of(buf, n);
    if (!isfinite(now)) return now;              /* silence: nothing to match */
    float g = (float)pow(10, (lufs - now) / 20);
    for (long i = 0; i < 2 * n; i++) buf[i] *= g;
    Mixer *m = calloc(1, sizeof *m);             /* just the limiter's state */
    if (!m) return now;
    m->rate = SR;
    Project *p = calloc(1, sizeof *p);
    if (!p) {
        free(m);
        return now;
    }
    p->fx.limit_on = 1;
    p->fx.limit_ceiling = (float)ceiling_db;
    long look = (long)(0.005 * SR);
    float *all = calloc((size_t)(n + look) * 2, sizeof(float));
    if (all) {
        memcpy(all, buf, (size_t)n * 2 * sizeof(float));
        for (long pos = 0; pos < n + look; pos += 4096)
            master_dynamics(m, p, all + 2 * pos, n + look - pos < 4096 ? (int)(n + look - pos) : 4096);
        memcpy(buf, all + 2 * look, (size_t)n * 2 * sizeof(float));
        free(all);
    }
    free(p);
    free(m);
    return now;
}
