/* SPDX-License-Identifier: MIT */
/* tinydaw: a small SFZ reader (basic region/group/global subset). */
#include "sf.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sndfile.h>

typedef struct {
    char sample[1024], default_path[1024];
    int lokey, hikey, lovel, hivel, keycenter, group;
    double tune, volume, pan;
    long offset, loop_start, loop_end;
    int loop, has_loop_start, has_loop_end;
    double attack, hold, decay, sustain, release;
} Cfg;

static char *trim(char *s)
{
    while (*s && isspace((unsigned char)*s)) s++;
    char *e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}
static void copyval(char *dst, size_t n, const char *v)
{
    while (*v && isspace((unsigned char)*v)) v++;
    size_t k = 0;
    if (*v == '"' || *v == '\'') {
        char q = *v++;
        while (*v && *v != q && k + 1 < n) dst[k++] = *v++;
    } else while (*v && !isspace((unsigned char)*v) && k + 1 < n) dst[k++] = *v++;
    dst[k] = 0;
}
static double numval(const char *v) { char *e = NULL; double d = strtod(v, &e); return e == v ? 0 : d; }
static int intval(const char *v) { char *e = NULL; long d = strtol(v, &e, 10); return e == v ? 0 : (int)d; }
static void path_fix(char *p) { for (char *c = p; *c; c++) if (*c == '\\') *c = '/'; }
static void dir_of(const char *path, char *out, size_t n)
{
    const char *a = strrchr(path, '/'), *b = strrchr(path, '\\');
    if (b > a) a = b;
    if (a) snprintf(out, n, "%.*s", (int)(a - path), path);
    else out[0] = 0;
}
static int make_path(char *out, size_t n, const char *sfz, const char *def, const char *sample)
{
    if (!sample[0]) return 0;
    char dir[1500], base[1800], rel[1500];
    dir_of(sfz, dir, sizeof dir);
    if (sample[0] == '/' || (isalpha((unsigned char)sample[0]) && sample[1] == ':')) snprintf(out, n, "%s", sample);
    else {
        if (def[0]) {
            if (def[0] == '/' || (isalpha((unsigned char)def[0]) && def[1] == ':')) snprintf(base, sizeof base, "%s", def);
            else snprintf(base, sizeof base, "%s/%s", dir, def);
        } else snprintf(base, sizeof base, "%s", dir);
        snprintf(rel, sizeof rel, "%.1499s", sample);
        path_fix(rel);
        size_t k = 0;
        for (const char *q = base; *q && k + 1 < n; q++) out[k++] = *q;
        if (k + 1 < n) out[k++] = '/';
        for (const char *q = rel; *q && k + 1 < n; q++) out[k++] = *q;
        out[k] = 0;
    }
    path_fix(out);
    return 1;
}
static int load_sample(SfInstrument *s, const char *path, char *err, size_t errn)
{
    SF_INFO info;
    memset(&info, 0, sizeof info);
    SNDFILE *f = sf_open(path, SFM_READ, &info);
    if (!f) { snprintf(err, errn, "cannot open sample %s", path); return -1; }
    long max_frames = 7200L * (info.samplerate > 0 ? info.samplerate : 44100);
    if (info.frames < 1 || info.frames > max_frames || info.frames > 200L * 1024 * 1024 ||
        (info.channels != 1 && info.channels != 2) || info.samplerate < 1000 || info.samplerate > 384000) {
        sf_close(f); snprintf(err, errn, "unsupported sample %s", path); return -1;
    }
    float *data = malloc((size_t)info.frames * (size_t)info.channels * sizeof(float));
    if (!data) { sf_close(f); snprintf(err, errn, "out of memory"); return -1; }
    sf_count_t got = sf_readf_float(f, data, info.frames);
    sf_close(f);
    if (got <= 0) { free(data); snprintf(err, errn, "cannot decode %s", path); return -1; }
    SfSample *ns = realloc(s->samples, (size_t)(s->nsamples + 1) * sizeof *s->samples);
    if (!ns) { free(data); snprintf(err, errn, "out of memory"); return -1; }
    s->samples = ns;
    s->samples[s->nsamples++] = (SfSample){data, (long)got, info.channels, info.samplerate};
    return s->nsamples - 1;
}
static void add_region(SfInstrument *s, const Cfg *c, const char *sfz, char *err, size_t errn)
{
    if (!c->sample[0]) return;
    char path[2048];
    if (!make_path(path, sizeof path, sfz, c->default_path, c->sample)) return;
    int si = load_sample(s, path, err, errn);
    if (si < 0) return;
    const SfSample *smp = &s->samples[si];
    SfZone z;
    memset(&z, 0, sizeof z);
    z.sample = si, z.sample_r = -1;
    z.lokey = c->lokey < 0 ? 0 : c->lokey > 127 ? 127 : c->lokey;
    z.hikey = c->hikey < 0 ? 0 : c->hikey > 127 ? 127 : c->hikey;
    z.lovel = c->lovel < 0 ? 0 : c->lovel > 127 ? 127 : c->lovel;
    z.hivel = c->hivel < 0 ? 0 : c->hivel > 127 ? 127 : c->hivel;
    z.root = c->keycenter < 0 ? 60 : c->keycenter > 127 ? 127 : c->keycenter;
    z.tune = c->tune;
    z.scale = 100;
    z.gain = pow(10.0, c->volume / 20.0);
    z.pan = c->pan < -1 ? -1 : c->pan > 1 ? 1 : c->pan;
    z.start = c->offset < 0 ? 0 : c->offset;
    z.end = smp->frames;
    z.loop_start = c->has_loop_start ? c->loop_start : 0;
    z.loop_end = c->has_loop_end ? c->loop_end : smp->frames;
    if (z.start >= smp->frames) z.start = 0;
    if (z.loop_start < 0) z.loop_start = 0;
    if (z.loop_end > smp->frames) z.loop_end = smp->frames;
    if (z.loop_end <= z.loop_start) z.loop_start = z.loop_end = 0;
    z.loop = c->loop;
    z.group = c->group;
    z.attack = c->attack < 0 ? 0 : c->attack;
    z.hold = c->hold < 0 ? 0 : c->hold;
    z.decay = c->decay < 0 ? 0 : c->decay;
    z.sustain = c->sustain < 0 ? 0 : c->sustain > 1 ? 1 : c->sustain;
    z.release = c->release < 0.005 ? 0.005 : c->release;
    SfZone *nz = realloc(s->zones, (size_t)(s->nzones + 1) * sizeof *s->zones);
    if (!nz) return;
    s->zones = nz;
    s->zones[s->nzones++] = z;
}

