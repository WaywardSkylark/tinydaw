/* SPDX-License-Identifier: MIT */
/* tinydaw: a small, bounds-checked SoundFont 2 reader. No external synth. */
#include "sf.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { const unsigned char *p; size_t n; } Buf;

static uint16_t u16(const unsigned char *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t u32(const unsigned char *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static int32_t s16(const unsigned char *p) { return (int16_t)u16(p); }
static int find_chunk(const Buf *b, size_t at, size_t end, const char *id, Buf *out)
{
    while (at + 8 <= end && at + 8 <= b->n) {
        uint32_t sz = u32(b->p + at + 4);
        size_t d = at + 8;
        if (sz > end - d) return 0;
        if (!memcmp(b->p + at, id, 4)) { out->p = b->p + d; out->n = sz; return 1; }
        at = (d + sz + 1) & ~(size_t)1;
    }
    return 0;
}
static int find_list(const Buf *b, const char *type, Buf *out)
{
    size_t at = 12;
    while (at + 12 <= b->n) {
        uint32_t sz = u32(b->p + at + 4);
        if (sz > b->n - at - 8) return 0;
        if (!memcmp(b->p + at, "LIST", 4) && !memcmp(b->p + at + 8, type, 4)) {
            out->p = b->p + at + 12;
            out->n = sz - 4;
            return 1;
        }
        at += 8 + sz;
        if (at & 1) at++;
    }
    return 0;
}

typedef struct { int op; int v; } Gen;
typedef struct { unsigned char has[64]; int v[64]; } GS;
static void gs_set(GS *g, int op, int v) { if (op >= 0 && op < 64) { g->has[op] = 1; g->v[op] = v; } }
static int gs_has(const GS *g, int op) { return op >= 0 && op < 64 && g->has[op]; }
static int gs_get(const GS *g, int op, int def) { return gs_has(g, op) ? g->v[op] : def; }
static void gs_apply(GS *d, const GS *s) { for (int i = 0; i < 64; i++) if (s->has[i]) { d->has[i] = 1; d->v[i] = s->v[i]; } }

static double tc_sec(int tc) { double s = pow(2.0, tc / 1200.0); return s < 0 ? 0 : s > 60 ? 60 : s; }
static double cb_gain(int cb) { double g = pow(10.0, -cb / 200.0); return g < 0 ? 0 : g > 4 ? 4 : g; }

static int parse_gen(const Buf *b, size_t at, size_t end, GS *g)
{
    while (at + 4 <= end) {
        int op = u16(b->p + at), v = s16(b->p + at + 2);
        gs_set(g, op, v);
        at += 4;
    }
    return 1;
}

/* Reads a zero-terminated 20-byte name. */
static void sfname(char *out, size_t n, const unsigned char *p)
{
    size_t k = 0;
    while (k + 1 < n && k < 20 && p[k]) { out[k] = (char)p[k]; k++; }
    out[k] = 0;
}

SfInstrument *sf2_load(const char *path, int want_bank, int want_prog, char *err, size_t errn)
{
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, errn, "cannot open %s", path); return NULL; }
    fseek(f, 0, SEEK_END);
    long fl = ftell(f);
    if (fl < 12 || fl > 256L * 1024 * 1024) { fclose(f); snprintf(err, errn, "not a SoundFont (size)"); return NULL; }
    unsigned char *mem = malloc((size_t)fl);
    if (!mem) { fclose(f); snprintf(err, errn, "out of memory"); return NULL; }
    fseek(f, 0, SEEK_SET);
    if (fread(mem, 1, (size_t)fl, f) != (size_t)fl) { free(mem); fclose(f); snprintf(err, errn, "cannot read %s", path); return NULL; }
    fclose(f);
    Buf all = {mem, (size_t)fl};
    if (memcmp(mem, "RIFF", 4) || memcmp(mem + 8, "sfbk", 4)) { free(mem); snprintf(err, errn, "not an SF2 file"); return NULL; }
    Buf sdta, pdta;
    memset(&sdta, 0, sizeof sdta); memset(&pdta, 0, sizeof pdta);
    if (!find_list(&all, "sdta", &sdta) || !find_list(&all, "pdta", &pdta)) {
        free(mem); snprintf(err, errn, "SF2 has no sdta/pdta"); return NULL;
    }
    Buf smpl, sm24;
    memset(&smpl, 0, sizeof smpl); memset(&sm24, 0, sizeof sm24);
    if (!find_chunk(&sdta, 0, sdta.n, "smpl", &smpl) || smpl.n < 2) { free(mem); snprintf(err, errn, "SF2 has no samples"); return NULL; }
    find_chunk(&sdta, 0, sdta.n, "sm24", &sm24);
    Buf phdr, pbag, pmod, pgen, inst, ibag, imod, igen, shdr;
    memset(&phdr, 0, sizeof phdr); memset(&pbag, 0, sizeof pbag); memset(&pmod, 0, sizeof pmod);
    memset(&pgen, 0, sizeof pgen); memset(&inst, 0, sizeof inst); memset(&ibag, 0, sizeof ibag);
    memset(&imod, 0, sizeof imod); memset(&igen, 0, sizeof igen); memset(&shdr, 0, sizeof shdr);
    if (!find_chunk(&pdta, 0, pdta.n, "phdr", &phdr) || !find_chunk(&pdta, 0, pdta.n, "pbag", &pbag) ||
        !find_chunk(&pdta, 0, pdta.n, "pgen", &pgen) || !find_chunk(&pdta, 0, pdta.n, "inst", &inst) ||
        !find_chunk(&pdta, 0, pdta.n, "ibag", &ibag) || !find_chunk(&pdta, 0, pdta.n, "igen", &igen) ||
        !find_chunk(&pdta, 0, pdta.n, "shdr", &shdr) || phdr.n < 38 || shdr.n < 46 ||
        (phdr.n % 38) || (shdr.n % 46) || (pbag.n % 4) || (pgen.n % 4) || (inst.n % 22) || (ibag.n % 4) || (igen.n % 4)) {
        free(mem); snprintf(err, errn, "damaged SF2 headers"); return NULL;
    }
    int nsh = (int)(shdr.n / 46) - 1, ninst = (int)(inst.n / 22) - 1, npre = (int)(phdr.n / 38) - 1;
    if (nsh < 1 || ninst < 1 || npre < 1) { free(mem); snprintf(err, errn, "empty SF2"); return NULL; }
    int chosen = -1;
    for (int i = 0; i < npre; i++) {
        const unsigned char *h = phdr.p + (size_t)i * 38;
        if (u16(h + 22) == want_bank && u16(h + 20) == want_prog) { chosen = i; break; }
    }
    if (chosen < 0) chosen = 0;
    SfInstrument *s = calloc(1, sizeof *s);
    s->samples = calloc((size_t)nsh, sizeof *s->samples);
    if (!s || !s->samples) { free(s); free(mem); snprintf(err, errn, "out of memory"); return NULL; }
    s->nsamples = nsh;
    s->kind = 1;
    for (int i = 0; i < nsh; i++) {           /* sample data: 16 bit signed, mono, nominal 44.1 kHz */
        const unsigned char *h = shdr.p + (size_t)i * 46;
        uint32_t st = u32(h + 20), en = u32(h + 24), ls = u32(h + 28), le = u32(h + 32);
        if (st > en || en > smpl.n / 2) { snprintf(err, errn, "sample %d out of bounds", i); goto bad; }
        long n = (long)(en - st);
        s->samples[i].frames = n;
        s->samples[i].channels = 1;
        uint32_t rate = u32(h + 36);
        s->samples[i].rate = rate >= 400 && rate <= 384000 ? (int)rate : 44100;
        s->samples[i].data = malloc((size_t)n * sizeof(float));
        if (!s->samples[i].data) { snprintf(err, errn, "out of memory"); goto bad; }
        for (long k = 0; k < n; k++) {
            long src = (long)st + k;
            int32_t v = s16(smpl.p + 2 * src);
            if (sm24.p && (size_t)src < sm24.n) v = v * 256 + sm24.p[src];   /* sm24: one low byte per sample */
            else v *= 256;
            s->samples[i].data[k] = (float)(v / 8388608.0);
        }
        (void)ls; (void)le;
    }
    /* instruments: each has a global zone (the first) then its zones */
    typedef struct { GS global; GS *z; int n; } IZone;
    IZone *iz = calloc((size_t)ninst, sizeof *iz);
    if (!iz) { snprintf(err, errn, "out of memory"); goto bad; }
    for (int i = 0; i < ninst; i++) {
        int b0 = (int)u16(inst.p + (size_t)i * 22 + 20);
        int b1 = (int)u16(inst.p + (size_t)(i + 1) * 22 + 20);
        if (b0 < 0 || b1 < b0 || (size_t)b1 * 4 > ibag.n || (size_t)(b1 + 1) * 4 > ibag.n) { free(iz); goto bad; }
        iz[i].n = b1 - b0;
        iz[i].z = calloc((size_t)(iz[i].n > 0 ? iz[i].n : 1), sizeof(GS));
        if (!iz[i].z) { free(iz); goto bad; }
        GS running;
        memset(&running, 0, sizeof running);
        for (int k = 0; k < iz[i].n; k++) {
            int g0 = (int)u16(ibag.p + (size_t)(b0 + k) * 4);
            int g1 = (int)u16(ibag.p + (size_t)(b0 + k + 1) * 4);
            if (g1 < g0 || (size_t)g1 * 4 > igen.n) { free(iz); goto bad; }
            GS g;
            memset(&g, 0, sizeof g);
            parse_gen(&igen, (size_t)g0 * 4, (size_t)g1 * 4, &g);
            if (k == 0 && !gs_has(&g, 53)) { gs_apply(&running, &g); iz[i].z[k] = g; continue; }
            iz[i].z[k] = g;
        }
        iz[i].global = running;
    }
    /* presets: global zones before the ones with an instrument */
    size_t zcap = (size_t)nsh * 16 + 1024;
    s->zones = calloc(zcap, sizeof *s->zones);
    if (!s->zones) { for (int i = 0; i < ninst; i++) free(iz[i].z); free(iz); snprintf(err, errn, "out of memory"); goto bad; }
    int cap = (int)zcap, nz = 0;
    for (int p = chosen; p <= chosen; p++) {
        const unsigned char *h = phdr.p + (size_t)p * 38;
        char pn[64]; sfname(pn, sizeof pn, h);
        int b0 = (int)u16(h + 24), b1 = (int)u16(phdr.p + (size_t)(p + 1) * 38 + 24);
        if (b0 < 0 || b1 < b0 || (size_t)(b1 + 1) * 4 > pbag.n || (size_t)b1 * 4 > pbag.n) continue;
        GS pg; memset(&pg, 0, sizeof pg);
        for (int k = 0; k < b1 - b0; k++) {
            int g0 = (int)u16(pbag.p + (size_t)(b0 + k) * 4);
            int g1 = (int)u16(pbag.p + (size_t)(b0 + k + 1) * 4);
            if (g1 < g0 || (size_t)g1 * 4 > pgen.n) continue;
            GS g; memset(&g, 0, sizeof g);
            parse_gen(&pgen, (size_t)g0 * 4, (size_t)g1 * 4, &g);
            if (!gs_has(&g, 41)) { gs_apply(&pg, &g); continue; }
            int ins = gs_get(&g, 41, -1);
            if (ins < 0 || ins >= ninst) continue;
            for (int z = 0; z < iz[ins].n && nz < cap; z++) {
                GS c = pg;
                gs_apply(&c, &iz[ins].global);
                gs_apply(&c, &iz[ins].z[z]);
                int si = gs_get(&c, 53, -1);
                if (si < 0 || si >= nsh) continue;
                SfZone q; memset(&q, 0, sizeof q);
                q.sample = si; q.sample_r = -1;
                q.lokey = gs_has(&c, 43) ? (gs_get(&c, 43, 0) & 127) : 0;
                q.hikey = gs_has(&c, 43) ? ((gs_get(&c, 43, 0) >> 8) & 127) : 127;
                q.lovel = gs_has(&c, 44) ? (gs_get(&c, 44, 0) & 127) : 0;
                q.hivel = gs_has(&c, 44) ? ((gs_get(&c, 44, 0) >> 8) & 127) : 127;
                for (int lv = 0; lv < 2; lv++) {     /* the preset's ranges narrow the instrument's */
                    const GS *pr = lv ? &g : &pg;
                    if (gs_has(pr, 43)) {
                        int lo = gs_get(pr, 43, 0) & 127, hi = (gs_get(pr, 43, 0) >> 8) & 127;
                        if (lo > q.lokey) q.lokey = lo;
                        if (hi < q.hikey) q.hikey = hi;
                    }
                    if (gs_has(pr, 44)) {
                        int lo = gs_get(pr, 44, 0) & 127, hi = (gs_get(pr, 44, 0) >> 8) & 127;
                        if (lo > q.lovel) q.lovel = lo;
                        if (hi < q.hivel) q.hivel = hi;
                    }
                }
                if (q.lokey > q.hikey || q.lovel > q.hivel) continue;
                const unsigned char *sh = shdr.p + (size_t)si * 46;
                long base_start = (long)u32(sh + 20), base_end = (long)u32(sh + 24);
                long base_ls = (long)u32(sh + 28), base_le = (long)u32(sh + 32);
                long add_s = gs_get(&c, 0, 0) + 32768L * gs_get(&c, 4, 0);
                long add_e = gs_get(&c, 1, 0) + 32768L * gs_get(&c, 12, 0);
                long add_ls = gs_get(&c, 2, 0) + 32768L * gs_get(&c, 45, 0);
                long add_le = gs_get(&c, 3, 0) + 32768L * gs_get(&c, 50, 0);
                q.start = add_s;                     /* relative to the decoded sample, which begins at base_start */
                q.end = base_end - base_start + add_e;
                q.loop_start = base_ls - base_start + add_ls;
                q.loop_end = base_le - base_start + add_le;
                long nfr = s->samples[si].frames;
                if (q.start < 0) q.start = 0;
                if (q.end > nfr) q.end = nfr;
                if (q.end < q.start + 1) continue;
                if (q.loop_start < q.start) q.loop_start = q.start;
                if (q.loop_end > q.end) q.loop_end = q.end;
                if (q.loop_end <= q.loop_start) q.loop_start = q.loop_end = 0;
                q.root = gs_has(&c, 58) ? gs_get(&c, 58, 60) : (int)sh[40];
                q.tune = gs_get(&c, 59, 0) * 100.0 + gs_get(&c, 60, 0) + (signed char)sh[41];   /* + pitchCorrection */
                q.scale = gs_get(&c, 56, 100);
                q.gain = cb_gain(gs_get(&c, 48, 0));
                q.pan = gs_get(&c, 17, 0) / 500.0;
                q.pan = q.pan < -1 ? -1 : q.pan > 1 ? 1 : q.pan;
                q.loop = gs_get(&c, 54, 0);
                if (q.loop == 2) q.loop = 0;         /* 2 is 'unused': no loop */
                q.one_shot = q.loop == 0;
                q.group = gs_get(&c, 57, 0);
                q.attack = tc_sec(gs_get(&c, 34, -12000));
                q.hold = tc_sec(gs_get(&c, 35, -12000));
                q.decay = tc_sec(gs_get(&c, 36, -12000));
                q.sustain = cb_gain(gs_get(&c, 37, 0));
                q.release = tc_sec(gs_get(&c, 38, -12000));
                if (q.release < 0.005) q.release = 0.005;
                int type = u16(sh + 44);
                int link = (int)u16(sh + 42);
                if ((type & 0x0C) && link >= 0 && link < nsh && link != si) {
                    int own = 0;                     /* most files give each side its own panned zone */
                    for (int z2 = 0; z2 < iz[ins].n && !own; z2++) own = gs_get(&iz[ins].z[z2], 53, -1) == link;
                    if (!own) q.sample_r = link;
                }
                s->zones[nz++] = q;
            }
        }
    }
    {
        const unsigned char *h = phdr.p + (size_t)chosen * 38;
        sfname(s->name, sizeof s->name, h);
        if (!s->name[0]) snprintf(s->name, sizeof s->name, "%s", path);
    }
    s->nzones = nz;
    for (int i = 0; i < ninst; i++) free(iz[i].z);
    free(iz); free(mem);
    if (!nz) { sf_free(s); snprintf(err, errn, "SF2 has no playable zones"); return NULL; }
    return s;
bad:
    for (int i = 0; i < s->nsamples; i++) free(s->samples[i].data);
    free(s->samples); free(s->zones); free(s); free(mem);
    snprintf(err, errn, "damaged SF2");
    return NULL;
}

