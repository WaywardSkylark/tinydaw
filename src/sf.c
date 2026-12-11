/* SPDX-License-Identifier: MIT */
#include "tuning.h"
/* tinydaw: the common SoundFont/SFZ voice pool. */
#include "sf.h"
#include "daw.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static void sf_voice_start(SfTrack *t, const SfInstrument *s, int zi, int note, int vel)
{
    if (!s || zi < 0 || zi >= s->nzones) return;
    const SfZone *z = &s->zones[zi];
    if (z->sample < 0 || z->sample >= s->nsamples) return;
    int slot = -1, stolen = 0;
    for (int i = 0; i < SF_VOICES; i++) if (!t->v[i].active) { slot = i; break; }
    if (slot < 0) {                              /* steal the oldest, with a short fade */
        slot = 0;
        for (int i = 1; i < SF_VOICES; i++)
            if (t->v[i].age_order < t->v[slot].age_order) slot = i;
        stolen = 1;
    }
    if (stolen && t->v[slot].active) {
        t->tail = t->v[slot];
        t->tail.released = 1;
        t->tail.release = 0.01;
        t->tail_on = 1;
    }
    SfVoice *v = &t->v[slot];
    memset(v, 0, sizeof *v);
    v->inst = s;
    v->zone = zi;
    v->note = note;
    v->active = 1;
    v->group = z->group;
    v->pos = (double)z->start;
    v->end = z->end;
    v->loop = z->loop;
    v->attack = z->attack < 0.001 ? 0 : z->attack;
    v->hold = z->hold;
    v->decay = z->decay;
    v->sustain = z->sustain;
    v->release = z->release < 0.005 ? 0.005 : z->release;
    v->env = v->attack > 0 ? 0 : 1;
    v->age = 0;
    v->age_order = ++t->age;
    double base = t->p ? tuning_ratio(t->p, note, z->root) : pow(2.0, (note - z->root) / 12.0);
    double extra = (z->scale > 0 ? z->scale / 100.0 : 1.0) * (note - z->root) + z->tune / 100.0;
    double ratio = base * pow(2.0, (extra - (note - z->root)) / 12.0);
    double sr = s->samples[z->sample].rate > 0 ? s->samples[z->sample].rate : 44100.0;
    v->step = sr / (double)SR * ratio;
    if (v->step <= 0 || ratio <= 0) v->active = 0;
    double g = z->gain * (vel < 0 ? 0 : vel > 127 ? 1 : vel / 127.0);
    double a = (z->pan + 1) * M_PI / 4;
    v->gl = g * cos(a) * 1.41421356;
    v->gr = g * sin(a) * 1.41421356;
}

void sf_track_init(SfTrack *t) { memset(t, 0, sizeof *t); t->next = -1; }

void sf_track_clear(SfTrack *t)
{
    for (int i = 0; i < SF_VOICES; i++)          /* a stop or a jump: a 10 ms fade, not a click */
        if (t->v[i].active) {
            t->v[i].released = 1;
            t->v[i].loop = t->v[i].loop == 1 ? 1 : 0;
            if (t->v[i].release > 0.01) t->v[i].release = 0.01;
        }
    t->tail_on = 0;
    t->nev = 0;
    t->next = -1;
}

void sf_track_note(SfTrack *t, const SfInstrument *s, int note, int vel, int on)
{
    if (!t || !s) return;
    t->inst = s;
    if (!on) {
        for (int i = 0; i < SF_VOICES; i++)
            if (t->v[i].active && t->v[i].note == note && !t->v[i].released) t->v[i].released = 1;
        return;
    }
    for (int z = 0; z < s->nzones; z++) {
        const SfZone *q = &s->zones[z];
        if (note < q->lokey || note > q->hikey || vel < q->lovel || vel > q->hivel) continue;
        if (q->group > 0)                         /* choke the previous hit in this group */
            for (int i = 0; i < SF_VOICES; i++)
                if (t->v[i].active && t->v[i].group == q->group && !t->v[i].released) {
                    t->v[i].released = 1;
                    if (t->v[i].release > 0.01) t->v[i].release = 0.01;
                }
        sf_voice_start(t, s, z, note, vel);
    }
}

void sf_track_event(SfTrack *t, int frame, int note, int vel, int on)
{
    if (!t || t->nev >= SF_EVENTS) return;
    int k = t->nev++;
    while (k > 0 && (t->ev[k - 1].frame > frame || (t->ev[k - 1].frame == frame && on && !t->ev[k - 1].on))) {
        t->ev[k] = t->ev[k - 1];
        k--;
    }
    t->ev[k] = (SfEvent){frame, note, vel, on};
}

static void env_step(SfVoice *v, double dt)
{
    if (v->released) {
        v->env -= dt / v->release;
        if (v->env <= 0) { v->env = 0; v->active = 0; }
        return;
    }
    v->age += dt;
    double a = v->attack, h = v->hold, d = v->decay;
    if (a > 0 && v->age < a) v->env = v->age / a;
    else if (v->age < a + h) v->env = 1;
    else if (d > 0 && v->age < a + h + d) {
        double k = (v->age - a - h) / d;
        v->env = 1 + (v->sustain - 1) * k;
    } else v->env = v->sustain;
}

