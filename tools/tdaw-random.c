/* SPDX-License-Identifier: MIT
 * The command line and tinydaw playback for the C tdaw-random.
 */

#define _XOPEN_SOURCE 700
#define _DEFAULT_SOURCE

#include "tdaw-random.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PATH_BUF 4096
#ifndef PATH_MAX
#define PATH_MAX PATH_BUF
#endif

static uint64_t splitmix64(uint64_t x)
{
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

/* --------------------------------------------------------------- playback */

static char *find_in_path(const char *name)
{
    const char *path = getenv("PATH");
    const char *p;
    if (strchr(name, '/')) return access(name, X_OK) == 0 ? xstrdup(name) : NULL;
    if (!path || !*path) path = "/usr/local/bin:/usr/bin:/bin";
    p = path;
    for (;;) {
        const char *end = strchr(p, ':');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len == 0) {
            if (access(name, X_OK) == 0) return xstrdup(name);
        } else if (len < (size_t)PATH_BUF) {
            size_t need = len + 1 + strlen(name) + 1;
            char *cand = xmalloc(need);
            snprintf(cand, need, "%.*s/%s", (int)len, p, name);
            if (access(cand, X_OK) == 0) return cand;
            free(cand);
        }
        if (!end) break;
        p = end + 1;
    }
    return NULL;
}

/* The directory holding this executable, for a tinydaw installed beside it. */
static char *program_dir(const char *argv0)
{
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    char *slash;
    if (n > 0) {
        exe[n] = 0;
        slash = strrchr(exe, '/');
        if (slash) {
            *slash = 0;
            return xstrdup(exe);
        }
    }
    if (strchr(argv0, '/')) {
        char *copy = xstrdup(argv0);
        slash = strrchr(copy, '/');
        if (slash) {
            *slash = 0;
            return copy;
        }
        free(copy);
    }
    return NULL;
}

static char *find_tinydaw(const char *argv0)
{
    const char *env = getenv("TINYDAW");
    char *found = NULL, *dir;
    if (env && *env) found = find_in_path(env);
    if (!found && (dir = program_dir(argv0)) != NULL) {
        size_t need = strlen(dir) + 1 + strlen("tinydaw") + 1;
        found = xmalloc(need);
        snprintf(found, need, "%s/tinydaw", dir);
        free(dir);
        if (access(found, X_OK) != 0) {
            free(found);
            found = NULL;
        }
    }
    if (!found) found = find_in_path("tinydaw");
    if (!found)
        fputs("tdaw-random: tinydaw not found (set TINYDAW, or put tinydaw on PATH)\n", stderr);
    return found;
}

typedef struct {
    const char *name;
    const char *args[5];
} Player;

static const Player PLAYERS[] = {
    {"paplay", {NULL}},
    {"pw-play", {NULL}},
    {"aplay", {"-q", NULL}},
    {"ffplay", {"-nodisp", "-autoexit", "-loglevel", "quiet", NULL}},
    {"mpv", {"--no-video", "--really-quiet", NULL}},
};

static int run_program(const char *prog, char *const argv[], int quiet)
{
    pid_t pid = fork();
    int status;
    if (pid < 0) {
        fprintf(stderr, "tdaw-random: can't run %s: %s\n", prog, strerror(errno));
        return -1;
    }
    if (pid == 0) {
        if (quiet) {
            int fd = open("/dev/null", O_WRONLY);
            if (fd >= 0) {
                dup2(fd, STDOUT_FILENO);
                dup2(fd, STDERR_FILENO);
                close(fd);
            }
        }
        execv(prog, argv);
        fprintf(stderr, "tdaw-random: can't run %s: %s\n", prog, strerror(errno));
        _exit(127);
    }
    while (waitpid(pid, &status, 0) < 0) {
        if (errno == EINTR) continue;
        return -1;
    }
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return 128 + (WIFSIGNALED(status) ? WTERMSIG(status) : 0);
}

static char *find_player(int *which)
{
    int i;
    for (i = 0; i < (int)(sizeof PLAYERS / sizeof PLAYERS[0]); i++) {
        char *p = find_in_path(PLAYERS[i].name);
        if (p) {
            *which = i;
            return p;
        }
    }
    return NULL;
}