int sf2_presets(const char *path, SfPreset *out, int max, char *err, size_t errn)
{
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, errn, "cannot open %s", path); return -1; }
    fseek(f, 0, SEEK_END);
    long fl = ftell(f);
    if (fl < 12 || fl > 256L * 1024 * 1024) { fclose(f); snprintf(err, errn, "not a SoundFont"); return -1; }
    unsigned char *mem = malloc((size_t)fl);
    fseek(f, 0, SEEK_SET);
    if (!mem || fread(mem, 1, (size_t)fl, f) != (size_t)fl) { free(mem); fclose(f); snprintf(err, errn, "cannot read"); return -1; }
    fclose(f);
    Buf all = {mem, (size_t)fl}, pdta, phdr;
    if (memcmp(mem, "RIFF", 4) || !find_list(&all, "pdta", &pdta) || !find_chunk(&pdta, 0, pdta.n, "phdr", &phdr) ||
        phdr.n < 76 || phdr.n % 38) { free(mem); snprintf(err, errn, "damaged SF2"); return -1; }
    int n = (int)(phdr.n / 38) - 1, k = 0;
    for (int i = 0; i < n && k < max; i++) {
        const unsigned char *h = phdr.p + (size_t)i * 38;
        out[k].bank = u16(h + 22);
        out[k].program = u16(h + 20);
        sfname(out[k].name, sizeof out[k].name, h);
        k++;
    }
    free(mem);
    return k;
}
