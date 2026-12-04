/* SPDX-License-Identifier: MIT
 * tdaw-random-gui: a small window on the C tdaw-random.  Pick a style and a length, make songs,
 * hear them, open one in tinydaw.  SDL2 and SDL2_ttf only; the work is done by tdaw-random-c, the
 * program beside this one, so the window and the command line can't drift apart.
 *
 *   tdaw-random-gui [FOLDER]     songs are written to FOLDER (default ~/Music/tdaw-random)
 *   tdaw-random-gui --selftest   no window: make one song through the same path, and say ok
 *   tdaw-random-gui --shot F.bmp [FOLDER]   make two songs, draw the window once into F.bmp, and leave
 *                                (with SDL_VIDEODRIVER=dummy no screen is needed: how the look is checked)
 */
#define _POSIX_C_SOURCE 200809L
#include <SDL.h>
#include <SDL_ttf.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define W 760
#define H 540
#define MAX_SONGS 200
#define ROWS 9

static const char *STYLES[] = {"any", "ambient", "chiptune", "disco", "dnb", "hiphop", "house",
                               "lofi", "rock", "synthwave", "techno", "trap"};
#define NSTYLES ((int)(sizeof STYLES / sizeof *STYLES))

typedef struct { char path[PATH_MAX]; char label[160]; } Entry;

static Entry songs[MAX_SONGS];
static int nsongs, selected = -1, scroll, style, bars = 32;
static char engine[PATH_MAX], folder[PATH_MAX], status[200] = "Pick a style and press Generate.";
static pid_t playing;

static void set_status(const char *fmt, const char *arg) { snprintf(status, sizeof status, fmt, arg); }