static int wav_seconds(const char *path, double *seconds)
{
    FILE *f = fopen(path, "rb");
    unsigned char head[12];
    unsigned long rate = 0, data = 0;
    int channels = 0, bits = 0;
    if (!f) return 0;
    if (fread(head, 1, 12, f) != 12 || memcmp(head, "RIFF", 4) || memcmp(head + 8, "WAVE", 4)) {
        fclose(f);
        return 0;
    }
    for (;;) {
        unsigned char h[8];
        unsigned long size;
        if (fread(h, 1, 8, f) != 8) break;
        size = (unsigned long)h[4] | ((unsigned long)h[5] << 8) |
               ((unsigned long)h[6] << 16) | ((unsigned long)h[7] << 24);
        if (!memcmp(h, "fmt ", 4)) {
            unsigned char fmt[16];
            if (size < 16 || fread(fmt, 1, 16, f) != 16) break;
            channels = fmt[2] | (fmt[3] << 8);
            rate = (unsigned long)fmt[4] | ((unsigned long)fmt[5] << 8) |
                   ((unsigned long)fmt[6] << 16) | ((unsigned long)fmt[7] << 24);
            bits = fmt[14] | (fmt[15] << 8);
            if (size > 16 && fseek(f, (long)(size - 16 + (size & 1)), SEEK_CUR) != 0) break;
        } else if (!memcmp(h, "data", 4)) {
            data = size;
            break;
        } else if (fseek(f, (long)(size + (size & 1)), SEEK_CUR) != 0) {
            break;
        }
    }
    fclose(f);
    if (!rate || !channels || !bits || !data) return 0;
    *seconds = (double)data / ((double)rate * channels * (bits / 8.0));
    return 1;
}

static int render_and_play(const char *tinydaw, const char *project, const char *wav,
                           int do_play, int show_wrote)
{
    char *argv[5];
    const char *base = strrchr(project, '/');
    int status;
    base = base ? base + 1 : project;
    fprintf(stderr, "rendering %s ...\n", base);
    argv[0] = (char *)tinydaw;
    argv[1] = (char *)project;
    argv[2] = (char *)"--export";
    argv[3] = (char *)wav;
    argv[4] = NULL;
    status = run_program(tinydaw, argv, 0);
    if (status != 0) {
        fprintf(stderr, "tdaw-random: tinydaw couldn't export %s (exit %d)\n", wav, status);
        return 1;
    }
    if (show_wrote) {
        double sec;
        if (wav_seconds(wav, &sec)) printf("wrote %s (%.1f s)\n", wav, sec);
        else printf("wrote %s\n", wav);
    }
    if (do_play) {
        int which = -1;
        char *player = find_player(&which);
        if (!player) {
            fprintf(stderr, "couldn't find an audio player; the render is at %s\n", wav);
            return 2;
        }
        {
            char *pargv[8];
            int n = 0, k;
            pargv[n++] = player;
            for (k = 0; PLAYERS[which].args[k]; k++) {
                if (n >= (int)(sizeof pargv / sizeof pargv[0]) - 2) internal_error("player arguments");
                pargv[n++] = (char *)PLAYERS[which].args[k];
            }
            pargv[n++] = (char *)wav;
            pargv[n] = NULL;
            status = run_program(player, pargv, 1);
            if (status != 0) {
                fprintf(stderr, "tdaw-random: %s couldn't play %s\n", PLAYERS[which].name, wav);
                free(player);
                return 2;
            }
        }
        free(player);
    }
    return 0;
}

static char *temp_wav(void)
{
    const char *dir = getenv("TMPDIR");
    size_t need;
    char *path;
    int fd;
    if (!dir || !*dir) dir = "/tmp";
    need = strlen(dir) + strlen("/tdaw-XXXXXX.wav") + 1;
    path = xmalloc(need);
    if (snprintf(path, need, "%s/tdaw-XXXXXX.wav", dir) >= (int)need) {
        fputs("tdaw-random: temporary path is too long\n", stderr);
        free(path);
        return NULL;
    }
    fd = mkstemps(path, 4);
    if (fd < 0) {
        fprintf(stderr, "tdaw-random: can't make a temporary file: %s\n", strerror(errno));
        free(path);
        return NULL;
    }
    if (close(fd) != 0) {
        fprintf(stderr, "tdaw-random: can't close %s: %s\n", path, strerror(errno));
        unlink(path);
        free(path);
        return NULL;
    }
    return path;
}

