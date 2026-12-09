/* A developer measure: 16 SF2 voices, like the 16-voice Synth bench. */
#include "sf.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
_Atomic int g_rate = 48000;

typedef struct { unsigned char p[65536]; size_t n; } B;
static void u16(B *b, unsigned v) { b->p[b->n++] = v; b->p[b->n++] = v >> 8; }
static void u32(B *b, unsigned v) { for (int i = 0; i < 4; i++) b->p[b->n++] = v >> (8 * i); }
static void nm(B *b, const char *s) { memset(b->p + b->n, 0, 20); memcpy(b->p + b->n, s, strlen(s) > 19 ? 19 : strlen(s)); b->n += 20; }
static void ch(B *o, const char *id, B *d) { memcpy(o->p + o->n, id, 4); o->n += 4; u32(o, (unsigned)d->n); memcpy(o->p + o->n, d->p, d->n); o->n += d->n; }
static B lst(const char *t, B *d) { B b = {{0}, 0}; memcpy(b.p, t, 4); b.n = 4; memcpy(b.p + b.n, d->p, d->n); b.n += d->n; B o = {{0}, 0}; ch(&o, "LIST", &b); return o; }
static int make(const char *path)
{
    B sm = {{0},0}, sdc = {{0},0}, sd = {{0},0}, ph = {{0},0}, pb = {{0},0}, pg = {{0},0}, in = {{0},0}, ib = {{0},0}, ig = {{0},0}, sh = {{0},0}, pd = {{0},0}, body = {{0},0}, out = {{0},0};
    for (int i = 0; i < 2000; i++) u16(&sm, (unsigned)(int)(12000 * sin(2 * 3.141592653589793 * 220 * i / 44100)));
    ch(&sdc, "smpl", &sm); sd = lst("sdta", &sdc);
    nm(&ph, "Bench"); u16(&ph, 0); u16(&ph, 0); u16(&ph, 0); u32(&ph, 0); u32(&ph, 0); u32(&ph, 0);
    nm(&ph, "EOP"); u16(&ph, 0); u16(&ph, 0); u16(&ph, 1); u32(&ph, 0); u32(&ph, 0); u32(&ph, 0);
    u16(&pb, 0); u16(&pb, 0); u16(&pb, 2); u16(&pb, 0);
    u16(&pg, 41); u16(&pg, 0); u16(&pg, 0); u16(&pg, 0);
    nm(&in, "I"); u16(&in, 0); nm(&in, "EOI"); u16(&in, 1);
    u16(&ib, 0); u16(&ib, 0); u16(&ib, 1); u16(&ib, 0);
    u16(&ig, 53); u16(&ig, 0); u16(&ig, 54); u16(&ig, 1); u16(&ig, 0); u16(&ig, 0);
    nm(&sh, "S"); u32(&sh, 0); u32(&sh, 2000); u32(&sh, 100); u32(&sh, 1900); u32(&sh, 44100);
    unsigned char r = 60, c = 0; sh.p[sh.n++] = r; sh.p[sh.n++] = c; u16(&sh, 0); u16(&sh, 1);
    nm(&sh, "EOS"); for (int i = 0; i < 13; i++) u16(&sh, 0);
    ch(&pd, "phdr", &ph); ch(&pd, "pbag", &pb); ch(&pd, "pmod", &sm); ch(&pd, "pgen", &pg);
    ch(&pd, "inst", &in); ch(&pd, "ibag", &ib); ch(&pd, "imod", &sm); ch(&pd, "igen", &ig); ch(&pd, "shdr", &sh);
    B pdl = lst("pdta", &pd); memcpy(body.p + body.n, "sfbk", 4); body.n = 4; memcpy(body.p + body.n, sd.p, sd.n); body.n += sd.n; memcpy(body.p + body.n, pdl.p, pdl.n); body.n += pdl.n;
    memcpy(out.p + out.n, "RIFF", 4); out.n = 4; u32(&out, (unsigned)body.n); memcpy(out.p + out.n, body.p, body.n); out.n += body.n;
    FILE *f = fopen(path, "wb"); if (!f) return 0; int ok = fwrite(out.p, 1, out.n, f) == out.n; fclose(f); return ok;
}
int main(void)
{
    const char *p = "/tmp/tinydaw-bench-sf2.sf2";
    if (!make(p)) return 1;
    char e[200]; SfInstrument *s = sf2_load(p, 0, 0, e, sizeof e); remove(p);
    if (!s) { fprintf(stderr, "sf2: %s\n", e); return 1; }
    SfTrack t; sf_track_init(&t);
    for (int i = 0; i < 16; i++) sf_track_note(&t, s, 48 + i, 100, 1);
    float buf[1024]; clock_t a = clock(); long frames = (long)SR * 8;
    for (long f = 0; f < frames; f += 256) sf_track_render(&t, buf, 256, 0.5);
    double sec = (double)(clock() - a) / CLOCKS_PER_SEC;
    printf("SF2 16 voices: %.2f%% of one core (%ld frames)\n", 100.0 * sec / ((double)frames / SR), frames);
    sf_track_clear(&t); sf_free(s); return 0;
}
