/* SPDX-License-Identifier: MIT */
/* tinydaw: Scala scales and keyboard mappings. */
#ifndef TUNING_H
#define TUNING_H
#include <stddef.h>
#define TUNING_MAX 256
#define TUNING_TEXT 16384
typedef struct {
    int kind;                   /* 0 = 12-TET (no tuning), 1 = a scale */
    char name[64];
    char scl[TUNING_TEXT], kbm[4096];
    int n;                      /* notes per octave, including 1/1 */
    double cents[TUNING_MAX];   /* scale degree cents from 1/1; cents[0] = 0 */
    int has_kbm;
    int first, last, middle, ref_note, octave_degree, map_n;
    double ref_hz;
    int map[TUNING_MAX];        /* -1 = unmapped */
} Tuning;

void tuning_equal(Tuning *t);
void tuning_builtin(Tuning *t, int which);
int tuning_builtin_count(void);
const char *tuning_builtin_name(int which);
int tuning_parse_scl(const char *text, Tuning *t, char *err, size_t errn);
int tuning_parse_kbm(const char *text, Tuning *t, char *err, size_t errn);
void tuning_set_text(Tuning *t);              /* parse the stored scl/kbm into cents/map */
struct Project;
double tuning_hz(const struct Project *p, int note);
double tuning_ratio(const struct Project *p, int note, int root);
double tuning_hz_a4(const struct Project *p, double a4, int note);
int tuning_degree(const struct Project *p, int note);       /* 0-based scale degree, -1 unmapped */
/* For offline renders that have no Project: the current song's tuning, or equal. */
void tuning_set_current(const Tuning *t, int key_root);
double tuning_hz_current(double a4, int note);
#endif