static int play_project(const char *argv0, const char *project, const char *wav, int do_play)
{
    char *tinydaw, *tmp = NULL;
    int rc;
    if (access(project, R_OK) != 0) {
        fprintf(stderr, "tdaw-random: can't read %s: %s\n", project, strerror(errno));
        return 1;
    }
    tinydaw = find_tinydaw(argv0);
    if (!tinydaw) return 1;
    if (!wav) {
        tmp = temp_wav();
        if (!tmp) {
            free(tinydaw);
            return 1;
        }
        wav = tmp;
    }
    rc = render_and_play(tinydaw, project, wav, do_play, wav != tmp);
    if (tmp) {
        if (rc != 2) unlink(tmp);
        free(tmp);
    }
    free(tinydaw);
    return rc == 2 ? 0 : rc;
}

/* --------------------------------------------------------------- command line */

typedef struct {
    int have_seed;
    long long seed;
    const char *genre;
    long long bars;
    const char *out;
    long long bpm;
    int have_bpm;
    const char *key;
    const char *title;
    const char *wav;
    int play;
} GenOpts;

static const char *GEN_USAGE =
    "usage: tdaw-random [-h] [--seed SEED] [--genre STYLE] [--bars BARS]\n"
    "                   [--out FILE.tdaw] [--bpm BPM] [--key \"A minor\"]\n"
    "                   [--title TITLE] [--play] [--wav OUT.wav] [--version]\n";

static void gen_help(void)
{
    printf("%s"
           "\nMake a random tinydaw song.\n\n"
           "  -g, --genre STYLE   house, techno, trap, lofi, synthwave, chiptune,\n"
           "                      ambient, dnb, hiphop, disco or rock\n"
           "  -s, --seed N        repeat a song exactly\n"
           "  -b, --bars N        length in bars (8 to 256, a multiple of 4; default 32)\n"
           "  -o, --out FILE      where to write the project\n"
           "      --bpm N         tempo (default: the style's)\n"
           "      --key \"A minor\" key and scale\n"
           "      --title TEXT    song title\n"
           "      --play          render with tinydaw and play the WAV\n"
           "      --wav OUT.wav   render with tinydaw to OUT.wav (and play with --play)\n"
           "  -h, --help          this text\n"
           "      --version       print the version\n"
           "\nAlso: tdaw-random genres   list the styles\n"
           "      tdaw-random play FILE [--wav OUT.wav] [--no-play]\n",
           GEN_USAGE);
}

static int bad_usage(const char *msg)
{
    fputs(GEN_USAGE, stderr);
    fprintf(stderr, "tdaw-random: error: %s\n", msg);
    return 2;
}

static int parse_ll(const char *s, long long *v)
{
    char *end;
    long long x;
    errno = 0;
    x = strtoll(s, &end, 10);
    if (end == s || *end != 0 || errno == ERANGE) return -1;
    *v = x;
    return 0;
}

/* The value after an option: its inline form, else the next argument. */
static const char *need_value(int argc, char **argv, int *i, const char *val,
                              const char *name)
{
    char msg[128];
    if (val) return val;
    if (*i + 1 < argc) return argv[++*i];
    snprintf(msg, sizeof msg, "argument %s: expected one argument", name);
    exit(bad_usage(msg));
}