void sf_track_render(SfTrack *t, float *out, int n, double gain)
{
    if (!t) return;
    int ei = 0;
    for (int i = 0; i < n; i++) {
        while (ei < t->nev && t->ev[ei].frame <= i) {
            sf_track_note(t, t->inst, t->ev[ei].note, t->ev[ei].vel, t->ev[ei].on);
            ei++;
        }
        for (int k = 0; k < SF_VOICES; k++) {
            SfVoice *v = &t->v[k];
            if (!v->active || !v->inst) continue;
            const SfZone *z = &v->inst->zones[v->zone];
            const SfSample *s = &v->inst->samples[z->sample];
            if (v->pos >= v->end || v->pos < 0) { v->active = 0; continue; }
            double p = v->pos;
            long ip = (long)p;
            double fr = p - ip;
            if (ip < 0 || ip >= s->frames - 1) { v->active = 0; continue; }
            float l = 0, r = 0;
            if (z->sample_r >= 0 && z->sample_r < v->inst->nsamples) {
                const SfSample *rs = &v->inst->samples[z->sample_r];
                l = s->data[ip] + (s->data[ip + 1] - s->data[ip]) * (float)fr;
                if (ip < rs->frames - 1) r = rs->data[ip] + (rs->data[ip + 1] - rs->data[ip]) * (float)fr;
            } else if (s->channels == 2) {
                l = s->data[2 * ip] + (s->data[2 * ip + 2] - s->data[2 * ip]) * (float)fr;
                r = s->data[2 * ip + 1] + (s->data[2 * ip + 3] - s->data[2 * ip + 1]) * (float)fr;
            } else l = r = s->data[ip] + (s->data[ip + 1] - s->data[ip]) * (float)fr;
            env_step(v, 1.0 / SR);
            float g = (float)(v->env * gain);
            out[2 * i] += l * g * (float)v->gl;
            out[2 * i + 1] += r * g * (float)v->gr;
            v->pos += v->step;
            while (v->loop && v->pos >= z->loop_end) {
                long L = z->loop_end - z->loop_start;
                if (L <= 0) { v->loop = 0; break; }
                if ((v->loop == 1 || !v->released) && z->loop_end <= v->end)
                    v->pos = z->loop_start + fmod(v->pos - z->loop_start, (double)L);
                else { v->loop = 0; break; }
            }
            if (v->pos >= v->end && !v->loop) v->active = 0;
            if (!v->active) v->env = 0;
        }
        if (t->tail_on) {
            SfVoice *v = &t->tail;
            if (!v->active || !v->inst) t->tail_on = 0;
            else {
                const SfZone *z = &v->inst->zones[v->zone];
                const SfSample *s = &v->inst->samples[z->sample];
                if (v->pos >= v->end || v->pos < 0) t->tail_on = 0;
                else {
                    long ip = (long)v->pos;
                    double fr = v->pos - ip;
                    if (ip < 0 || ip >= s->frames - 1) t->tail_on = 0;
                    else {
                        float l = 0, r = 0;
                        if (z->sample_r >= 0 && z->sample_r < v->inst->nsamples) {
                            const SfSample *rs = &v->inst->samples[z->sample_r];
                            l = s->data[ip] + (s->data[ip + 1] - s->data[ip]) * (float)fr;
                            if (ip < rs->frames - 1) r = rs->data[ip] + (rs->data[ip + 1] - rs->data[ip]) * (float)fr;
                        } else if (s->channels == 2) {
                            l = s->data[2 * ip] + (s->data[2 * ip + 2] - s->data[2 * ip]) * (float)fr;
                            r = s->data[2 * ip + 1] + (s->data[2 * ip + 3] - s->data[2 * ip + 1]) * (float)fr;
                        } else l = r = s->data[ip] + (s->data[ip + 1] - s->data[ip]) * (float)fr;
                        env_step(v, 1.0 / SR);
                        out[2 * i] += l * (float)(v->env * gain) * (float)v->gl;
                        out[2 * i + 1] += r * (float)(v->env * gain) * (float)v->gr;
                        v->pos += v->step;
                        if (v->pos >= v->end) t->tail_on = 0;
                    }
                }
            }
        }
    }
    t->nev = 0;                                  /* this block's events are played: the next block queues its own */
}

int sf_track_active(const SfTrack *t)
{
    for (int i = 0; i < SF_VOICES; i++) if (t->v[i].active) return 1;
    return t->tail_on;
}

const char *sf_name(const SfInstrument *s) { return s ? s->name : ""; }

void sf_free(SfInstrument *s)
{
    if (!s) return;
    for (int i = 0; i < s->nsamples; i++) free(s->samples[i].data);
    free(s->samples);
    free(s->zones);
    free(s);
}