static void apply_opt(Cfg *c, const char *k, const char *v, int *unsupported)
{
    if (!strcmp(k, "sample")) copyval(c->sample, sizeof c->sample, v);
    else if (!strcmp(k, "default_path")) copyval(c->default_path, sizeof c->default_path, v);
    else if (!strcmp(k, "lokey")) c->lokey = intval(v);
    else if (!strcmp(k, "hikey")) c->hikey = intval(v);
    else if (!strcmp(k, "key")) c->lokey = c->hikey = c->keycenter = intval(v);
    else if (!strcmp(k, "lovel")) c->lovel = intval(v);
    else if (!strcmp(k, "hivel")) c->hivel = intval(v);
    else if (!strcmp(k, "pitch_keycenter")) c->keycenter = intval(v);
    else if (!strcmp(k, "tune")) c->tune += numval(v);
    else if (!strcmp(k, "transpose")) c->tune += 100.0 * intval(v);
    else if (!strcmp(k, "volume")) c->volume = numval(v);
    else if (!strcmp(k, "pan")) c->pan = numval(v);
    else if (!strcmp(k, "loop_mode")) {
        if (!strcmp(v, "no_loop")) c->loop = 0;
        else if (!strcmp(v, "one_shot")) c->loop = 0;
        else if (!strcmp(v, "loop_continuous")) c->loop = 1;
        else if (!strcmp(v, "loop_sustain")) c->loop = 3;
        else (*unsupported)++;
    }
    else if (!strcmp(k, "loop_start")) { c->loop_start = intval(v); c->has_loop_start = 1; }
    else if (!strcmp(k, "loop_end")) { c->loop_end = intval(v); c->has_loop_end = 1; }
    else if (!strcmp(k, "offset")) c->offset = intval(v);
    else if (!strcmp(k, "ampeg_attack")) c->attack = numval(v);
    else if (!strcmp(k, "ampeg_hold")) c->hold = numval(v);
    else if (!strcmp(k, "ampeg_decay")) c->decay = numval(v);
    else if (!strcmp(k, "ampeg_sustain")) c->sustain = numval(v) / 100.0;
    else if (!strcmp(k, "ampeg_release")) c->release = numval(v);
    else if (!strcmp(k, "group") || !strcmp(k, "off_by")) c->group = intval(v);
    else (*unsupported)++;
}