static int parse_gen(int argc, char **argv, GenOpts *o, int *help)
{
    int i;
    *help = 0;
    memset(o, 0, sizeof *o);
    o->bars = 32;
    for (i = 0; i < argc; i++) {
        const char *a = argv[i];
        const char *val = NULL, *eq;
        size_t nlen;
        if (!strcmp(a, "--")) {
            if (i + 1 < argc) return bad_usage("unrecognized arguments after --");
            break;
        }
        if (a[0] != '-' || !a[1]) return bad_usage("unrecognized arguments");
        if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            *help = 1;
            return 0;
        }
        if (!strcmp(a, "--version")) {
            printf("tdaw-random %s\n", VERSION);
            return 1;
        }
        if (a[1] == '-') {
            eq = strchr(a, '=');
            nlen = eq ? (size_t)(eq - a) : strlen(a);
            if (eq) val = eq + 1;
            if (nlen == 6 && !strncmp(a, "--seed", 6)) {
                val = need_value(argc, argv, &i, val, "--seed");
                if (parse_ll(val, &o->seed) < 0)
                    return bad_usage("argument --seed: invalid int value");
                o->have_seed = 1;
            } else if (nlen == 7 && !strncmp(a, "--genre", 7)) {
                val = need_value(argc, argv, &i, val, "--genre");
                o->genre = val;
            } else if (nlen == 6 && !strncmp(a, "--bars", 6)) {
                val = need_value(argc, argv, &i, val, "--bars");
                if (parse_ll(val, &o->bars) < 0)
                    return bad_usage("argument --bars: invalid int value");
            } else if (nlen == 5 && !strncmp(a, "--out", 5)) {
                val = need_value(argc, argv, &i, val, "--out");
                o->out = val;
            } else if (nlen == 5 && !strncmp(a, "--bpm", 5)) {
                val = need_value(argc, argv, &i, val, "--bpm");
                if (parse_ll(val, &o->bpm) < 0)
                    return bad_usage("argument --bpm: invalid int value");
                o->have_bpm = 1;
            } else if (nlen == 5 && !strncmp(a, "--key", 5)) {
                val = need_value(argc, argv, &i, val, "--key");
                o->key = val;
            } else if (nlen == 7 && !strncmp(a, "--title", 7)) {
                val = need_value(argc, argv, &i, val, "--title");
                o->title = val;
            } else if (nlen == 6 && !strncmp(a, "--play", 6) && !val) {
                o->play = 1;
            } else if (nlen == 5 && !strncmp(a, "--wav", 5)) {
                val = need_value(argc, argv, &i, val, "--wav");
                o->wav = val;
            } else {
                char msg[128];
                snprintf(msg, sizeof msg, "unrecognized arguments: %s", a);
                return bad_usage(msg);
            }
        } else {
            char opt = a[1];
            if (a[2]) val = a + 2;
            else {
                if (++i >= argc) {
                    char msg[64];
                    snprintf(msg, sizeof msg, "argument -%c: expected one argument", opt);
                    return bad_usage(msg);
                }
                val = argv[i];
            }
            if (opt == 's') {
                if (parse_ll(val, &o->seed) < 0)
                    return bad_usage("argument -s/--seed: invalid int value");
                o->have_seed = 1;
            } else if (opt == 'g') {
                o->genre = val;
            } else if (opt == 'b') {
                if (parse_ll(val, &o->bars) < 0)
                    return bad_usage("argument -b/--bars: invalid int value");
            } else if (opt == 'o') {
                o->out = val;
            } else {
                char msg[64];
                snprintf(msg, sizeof msg, "unrecognized arguments: %s", a);
                return bad_usage(msg);
            }
        }
    }
    return 0;
}

static char *slugify(const char *text)
{
    size_t n = strlen(text), i, j = 0;
    char *out = xmalloc(n + 1);
    int pending = 0;
    for (i = 0; i < n; i++) {
        int c = (unsigned char)text[i];
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            if (pending && j > 0) out[j++] = '-';
            pending = 0;
            out[j++] = (char)c;
        } else {
            pending = 1;
        }
    }
    out[j] = 0;
    if (j == 0) {
        free(out);
        return xstrdup("random-song");
    }
    return out;
}

static char *default_out(const char *title)
{
    char *slug = slugify(title);
    size_t need = strlen(slug) + 16;
    char *out = xmalloc(need);
    int k;
    if (snprintf(out, need, "%s.tdaw", slug) >= (int)need) internal_error("output name");
    for (k = 2; access(out, F_OK) == 0; k++) {
        need = strlen(slug) + 32;
        out = xrealloc(out, need);
        if (snprintf(out, need, "%s-%d.tdaw", slug, k) >= (int)need)
            internal_error("output name");
    }
    free(slug);
    return out;
}

static long long random_seed(void)
{
    struct timespec ts;
    uint64_t x;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) {
        ts.tv_sec = time(NULL);
        ts.tv_nsec = 0;
    }
    x = (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
    x ^= (uint64_t)getpid() << 32;
    x ^= (uint64_t)(uintptr_t)&ts;
    return (long long)(splitmix64(x) & 0x3fffffffULL);
}

static void duration_text(double seconds, char *out, size_t n)
{
    long total = round_even(seconds);
    long m = total / 60, s = total % 60;
    int got = snprintf(out, n, "%ld:%02ld", m, s);
    if (got < 0 || (size_t)got >= n) internal_error("duration");
}