/* tdaw-random-c is looked for beside this program, then on the PATH */
static void find_engine(const char *argv0)
{
    char self[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", self, sizeof self - 1);
    if (n < 0) { snprintf(self, sizeof self, "%s", argv0); n = (ssize_t)strlen(self); }
    self[n] = 0;
    char *slash = strrchr(self, '/');
    if (slash) {
        *slash = 0;
        snprintf(engine, sizeof engine, "%.*s/tdaw-random-c", (int)(sizeof engine - 16), self);
        if (access(engine, X_OK) == 0) return;
    }
    snprintf(engine, sizeof engine, "tdaw-random-c");
}

static void add_song(const char *path, const char *label)
{
    if (nsongs == MAX_SONGS) { memmove(songs, songs + 1, sizeof *songs * (MAX_SONGS - 1)); nsongs--; }
    snprintf(songs[nsongs].path, sizeof songs[nsongs].path, "%s", path);
    snprintf(songs[nsongs].label, sizeof songs[nsongs].label, "%s", label);
    selected = nsongs++;
    scroll = nsongs > ROWS ? nsongs - ROWS : 0;
}

/* the songs already in the folder, so yesterday's are there to play */
static void load_folder(void)
{
    struct dirent **names;
    int n = scandir(folder, &names, NULL, alphasort);
    for (int i = 0; i < n; i++) {
        size_t len = strlen(names[i]->d_name);
        if (len > 5 && strcmp(names[i]->d_name + len - 5, ".tdaw") == 0) {
            char path[PATH_MAX];
            snprintf(path, sizeof path, "%.*s/%s", (int)(sizeof path - 260), folder, names[i]->d_name);
            add_song(path, names[i]->d_name);
        }
        free(names[i]);
    }
    if (n >= 0) free(names);
    selected = -1;
}

/* One song: tdaw-random-c writes it and prints its line ("Title"  style  scale  bpm  bars  (m:ss)),
 * which becomes the row's text.  The name is ours (time and a count), so two never collide. */
static int generate(void)
{
    static int count;
    char path[PATH_MAX], cmd[PATH_MAX * 2 + 200], genre[40] = "", line[300], first[160] = "", err[200] = "";
    snprintf(path, sizeof path, "%.*s/song-%ld-%d.tdaw", (int)(sizeof path - 60), folder, (long)time(NULL), ++count);
    if (style > 0) snprintf(genre, sizeof genre, "-g %s", STYLES[style]);
    /* (the paths are ours or the user's own folder, in single quotes; a quote in the folder's name is refused at start) */
    snprintf(cmd, sizeof cmd, "'%s' %s -b %d -o '%s' 2>&1", engine, genre, bars, path);
    FILE *p = popen(cmd, "r");
    if (!p) { set_status("Couldn't run %s", engine); return 0; }
    while (fgets(line, sizeof line, p)) {
        line[strcspn(line, "\n")] = 0;
        if (!*first && line[0] == '"') snprintf(first, sizeof first, "%s", line);
        if (*line) snprintf(err, sizeof err, "%.199s", line);
    }
    int rc = pclose(p);
    if (rc != 0 || !*first || access(path, R_OK) != 0) { set_status("No song: %s", *err ? err : "tdaw-random-c said nothing"); return 0; }
    add_song(path, first);
    set_status("Made %s", first);
    return 1;
}

static void stop(void)
{
    if (playing > 0) { kill(-playing, SIGTERM); waitpid(playing, NULL, 0); playing = 0; }
}

/* in its own process group, so Stop ends the renderer and the player under it too */
static void spawn(const char *a, const char *b, const char *c, int track)
{
    pid_t pid = fork();
    if (pid == 0) {
        setpgid(0, 0);
        if (!freopen("/dev/null", "w", stdout)) _exit(126);
        execlp(a, a, b, c, (char *)NULL);
        _exit(127);
    }
    if (pid > 0 && track) playing = pid;
}

static void play(void)
{
    if (selected < 0) { set_status("%s", "Pick a song in the list first."); return; }
    stop();
    spawn(engine, "play", songs[selected].path, 1);
    set_status("Playing %s (tinydaw renders it first: a few seconds)", songs[selected].label);
}

/* ---- drawing ---- */
static SDL_Renderer *ren;
static TTF_Font *font, *big;
typedef struct { SDL_Rect r; const char *text; } Button;

static void text(TTF_Font *f, const char *s, int x, int y, SDL_Color c, int maxw)
{
    if (!*s) return;
    SDL_Surface *surf = TTF_RenderUTF8_Blended(f, s, c);
    if (!surf) return;
    SDL_Texture *t = SDL_CreateTextureFromSurface(ren, surf);
    SDL_Rect src = {0, 0, surf->w > maxw ? maxw : surf->w, surf->h}, dst = {x, y, src.w, src.h};
    SDL_RenderCopy(ren, t, &src, &dst);
    SDL_DestroyTexture(t);
    SDL_FreeSurface(surf);
}

static const SDL_Color INK = {0xd8, 0xf6, 0xff, 255}, DIM = {0x6f, 0x9a, 0xb0, 255}, HOT = {0x06, 0x12, 0x1c, 255};

static void button(const Button *b, int on, int mx, int my)
{
    SDL_Point m = {mx, my};
    int over = SDL_PointInRect(&m, &b->r);
    if (on) SDL_SetRenderDrawColor(ren, 0x2f, 0xe6, 0xff, 255);
    else if (over) SDL_SetRenderDrawColor(ren, 0x1c, 0x4a, 0x66, 255);
    else SDL_SetRenderDrawColor(ren, 0x10, 0x2a, 0x3d, 255);
    SDL_RenderFillRect(ren, &b->r);
    SDL_SetRenderDrawColor(ren, 0x2f, 0xe6, 0xff, 255);
    SDL_RenderDrawRect(ren, &b->r);
    int tw = 0, th = 0;
    TTF_SizeUTF8(font, b->text, &tw, &th);
    text(font, b->text, b->r.x + (b->r.w - tw) / 2, b->r.y + (b->r.h - th) / 2, on ? HOT : INK, b->r.w);
}

static int hit(const Button *b, int x, int y) { SDL_Point p = {x, y}; return SDL_PointInRect(&p, &b->r); }

static TTF_Font *open_font(const char *pattern, int size)
{
    char cmd[200], path[PATH_MAX] = "";
    snprintf(cmd, sizeof cmd, "fc-match -f '%%{file}' '%s' 2>/dev/null", pattern);
    FILE *p = popen(cmd, "r");
    if (p) { if (!fgets(path, sizeof path, p)) path[0] = 0; pclose(p); }
    TTF_Font *f = *path ? TTF_OpenFont(path, size) : NULL;
    return f ? f : TTF_OpenFont("/usr/share/fonts/TTF/DejaVuSans.ttf", size);
}

int main(int argc, char **argv)
{
    int selftest = argc > 1 && strcmp(argv[1], "--selftest") == 0;
    const char *shot = argc > 2 && strcmp(argv[1], "--shot") == 0 ? argv[2] : NULL;
    if (shot) { argv += 2; argc -= 2; }
    const char *home = getenv("HOME");
    find_engine(argv[0]);
    if (selftest) {
        const char *tmp = getenv("TMPDIR");
        snprintf(folder, sizeof folder, "%s/tdaw-gui-selftest-%ld", tmp ? tmp : "/tmp", (long)getpid());
    } else if (argc > 1) snprintf(folder, sizeof folder, "%s", argv[1]);
    else snprintf(folder, sizeof folder, "%s/Music/tdaw-random", home ? home : ".");
    if (strchr(folder, '\'') || strchr(engine, '\'')) { fprintf(stderr, "tdaw-random-gui: a ' in a folder's name isn't supported: %s\n", folder); return 2; }
    char parent[PATH_MAX];
    snprintf(parent, sizeof parent, "%s", folder);
    char *slash = strrchr(parent, '/');
    if (slash && slash != parent) { *slash = 0; mkdir(parent, 0755); }
    if (mkdir(folder, 0755) != 0 && errno != EEXIST) { fprintf(stderr, "tdaw-random-gui: can't make %s: %s\n", folder, strerror(errno)); return 2; }

    if (selftest) {
        bars = 8; style = 7;
        int ok = generate() && nsongs == 1 && strstr(songs[0].label, "lofi") != NULL;
        if (ok) { unlink(songs[0].path); rmdir(folder); }
        printf("tdaw-random-gui selftest: %s (%s)\n", ok ? "ok" : "FAILED", status);
        return ok ? 0 : 1;
    }

    if (SDL_Init(SDL_INIT_VIDEO) != 0 || TTF_Init() != 0) { fprintf(stderr, "tdaw-random-gui: %s\n", SDL_GetError()); return 1; }
    SDL_Window *win = SDL_CreateWindow("tdaw-random", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, W, H, SDL_WINDOW_ALLOW_HIGHDPI);
    ren = win ? SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC) : NULL;
    if (!ren) ren = win ? SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE) : NULL;
    font = open_font("sans", 15);
    big = open_font("sans:bold", 22);
    if (!ren || !font || !big) { fprintf(stderr, "tdaw-random-gui: no window or no font: %s\n", SDL_GetError()); return 1; }
    SDL_RenderSetLogicalSize(ren, W, H);
    load_folder();
    if (shot) { style = 6; generate(); style = 10; bars = 16; generate(); }

    Button styles[NSTYLES];
    for (int i = 0; i < NSTYLES; i++) styles[i] = (Button){{20, 64 + i * 34, 130, 28}, STYLES[i]};
    Button less = {{180, 64, 34, 30}, "-"}, more = {{300, 64, 34, 30}, "+"}, gen = {{360, 64, 150, 30}, "Generate"};
    Button bplay = {{180, 440, 110, 34}, "Play"}, bstop = {{300, 440, 110, 34}, "Stop"}, bopen = {{420, 440, 180, 34}, "Open in tinydaw"};
    SDL_Rect list = {180, 112, W - 200, ROWS * 34 + 8};

    for (int running = 1; running;) {
        SDL_Event e;
        int mx, my;
        SDL_GetMouseState(&mx, &my);
        /* (a wait, not a spin: redrawn on an event, and twice a second to see the player end) */
        if (SDL_WaitEventTimeout(&e, 500)) do {
            if (e.type == SDL_QUIT) running = 0;
            else if (e.type == SDL_MOUSEWHEEL) {
                scroll -= e.wheel.y;
                if (scroll > nsongs - ROWS) scroll = nsongs - ROWS;
                if (scroll < 0) scroll = 0;
            } else if (e.type == SDL_KEYDOWN) {
                SDL_Keycode k = e.key.keysym.sym;
                if (k == SDLK_ESCAPE || k == SDLK_q) running = 0;
                else if (k == SDLK_g || k == SDLK_RETURN) generate();
                else if (k == SDLK_SPACE) { if (playing) { stop(); set_status("%s", "Stopped."); } else play(); }
                else if (k == SDLK_UP && selected > 0) selected--;
                else if (k == SDLK_DOWN && selected < nsongs - 1) selected++;
                if (selected >= 0 && selected < scroll) scroll = selected;
                if (selected >= scroll + ROWS) scroll = selected - ROWS + 1;
            } else if (e.type == SDL_MOUSEBUTTONDOWN && e.button.button == SDL_BUTTON_LEFT) {
                int x = e.button.x, y = e.button.y;
                for (int i = 0; i < NSTYLES; i++) if (hit(&styles[i], x, y)) style = i;
                if (hit(&less, x, y) && bars > 8) bars -= 8;
                if (hit(&more, x, y) && bars < 256) bars += 8;
                if (hit(&gen, x, y)) generate();
                if (hit(&bplay, x, y)) play();
                if (hit(&bstop, x, y)) { stop(); set_status("%s", "Stopped."); }
                if (hit(&bopen, x, y)) {
                    if (selected < 0) set_status("%s", "Pick a song in the list first.");
                    else { spawn("tinydaw", songs[selected].path, NULL, 0); set_status("Opening %s in tinydaw", songs[selected].label); }
                }
                SDL_Point p = {x, y};
                if (SDL_PointInRect(&p, &list)) {
                    int row = scroll + (y - list.y - 4) / 34;
                    if (row >= 0 && row < nsongs) selected = row;
                }
            }
        } while (SDL_PollEvent(&e));
        if (playing > 0 && waitpid(playing, NULL, WNOHANG) == playing) { playing = 0; set_status("%s", "Finished."); }
        while (waitpid(-1, NULL, WNOHANG) > 0) {}   /* (tinydaw windows we opened, once closed) */

        SDL_GetMouseState(&mx, &my);
        SDL_SetRenderDrawColor(ren, 0x06, 0x12, 0x1c, 255);
        SDL_RenderClear(ren);
        text(big, "TDAW://RANDOM", 20, 18, (SDL_Color){0x2f, 0xe6, 0xff, 255}, W);
        text(font, folder, 230, 24, DIM, W - 250);
        for (int i = 0; i < NSTYLES; i++) button(&styles[i], i == style, mx, my);
        char n[24];
        snprintf(n, sizeof n, "%d bars", bars);
        button(&less, 0, mx, my); button(&more, 0, mx, my);
        text(font, n, 226, 70, INK, 70);
        button(&gen, 0, mx, my);
        SDL_SetRenderDrawColor(ren, 0x0b, 0x1e, 0x2c, 255);
        SDL_RenderFillRect(ren, &list);
        SDL_SetRenderDrawColor(ren, 0x1c, 0x4a, 0x66, 255);
        SDL_RenderDrawRect(ren, &list);
        if (!nsongs) text(font, "No songs yet.", list.x + 12, list.y + 12, DIM, list.w);
        for (int i = scroll; i < nsongs && i < scroll + ROWS; i++) {
            SDL_Rect row = {list.x + 4, list.y + 4 + (i - scroll) * 34, list.w - 8, 32};
            if (i == selected) { SDL_SetRenderDrawColor(ren, 0x1c, 0x4a, 0x66, 255); SDL_RenderFillRect(ren, &row); }
            text(font, songs[i].label, row.x + 8, row.y + 6, INK, row.w - 16);
        }
        button(&bplay, playing > 0, mx, my); button(&bstop, 0, mx, my); button(&bopen, 0, mx, my);
        text(font, status, 180, 490, DIM, W - 200);
        text(font, "G generate   Space play/stop   Up/Down pick   Q quit", 180, 512, DIM, W - 200);
        if (shot) {
            SDL_Surface *px = SDL_CreateRGBSurfaceWithFormat(0, W, H, 32, SDL_PIXELFORMAT_ARGB8888);
            int bad = !px || SDL_RenderReadPixels(ren, NULL, SDL_PIXELFORMAT_ARGB8888, px->pixels, px->pitch) || SDL_SaveBMP(px, shot);
            if (bad) fprintf(stderr, "tdaw-random-gui: no picture: %s\n", SDL_GetError());
            return bad;
        }
        SDL_RenderPresent(ren);
    }
    stop();
    TTF_Quit();
    SDL_Quit();
    return 0;
}