SfInstrument *sfz_load(const char *path, char *err, size_t errn)
{
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, errn, "cannot open %s", path); return NULL; }
    fseek(f, 0, SEEK_END);
    long fl = ftell(f);
    if (fl < 2 || fl > 8L * 1024 * 1024) { fclose(f); snprintf(err, errn, "not an SFZ"); return NULL; }
    char *txt = malloc((size_t)fl + 1);
    if (!txt) { fclose(f); snprintf(err, errn, "out of memory"); return NULL; }
    fseek(f, 0, SEEK_SET);
    size_t got = fread(txt, 1, (size_t)fl, f);
    fclose(f);
    txt[got] = 0;
    SfInstrument *s = calloc(1, sizeof *s);
    if (!s) { free(txt); snprintf(err, errn, "out of memory"); return NULL; }
    s->kind = 2;
    Cfg global, group, reg;
    memset(&global, 0, sizeof global);
    global.hikey = global.hivel = 127;
    global.keycenter = 60;
    global.sustain = 1;
    global.release = 0.05;
    group = global;
    reg = group;
    int in_region = 0, mode = 0, unsupported = 0;
    char line[4096];
    char *p = txt;
    while (*p) {
        char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len >= sizeof line) len = sizeof line - 1;
        memcpy(line, p, len); line[len] = 0;
        if (nl) p = nl + 1; else p += strlen(p);
        char *comment = strstr(line, "//");
        if (comment) *comment = 0;
        char *q = trim(line);
        if (!*q) continue;
        /* headers and opcodes may share a line ("<region> sample=a b.wav key=60"); a value runs
         * up to the next "name=" or "<", so sample paths may contain spaces */
        char *scan = q;
        while (*scan) {
            while (*scan && isspace((unsigned char)*scan)) scan++;
            if (!*scan) break;
            if (*scan == '<') {
                char *e = strchr(scan, '>');
                if (!e) break;
                *e = 0;
                char *h = scan + 1;
                scan = e + 1;
                if (!strcmp(h, "global")) {
                    if (in_region) add_region(s, &reg, path, err, errn);
                    in_region = 0;
                    memset(&global, 0, sizeof global);
                    global.hikey = global.hivel = 127;
                    global.keycenter = 60; global.sustain = 1; global.release = .05;
                    group = global;
                    mode = 1;
                } else if (!strcmp(h, "group")) {
                    if (in_region) add_region(s, &reg, path, err, errn);
                    in_region = 0;
                    group = global;
                    mode = 2;
                } else if (!strcmp(h, "region")) {
                    if (in_region) add_region(s, &reg, path, err, errn);
                    reg = group;
                    in_region = 1;
                    mode = 3;
                } else if (!strcmp(h, "control")) {
                    if (in_region) add_region(s, &reg, path, err, errn);
                    in_region = 0;
                    mode = 0;
                }
                continue;
            }
            char *eq = strchr(scan, '=');
            if (!eq) break;
            char *k = scan, *v = eq + 1, *end = v;
            for (;;) {
                while (*end && !isspace((unsigned char)*end)) end++;
                char *n = end;
                while (*n && isspace((unsigned char)*n)) n++;
                if (!*n || *n == '<') break;
                char *w = n;
                while (isalnum((unsigned char)*w) || *w == '_') w++;
                if (w > n && *w == '=') break;
                end = n;
            }
            char save = *end;
            *eq = 0;
            *end = 0;
            if (mode) {
                Cfg *tgt = mode == 1 ? &global : mode == 2 ? &group : &reg;
                apply_opt(tgt, trim(k), trim(v), &unsupported);
            }
            if (!save) break;
            scan = end + 1;
        }
    }
    if (in_region) add_region(s, &reg, path, err, errn);
    s->unsupported = unsupported;
    free(txt);
    if (!s->nzones) { sf_free(s); snprintf(err, errn, "SFZ has no playable regions"); return NULL; }
    const char *b = strrchr(path, '/');
    snprintf(s->name, sizeof s->name, "%s", b ? b + 1 : path);
    return s;
}