static int cmd_gen(const char *argv0, const GenOpts *o)
{
    long long seed = o->have_seed ? o->seed : random_seed();
    Composer *c = comp_new(seed, o->genre, o->bars, o->bpm, o->have_bpm, o->key, o->title);
    Song song;
    char *out = NULL;
    int rc = 0;
    if (!c) return 1;
    compose(c, &song);
    out = (o->out && *o->out) ? xstrdup(o->out) : default_out(song.title);
    if (save_song(&song, out) < 0) {
        rc = 1;
    } else {
        char dur[32], bpm[32];
        long end = 0;
        int i;
        char *abs;
        for (i = 0; i < song.nclips; i++) {
            long e = song.clips[i].start + song.clips[i].length;
            if (e > end) end = e;
        }
        duration_text((double)end / song.rate, dur, sizeof dur);
        if (snprintf(bpm, sizeof bpm, "%g", song.bpm) < 0) internal_error("tempo");
        printf("\"%s\"  %s  %s  %s bpm  %d bars  (%s)\n", song.title,
               comp_genre_name(c), comp_scale_name(c), bpm, comp_bars(c), dur);
        abs = realpath(out, NULL);
        printf("wrote %s\n", abs ? abs : out);
        free(abs);
        printf("seed %lld   (again: --seed %lld)\n", seed, seed);
        if (!o->play && !(o->wav && *o->wav)) {
            printf("play it in tinydaw:  tinydaw %s\n", out);
            printf("or hear it here:     tdaw-random play %s\n", out);
        }
        if ((o->wav && *o->wav) || o->play) {
            char *tinydaw = find_tinydaw(argv0);
            if (!tinydaw) {
                rc = 1;
            } else if (o->wav && *o->wav) {
                rc = render_and_play(tinydaw, out, o->wav, o->play, 1);
            } else {
                char *tmp = temp_wav();
                if (!tmp) rc = 1;
                else {
                    rc = render_and_play(tinydaw, out, tmp, 1, 0);
                    if (rc != 2) unlink(tmp);
                    if (rc == 2) rc = 0;
                    free(tmp);
                }
            }
            free(tinydaw);
        }
    }
    song_free(&song);
    comp_free(c);
    free(out);
    return rc;
}


static int cmd_play(const char *argv0, int argc, char **argv)
{
    const char *project = NULL, *wav = NULL;
    int no_play = 0, i;
    for (i = 0; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            printf("usage: tdaw-random play FILE [--wav OUT.wav] [--no-play]\n\n"
                   "Render a .tdaw file with tinydaw and play the WAV.\n");
            return 0;
        }
        if (!strcmp(a, "--no-play")) {
            no_play = 1;
        } else if (!strncmp(a, "--wav=", 6)) {
            if (!a[6]) {
                fputs("usage: tdaw-random play FILE [--wav OUT.wav] [--no-play]\n", stderr);
                fputs("tdaw-random play: error: argument --wav: expected one argument\n", stderr);
                return 2;
            }
            wav = a + 6;
        } else if (!strcmp(a, "--wav")) {
            if (++i >= argc) {
                fputs("usage: tdaw-random play FILE [--wav OUT.wav] [--no-play]\n", stderr);
                fputs("tdaw-random play: error: argument --wav: expected one argument\n", stderr);
                return 2;
            }
            wav = argv[i];
        } else if (a[0] == '-' && a[1]) {
            fprintf(stderr, "usage: tdaw-random play FILE [--wav OUT.wav] [--no-play]\n");
            fprintf(stderr, "tdaw-random play: error: unrecognized arguments: %s\n", a);
            return 2;
        } else if (!project) {
            project = a;
        } else {
            fputs("usage: tdaw-random play FILE [--wav OUT.wav] [--no-play]\n", stderr);
            fputs("tdaw-random play: error: unrecognized arguments\n", stderr);
            return 2;
        }
    }
    if (!project) {
        fputs("usage: tdaw-random play FILE [--wav OUT.wav] [--no-play]\n", stderr);
        fputs("tdaw-random play: error: the following arguments are required: file\n", stderr);
        return 2;
    }
    if (wav && !*wav) wav = NULL;
    if (no_play && !wav) {
        fputs("usage: tdaw-random play FILE [--wav OUT.wav] [--no-play]\n", stderr);
        fputs("tdaw-random play: error: --no-play needs --wav OUT.wav "
              "(otherwise there is nothing to keep)\n", stderr);
        return 2;
    }
    return play_project(argv0, project, wav, !no_play);
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "play"))
        return cmd_play(argv[0], argc - 2, argv + 2);
    if (argc > 1 && !strcmp(argv[1], "genres")) {
        print_genres();
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "gui")) {
        fputs("tdaw-random: gui is not in this build (the Python tdaw-random has the deck)\n", stderr);
        return 1;
    }
    {
        GenOpts o;
        int help = 0, parsed;
        int start = (argc > 1 && !strcmp(argv[1], "gen")) ? 2 : 1;
        parsed = parse_gen(argc - start, argv + start, &o, &help);
        if (parsed == 1) return 0;
        if (parsed != 0) return parsed;
        if (help) {
            gen_help();
            return 0;
        }
        return cmd_gen(argv[0], &o);
    }
}
