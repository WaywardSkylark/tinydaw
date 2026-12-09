/* SPDX-License-Identifier: MIT */
/* tinydaw: loading/caching SoundFont and SFZ instruments. Main thread only. */
#include "sf.h"
#include "daw.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Cache {
    char path[1024];
    int kind, bank, program;
    SfInstrument *inst;
    char error[200];
    struct Cache *next;
} Cache;
static Cache *cache;

static Cache *find(const char *path, int kind, int bank, int program)
{
    for (Cache *c = cache; c; c = c->next)
        if (c->kind == kind && c->bank == bank && c->program == program && !strcmp(c->path, path)) return c;
    return NULL;
}

SfInstrument *sf_get(const char *path, int kind, int bank, int program, char *err, size_t errn)
{
    if (!path || !path[0]) { snprintf(err, errn, "no file"); return NULL; }
    Cache *c = find(path, kind, bank, program);
    if (!c) {
        c = calloc(1, sizeof *c);
        if (!c) { snprintf(err, errn, "out of memory"); return NULL; }
        snprintf(c->path, sizeof c->path, "%s", path);
        c->kind = kind;
        c->bank = bank;
        c->program = program;
        c->inst = kind == 1 ? sf2_load(path, bank, program, c->error, sizeof c->error)
                            : sfz_load(path, c->error, sizeof c->error);
        c->next = cache;
        cache = c;
    }
    if (!c->inst) { snprintf(err, errn, "%s", c->error); return NULL; }
    return c->inst;
}

void sf_track_load(Track *t, char *err, size_t errn)
{
    t->sf = NULL;
    if (!t || !t->sf_path[0]) return;
    int kind = t->sf_kind ? t->sf_kind : (strstr(t->sf_path, ".sfz") || strstr(t->sf_path, ".SFZ")) ? 2 : 1;
    t->sf = sf_get(t->sf_path, kind, t->sf_bank, t->sf_program, err, errn);
}

void sf_track_reload(Project *p)
{
    for (int t = 0; t < p->ntracks; t++) {
        char err[200];
        sf_track_load(&p->tracks[t], err, sizeof err);
    }
}

int sf_track_set(Project *p, int track, const char *path, int kind, int bank, int program, char *err, size_t errn)
{
    if (track < 0 || track >= p->ntracks) return -1;
    SfInstrument *s = sf_get(path, kind, bank, program, err, errn);
    Track *t = &p->tracks[track];
    t->sf = s;
    snprintf(t->sf_path, sizeof t->sf_path, "%s", path);
    t->sf_kind = kind;
    t->sf_bank = bank;
    t->sf_program = program;
    t->instrument = 0;
    t->synth = 0;
    t->synth_prev_instrument = 0;
    return s ? 0 : -1;
}

void sf_cache_forget(void)
{
    while (cache) {
        Cache *n = cache->next;
        sf_free(cache->inst);
        free(cache);
        cache = n;
    }
}
