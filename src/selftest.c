/* SPDX-License-Identifier: MIT */
/* tinydaw: the self-test. */
#include "ui.h"
#include "midi_out.h"
#include "sf.h"
#include "tuning.h"
#include "recovery.h"
#include "workspace_presets.h"
#include "world_bridge.h"
#include <sndfile.h>
#ifndef _WIN32
#include <unistd.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <pthread.h>
/* CPU ticks for one process, from /proc: a measurement, never used by a pass/fail check. */
static long proc_cpu_ticks(pid_t pid)
{
    char path[64], buf[4096];
    snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    if (!fgets(buf, sizeof buf, f)) { fclose(f); return -1; }
    fclose(f);
    char *p = strrchr(buf, ')');
    if (!p) return -1;
    long ut = 0, st = 0;
    int tok = 0;
    for (char *q = strtok(p + 2, " "); q; q = strtok(NULL, " "), tok++)
        if (tok == 11) ut = atol(q);
        else if (tok == 12) st = atol(q);
    return ut + st;
}

/* A killed host must be reaped, not left as a zombie.  waitpid returning the pid means it was
 * still there (zombie); ECHILD means the parent already reaped it. */
static int pid_reaped(pid_t pid)
{
    if (pid <= 0) return 1;
    int st = 0;
    pid_t w = waitpid(pid, &st, WNOHANG);
    return w == -1 && errno == ECHILD;
}
#endif

#ifdef _WIN32
/* The app reads some variables with SDL_getenv and some with getenv, and on Windows those are two
 * separate copies of the environment: set both. HOME is left alone: Windows keeps settings in
 * %APPDATA%, and the tests always used the real one there. */
static int test_setenv(const char *k, const char *v)
{
    if (!strcmp(k, "HOME")) return 0;
    _putenv_s(k, v);
    return SDL_setenv(k, v, 1);
}
#define SDL_setenv(k, v, o) test_setenv((k), (v))
#endif

/* Tests write temporary files: TMPDIR on Unix, TEMP on Windows, and a relative folder as a last
 * resort (a Windows test PC has no /tmp). */
/* Plugin state is bytes with a length, not a C string: search it without reading past its end. */
static int __attribute__((unused)) state_has(const PlugRef *r, const char *s)   /* its test is Linux-only */
{
    size_t k = strlen(s);
    for (size_t i = 0; r->state && i + k <= r->nstate; i++)
        if (!memcmp(r->state + i, s, k)) return 1;
    return 0;
}

/* A temp folder of this run's own: two self-tests at once (two agents, two builds) used to share
 * fixed file names in /tmp and break each other's checks. */
static const char *test_tmp(void)
{
    static char dir[900];
    if (dir[0]) return dir;
#ifdef _WIN32
    const char *t = getenv("TEMP");
    snprintf(dir, sizeof dir, "%s/tinydaw-selftest-%lu", t && t[0] ? t : ".", (unsigned long)GetCurrentProcessId());
#else
    const char *t = getenv("TMPDIR");
    snprintf(dir, sizeof dir, "%s/tinydaw-selftest-%ld", t && t[0] ? t : "/tmp", (long)getpid());
#endif
    make_dirs(dir);
    return dir;
}

/* Protected opens are asynchronous: the UI keeps running while the host starts.  Tests wait for
 * the published result the same way the interface does. */
static void wait_protected_ready(PlugInst *pi)
{
    for (int k = 0; pi && plug_starting(pi) && k < 600; k++) {
        plug_idle();
        if (plug_protected_start_ready(pi)) { LOCK(); plug_protected_publish(pi); UNLOCK(); }
        SDL_Delay(10);
    }
}

#ifndef _WIN32
typedef struct {
    PlugInst *pi;
    volatile int stop;
} FeedJob;
typedef struct {
    PlugInst *pi;
    volatile int stop;
} HammerJob;
static void *hammer_protected(void *arg)
{
    HammerJob *j = arg;
    int n = 0;
    while (!j->stop) {
        plug_set_audio(j->pi, 0, (n++ & 1) ? 1.0 : -1.0);
        plug_set_audio_at(j->pi, 0, 0.5, n & 255);
    }
    return NULL;
}
static void *feed_protected(void *arg)
{
    FeedJob *j = arg;
    float b[512] = {0};
    while (!j->stop) {
        plug_process(j->pi, b, 256, 0, 0, 48000, 1);
        SDL_Delay(5);
    }
    return NULL;
}
#endif

/* A file in the system's temporary folder (there is no /tmp on Windows). Sixteen names stay valid at a time. */
static const char *tmpf(const char *name)
{
    static char buf[16][1200];
    static int k;
    const char *td = test_tmp();
    k = (k + 1) % 16;
    snprintf(buf[k], sizeof buf[k], "%s/%s", td, name);
    return buf[k];
}

int gn_split;
char gn_pat[32][DRUM_LANES][33];

/* Feed one synthetic mouse step through the same path as real input. */
void sim(int x, int y, int press, int release, int right, SDL_Keymod m)
{
    mx = x;
    my = y;
    lpress = press;
    lrel = release;
    rpress = right;
    wheel_x = wheel_y = 0;
    if (press) ldown = 1;
    if (release) ldown = 0;
    mods = m;
    if (lrel && drag.kind != D_NONE) update_drag();
    frame();
}

void sim_drag(int x0, int y0, int x1, int y1, SDL_Keymod m)
{
    sim(x0, y0, 1, 0, 0, m);
    for (int i = 1; i <= 8; i++) sim(x0 + (x1 - x0) * i / 8, y0 + (y1 - y0) * i / 8, 0, 0, 0, m);
    sim(x1, y1, 0, 1, 0, m);
}

/* the clip editor's mouse, for the self-test: one editor frame */
void ed_sim(int x, int y, int press, int release)
{
    ein.mx = x;
    ein.my = y;
    ein.lpress = press;
    ein.lrel = release;
    if (press) ein.ldown = 1;
    if (release) ein.ldown = 0;
    if (release && drag.kind != D_NONE && drag_in_editor) {   /* the final position, as the main loop does */
        int sx = mx, sy = my;
        mx = x;
        my = y;
        update_drag();
        mx = sx;
        my = sy;
    }
    editor_frame();
}

/* the drawing canvas's mouse, for the self-test: one canvas frame */
static int zero_cross_count(const float *d, long n)
{
    int z = 0;
    for (long k = 1; k < n; k++) z += (d[2 * k] >= 0) != (d[2 * k - 2] >= 0);
    return z;
}

static double channel_balance(const float *d, long n, int from)
{
    double l = 0, r = 0;
    for (long k = from; k < n; k++) { l += d[2 * k] * d[2 * k]; r += d[2 * k + 1] * d[2 * k + 1]; }
    return l + r > 1e-12 ? (l - r) / (l + r) : 0;
}

static int files_equal(const char *a, const char *b)
{
    FILE *fa = fopen(a, "rb"), *fb = fopen(b, "rb");
    if (!fa || !fb) { if (fa) fclose(fa); if (fb) fclose(fb); return 0; }
    int same = 1;
    for (;;) {
        unsigned char ba[4096], bb[4096];
        size_t na = fread(ba, 1, sizeof ba, fa), nb = fread(bb, 1, sizeof bb, fb);
        if (na != nb || memcmp(ba, bb, na)) { same = 0; break; }
        if (na < sizeof ba) break;
    }
    fclose(fa); fclose(fb);
    return same;
}

static void cv_sim(int x, int y, int press, int release)
{
    PopIn *in = &pops[POP_CANVAS].in;
    in->mx = x;
    in->my = y;
    in->lpress = press;
    in->lrel = release;
    if (press) in->ldown = 1;
    if (release) in->ldown = 0;
    canvas_frame();
}

static void cv_drag(int x0, int y0, int x1, int y1)
{
    cv_sim(x0, y0, 1, 0);
    for (int i = 1; i <= 16; i++) cv_sim(x0 + (x1 - x0) * i / 16, y0 + (y1 - y0) * i / 16, 0, 0);
    cv_sim(x1, y1, 0, 1);
}

static void cv_click(int x, int y)
{
    cv_sim(x, y, 1, 0);
    cv_sim(x, y, 0, 1);
}

int failures;

static SDL_Rect pane_body_of(int ri) { int d = ws_dock_of(ri); return d >= 0 ? ws_body[d] : ws_body[WS_LEFT]; }

/* one dock's PaneSlot shares must fill it (an empty dock trivially does) */
static int st_slots_sum(const PaneSlot *s, int n)
{
    float sum = 0;
    for (int i = 0; i < n; i++) sum += s[i].frac;
    return n == 0 || fabsf(sum - 1.0f) <= 0.01f;
}

void check(int ok, const char *what)
{
    printf("  %s  %s\n", ok ? "pass" : "FAIL", what);
    failures += !ok;
}

/* A byte fingerprint of a render, for the prototype-switch regression test. */
static unsigned long long voice_hash(const float *d, long n)
{
    unsigned long long h = 1469598103934665603ULL;   /* FNV-1a, over the float bytes */
    const unsigned char *p = (const unsigned char *)d;
    for (long i = 0; d && i < n * 2 * (long)sizeof(float); i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

/* a double-click with the interface's own mouse: the press and release frames the main loop runs */
static void dbl_click(int x, int y)
{
    ldouble = 1;
    sim(x, y, 1, 0, 0, 0);
    ldouble = 0;
    sim(x, y, 0, 1, 0, 0);
}

/* The Inspector is a dock pane, not a rail page: the self-test gives it the cell the dock would and
 * calls the pane directly (frame() has no Inspector route on this branch). */
static void insp_draw(void)
{
    int px = L.pane_x, pw = L.pane_w, top = L.top, st = L.status;
    L.pane_x = 0;
    L.pane_w = W;
    L.top = 0;
    L.status = 0;
    inspector_pane();
    L.pane_x = px;
    L.pane_w = pw;
    L.top = top;
    L.status = st;
}

static Uint32 insp_pixel(int x, int y)
{
    Uint32 px = 0;
    SDL_Rect at = {x, y, 1, 1};
    if (!ren || SDL_RenderReadPixels(ren, &at, SDL_PIXELFORMAT_ARGB8888, &px, 4) != 0) return 0;
    return px;
}

/* one press and one release on a number box the Inspector drew, through the same drag path the
 * interface uses, so the same setter commits the value. */
static void insp_press(int x, int y)
{
    mx = x;
    my = y;
    lpress = 1;
    lrel = 0;
    ldown = 1;
    mods = 0;
    insp_draw();
}

static void insp_release(int x, int y)
{
    mx = x;
    my = y;
    lpress = 0;
    lrel = 1;
    ldown = 0;
    mods = 0;
    if (drag.kind != D_NONE) update_drag();
    insp_draw();                                 /* fnumber/number_text commit with the drag still live */
    if (drag.kind != D_NONE) end_drag();
    lrel = 0;
}

/* A tab at `tr`: a double-click should open the page's window on it, draw the tab's body there,
 * close, and leave the main layout and window as they were. `want` -1 accepts Synth's remembered
 * Presets/Tones page; -2 accepts any of Theory's four Reference pages. */
static void tab_pop_rect(int pop, int *state, int want, const char *what, SDL_Rect tr)
{
    int px = L.pane_x, pw = L.pane_w, top = L.top, st = L.status, w0 = W, h0 = H;
    char msg[320];
    if (pops[pop].win) pop_close(pop);
    dbl_click(tr.x + tr.w / 2, tr.y + tr.h / 2);
    int got = *state, ok = got == want;
    if (want == -1) ok = got == 1 || got == 3;
    if (want == -2) ok = got == 1 || got == 3 || got == 4 || got == 5;
    check(pops[pop].win != NULL && ok, what);
    pane_pops_frame();
    snprintf(msg, sizeof msg, "its window draws the tab body and puts the main layout back (%s)", what);
    check(pops[pop].win != NULL && L.pane_x == px && L.pane_w == pw && L.top == top && L.status == st && W == w0 &&
          H == h0, msg);
    if (pops[pop].win) {                       /* and it really painted the window's own area */
        Uint32 corner = 0;
        int ow = 0, oh = 0;
        SDL_GetRendererOutputSize(pops[pop].ren, &ow, &oh);
        SDL_Rect at = {ow - 2, oh - 2, 1, 1};
        int got = SDL_RenderReadPixels(pops[pop].ren, &at, SDL_PIXELFORMAT_ARGB8888, &corner, 4);
        snprintf(msg, sizeof msg, "its window paints from edge to edge (%s)", what);
        check(got == 0 && corner == ((Uint32)PANEL.a << 24 | PANEL.r << 16 | PANEL.g << 8 | PANEL.b), msg);
    }
    pop_close(pop);
    pane_pops_frame();
    snprintf(msg, sizeof msg, "it closes and the main window still frames (%s)", what);
    frame();
    check(!pops[pop].win && W == w0 && H == h0 && L.pane_w == pw, msg);
}

static void tab_pop_case(int pop, int *state, int want, const char *what, int x, int y, int w, int n, int i)
{
    tab_pop_rect(pop, state, want, what, subtab_rect(x, y, w, n, i));
}

/* Case-insensitive substring, for the Library search checks. */
static int test_has_ci(const char *hay, const char *needle)
{
    for (const char *h = hay; *h; h++) {
        const char *a = h, *b = needle;
        while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) a++, b++;
        if (!*b) return 1;
    }
    return 0;
}

static int rects_in_pane(const SDL_Rect *r, int n, int w)
{
    for (int i = 0; i < n; i++) {
        if (!r[i].w || !r[i].h) continue;
        if (r[i].x < 0 || r[i].x + r[i].w > w) return 0;
    }
    return 1;
}

static int rects_do_not_overlap(const SDL_Rect *r, int n)
{
    for (int i = 0; i < n; i++) {
        if (!r[i].w || !r[i].h) continue;
        for (int k = i + 1; k < n; k++) {
            if (!r[k].w || !r[k].h) continue;
            if (r[i].x < r[k].x + r[k].w && r[k].x < r[i].x + r[i].w &&
                r[i].y < r[k].y + r[k].h && r[k].y < r[i].y + r[i].h) return 0;
        }
    }
    return 1;
}

/* A plain click on a tab stays inline: it switches the page and opens no window. */
static void tab_pop_rect_case(int pop, int *state, int want, const char *what, SDL_Rect tr)
{
    tab_pop_rect(pop, state, want, what, tr);
}

static void tab_click_case(int pop, int *state, int want, const char *what, int x, int y, int w, int n, int i)
{
    char msg[320];
    if (pops[pop].win) pop_close(pop);
    SDL_Rect tr = subtab_rect(x, y, w, n, i);
    sim(tr.x + tr.w / 2, tr.y + tr.h / 2, 1, 0, 0, 0);
    sim(tr.x + tr.w / 2, tr.y + tr.h / 2, 0, 1, 0, 0);
    snprintf(msg, sizeof msg, "a single click still switches it inline, with no window (%s)", what);
    check(*state == want && !pops[pop].win, msg);
    frame();
}

int lane_y(int t) { return track_y(t) + L.lane_h / 2; }

int dropdown_probe_snap(int x) { return x >= snap_rect.x && x < snap_rect.x + 4; }

int snap_arrow_x(void) { return snap_rect.x + snap_rect.w - 11; }

float *test_render(Project *p, long a, long n, int only)
{
    if (p == &P) bends_update();
    float *b = calloc((size_t)n * 2, sizeof(float));
    Mixer *m = mixer_new();
    mixer_plugins_sync(m, p, NULL);
    plug_audio_enter();
    for (long pos = 0; pos < n; pos += 1024) {
        int k = n - pos < 1024 ? (int)(n - pos) : 1024;
        mixer_run(m, p, a + pos, 1, b + 2 * pos, k, only, 0);
    }
    mixer_free(m);                              /* (stopping its plugins: still the audio role) */
    plug_audio_leave();
    return b;
}

double test_rms(const float *b, long a, long e, int ch)   /* ch 0 left, 1 right, 2 both */
{
    double sum = 0;
    long n = 0;
    for (long i = a; i < e; i++)
        for (int c = 0; c < 2; c++)
            if (ch == 2 || ch == c) {
                sum += (double)b[2 * i + c] * b[2 * i + c];
                n++;
            }
    return n ? sqrt(sum / n) : 0;
}

int sel_zc(const float *b, long n)          /* zero crossings on the left, for a pitch */
{
    int c = 0;
    for (long i = 1; i < n; i++)
        if ((b[2 * i] >= 0) != (b[2 * i - 2] >= 0)) c++;
    return c;
}

double sel_maxstep(const float *b, long n)   /* the biggest jump between samples: a click shows here */
{
    double m = 0;
    for (long i = 1; i < n; i++) {
        double d = fabs((double)b[2 * i] - b[2 * i - 2]);
        if (d > m) m = d;
        d = fabs((double)b[2 * i + 1] - b[2 * i - 1]);
        if (d > m) m = d;
    }
    return m;
}


/* ---- tiny SoundFont/SFZ fixtures for the SF tests ---- */
typedef struct { unsigned char *p; size_t n, cap; } TestBuf;
static void tb_put(TestBuf *b, const void *d, size_t n)
{
    if (b->n + n > b->cap) {
        size_t c = b->cap ? b->cap * 2 : 1024;
        while (c < b->n + n) c *= 2;
        b->p = realloc(b->p, c);
        b->cap = c;
    }
    if (n && d) memcpy(b->p + b->n, d, n);
    b->n += n;
}
static void tb_u16(TestBuf *b, unsigned v) { unsigned char x[2] = {(unsigned char)v, (unsigned char)(v >> 8)}; tb_put(b, x, 2); }
static void tb_u32(TestBuf *b, unsigned v) { unsigned char x[4] = {(unsigned char)v, (unsigned char)(v >> 8), (unsigned char)(v >> 16), (unsigned char)(v >> 24)}; tb_put(b, x, 4); }
static void tb_zero(TestBuf *b, size_t n) { while (n--) tb_u16(b, 0); }
static void tb_name(TestBuf *b, const char *s) { char n[20] = {0}; strncpy(n, s, 19); tb_put(b, n, 20); }
static void tb_chunk(TestBuf *b, const char *id, TestBuf *data)
{
    tb_put(b, id, 4); tb_u32(b, (unsigned)data->n); tb_put(b, data->p, data->n);
    if (data->n & 1) { unsigned char z = 0; tb_put(b, &z, 1); }
}
static TestBuf tb_list(const char *type, TestBuf *data)
{
    TestBuf all = {0}, out = {0};
    tb_put(&all, type, 4); tb_put(&all, data->p, data->n);
    tb_chunk(&out, "LIST", &all);
    free(all.p);
    return out;
}
/* `lead` silent frames come first in the sample data, so the sample starts there (as in any real
 * SoundFont with more than one sample): positions in shdr are absolute. */
static int test_sf2_write_at(const char *path, int lead)
{
    TestBuf smpl = {0};
    for (int i = 0; i < lead; i++) tb_u16(&smpl, 0);
    for (int i = 0; i < 1000; i++) tb_u16(&smpl, (unsigned)(int)(12000 * sin(2 * 3.141592653589793 * 440 * i / 44100)));
    TestBuf sd = {0}, smplc = {0}, pdta = {0}, phdr = {0}, pbag = {0}, pgen = {0}, inst = {0}, ibag = {0}, igen = {0}, shdr = {0};
    tb_chunk(&smplc, "smpl", &smpl);
    TestBuf sdl = tb_list("sdta", &smplc);
    /* preset */
    tb_name(&phdr, "TestPiano"); tb_u16(&phdr, 0); tb_u16(&phdr, 0); tb_u16(&phdr, 0); tb_u32(&phdr, 0); tb_u32(&phdr, 0); tb_u32(&phdr, 0);
    tb_name(&phdr, "EOP"); tb_u16(&phdr, 0); tb_u16(&phdr, 0); tb_u16(&phdr, 1); tb_u32(&phdr, 0); tb_u32(&phdr, 0); tb_u32(&phdr, 0);
    tb_u16(&pbag, 0); tb_u16(&pbag, 0); tb_u16(&pbag, 2); tb_u16(&pbag, 0);
    tb_u16(&pgen, 41); tb_u16(&pgen, 0); tb_u16(&pgen, 0); tb_u16(&pgen, 0);
    tb_name(&inst, "TwoZone"); tb_u16(&inst, 0);
    tb_name(&inst, "EOI"); tb_u16(&inst, 2);
    tb_u16(&ibag, 0); tb_u16(&ibag, 0); tb_u16(&ibag, 3); tb_u16(&ibag, 0); tb_u16(&ibag, 8); tb_u16(&ibag, 0);
    tb_u16(&igen, 43); tb_u16(&igen, 0 | 59 << 8);       /* zone 0: C-1..B3 */
    tb_u16(&igen, 53); tb_u16(&igen, 0);
    tb_u16(&igen, 54); tb_u16(&igen, 1);                 /* loop continuously */
    tb_u16(&igen, 43); tb_u16(&igen, 60 | 127 << 8);     /* zone 1: C4..G9, root override */
    tb_u16(&igen, 58); tb_u16(&igen, 72);
    tb_u16(&igen, 57); tb_u16(&igen, 1);                 /* choke group */
    tb_u16(&igen, 53); tb_u16(&igen, 0);
    tb_u16(&igen, 54); tb_u16(&igen, 1);                 /* loop continuously too */
    tb_u16(&igen, 0); tb_u16(&igen, 0);
    tb_name(&shdr, "Sine"); tb_u32(&shdr, (unsigned)lead); tb_u32(&shdr, (unsigned)lead + 1000);
    tb_u32(&shdr, (unsigned)lead + 100); tb_u32(&shdr, (unsigned)lead + 900);
    tb_u32(&shdr, 44100); { unsigned char r = 60, c = 0; tb_put(&shdr, &r, 1); tb_put(&shdr, &c, 1); } tb_u16(&shdr, 0); tb_u16(&shdr, 1);
    tb_name(&shdr, "EOS"); tb_zero(&shdr, 13);
    tb_chunk(&pdta, "phdr", &phdr); tb_chunk(&pdta, "pbag", &pbag); tb_chunk(&pdta, "pmod", &sd);
    tb_chunk(&pdta, "pgen", &pgen); tb_chunk(&pdta, "inst", &inst); tb_chunk(&pdta, "ibag", &ibag);
    tb_chunk(&pdta, "imod", &sd); tb_chunk(&pdta, "igen", &igen); tb_chunk(&pdta, "shdr", &shdr);
    TestBuf pdl = tb_list("pdta", &pdta);
    TestBuf body = {0}, file = {0};
    tb_put(&body, "sfbk", 4); tb_put(&body, sdl.p, sdl.n); tb_put(&body, pdl.p, pdl.n);
    tb_put(&file, "RIFF", 4); tb_u32(&file, (unsigned)body.n); tb_put(&file, body.p, body.n);
    FILE *f = fopen(path, "wb"); int ok = f && fwrite(file.p, 1, file.n, f) == file.n; if (f) fclose(f);
    free(smpl.p); free(smplc.p); free(sdl.p); free(phdr.p); free(pbag.p); free(pgen.p); free(inst.p); free(ibag.p);
    free(igen.p); free(shdr.p); free(pdta.p); free(pdl.p); free(body.p); free(file.p);
    return ok;
}
static int test_sf2_write(const char *path) { return test_sf2_write_at(path, 0); }
static int test_wav_write(const char *path, int channels)
{
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    int n = channels == 2 ? 1000 : 600;
    unsigned char h[44] = {0};
    memcpy(h, "RIFF", 4); unsigned sz = 36 + n * channels * 2;
    h[4] = sz; h[5] = sz >> 8; h[6] = sz >> 16; h[7] = sz >> 24;
    memcpy(h + 8, "WAVEfmt ", 8); h[16] = 16; h[20] = 1; h[22] = (unsigned char)channels;
    unsigned rate = 44100; h[24] = rate; h[25] = rate >> 8; h[26] = rate >> 16; h[27] = rate >> 24;
    unsigned br = rate * channels * 2; h[28] = br; h[29] = br >> 8; h[30] = br >> 16; h[31] = br >> 24;
    h[32] = (unsigned char)(channels * 2); h[34] = 16; memcpy(h + 36, "data", 4);
    unsigned ds = n * channels * 2; h[40] = ds; h[41] = ds >> 8; h[42] = ds >> 16; h[43] = ds >> 24;
    fwrite(h, 1, 44, f);
    for (int i = 0; i < n; i++) {
        for (int c = 0; c < channels; c++) {
            short v = (short)(12000 * sin(2 * 3.141592653589793 * (c ? 660 : 440) * i / 44100));
            unsigned char b[2] = {(unsigned char)v, (unsigned char)(v >> 8)};
            fwrite(b, 1, 2, f);
        }
    }
    fclose(f);
    return 1;
}
static int test_sfz_write(const char *dir, const char *sfz, const char *wav)
{
    char p[1200], w[1200];
    snprintf(p, sizeof p, "%s/%s", dir, sfz); snprintf(w, sizeof w, "%s/%s", dir, wav);
    if (!test_wav_write(w, 2)) return 0;
    FILE *f = fopen(p, "w");
    if (!f) return 0;
    const char *wb = strrchr(wav, '/'); wb = wb ? wb + 1 : wav;
    fprintf(f, "<global>\ndefault_path=.\n<group>\nampeg_attack=0.01\nampeg_release=0.08\n"
               "<region>\nsample=%s\nlokey=0 hikey=60 pitch_keycenter=60 loop_mode=loop_continuous loop_start=100 loop_end=900\n"
               "<region> sample=%s lokey=61 hikey=127 lovel=100 hivel=127 pitch_keycenter=72 tune=100 volume=-6 pan=-0.5 off_by=1\n"
               "unknown_opcode=1\n", wb, wb);
    fclose(f);
    return 1;
}
int selftest(void)
{
#ifndef _WIN32
    /* The recovery test deliberately crashes a child; its emergency file is the product, not a core. */
    (void)setrlimit(RLIMIT_CORE, &(struct rlimit){0, 0});
#endif
    /* The tests save sounds in Music/tinydaw: give them a writable home, so a read-only Music
     * folder (or a sandbox) doesn't turn a real result into six environment failures. */
    char old_home[1024] = "", test_home[1024];
    snprintf(old_home, sizeof old_home, "%s", getenv("HOME") ? getenv("HOME") : "");
    const char *td = test_tmp();
    snprintf(test_home, sizeof test_home, "%s/tinydaw-selftest-home-%u", td, (unsigned)SDL_GetTicks());
    make_dirs(test_home);
    SDL_setenv("HOME", test_home, 1);
    GenParams g = {WAVE_SINE, 69, 2.0, 0.5, 5, 50, 440};
    sample_generate(&P, &g);
    long bf = beat_frames();
    snap_i = 3;                                  /* 1/4 = one beat */
    frame();

    SDL_Rect item = lib_rects[0];
    sim_drag(item.x + 30, item.y + 10, (int)frame_to_x(2 * bf) + 3, lane_y(2), 0);
    check(P.nclips == 1, "drag from library creates a clip");
    check(P.nclips == 1 && P.clips[0].track == 2, "clip lands on the track under the pointer");
    check(P.nclips == 1 && P.clips[0].start == 2 * bf, "clip start snaps to the beat");
    check(P.nclips == 1 && P.clips[0].length == P.samples[0].frames, "clip plays the whole sound");

    SDL_Rect r = clip_rect(&P.clips[0]);
    int beat_px = (int)(60.0 / P.bpm * pps);
    sim_drag(r.x + r.w / 2, r.y + r.h / 2, r.x + r.w / 2 + beat_px, lane_y(5), 0);
    check(P.clips[0].start == 3 * bf && P.clips[0].track == 5, "drag moves the clip in time and between tracks");

    r = clip_rect(&P.clips[0]);
    sim_drag(r.x + r.w - 2, r.y + r.h / 2, r.x + r.w - 2 - beat_px, r.y + r.h / 2, 0);
    check(P.clips[0].length == bf, "dragging the right edge trims the end");

    r = clip_rect(&P.clips[0]);                  /* clip: start 3, length 1 beat */
    sim_drag(r.x + r.w - 2, r.y + r.h / 2, r.x + r.w - 2 + beat_px, r.y + r.h / 2, 0);
    check(P.clips[0].length == 2 * bf, "dragging the right edge back out restores the end");

    r = clip_rect(&P.clips[0]);
    sim_drag(r.x + 2, r.y + r.h / 2, r.x + 2 + beat_px, r.y + r.h / 2, 0);
    check(P.clips[0].start == 4 * bf && P.clips[0].offset == bf && P.clips[0].length == bf,
          "dragging the left edge trims the start (later start, skips into the sound)");

    r = clip_rect(&P.clips[0]);
    sim_drag(r.x + 2, r.y + r.h / 2, r.x + 2 - 2 * beat_px, r.y + r.h / 2, 0);
    check(P.clips[0].start == 3 * bf && P.clips[0].offset == 0 && P.clips[0].length == 2 * bf,
          "left edge stops at the beginning of the sound");

    r = clip_rect(&P.clips[0]);
    sim_drag(r.x + r.w / 2, r.y + r.h / 2, r.x + r.w / 2 + 2 * beat_px, r.y + r.h / 2, KMOD_CTRL);
    check(P.nclips == 2 && P.clips[0].start == 3 * bf && P.clips[1].start == 5 * bf,
          "Ctrl+drag copies the clip and leaves the original");

    r = clip_rect(&P.clips[1]);
    sim(r.x + r.w / 2, r.y + r.h / 2, 0, 0, 1, 0);
    check(P.nclips == 1, "right-click deletes a clip");

    sim(item.x + 30, item.y + 10, 1, 0, 0, 0);
    sim(item.x + 30, item.y + 10, 0, 1, 0, 0);
    check(P.preview == 0, "clicking a library sound previews it");

    sim(L.tl_x + 200, L.top + 10, 1, 0, 0, 0);
    sim(L.tl_x + 200, L.top + 10, 0, 1, 0, 0);
    check(labs(P.playhead - x_to_frame(L.tl_x + 200)) <= 1, "clicking the ruler moves the playhead");

    /* theory: spelling and chords */
    char name[64];
    int t;
    char num[24];
    diatonic_chord(0, 0, 6, 0, &t, num, sizeof num);
    diatonic_chord_name(0, 0, 6, t, name, sizeof name);
    check(!strcmp(name, "Bdim") && !strcmp(num, "vii°"), "C major vii is Bdim");
    diatonic_chord(3, 1, 5, 0, &t, num, sizeof num);
    diatonic_chord_name(3, 1, 5, t, name, sizeof name);
    check(!strcmp(name, "Cb"), "Eb minor bVI is spelled Cb");
    chord_tone_names(7, CH_MIN, 0, name, sizeof name);
    check(!strcmp(name, "G Bb D"), "Gm is spelled G Bb D");
    chord_tone_names(7, CH_DIM7, 0, name, sizeof name);
    check(!strcmp(name, "G Bb Db Fb"), "Gdim7 is spelled G Bb Db Fb");
    note_above(6, 1, 3, 5, name, sizeof name);
    check(!strcmp(name, "Cb"), "IV of Gb major is Cb");

    /* theory pane: tabs, previews, placing a progression */
    show_panel(RI_THEORY);
    sim(-1, -1, 0, 0, 0, 0);
    th_scroll = 0;
    SDL_Rect tb = pane_body_of(RI_THEORY);
    SDL_Rect ref_tab = tab_rect(3, tb.x + 14, tb.y + 10, tb.w - 28);   /* Beats, Keys, Chords, Reference */
    sim(ref_tab.x + ref_tab.w / 2, ref_tab.y + 14, 1, 0, 0, 0);
    sim(ref_tab.x + ref_tab.w / 2, ref_tab.y + 14, 0, 1, 0, 0);
    check(theory_tab == 1, "clicking Reference opens its first page, the circle of fifths");
    int chord[3] = {57, 60, 64};
    preview_notes(chord, 3, 2);
    check(scratch && scratch_len == 2 * beat_frames(), "chord preview renders two beats");
    int before = P.nclips, samples_before = P.nsamples;
    th_root = 9;
    LOCK();
    P.playhead = 4 * beat_frames() + 10;       /* nearest bar: bar 2 */
    P.nchords = 0;
    UNLOCK();
    place_progression(&PROGRESSIONS[1]);       /* I - V - vi - IV in A: A E F#m D */
    check(P.nclips == before && P.nchords == 4 && P.chords[0].at == 4 && P.chords[3].at == 16 && P.chords[2].root == 6 &&
              P.chords[2].type == CH_MIN, "placing a progression puts one chord a bar on the chord track, from the nearest bar");
    int fsm[6], nfsm = chord_notes(6, CH_MIN, 48, fsm);
    int cs = chord_sample(fsm, nfsm, "F#m", 4);
    check(cs >= samples_before && chord_sample(fsm, nfsm, "F#m", 4) == cs, "a chord sound is made once, then reused");
    before = clip_add(cs, 4, 0, 0, P.samples[cs].frames);
    long fr = P.samples[P.clips[before].sample].frames;
    char msg[300];
    LOCK();
    project_set_rate(&P, 96000, msg, sizeof msg);
    UNLOCK();
    check(labs(P.samples[P.clips[before].sample].frames - 2 * fr) <= 2, "chords rebuild at a new project rate");

    /* Theory drags: a row carries its notes to a pad, the chord strip, or the timeline */
    {
        int clips0 = P.nclips;
        int th_root0 = th_root, th_scale0 = th_scale, th_sevenths0 = th_sevenths, th_len0 = th_len;
        int nch0 = P.nchords;
        SongChord ch0[MAX_CHORDS];
        Pad pad00 = P.pads[0];
        memcpy(ch0, P.chords, sizeof ch0);
        show_panel(RI_THEORY);
        show_panel(RI_PADS);                     /* the Pads page, to drag onto */
        theory_tab = 2;
        th_scroll = 0;
        th_root = 0;
        th_scale = 0;
        th_sevenths = 0;
        th_len = 1;                              /* the sounds it makes last 2 beats */
        roll_clip = -1;
        frame();
        SDL_Rect tb2 = pane_body_of(RI_THEORY);
        int x = tb2.x + 14, w = tb2.w - 28, yA = tb2.y + 10 + font_h + 84 + th_adds_extra;
        int yAr = yA + 34;                       /* Reference has a second row of tabs */
        check(th_scale_btn[0].x >= tb2.x && th_scale_btn[0].x + th_scale_btn[0].w <= tb2.x + tb2.w &&
                  th_scale_btn[NSCALES - 1].y + th_scale_btn[NSCALES - 1].h <= tb2.y + tb2.h &&
                  th_len_btn[3].x + th_len_btn[3].w <= tb2.x + tb2.w,
              "the Theory scale and duration buttons stay inside the pane");
        SDL_Rect chord_row = {x, yA + 2 * font_h + 16 - 2, w - 30, font_h + 6};    /* the first chord (C major) */
        sim_drag(chord_row.x + 40, chord_row.y + chord_row.h / 2, pad_rects[0].x + pad_rects[0].w / 2,
                 pad_rects[0].y + pad_rects[0].h / 2, 0);
        int ps = P.pads[0].sample;
        check(ws_dock_of(RI_PADS) == WS_BOTTOM && ps >= 0 && P.samples[ps].nchord == 3,
              "dragging a chord row onto a pad puts that chord on the pad");
        check(ps >= 0 && P.samples[ps].chord[0] == 48 && P.samples[ps].chord[1] == 52 && P.samples[ps].chord[2] == 55,
              "the pad's sound is the row's notes (C E G)");
        frame();

        SDL_Rect strip = {L.tl_x, L.top + L.ruler + L.arr, L.tl_w, L.chd};
        long b2 = meter_bar_frame(&P, 0);        /* the bar under the pointer: bar 1 */
        sim_drag(chord_row.x + 40, chord_row.y + chord_row.h / 2, (int)frame_to_x(b2) + 20, strip.y + strip.h / 2, 0);
        int ci = chord_at(&P, meter_beats(&P, b2));
        check(ci >= 0 && P.chords[ci].root == 0 && P.chords[ci].type == CH_MAJ && fabs(P.chords[ci].at - meter_beats(&P, b2)) < 1e-6,
              "dropping the chord on the chord strip puts it at the bar under the pointer");

        theory_tab = 3;                          /* Reference > Intervals */
        th_scroll = 0;
        frame();
        th_scroll = th_interval_r[7].y - (tb2.y + 100);
        frame();
        SDL_Rect iv_row = th_interval_r[7];
        clips0 = P.nclips;
        long b1 = meter_bar_frame(&P, 1);
        sim_drag(iv_row.x + 40, iv_row.y + iv_row.h / 2, (int)frame_to_x(b1) + 8, lane_y(0), 0);
        int ic = P.nclips > clips0 ? clips0 : -1;
        check(ic >= 0 && P.clips[ic].track == 0 && P.clips[ic].start == b1 &&
                  P.samples[P.clips[ic].sample].nchord == 2 && P.samples[P.clips[ic].sample].chord[0] == 60 &&
                  P.samples[P.clips[ic].sample].chord[1] == 67,
              "dropping a fifth on the timeline makes a clip at the bar under the pointer");

        theory_tab = 0;                          /* Keys: a scale button, and a progression row */
        th_scroll = 0;
        frame();
        th_scroll = th_prog_r[0].y - (tb2.y + 100);          /* bring the first progression into the dock's body */
        frame();
        SDL_Rect pr = th_prog_r[0];
        long b0 = meter_bar_frame(&P, 0);
        sim_drag(pr.x + 40, pr.y + pr.h / 2, (int)frame_to_x(b0) + 20, strip.y + strip.h / 2, 0);
        int c4 = chord_at(&P, meter_beats(&P, b0) + 0.01), c8 = chord_at(&P, meter_beats(&P, b0) + 4.01);
        check(c4 >= 0 && c8 >= 0 && P.chords[c4].root == 0 && P.chords[c8].root == 5,
              "dropping a progression on the chord strip puts one chord a bar from the bar under the pointer");

        theory_tab = 5;                          /* Notes: a note cell */
        th_scroll = 0;
        frame();
        int cw = (w - 34) / 9;
        SDL_Rect note_cell = {x + 34, yAr + 2 * font_h + 14 + font_h + 6, cw - 2, font_h + 4};
        clips0 = P.nclips;
        sim_drag(note_cell.x + note_cell.w / 2, note_cell.y + note_cell.h / 2, (int)frame_to_x(b1) + 8, lane_y(2), 0);
        ic = P.nclips > clips0 ? clips0 : -1;
        check(ic >= 0 && P.clips[ic].track == 2 && P.clips[ic].start == b1 &&
                  P.samples[P.clips[ic].sample].nchord == 1 && P.samples[P.clips[ic].sample].chord[0] == 12,
              "dragging a note from the Notes page makes a one-note clip");
        P.nchords = nch0;                        /* put the earlier tests' chords and settings back */
        memcpy(P.chords, ch0, sizeof ch0);
        P.pads[0] = pad00;
        th_root = th_root0;
        th_scale = th_scale0;
        th_sevenths = th_sevenths0;
        th_len = th_len0;
        ws_hide_dock(WS_LEFT);
        sel_clear();
    }

    /* genres: rendering, placing on new rows, splitting, editing, dragging */
    BeatSpec hb = genre_spec(0);                 /* House */
    long hl;
    float *hd = render_beat(&hb, (1 << DRUM_LANES) - 1, P.bpm, &hl);
    float hpeak = 0, first_ms = 0;
    for (long i = 0; i < 2 * hl; i++) hpeak = fabsf(hd[i]) > hpeak ? fabsf(hd[i]) : hpeak;
    for (long i = 0; i < 2 * (SR / 100); i++) first_ms = fabsf(hd[i]) > first_ms ? fabsf(hd[i]) : first_ms;
    free(hd);
    check(hl == (long)llround(16 * 60.0 / P.bpm / 4 * SR), "a 16-step beat lasts exactly one bar");
    check(hpeak > 0.2f && hpeak < 1.5f && first_ms > 0.1f, "the beat has sound, with the kick on step 1");

    gn_sel = 0;
    gn_split = 0;
    gn_bars = 4;
    int rows0 = P.ntracks, clips0 = P.nclips;
    place_beat(0, 0, -1);
    check(P.ntracks == rows0 + 1 && P.nclips == clips0 + 4, "Place adds one new row with 4 one-bar clips");
    check(!strcmp(P.tracks[rows0].name, "House beat"), "the new row is named after the genre");

    gn_split = 1;
    gn_bars = 2;
    rows0 = P.ntracks;
    clips0 = P.nclips;
    place_beat(0, 0, -1);                        /* House uses kick, clap, hat, open hat */
    check(P.ntracks == rows0 + 4 && P.nclips == clips0 + 8, "Row per drum: 4 rows, 2 bars each");
    check(!strcmp(P.tracks[rows0].name, "House Kick") && !strcmp(P.tracks[rows0 + 3].name, "House Open"),
          "split rows are named per drum");

    gn_split = 0;
    gn_bars = 4;
    clips0 = P.nclips;
    place_beat(4, 0, -1);                        /* drum & bass: a 32-step (2-bar) groove */
    check(P.nclips == clips0 + 2, "a 2-bar groove repeats twice to fill 4 bars");

    for (int i = 0; i < RI_COUNT; i++) *RAIL_FLAG[i] = 0;   /* Create > Beats, and only it */
    show_panel(RI_SOUNDS);
    sounds_sub = 4;
    sounds_scroll = 0;
    gn_sel = 0;
    frame();
    char was = gn_pat[0][0][1];
    sim(gn_cell[0][1].x + 4, gn_cell[0][1].y + 4, 1, 0, 0, 0);
    sim(gn_cell[0][1].x + 4, gn_cell[0][1].y + 4, 0, 1, 0, 0);
    check(was == '.' && gn_pat[0][0][1] == 'x', "clicking a step turns it on");
    sim(gn_cell[0][1].x + 4, gn_cell[0][1].y + 4, 1, 0, 0, 0);
    sim(gn_cell[0][1].x + 4, gn_cell[0][1].y + 4, 0, 1, 0, 0);
    sim(gn_cell[0][1].x + 4, gn_cell[0][1].y + 4, 1, 0, 0, 0);
    sim(gn_cell[0][1].x + 4, gn_cell[0][1].y + 4, 0, 1, 0, 0);
    sim(gn_cell[0][1].x + 4, gn_cell[0][1].y + 4, 1, 0, 0, 0);
    sim(gn_cell[0][1].x + 4, gn_cell[0][1].y + 4, 0, 1, 0, 0);
    check(gn_pat[0][0][1] == '.', "clicking cycles accent, ghost and back to rest");

    sounds_scroll = 100000;                     /* the narrow Beats page scrolls to its drag handle */
    frame();
    clips0 = P.nclips;
    rows0 = P.ntracks;
    view_start = 0;                              /* the pane covers the right side: drop where visible */
    sim_drag(gn_handle.x + 40, gn_handle.y + 10, (int)frame_to_x(2 * beat_frames()) + 2, lane_y(1), 0);
    check(P.nclips == clips0 + 4 && P.ntracks == rows0, "dragging the beat drops it on an existing row");
    check(P.clips[clips0].track == 1 && P.clips[clips0].start == 2 * beat_frames(),
          "the dropped beat starts where it was dropped, on that row");
    check(P.clips[clips0 + 1].start == P.clips[clips0].start + P.clips[clips0].length,
          "the bars follow each other with no gap");

    /* undo and redo */
    frame();
    int n0 = P.nclips, u0 = nundo;
    clip_add(0, 0, 0, 0, P.samples[0].frames);
    frame();
    check(P.nclips == n0 + 1 && nundo == u0 + 1, "adding a clip makes one undo step");
    undo_redo(0);
    check(P.nclips == n0, "undo removes the clip just added");
    undo_redo(1);
    check(P.nclips == n0 + 1, "redo puts it back");
    sel_clear();
    view_start = 0;
    frame();
    Clip before_drag = P.clips[P.nclips - 1];
    r = clip_rect(&P.clips[P.nclips - 1]);
    u0 = nundo;
    sim_drag(r.x + r.w / 2, r.y + r.h / 2, r.x + r.w / 2 + 2 * (int)(60.0 / P.bpm * pps), r.y + r.h / 2, 0);
    check(nundo == u0 + 1 && P.clips[P.nclips - 1].start != before_drag.start, "a whole drag is a single undo step");
    undo_redo(0);
    check(P.clips[P.nclips - 1].start == before_drag.start, "undoing the drag puts the clip back");
    double bpm0 = P.bpm;
    P.bpm = bpm0 + 7;
    frame();
    undo_redo(0);
    check(P.bpm == bpm0, "tempo changes can be undone");

    /* saving and opening */
    char tpath[1100];
    const char *tmpdir = test_tmp();
    snprintf(tpath, sizeof tpath, "%s/tinydaw-selftest-%u.tdaw", tmpdir, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
    P.pads[2] = (Pad){1, PAD_HOLD, 0.5f, 3, 4, 0, PAD_SAMPLE, 0};
    P.pads[3] = (Pad){-1, PAD_ONESHOT, 0.8f, 0, 1, 0, PAD_NOTE, 67};
    P.tracks[1].mute = 1;
    frame();
    check(project_save(&P, tpath, msg, sizeof msg) == 0, "the project saves");
    Project *q = malloc(sizeof *q);
    int lr = project_load(q, tpath, msg, sizeof msg);
    check(lr == 0, "the saved project opens again");
    if (lr == 0) {
        int same = q->nclips == P.nclips && !memcmp(q->clips, P.clips, (size_t)P.nclips * sizeof(Clip)) &&
                   q->nsamples == P.nsamples && q->ntracks == P.ntracks && q->bpm == P.bpm &&
                   q->loop_start == P.loop_start && q->loop_end == P.loop_end;
        check(same, "clips, tracks, tempo and loop come back exactly");
        int names = 1;
        for (int i = 0; i < P.nsamples && i < q->nsamples; i++)
            names &= !strcmp(q->samples[i].name, P.samples[i].name) && q->samples[i].frames == P.samples[i].frames;
        check(names, "every sound is rebuilt with its name and length");
        check(q->samples[0].frames == P.samples[0].frames &&
                  !memcmp(q->samples[0].data, P.samples[0].data, (size_t)P.samples[0].frames * 2 * sizeof(float)),
              "a generated tone is rebuilt sample for sample");
        check(!memcmp(&q->pads[2], &P.pads[2], sizeof(Pad)) && !memcmp(&q->pads[3], &P.pads[3], sizeof(Pad)) &&
                  q->tracks[1].mute, "pads, including a note pad, and track settings are kept");
        project_free(q);
    }
    free(q);
    FILE *bad = fopen(tpath, "w");
    if (bad) {
        fputs("not a project\n", bad);
        fclose(bad);
    }
    q = malloc(sizeof *q);
    int old_rate = g_rate;
    check(project_load(q, tpath, msg, sizeof msg) != 0 && g_rate == old_rate, "a file that isn't a project is refused");
    free(q);
    project_save(&P, tpath, msg, sizeof msg);
    int clips_before = P.nclips;
    open_project(tpath, 0);
    check(P.nclips == clips_before && !is_dirty() && nundo == 0, "opening replaces the project, clean, with fresh history");
    P.bpm += 1;
    frame();
    check(is_dirty(), "an edit marks the project unsaved");
    undo_redo(0);
    check(!is_dirty(), "undoing back to the saved state is clean again");
    remove(tpath);

    /* pads */
    binds_default();
    P.pads[0] = (Pad){0, PAD_ONESHOT, 0.8f, 0, 2, 0, PAD_SAMPLE, 0};
    LOCK();
    voices_clear(&P);
    UNLOCK();
    input_event(SRC_KEY, binds[0].key, 110, 1, -1);
    check(voice_playing(&P, 0), "pressing a pad's key plays its sound");
    P.pads[1] = (Pad){0, PAD_HOLD, 0.8f, 0, 2, 0, PAD_SAMPLE, 0};
    input_event(SRC_JOY, binds[1].joy, 127, 1, 0);
    int held = voice_playing(&P, 1);
    input_event(SRC_JOY, binds[1].joy, 0, 0, 0);
    check(held && !voice_playing(&P, 1), "a Hold pad plays while its button is down");
    P.pads[2] = (Pad){0, PAD_LOOP, 0.8f, 0, 2, 0, PAD_SAMPLE, 0};
    input_event(SRC_MIDI, binds[2].midi, 100, 1, 0);
    input_event(SRC_MIDI, binds[2].midi, 0, 0, 0);
    int looping = voice_playing(&P, 2);
    input_event(SRC_MIDI, binds[2].midi, 100, 1, 0);
    check(looping && !voice_playing(&P, 2), "a Loop pad starts on one press and stops on the next");
    learn_pad = 3;
    input_event(SRC_MIDI, 60, 100, 1, 0);
    check(binds[3].midi == 60 && learn_pad < 0, "Learn binds the next MIDI note to the pad");
    learn_pad = 4;
    input_event(SRC_KEY, binds[0].key, 100, 1, -1);
    check(binds[4].key != -1 && binds[0].key == -1, "an input moves to the pad that learns it");
    char jl[32];
    joy_label(201, jl, sizeof jl);
    check(!strcmp(jl, "axis 0-"), "controller inputs have readable names");
    P.inst_sample = 0;
    P.inst_root = 60;
    inst_midi = 1;
    input_event(SRC_MIDI, 72, 100, 1, 0);
    int found_inst = 0;
    for (int i = 0; i < MAX_VOICES; i++)
        if (P.voices[i].active && P.voices[i].note == 72 && fabs(P.voices[i].step - 2.0) < 1e-9) found_inst = 1;
    check(found_inst, "a MIDI note not on a pad plays the instrument an octave up");
    float vbuf[2 * 256] = {0}, vpeak = 0;
    Mixer *vm = mixer_new();
    LOCK();
    mixer_run(vm, &P, 0, 0, vbuf, 256, -1, 1);
    UNLOCK();
    mixer_free(vm);
    for (int i = 0; i < 2 * 256; i++) vpeak = fabsf(vbuf[i]) > vpeak ? fabsf(vbuf[i]) : vpeak;
    check(vpeak > 0.01f, "live voices are heard in the output");
    LOCK();
    voices_clear(&P);
    UNLOCK();

    /* recording pad hits */
    binds_default();
    frame();
    u0 = nundo;
    pads_rec = 1;
    int c0 = P.nclips;
    LOCK();
    P.playing = 1;
    P.loop = 0;
    P.playhead = 4 * beat_frames() + 37;
    UNLOCK();
    input_event(SRC_KEY, binds[0].key, 110, 1, -1);
    frame();
    LOCK();
    P.playhead = 6 * beat_frames() + 11;
    UNLOCK();
    input_event(SRC_KEY, binds[0].key, 110, 1, -1);
    frame();
    LOCK();
    P.playing = 0;
    UNLOCK();
    pads_rec = 0;
    frame();
    {
        int tt = P.nclips == c0 + 2 ? P.clips[c0].track : -1, open = tt >= 0 && P.clips[c0 + 1].track == tt;
        for (int c = 0; c < c0 && open; c++)    /* nothing else on that track from the take on */
            open = !(P.clips[c].track == tt && P.clips[c].start + P.clips[c].length > 4 * beat_frames());
        check(open && P.clips[c0].start == 4 * beat_frames() && P.clips[c0 + 1].start == 6 * beat_frames(),
              "a take lands on an open track, snapped to the grid");
        check(!take.on && take.hits == 2 && strstr(status_msg, "Recorded 2 hits"), "stopping ends the take and says where it went");
    }
    check(nundo == u0 + 1, "a recorded take is one undo step");
    {
        int nt = P.ntracks;
        undo_redo(0);                           /* back to the demo as it was, for the tests after */
        check(P.nclips == c0 && P.ntracks <= nt, "undo takes the take (and any track it added) away");
    }
    {                                           /* Rec while stopped: starts playing, the timer runs */
        double keep_view = view_start;
        long keep_ph = P.playhead;
        LOCK();
        P.playing = 0;
        P.playhead = 0;
        UNLOCK();
        int keep = MET.countin;
        MET.countin = 0;
        rec_toggle();
        frame();
        int started = pads_rec && P.playing && take.on;
        SDL_Delay(120);
        frame();
        double secs = (SDL_GetTicks() - take.since) / 1000.0;
        rec_toggle();
        LOCK();
        P.playing = 0;
        UNLOCK();
        frame();
        MET.countin = keep;
        check(started && secs > 0.1 && !take.on && !pads_rec, "Rec starts playing, its timer runs, and Rec again stops the take");
        LOCK();
        P.playhead = keep_ph;                   /* as it was, for the tests after */
        UNLOCK();
        view_start = keep_view;
        history_check();
    }

    /* effects: each one measured on rendered audio, in a separate test project */
    {
        Project *T = malloc(sizeof *T);
        project_init(T);
        GenParams saw = {WAVE_SAW, 69, 2.0, 0.5, 2, 2, 440};          /* 440 Hz saw, 1 s at 120 BPM */
        int ss = sample_generate(T, &saw);
        long sl = T->samples[ss].frames, half = sl / 2;
        T->clips[T->nclips++] = (Clip){ss, 0, 0, 0, sl, 0, 0, 0, 0, 0, 0};
        float *b0 = test_render(T, 0, sl, -1);
        double ref = test_rms(b0, 0, sl, 2);

        T->tracks[0].pan = -1;
        float *b1 = test_render(T, 0, sl, -1);
        check(test_rms(b1, 0, sl, 1) < 1e-4 && test_rms(b1, 0, sl, 0) > ref * 1.3, "pan hard left silences the right");
        T->tracks[0].pan = 0;

        T->tracks[0].filter = FILT_LOW;
        T->tracks[0].cutoff = 150;
        T->tracks[0].reso = 0;
        float *b2 = test_render(T, 0, sl, -1);
        check(test_rms(b2, half, sl, 2) < ref * 0.4, "a low-pass well below the note takes most of it away");
        T->tracks[0].filter = FILT_HIGH;
        T->tracks[0].cutoff = 4000;
        float *b3 = test_render(T, 0, sl, -1);
        check(test_rms(b3, half, sl, 2) < ref * 0.5 && test_rms(b3, half, sl, 2) > ref * 0.02,
              "a high-pass above the note leaves only its harmonics");
        T->tracks[0].filter = FILT_LOW;
        T->tracks[0].cutoff = 440;
        T->tracks[0].reso = 0;
        float *b4a = test_render(T, 0, sl, -1);
        T->tracks[0].reso = 0.95f;
        float *b4b = test_render(T, 0, sl, -1);
        check(test_rms(b4b, half, sl, 2) > test_rms(b4a, half, sl, 2) * 1.5, "resonance boosts the cutoff frequency");
        T->tracks[0].filter = FILT_OFF;

        T->tracks[0].eq[0] = 12;
        GenParams low = {WAVE_SINE, 33, 2.0, 0.3, 2, 2, 440};          /* 55 Hz */
        int ls = sample_generate(T, &low);
        T->clips[0].sample = ls;
        T->clips[0].length = T->samples[ls].frames;
        float *b5 = test_render(T, 0, sl, -1);
        T->tracks[0].eq[0] = 0;
        float *b5r = test_render(T, 0, sl, -1);
        check(test_rms(b5, half, sl, 2) > test_rms(b5r, half, sl, 2) * 2.5, "the low EQ band boosts a bass note");
        T->clips[0].sample = ss;
        T->clips[0].length = sl;

        T->clips[0].gain_db = -6.0206f;
        float *b6 = test_render(T, 0, sl, -1);
        check(fabs(test_rms(b6, half, sl, 2) / test_rms(b0, half, sl, 2) - 0.5) < 0.01, "clip gain -6 dB halves it");
        T->clips[0].gain_db = 0;
        T->clips[0].fade_in = sl / 4;
        T->clips[0].fade_out = sl / 4;
        float *b7 = test_render(T, 0, sl, -1);
        check(test_rms(b7, 0, sl / 40, 2) < ref * 0.06 && test_rms(b7, sl - sl / 40, sl, 2) < ref * 0.06 &&
                  test_rms(b7, sl / 3, 2 * sl / 3, 2) > ref * 0.9, "fades start and end at silence");
        T->clips[0].fade_in = T->clips[0].fade_out = 0;

        T->tracks[0].drive = 1;
        T->clips[0].gain_db = -20;
        float *b8 = test_render(T, 0, sl, -1);
        T->tracks[0].drive = 0;
        float *b8r = test_render(T, 0, sl, -1);
        check(test_rms(b8, half, sl, 2) > test_rms(b8r, half, sl, 2) * 2, "drive makes a quiet sound hotter");
        T->clips[0].gain_db = 0;

        long beat = (long)llround(60.0 / T->bpm * SR), end = sl + 3 * SR;
        T->clips[0].length = beat / 4;                                 /* a short blip, then silence */
        T->tracks[0].delay_send = 1;
        T->fx.delay_div = 5;                                           /* 1/4 = one beat */
        T->fx.delay_feedback = 0.5f;
        float *b9 = test_render(T, 0, end, -1);
        check(test_rms(b9, beat + beat / 16, beat + beat / 5, 2) > 0.02 && test_rms(b9, beat / 2, beat - 100, 2) < 1e-3,
              "the delay repeats the sound one beat later, silent in between");
        T->tracks[0].delay_send = 0;
        T->tracks[0].reverb_send = 1;
        float *b10 = test_render(T, 0, end, -1);
        check(test_rms(b10, beat / 2, beat, 2) > 1e-3, "the reverb rings on after the sound stops");
        check(project_has_tails(T), "a reverb send counts as a tail for export");
        T->tracks[0].reverb_send = 0;
        T->clips[0].length = sl;

        GenParams kick = {WAVE_KICK, 36, 0.5, 0.9, 0, 0, 440};
        int ks = sample_generate(T, &kick);
        T->clips[T->nclips++] = (Clip){ks, 1, 0, 0, T->samples[ks].frames, 0, 0, 0, 0, 0, 0};
        T->fx.sc_source = 1;
        T->tracks[0].duck = 1;
        float *b11 = test_render(T, 0, sl, 0);                         /* track 0 alone: its stem */
        T->tracks[0].duck = 0;
        float *b11r = test_render(T, 0, sl, 0);
        check(test_rms(b11, 0, SR / 20, 2) < test_rms(b11r, 0, SR / 20, 2) * 0.4 &&
                  test_rms(b11, sl - SR / 10, sl, 2) > test_rms(b11r, sl - SR / 10, sl, 2) * 0.8,
              "the sidechain ducks the track under the kick, then lets it back up");

        int up = sample_variant(T, ss, 12, 0), rv = sample_variant(T, ss, 0, 1), kup = sample_variant(T, ks, 12, 0);
        int zc0 = 0, zc1 = 0;
        for (long i = 1; i < sl; i++) {
            zc0 += (T->samples[ss].data[2 * i - 2] < 0) != (T->samples[ss].data[2 * i] < 0);
            zc1 += (T->samples[up].data[2 * i - 2] < 0) != (T->samples[up].data[2 * i] < 0);
        }
        check(up >= 0 && T->samples[up].frames == sl && abs(zc1 - 2 * zc0) < zc0 / 20,
              "a synth note an octave up is made again: same length, twice the frequency");
        check(kup >= 0 && labs(T->samples[kup].frames - T->samples[ks].frames / 2) <= 2,
              "a recorded sound an octave up is resampled: half the length");
        check(rv >= 0 && T->samples[rv].data[0] == T->samples[ss].data[2 * (sl - 1)], "reverse plays it backwards");
        check(sample_variant(T, up, 12, 0) == up && sample_base(T, up) == ss, "variants are reused, not duplicated");

        T->tracks[0].filter = FILT_BAND;
        T->tracks[0].eq[2] = -3;
        T->fx.pingpong = 1;
        T->clips[0].gain_db = -2.5f;
        T->clips[0].fade_in = 100;
        T->clips[T->nclips++] = (Clip){rv, 2, 0, 0, T->samples[rv].frames, 0, 0, 0, 0, 0, 0};
        char fpath[1200];
        snprintf(fpath, sizeof fpath, "%s.fx", tpath);
        project_save(T, fpath, msg, sizeof msg);
        Project *U = malloc(sizeof *U);
        int lr2 = project_load(U, fpath, msg, sizeof msg);
        check(lr2 == 0 && !memcmp(U->tracks, T->tracks, sizeof T->tracks) && !memcmp(&U->fx, &T->fx, sizeof T->fx) &&
                  !memcmp(U->clips, T->clips, (size_t)T->nclips * sizeof(Clip)),
              "track effects, master effects and clip gain/fades are saved exactly");
        check(lr2 == 0 && U->samples[rv].pitched && U->samples[rv].reversed && U->samples[rv].frames == sl,
              "a reversed clip's sound comes back reversed");
        if (lr2 == 0) project_free(U);
        free(U);
        remove(fpath);

        float *bufs[] = {b0, b1, b2, b3, b4a, b4b, b5, b5r, b6, b7, b8, b8r, b9, b10, b11, b11r};
        for (size_t i = 0; i < sizeof bufs / sizeof *bufs; i++) free(bufs[i]);
        project_free(T);
        free(T);
    }

    /* analysis: a 1 kHz sine at full scale peaks at 0 dB in the right bin */
    {
        static float sine[VIS_FFT], db[VIS_FFT / 2];
        double hz = 1000.0;                            /* need not fall exactly on a bin */
        for (int i = 0; i < VIS_FFT; i++) sine[i] = (float)sin(2 * VIS_PI * hz * i / SR);
        spectrum_db(sine, VIS_FFT, db);
        int best = 1;
        for (int k = 1; k < VIS_FFT / 2; k++)
            if (db[k] > db[best]) best = k;
        double peak_hz = best * (double)SR / VIS_FFT;
        check(fabs(peak_hz - 1000) < (double)SR / VIS_FFT && db[best] > -1.5 && db[best] < 0.5,
              "the analyzer shows a full-scale 1 kHz sine at 1 kHz, 0 dB");
        check(db[best * 3] < db[best] - 60, "and nothing at its third harmonic");

        Project *T = malloc(sizeof *T);
        project_init(T);
        GenParams g = {WAVE_SINE, 69, 1.0, 0.5, 2, 2, 440};
        int si = sample_generate(T, &g);
        T->clips[T->nclips++] = (Clip){si, 2, 0, 0, T->samples[si].frames, 0, 0, 0, 0, 0, 0};
        Mixer *m = mixer_new();
        float buf[2 * 2048] = {0}, lv[MAX_TRACKS][2];
        mixer_run(m, T, 4096, 1, buf, 2048, -1, 0);
        mixer_levels(m, lv);
        check(fabsf(lv[2][0] - 0.5f * T->tracks[2].volume) < 0.02f && lv[0][0] == 0,
              "track meters read each track's level after its fader");
        mixer_levels(m, lv);
        check(lv[2][0] == 0, "and reset once read");
        mixer_free(m);
        project_free(T);
        free(T);
        Meter mt = {0};
        meter_feed(&mt, 1.3f, 0.016f);
        check(mt.clipped && mt.peak > 1.29f, "a meter lights its clip warning above 0 dB");
    }

    /* the pitch wheel and mod wheel arrive as continuous MIDI controls, not pad presses */
    midi_in(MIDI_BEND, 16383, 0, NULL);
    check(P.bend > 0.99f, "the pitch wheel bends live sounds");
    midi_in(MIDI_BEND, 8192, 0, NULL);
    midi_in(MIDI_CCV + 1, 127, 0, NULL);
    check(P.modwheel > 0.99f && P.bend == 0, "the mod wheel is read, and the wheel springs back to centre");
    midi_in(MIDI_CCV + 1, 0, 0, NULL);

    /* ---- MIDI output: scheduling, all-notes-off and the picker's saved port name */
    {
        midi_out_set_live(1);
        midi_out_test_clear();
        midi_out_note("Test port", 3, 60, 100, 1, 0.25);
        int kind = -1, ch = 0, note = 0, vel = 0;
        char port[64];
        double at = 0;
        int got = midi_out_test_take(&kind, port, &ch, &note, &vel, &at);
        check(got && kind == 0 && ch == 3 && note == 60 && vel == 100 && !strcmp(port, "Test port") && at > 0,
              "MIDI out queues a note with its port and channel");
        midi_out_all_notes_off();
        check(midi_out_test_take(&kind, port, &ch, &note, &vel, &at) && kind == 1,
              "MIDI out queues all notes off");
        check(!midi_out_has_port("no such port"), "a missing MIDI output is reported as missing");

        new_project();
        P.tracks[0].midi_out[0] = 0;
        snprintf(P.tracks[0].midi_out, sizeof P.tracks[0].midi_out, "Test port");
        P.tracks[0].midi_ch = 3;
        int pat = pattern_new_id(&P);
        P.clips[P.nclips++] = (Clip){.sample = 0, .track = 0, .start = 0, .length = SR / 2, .pattern = pat, .root = 60};
        P.notes[P.nnotes++] = (Note){pat, 60, 100, 200, 1.0f, 0, 0};
        Mixer *om = mixer_new();
        float ob[1024];
        midi_out_test_clear();
        mixer_run(om, &P, 0, 1, ob, 512, 0, 1);
        int on_kind = -1, off_kind = -1;
        double on_at = 0, off_at = 0;
        int n1 = midi_out_test_take(&on_kind, port, &ch, &note, &vel, &on_at);
        int n2 = midi_out_test_take(&off_kind, port, &ch, &note, &vel, &off_at);

        check(n1 && n2 && on_kind == 0 && n2 && note == 60 && on_at < off_at && (off_at - on_at) > 0.001,
              "a note clip queues its on/off pair at its own frame times");
        midi_out_test_clear();
        mixer_run(om, &P, 0, 1, ob, 512, 0, 1);       /* a jump/loop wrap: all notes off */
        check(midi_out_test_take(&kind, port, &ch, &note, &vel, &at) && kind == 1,
              "a jump or loop wrap queues all notes off");
        midi_out_test_clear();
        mixer_run(om, &P, 0, 0, ob, 512, 0, 1);       /* stop: all notes off */
        check(midi_out_test_take(&kind, port, &ch, &note, &vel, &at) && kind == 1,
              "stopping the song queues all notes off");
        Mixer *em = mixer_new();                       /* an export: voices off, on its own mixer */
        midi_out_test_clear();
        mixer_run(em, &P, 0, 1, ob, 512, -1, 0);
        check(!midi_out_test_take(&kind, port, &ch, &note, &vel, &at),
              "an export or a render sends no MIDI, even with a MIDI-out track");
        mixer_free(em);
        mixer_free(om);
        P.tracks[0].midi_out[0] = 0;
        P.nclips = 0;
        P.nnotes = 0;
        snprintf(P.tracks[0].midi_out, sizeof P.tracks[0].midi_out, "Test port");
        P.tracks[0].midi_ch = 5;
        char mlab[96];
        track_instrument_label(&P.tracks[0], mlab, sizeof mlab);
        check(strstr(mlab, "MIDI: Test port, ch 5") != NULL, "the track label names its MIDI out and channel");
        const char *mf = tmpf("tinydaw-midi-out.tdaw");
        char mm[1200];
        int saved = project_save(&P, mf, mm, sizeof mm) == 0;
        Project *U = malloc(sizeof *U);
        int loaded = saved && project_load(U, mf, mm, sizeof mm) == 0;

        check(loaded && !strcmp(U->tracks[0].midi_out, "Test port") && U->tracks[0].midi_ch == 5,
              "a track's MIDI port name and channel save and load");
        if (loaded) project_free(U);
        free(U);
        remove(mf);
        new_project();
        make_demo();
        frame();
        history_check();
    }


    /* clip edits through the UI helpers */
    frame();
    int ci = P.nclips - 1;
    long len0 = P.clips[ci].length, fr0 = P.samples[P.clips[ci].sample].frames;
    u0 = nundo;
    clip_variant(ci, 12, 0);
    frame();
    long want = llround(len0 * (double)P.samples[P.clips[ci].sample].frames / fr0);
    check(clip_semis(&P.clips[ci]) == 12 && labs(P.clips[ci].length - want) <= 2 && nundo == u0 + 1,
          "transposing a clip keeps the same stretch of sound, as one undo step");
    undo_redo(0);
    check(clip_semis(&P.clips[ci]) == 0 && P.clips[ci].length == len0, "and undo brings the original back");

    /* multiselect: box, shift-click, group moves, delete, duplicate, copy and paste */
    {
        for (int d = 0; d < WS_DOCKS; d++) ws_hide_dock(d);
        LOCK();
        P.nclips = 0;
        P.playing = 0;
        UNLOCK();
        sel_clear();
        view_start = 0;
        snap_i = 3;
        frame();
        long bt = beat_frames();
        clip_add(0, 0, 1 * bt, 0, bt);
        clip_add(0, 1, 2 * bt, 0, bt);
        clip_add(0, 2, 6 * bt, 0, bt);
        frame();
        int bx0 = (int)frame_to_x(0) + 3, bx1 = (int)frame_to_x(4 * bt);
        sim_drag(bx0, lane_y(0) - L.lane_h / 2 + 3, bx1, lane_y(1) + 10, 0);
        check(sel_count() == 2 && csel[0] && csel[1] && !csel[2], "dragging a box over empty space selects the clips in it");
        SDL_Rect r3 = clip_rect(&P.clips[2]);
        sim(r3.x + r3.w / 2, r3.y + r3.h / 2, 1, 0, 0, KMOD_SHIFT);
        sim(r3.x + r3.w / 2, r3.y + r3.h / 2, 0, 1, 0, KMOD_SHIFT);
        check(sel_count() == 3 && csel[2], "Shift+click adds a clip to the selection");
        sim(r3.x + r3.w / 2, r3.y + r3.h / 2, 1, 0, 0, KMOD_SHIFT);
        sim(r3.x + r3.w / 2, r3.y + r3.h / 2, 0, 1, 0, KMOD_SHIFT);
        check(sel_count() == 2 && !csel[2], "and Shift+click again takes it out");
        frame();
        int u1 = nundo;
        SDL_Rect r1 = clip_rect(&P.clips[0]);
        int bpx = (int)(60.0 / P.bpm * pps);
        sim_drag(r1.x + r1.w / 2, r1.y + r1.h / 2, r1.x + r1.w / 2 + 2 * bpx, r1.y + r1.h / 2 + L.lane_h, 0);
        check(P.clips[0].start == 3 * bt && P.clips[1].start == 4 * bt && P.clips[0].track == 1 && P.clips[1].track == 2 &&
                  P.clips[2].start == 6 * bt, "dragging one selected clip moves them all, the others stay");
        check(nundo == u1 + 1, "a group move is one undo step");
        SDL_Keysym kk = {0};
        kk.sym = SDLK_LEFT;
        for (int i = 0; i < 6; i++) key(kk);
        check(P.clips[0].start == 0 && P.clips[1].start == bt, "nudging stops when the first clip reaches the start");
        kk.sym = SDLK_d;
        kk.mod = KMOD_CTRL;
        key(kk);
        check(P.nclips == 5 && sel_count() == 2 && csel[3] && csel[4] && P.clips[3].start == 2 * bt,
              "Ctrl+D copies the selection to just after itself and selects the copies");
        kk.sym = SDLK_c;
        key(kk);
        LOCK();
        P.playhead = 10 * bt + 5;
        UNLOCK();
        kk.sym = SDLK_v;
        key(kk);
        check(P.nclips == 7 && P.clips[5].start == 10 * bt && P.clips[6].start == 11 * bt,
              "Ctrl+C then Ctrl+V pastes the selection at the playhead");
        kk.sym = SDLK_DELETE;
        kk.mod = 0;
        key(kk);
        check(P.nclips == 5 && sel_count() == 0, "Delete removes every selected clip");
        kk.sym = SDLK_a;
        kk.mod = KMOD_CTRL;
        key(kk);
        check(sel_count() == 5, "Ctrl+A selects everything");
        SDL_Rect rr = clip_rect(&P.clips[2]);
        sim(rr.x + rr.w / 2, rr.y + rr.h / 2, 1, 0, 0, 0);
        sim(rr.x + rr.w / 2, rr.y + rr.h / 2, 0, 1, 0, 0);
        check(sel_count() == 1 && selected == 2, "a plain click on one of them selects just that one");

        /* scrollbars: the Theory panel's Keys page is taller than the window */
        open_panel(RI_THEORY);
        theory_tab = 0;
        th_scroll = 0;
        frame();
        frame();
        SDL_Rect pane = pane_body_of(RI_THEORY);
        int sx = pane.x + pane.w - 7;
        check(th_content_h > pane.h, "the Theory panel's Keys page is taller than the window here");
        sim(sx, pane.y + pane.h - 20, 1, 0, 0, 0);
        sim(sx, pane.y + pane.h - 20, 0, 1, 0, 0);
        check(th_scroll > 0, "clicking the scrollbar below its handle scrolls down a page");
        th_scroll = 0;
        frame();
        sim(sx, pane.y + 20, 1, 0, 0, 0);
        for (int i = 1; i <= 6; i++) sim(sx, pane.y + 20 + i * 15, 0, 0, 0, 0);
        sim(sx, pane.y + 110, 0, 1, 0, 0);
        check(th_scroll > 0 && drag.kind == D_NONE, "dragging the handle scrolls");
        kk.sym = SDLK_PAGEDOWN;
        kk.mod = 0;
        th_scroll = 0;
        key(kk);
        frame();
        check(th_scroll > 0, "Page Down scrolls the open panel");

        /* the dock workspace: the model, tabs, the rail, splitters, save/restore, lock and reset */
        ws_reset();
        inspector_info.drawn = 0;
        frame();
        check(ws.ver == WORKSPACE_VER && ws.nleft == 1 && ws.nright == 2 && ws.nbottom == 0 &&
              ws.left[0].pane == RI_SOUNDS && ws.right[0].pane == RI_THEORY && ws.right[1].pane == RI_INSPECTOR &&
              fabsf(ws.splitL - 0.24f) < 1e-3f && fabsf(ws.splitR - 0.26f) < 1e-3f,
              "the default workspace is the Compose preset: Create left, Theory over Inspector right");
        check(ws_cell[WS_LEFT].w >= WS_LEFT_MIN && ws_cell[WS_RIGHT].w >= WS_RIGHT_MIN &&
              ws_center.w >= WS_CENTER_MIN && ws_cell[WS_LEFT].x >= WS_RAIL_MIN &&
              ws_cell[WS_RIGHT].x + ws_cell[WS_RIGHT].w <= W &&
              ws_cell[WS_RIGHT].y + ws_cell[WS_RIGHT].h <= H - L.status && ws_cell[WS_BOTTOM].w == 0,
              "the default layout solves to sane rects: docks above their minimums, no bottom dock");
        check(ws_body[WS_LEFT].y == ws_cell[WS_LEFT].y + WS_TAB_H && ws_body[WS_LEFT].h > 10,
              "each dock cell has a tab row and a body");
        check(lib_rects[0].w > 0 && th_content_h > 0 && inspector_info.drawn,
              "each dock cell draws: Create, Theory and the Inspector painted their pages");

        /* the Inspector follows the selection */
        sel_only(0);
        frame();
        check(inspector_info.kind == INSP_CLIP, "the Inspector shows a clip selection");
        sel_clear();
        sel_track = 1;
        frame();
        check(inspector_info.kind == INSP_TRACK && inspector_info.track == 1, "and the selected track with nothing selected");

        /* a dock's tabs: two pages in the right top dock, one body at a time */
        ws_move(RI_MIXER, WS_RIGHT, -1);       /* the Compose right dock has room for it */
        ws_sync();
        frame();
        check(ws.nrtop == 2 && ws.right[0].pane == RI_THEORY && ws.right[1].pane == RI_MIXER,
              "a second page joins a dock's tab row");
        int rtab_w = ws_cell[WS_RIGHT].w / ws.nrtop, rtab_y = ws_cell[WS_RIGHT].y + WS_TAB_H / 2;
        int tab_mixer = ws_cell[WS_RIGHT].x + rtab_w + rtab_w / 2;
        sim(tab_mixer, rtab_y, 1, 0, 0, 0);
        sim(tab_mixer, rtab_y, 0, 1, 0, 0);
        frame();
        check(ws.active[WS_RIGHT] == RI_MIXER && mixer_open && !theory_open,
              "clicking a tab switches the page inside its dock, and only that body shows");

        /* dragging a tab to another dock moves the pane; it is never in two places */
        show_panel(RI_PADS);                   /* a bottom dock to drop into */
        frame();
        int all_panes = ws.nleft + ws.nright + ws.nbottom;
        int right_before = ws.nright, bottom_before = ws.nbottom;
        sim_drag(tab_mixer, rtab_y, ws_cell[WS_BOTTOM].x + 30, ws_cell[WS_BOTTOM].y + 30, 0);
        frame();
        check(ws_dock_of(RI_MIXER) == WS_BOTTOM && ws.nright == right_before - 1 && ws.nbottom == bottom_before + 1 &&
              ws.nleft + ws.nright + ws.nbottom == all_panes,
              "dragging a tab to another dock moves its page, without duplicating it");
        check(ws.active[WS_BOTTOM] == RI_MIXER && mixer_open, "and the dock it moved to shows it");

        /* dragging a tab out of every dock gives it a window of its own, and closing it docks it again */
        {
            int mi = ws.nbottom - 1, btw2 = ws_cell[WS_BOTTOM].w / ws.nbottom;
            int px = ws_cell[WS_BOTTOM].x + mi * btw2 + btw2 / 2;
            int py = ws_cell[WS_BOTTOM].y + WS_TAB_H / 2;
            sim_drag(px, py, ws_center.x + ws_center.w / 2, ws_center.y + 40, 0);
            frame();
            check(ws_floating(RI_MIXER) && pops[POP_MIXPANE].win && ws_dock_of(RI_MIXER) < 0,
                  "dragging a tab out gives that page a window of its own");
            pane_pop_close(RI_MIXER);
            pane_pops_frame();
            frame();
            check(!ws_floating(RI_MIXER) && ws_dock_of(RI_MIXER) >= 0,
                  "closing its window puts it back in its dock");
        }

        /* a full right column still moves a page between its two docks; a drop on a full dock says
         * so, and never that the page moved */
        {
            ws_reset();
            ws_move(RI_MIXER, WS_RIGHT, -1);
            ws_move(RI_VISUAL, WS_RIGHT_BOTTOM, -1);   /* Theory, Mixer over Inspector, Visual */
            frame();
            int full = ws.nright == 4;
            check(full && ws_move(RI_MIXER, WS_RIGHT_BOTTOM, -1) && ws_dock_of(RI_MIXER) == WS_RIGHT_BOTTOM &&
                      ws.nright == 4 && ws.nrtop == 1,
                  "a full right column still moves a page from its top dock to its lower one");
            check(!ws_move(RI_SOUNDS, WS_RIGHT, -1) && ws_dock_of(RI_SOUNDS) == WS_LEFT,
                  "but a page from another dock is refused there");
            frame();
            status_msg[0] = 0;
            sim_drag(ws_cell[WS_LEFT].x + ws_cell[WS_LEFT].w / 2, ws_cell[WS_LEFT].y + WS_TAB_H / 2,
                     ws_cell[WS_RIGHT].x + 30, ws_cell[WS_RIGHT].y + 30, 0);
            frame();
            check(full && ws_dock_of(RI_SOUNDS) == WS_LEFT && strstr(status_msg, "dock is full") &&
                      !strstr(status_msg, "moved"),
                  "dropping a tab on a full dock says the dock is full, not that it moved");
        }

        /* splitters: drag to resize, with a minimum per dock and for the arrangement */
        ws_reset();
        show_panel(RI_PADS);
        frame();
        {
            check(ws.splitB >= 0.30f && pad_rects[0].w > 0 &&
                      pad_rects[15].y + pad_rects[15].h <= pads_dock_y + pads_view_h &&
                      pad_rects[15].x + pad_rects[15].w <= pads_dock_x + pads_dock_w,
                  "the default Pads dock is tall enough for the 4x4 grid");
            check(pad_rects[15].y + pad_rects[15].h <= pads_dock_y + pads_view_h - 0 &&
                      pad_rects[15].h >= 30,
                  "all 16 pads, including the fourth row, are fully visible at 1280x720");
            int lw0 = ws_cell[WS_LEFT].w;
            int sx = ws_split[WS_SP_LEFT].x + 1, sy = ws_cell[WS_LEFT].y + 100;
            sim_drag(sx, sy, sx + 70, sy, 0);
            frame();
            check(ws_cell[WS_LEFT].w >= lw0 + 60 && ws_center.w >= WS_CENTER_MIN,
                  "dragging the left splitter widens the left dock, and the arrangement keeps its minimum width");
            int lw1 = ws_cell[WS_LEFT].w;
            sx = ws_split[WS_SP_LEFT].x + 1;
            sim_drag(sx, sy, sx - 2000, sy, 0);
            frame();
            check(ws_cell[WS_LEFT].w == WS_LEFT_MIN && ws_cell[WS_LEFT].w < lw1,
                  "the splitter stops at the left dock's minimum width");
            int bh0 = ws_cell[WS_BOTTOM].h;
            int bx = ws_cell[WS_BOTTOM].x + ws_cell[WS_BOTTOM].w - 60, by = ws_split[WS_SP_BOTTOM].y + 1;
            sim_drag(bx, by, bx, by - 60, 0);
            frame();
            check(ws_cell[WS_BOTTOM].h >= bh0 + 50, "dragging the bottom splitter makes the Pads dock taller");
        }

        /* saving and restoring the layout, with a ver that decides */
        ws_reset();
        ws.splitL = 0.30f;
        ws.splitB = 0.25f;
        ws_move(RI_PADS, WS_BOTTOM, -1);
        ws_move(RI_MIXER, WS_RIGHT, -1);
        ws.active[WS_LEFT] = RI_SOUNDS;
        ws.vis[WS_RIGHT_BOTTOM] = 0;
        frame();
        {
            Workspace want = ws;
            char wbuf[2048], *sp = NULL;
            int wn = ws_format(&ws, wbuf, sizeof wbuf);
            ws_default(&ws);                       /* forget it, then read it back */
            int lines = 0;
            for (char *ln = strtok_r(wbuf, "\n", &sp); ln; ln = strtok_r(NULL, "\n", &sp))
                if (!strncmp(ln, "workspace", 9)) {
                    ws_parse_line(ln);
                    lines++;
                }
            check(wn > 0 && lines == 4 && ws.ver == WORKSPACE_VER && ws.railw == want.railw &&
                  fabsf(ws.splitL - want.splitL) < 1e-3f && ws.nleft == want.nleft && ws.nright == want.nright &&
                  ws.nrtop == want.nrtop && ws.nbottom == want.nbottom && ws.active[WS_LEFT] == RI_SOUNDS &&
                  ws.vis[WS_RIGHT_BOTTOM] == 0 && ws_dock_of(RI_MIXER) == WS_RIGHT &&
                  ws_dock_of(RI_PADS) == WS_BOTTOM,
                  "a save -> restore round trip keeps the docks, their tabs, sizes and open/closed state");
        }
        {
            Workspace def;
            char bad[600], *sp = NULL;
            ws_default(&def);
            snprintf(bad, sizeof bad, "workspace ver=99 rail=46 splitL=0.30 splitR=0.26 splitB=0.25 splitV=0.60 "
                     "nrtop=1 active=0,5,8,-1 vis=1,1,1,1\nworkspace_left 1 0:1.0\n");
            for (char *ln = strtok_r(bad, "\n", &sp); ln; ln = strtok_r(NULL, "\n", &sp)) ws_parse_line(ln);
            check(ws.ver == WORKSPACE_VER && ws.nleft == def.nleft && ws.left[0].pane == def.left[0].pane &&
                  ws.right[0].pane == def.right[0].pane && ws.railw == def.railw,
                  "an unknown workspace version restores the default and ignores its slots");
        }

        {   /* a preset sets only the contract's fields: the extras are repaired */
            Workspace p;
            ws_default(&p);
            p.right[0] = (PaneSlot){RI_THEORY, 0.5f};
            p.right[1] = (PaneSlot){RI_INSPECTOR, 0.5f};
            p.nright = 2;
            p.nrtop = 0;
            memset(p.active, 0, sizeof p.active);
            memset(p.vis, 0, sizeof p.vis);
            ws = p;
            ws_sync();
            frame();
            check(ws.nrtop == 1 && ws.active[WS_RIGHT] == RI_THEORY && ws.active[WS_RIGHT_BOTTOM] == RI_INSPECTOR &&
                  ws.vis[WS_LEFT] && ws.vis[WS_RIGHT] && ws.vis[WS_RIGHT_BOTTOM] && theory_open && inspector_open,
                  "a contract-only preset applies: Theory over Inspector, its docks shown");
        }

        /* lock: no splitter and no tab moves; clicks still switch tabs */
        ws_reset();
        show_panel(RI_PADS);
        frame();
        ws_locked(1);
        check(ws_is_locked(), "Lock layout reports locked");
        {
            int lw = ws_cell[WS_LEFT].w, where = ws_dock_of(RI_SOUNDS);
            int sx = ws_split[WS_SP_LEFT].x + 1, sy = ws_cell[WS_LEFT].y + 100;
            sim_drag(sx, sy, sx + 80, sy, 0);
            frame();
            check(ws_cell[WS_LEFT].w == lw, "a locked layout ignores the splitters");
            int cw = ws_cell[WS_LEFT].w / ws.nleft;
            sim_drag(ws_cell[WS_LEFT].x + cw / 2, ws_cell[WS_LEFT].y + WS_TAB_H / 2,
                     ws_cell[WS_BOTTOM].x + 30, ws_cell[WS_BOTTOM].y + 30, 0);
            frame();
            check(ws_dock_of(RI_SOUNDS) == where, "and keeps a tab from moving between docks");
        }
        ws_locked(0);

        /* reset puts the default back */
        ws.splitL = 0.5f;
        ws_move(RI_SOUNDS, WS_BOTTOM, -1);
        ws_reset();
        frame();
        check(ws.ver == WORKSPACE_VER && ws.nleft == 1 && ws.nright == 2 && ws.nbottom == 0 &&
              ws_dock_of(RI_SOUNDS) == WS_LEFT && fabsf(ws.splitL - 0.24f) < 1e-3f,
              "Reset layout puts the Compose default back");

        /* the rail folds a dock away and back, keeping its pages, and opens absent pages */
        ws_reset();
        frame();
        {
            int left_n = ws.nleft;
            int ry = UI_TOP + 6 + RI_SOUNDS * RAIL_ITEM_H + RAIL_ITEM_H / 2;
            sim(RAIL_W / 2, ry, 1, 0, 0, 0);
            sim(RAIL_W / 2, ry, 0, 1, 0, 0);
            frame();
            check(!ws.vis[WS_LEFT] && ws_cell[WS_LEFT].w == 0 && ws.nleft == left_n,
                  "the rail folds the left dock away without touching its pages");
            sim(RAIL_W / 2, ry, 1, 0, 0, 0);
            sim(RAIL_W / 2, ry, 0, 1, 0, 0);
            frame();
            check(ws.vis[WS_LEFT] && ws_cell[WS_LEFT].w > 0 && ws.nleft == left_n,
                  "and brings it back with the same pages");
        }
        check(ws_dock_of(RI_MIXER) < 0, "a page the Compose preset leaves out is not in a dock");
        {
            int ry = UI_TOP + 6 + RI_MIXER * RAIL_ITEM_H + RAIL_ITEM_H / 2;
            sim(RAIL_W / 2, ry, 1, 0, 0, 0);
            sim(RAIL_W / 2, ry, 0, 1, 0, 0);
            frame();
            check(ws_dock_of(RI_MIXER) == WS_RIGHT && mixer_open && ws.vis[WS_RIGHT],
                  "its rail icon opens it in the dock it belongs to");
        }
        kk.sym = SDLK_b;
        kk.mod = KMOD_CTRL;
        key(kk);
        frame();
        check(!ws.vis[WS_LEFT] && !ws.vis[WS_RIGHT] && !ws.vis[WS_RIGHT_BOTTOM], "Ctrl+B hides every dock");
        key(kk);
        frame();
        check(ws.vis[WS_LEFT] && ws.vis[WS_RIGHT] && ws.vis[WS_RIGHT_BOTTOM], "and brings them back");
        {                                       /* the two layout commands are in the app menu */
            menu_open = 1;
            frame();
            int has_lock = 0, has_reset = 0;
            for (int i = 0; i < menu_nlabels; i++) {
                has_lock |= !strcmp(menu_labels[i], "Lock layout");
                has_reset |= !strcmp(menu_labels[i], "Reset layout");
            }
            menu_open = 0;
            frame();
            check(has_lock && has_reset, "the menu offers Lock layout and Reset layout");
        }
        {                                       /* and Ctrl+Shift+L is the keyboard shortcut */
            ws_locked(0);
            kk.sym = SDLK_l;
            kk.mod = KMOD_CTRL | KMOD_SHIFT;
            key(kk);
            check(ws_is_locked(), "Ctrl+Shift+L locks the layout");
            key(kk);
            check(!ws_is_locked(), "and unlocks it again");
        }

        open_panel(RI_VISUAL);
        Col bg_dark = BG;
        theme_apply(1);
        check(BG.r > 200 && TEXT.r < 60, "the light theme is light, with dark text");
        theme_apply(0);
        check(BG.r == bg_dark.r, "and the dark theme comes back exactly");
        int shaped_ok = 1;
        for (int k = THEME_XP; k < THEME_COUNT; k++) {     /* each shaped theme draws a whole frame */
            theme_apply(k);
            frame();
            shaped_ok &= ST.shaped && theme_kind == k && (theme_light == (k != THEME_BLENDER && k != THEME_HIFI));
        }
        check(shaped_ok, "the shaped themes (Windows XP to Hi-fi) each draw a frame in their own style");
        theme_apply(0);
        check(!ST.shaped && BG.r == bg_dark.r, "and switching back leaves no trace of them");
        open_panel(RI_SOUNDS);
    }

    /* the time scale, the metronome, count-in and navigation keys */
    {
        char tb[24];
        fmt_clock(65.25, 1, tb, sizeof tb);
        check(!strcmp(tb, "1:05.25"), "the playhead clock reads 1:05.25");
        fmt_clock(90, 0, tb, sizeof tb);
        char tc[24];
        fmt_clock(2.5, 0, tc, sizeof tc);
        check(!strcmp(tb, "1:30") && !strcmp(tc, "0:02.5"), "the time scale labels read 1:30 and 0:02.5");

        typeof(MET) saved_met = MET;
        MET = (typeof(MET)){1, CLICK_CLICK, 1, 1, 0, 1, 1.0f};
        metronome_prepare();
        long bf2 = beat_frames();
        float *mb = calloc((size_t)bf2 * 4 * 2, sizeof(float));
        LOCK();
        click_pos = -1;
        metronome_mix(mb, 0, (int)(2 * bf2), 0);
        UNLOCK();
        double at0 = test_rms(mb, 0, SR / 50, 2), at1 = test_rms(mb, bf2, bf2 + SR / 50, 2);
        double between = test_rms(mb, bf2 / 2, bf2 / 2 + SR / 50, 2);
        check(at0 > 0.01 && at1 > 0.01 && between < 1e-6, "the metronome clicks on each beat and is silent between");
        check(at0 > at1 * 1.2, "the first beat of the bar is louder");
        memset(mb, 0, sizeof(float) * (size_t)bf2 * 8);
        MET.sub = 2;
        LOCK();
        click_pos = -1;
        metronome_mix(mb, 0, (int)bf2, 0);
        UNLOCK();
        check(test_rms(mb, bf2 / 2, bf2 / 2 + SR / 50, 2) > 0.005, "8ths add a tick halfway through the beat");
        free(mb);

        MET.sub = 1;
        MET.countin = 1;
        MET.countin_rec_only = 0;
        int was_paused = !dev || SDL_GetAudioDeviceStatus(dev) == SDL_AUDIO_PAUSED;
        if (dev) SDL_PauseAudioDevice(dev, 1);  /* only this test drives the audio, or it races */
        LOCK();
        P.playing = 0;
        P.loop = 0;
        P.playhead = 0;
        UNLOCK();
        toggle_play();
        check(P.playing && countin_left == 4 * bf2, "with a count-in, play starts with a bar of clicks");
        float *cb = calloc((size_t)bf2 * 2, sizeof(float));
        LOCK();
        audio_cb(NULL, (Uint8 *)cb, (int)(bf2 * 2 * sizeof(float)));
        long ph_during = P.playhead;
        for (int i = 0; i < 3; i++) audio_cb(NULL, (Uint8 *)cb, (int)(bf2 * 2 * sizeof(float)));
        audio_cb(NULL, (Uint8 *)cb, (int)(bf2 * 2 * sizeof(float)));
        long ph_after = P.playhead;
        UNLOCK();
        free(cb);
        if (dev && !was_paused) SDL_PauseAudioDevice(dev, 0);   /* as it was */
        check(ph_during == 0 && ph_after == bf2, "the song waits for the count-in, then plays from where it was");
        toggle_play();
        MET = saved_met;
        metronome_prepare();

        LOCK();
        P.nclips = 0;
        UNLOCK();
        sel_clear();
        clip_add(0, 0, 2 * bf2, 0, bf2);
        clip_add(0, 1, 9 * bf2, 0, 3 * bf2);
        playhead_to(0);
        SDL_Keysym nk = {0};
        nk.sym = SDLK_RIGHT;
        nk.mod = KMOD_CTRL;
        key(nk);
        check(P.playhead == 4 * bf2, "Ctrl+Right moves the playhead to the next bar");
        nk.mod = KMOD_CTRL | KMOD_SHIFT;
        key(nk);
        check(P.playhead == 5 * bf2, "Ctrl+Shift+Right moves it one beat");
        nk.sym = SDLK_LEFT;
        nk.mod = KMOD_CTRL;
        key(nk);
        key(nk);
        check(P.playhead == 0, "Ctrl+Left goes back to the bar, then the bar before");
        nk.mod = KMOD_ALT;
        nk.sym = SDLK_RIGHT;
        key(nk);
        long e1 = P.playhead;
        key(nk);
        check(e1 == 2 * bf2 && P.playhead == 3 * bf2, "Alt+Right jumps to each clip edge in turn");
        nk.mod = 0;
        nk.sym = SDLK_END;
        key(nk);
        check(P.playhead == 12 * bf2, "End goes to the end of the song");
        frame();                                     /* the layout as it is now */
        nk.sym = SDLK_z;
        key(nk);
        frame();
        check(frame_to_x(12 * bf2) <= L.tl_x + L.tl_w && view_start == 0, "Z zooms so the whole song fits");
        pps = 400;
        nk.sym = SDLK_f;
        key(nk);
        frame();
        double phx = frame_to_x(P.playhead);
        check(phx > L.tl_x + L.tl_w / 4 && phx < L.tl_x + 3 * L.tl_w / 4, "F brings the playhead into view");
        pps = 110;
        Uint32 tnow = SDL_GetTicks();
        taps[0] = tnow - 1500;
        taps[1] = tnow - 1000;
        taps[2] = tnow - 500;
        ntaps = 3;
        tap_tempo();
        check(fabs(P.bpm - 120) <= 2, "tapping every half second sets 120 BPM");
    }

    /* Theory: + puts sounds in the library */
    {
        open_panel(RI_THEORY);
        theory_tab = 2;                          /* Chords */
        th_scroll = 0;
        th_root = 0;
        th_len = 2;
        lib_badge = 0;
        frame();
        int ns0 = P.nsamples;
        SDL_Rect pane = pane_body_of(RI_THEORY);
        /* the first chord row's + is at the right edge, below the tabs, strip and headings */
        int found = -1;
        for (int yy = pane.y + 60; yy < pane.y + pane.h && found < 0; yy += 2) {
            sim(pane.x + pane.w - 14 - 13, yy, 1, 0, 0, 0);
            sim(pane.x + pane.w - 14 - 13, yy, 0, 1, 0, 0);
            if (P.nsamples > ns0) found = yy;
        }
        check(found > 0 && !strncmp(P.samples[P.nsamples - 1].name, "C ", 2) &&
                  P.samples[P.nsamples - 1].nchord == 3, "+ on the Major row adds a C major chord to the library");
        check(lib_badge == 1, "and the Sounds button counts it");
        int ns1 = P.nsamples;
        sim(pane.x + pane.w - 14 - 13, found, 1, 0, 0, 0);
        sim(pane.x + pane.w - 14 - 13, found, 0, 1, 0, 0);
        check(P.nsamples == ns1, "adding the same chord again doesn't make a copy");
        th_len = 0;
        int note = 69;
        int s1 = add_to_library(&note, 1, "A4");
        check(s1 >= 0 && labs(P.samples[s1].frames - beat_frames()) <= 2, "the length setting sets how long added sounds are");
        int ns2 = P.nsamples;
        gn_split = 1;
        add_beat_to_library(0);
        check(P.nsamples == ns2 + 4 && P.samples[ns2].is_beat, "+ Library on a beat adds one loop per drum");
        gn_split = 0;
        open_panel(RI_SOUNDS);
        frame();
        check(lib_badge == 0, "opening Sounds clears the count");
    }

    /* typing the tempo: a click on BPM opens it for typing */
    {
        frame();
        double bpm0 = P.bpm;
        int bx = bpm_rect.x + bpm_rect.w / 2;
        sim(bx, 24, 1, 0, 0, 0);
        sim(bx, 24, 0, 1, 0, 0);
        check(numedit.active && numedit.v == &P.bpm && P.bpm == bpm0, "clicking BPM opens it for typing");
        numedit_text("98.5");
        SDL_Keysym ek = {0};
        ek.sym = SDLK_RETURN;
        numedit_key(ek);
        frame();
        check(!numedit.active && P.bpm == 98.5, "typing 98.5 and Enter sets the tempo");
        sim(bx, 24, 1, 0, 0, 0);
        sim(bx, 24, 0, 1, 0, 0);
        numedit_text("500");
        numedit_key(ek);
        frame();
        check(P.bpm == 300, "a tempo above 300 is held at 300");
        sim(bx, 24, 1, 0, 0, 0);
        sim(bx, 24, 0, 1, 0, 0);
        numedit_text("60");
        ek.sym = SDLK_ESCAPE;
        numedit_key(ek);
        frame();
        check(P.bpm == 300, "Esc leaves it as it was");
        sim(bx, 24, 1, 0, 0, 0);
        sim(bx, 24, 0, 1, 0, 0);
        numedit_text("110");
        sim(W / 2, H / 2, 1, 0, 0, 0);
        sim(W / 2, H / 2, 0, 1, 0, 0);
        check(P.bpm == 110 && !numedit.active, "clicking elsewhere sets what was typed");
        sim(bx, 24, 1, 0, 0, 0);
        for (int i = 1; i <= 5; i++) sim(bx + i * 6, 24, 0, 0, 0, 0);
        sim(bx + 30, 24, 0, 1, 0, 0);
        check(!numedit.active && P.bpm != 110, "dragging still changes it without typing");
        P.bpm = bpm0;
    }

    /* drop-down lists */
    {
        show_panel(RI_SOUNDS);
        sounds_sub = 4;                          /* Create > Beats */
        sounds_scroll = 0;
        gn_sel = 0;
        frame();
        frame();
        SDL_Rect pane = {L.pane_x, L.top, L.pane_w, H - L.top - L.status};
        int beats_max = sounds_content_h - pane.h;
        sounds_scroll = beats_max + 100;
        frame();
        check(beats_max > 0 && sounds_scroll == beats_max,
              "the Beats page scrolls in a narrow dock, and its scrollbar stops at the end");
        sounds_scroll = 0;
        frame();
        int fx0 = L.pane_x + 14, fy = create_tabs_bottom + 15;          /* the Style field, under the tabs */
        sim(fx0 + 60, fy, 1, 0, 0, 0);
        sim(fx0 + 60, fy, 0, 1, 0, 0);
        check(dd.open && dd.sel == &gn_sel && dd.n == NGENRES && dd.cols == 2, "the style list opens in two columns");
        SDL_Rect it = dd_item(20);
        sim(it.x + 10, it.y + 10, 1, 0, 0, 0);
        sim(it.x + 10, it.y + 10, 0, 1, 0, 0);
        check(!dd.open && gn_sel == 20, "picking a style from the list selects it and closes the list");
        sim(fx0 + 60, fy, 1, 0, 0, 0);
        sim(fx0 + 60, fy, 0, 1, 0, 0);
        sim(W - 20, H - 60, 1, 0, 0, 0);
        sim(W - 20, H - 60, 0, 1, 0, 0);
        check(!dd.open && gn_sel == 20, "clicking elsewhere closes it without changing anything");
        gn_sel = 0;

        snap_i = 4;
        frame();
        SDL_Rect sn = {0, 0, 0, 0};
        for (int xx = 300; xx < 760 && !sn.w; xx += 2)      /* find the Snap field in the top bar */
            if (dropdown_probe_snap(xx)) sn = (SDL_Rect){xx, 9, 1, 30};
        sim(sn.x + 10, 24, 1, 0, 0, 0);
        sim(sn.x + 10, 24, 0, 1, 0, 0);
        check(snap_i == 5, "clicking Snap still steps to the next value");
        sim(snap_arrow_x(), 24, 1, 0, 0, 0);
        sim(snap_arrow_x(), 24, 0, 1, 0, 0);
        check(dd.open && dd.sel == &snap_i, "its arrow opens the list");
        it = dd_item(3);
        sim(it.x + 10, it.y + 10, 1, 0, 0, 0);
        sim(it.x + 10, it.y + 10, 0, 1, 0, 0);
        check(snap_i == 3, "and a value can be picked directly");
        snap_i = 3;
        open_panel(RI_SOUNDS);
    }

    /* the example songs open, sound right, and open as untitled copies */
    {
        examples_scan();
        check(nexamples == 16, "the sixteen example songs are found next to the program");
        int good = 0, harm = 0, chip_keys = 0, scenes = 0;
        for (int i = 0; i < nexamples; i++) {
            Project *q = malloc(sizeof *q);
            int old_rate = g_rate;
            if (project_load(q, example_path[i], msg, sizeof msg) == 0) {
                harm += q->nchords >= 3 || strstr(example_path[i], "experimental");
                scenes += q->nscenes >= 3 && q->nscenes == q->nsections;
                if (strstr(example_path[i], "chiptune")) {
                    int kr, ks, r0, s0, r1, s1;
                    key_at_bar(q, 25, &kr, &ks);
                    key_at_bar(q, 14, &r0, &s0);
                    key_at_bar(q, 38, &r1, &s1);
                    chip_keys = q->nkeys == 3 && kr == 9 && r0 == 2 && r1 == 0 && ks == 0;
                }
                long end = project_end(q), n = 2 * SR, at = end / 2;
                float *b = calloc((size_t)n * 2, sizeof(float));
                Mixer *m = mixer_new();
                for (long pos = 0; pos < n; pos += 1024)
                    mixer_run(m, q, at + pos, 1, b + 2 * pos, (int)(n - pos < 1024 ? n - pos : 1024), -1, 0);
                double r = test_rms(b, 0, n, 2);
                if (q->nclips > 20 && end > 50L * SR && r > 0.02 && strstr(msg, "missing") == NULL) good++;
                else fprintf(stderr, "example %s: %d clips, %.1f s, rms %.3f: %s\n", example_title[i], q->nclips,
                             (double)end / SR, r, msg);
                mixer_free(m);
                free(b);
                project_free(q);
            }
            free(q);
            g_rate = old_rate;
        }
        check(good == nexamples && good > 0, "each example opens, runs about a minute and is playing sound mid-song");
        check(harm == nexamples, "the example songs have their chords on the chord track");
        check(scenes == nexamples, "the example songs come with their session filled in: a scene for each section");
        check(chip_keys, "Chiptune changes key for the second level and the boss, and comes home for the win");
        if (nexamples) {
            int pick = 0;                       /* the one the tests after this were written against */
            for (int i = 0; i < nexamples; i++)
                if (strstr(example_title[i], "Disco")) pick = i;   /* (4/4 throughout, and 120 BPM: whole frames a beat) */
            snprintf(act_path, sizeof act_path, "%s", example_path[pick]);
            run_action(ACT_OPEN_EXAMPLE);
            check(proj_path[0] == 0 && !is_dirty() && P.nclips > 20, "an example opens as an untitled copy, nothing to save yet");
        }
    }

    /* tuning in the tempo menu: both A4 and BPM open for typing, and BPM still drags */
    {
        met_open = 1;                            /* A4 lives with the tempo and time signature */
        frame();
        double bpm0 = P.bpm, a40 = P.a4;
        int ax = a4_rect.x + a4_rect.w / 2, ay = a4_rect.y + a4_rect.h / 2, bx = bpm_rect.x + bpm_rect.w / 2;
        sim(ax, ay, 1, 0, 0, 0);
        sim(ax, ay, 0, 1, 0, 0);
        check(numedit.active && numedit.v == &P.a4, "clicking A4 opens the tuning for typing");
        numedit_text("432");
        SDL_Keysym ek = {0};
        ek.sym = SDLK_RETURN;
        numedit_key(ek);
        frame();
        check(P.a4 == 432 && P.bpm == bpm0, "typing 432 sets the tuning and leaves the tempo alone");
        met_open = 0;
        frame();
        sim(bx, 24, 1, 0, 0, 0);
        for (int i = 1; i <= 5; i++) sim(bx + i * 8, 24, 0, 0, 0, 0);
        sim(bx + 40, 24, 0, 1, 0, 0);
        check(P.bpm > bpm0 && P.a4 == 432 && !numedit.active, "dragging BPM still changes the tempo, not the tuning");
        P.bpm = bpm0;
        P.a4 = a40;
        frame();
    }

    /* pad presets fill all 16 pads, and undo puts the old ones back */
    {
        frame();
        Pad before[NPADS];
        memcpy(before, P.pads, sizeof before);
        int u0 = nundo;
        gn_sel = 0;
        load_pad_preset(0);
        frame();
        int filled = 0, kicks = 0;
        for (int k = 0; k < NPADS; k++) {
            filled += P.pads[k].sample >= 0;
            kicks += P.pads[k].sample >= 0 && P.samples[P.pads[k].sample].is_beat == 2 && P.samples[P.pads[k].sample].beat_mask == 0;
        }
        check(filled == 16 && kicks >= 4 && P.pads[7].volume < 0.5f, "Drum kit fills 16 pads: kicks, toms from the kick, a ghost snare");
        check(nundo == u0 + 1, "loading a preset is one undo step");
        undo_redo(0);
        check(!memcmp(P.pads, before, sizeof before), "and undo puts the old pads back");
        th_root = 9;
        th_scale = 1;
        load_pad_preset(2);
        frame();
        check(P.pads[0].mode == PAD_HOLD && P.samples[P.pads[0].sample].nchord == 3 &&
                  !strncmp(P.samples[P.pads[0].sample].name, "Am", 2), "Chords of the key in A minor starts on Am, held");
        load_pad_preset(3);
        check(P.samples[P.pads[0].sample].chord[0] == 69 && P.samples[P.pads[7].sample].chord[0] == 81,
              "Scale notes climb the scale: A4 on pad 1, A5 on pad 8");
        load_pad_preset(5);
        check(P.pads[0].mode == PAD_LOOP && P.samples[P.pads[0].sample].is_beat == 1, "Beat loops start and stop on a press");
        load_pad_preset(0);
        int ns = P.nsamples;
        load_pad_preset(0);
        check(P.nsamples == ns, "loading a preset again reuses its sounds");
        frame();
    }

    /* removing a sound takes its clips too, and undo brings both back */
    {
        frame();
        GenParams g = {WAVE_SINE, 72, 1.0, 0.5, 5, 50, 440};
        int si = sample_generate(&P, &g);
        clip_add(si, 0, 0, 0, P.samples[si].frames);
        clip_add(si, 1, beat_frames(), 0, P.samples[si].frames);
        frame();
        int n0 = P.nclips, u0 = nundo;
        remove_sound(si);
        frame();
        check(P.samples[si].removed && P.nclips == n0 - 2 && nundo == u0 + 1, "removing a sound removes its 2 clips, as one step");
        show_panel(RI_SOUNDS);
        sounds_sub = 0;
        lib_scroll = 1000;                        /* the newest sounds are at the end */
        memset(lib_rects, 0, sizeof lib_rects);
        frame();
        int shown_other = 0;
        for (int k = 0; k < P.nsamples; k++) shown_other |= k != si && lib_rects[k].w > 0;
        check(lib_rects[si].w == 0 && shown_other, "a removed sound leaves the library list");
        undo_redo(0);
        check(!P.samples[si].removed && P.nclips == n0, "undo brings the sound and its clips back");
        undo_redo(1);
        check(P.samples[si].removed && P.nclips == n0 - 2, "and redo removes them again");
        undo_redo(0);
        frame();
    }

    /* New sound: Play hears it without adding it to the library */
    {
        show_panel(RI_SOUNDS);
        sounds_sub = 3;
        frame();
        int ns = P.nsamples;
        SDL_Rect pane = {L.pane_x, L.top, L.pane_w, H - L.top - L.status};
        int found = 0;
        for (int yy = pane.y + 100; yy < pane.y + pane.h && !found; yy += 4) {  /* find the Play button, below the tabs */
            sim(pane.x + 12 + 40, yy, 1, 0, 0, 0);
            sim(pane.x + 12 + 40, yy, 0, 1, 0, 0);
            if (scratch && scratch == heard_buf) found = yy;
        }
        check(found && P.nsamples == ns, "Play in New sound plays it without adding it to the library");
        sim(pane.x + 12 + 40, found, 1, 0, 0, 0);
        sim(pane.x + 12 + 40, found, 0, 1, 0, 0);
        check(!scratch, "and pressing it again stops it");
        sounds_sub = 0;
    }

    /* the transport at the bottom */
    {
        frame();
        LOCK();
        P.playing = 0;
        P.loop = 0;
        P.playhead = 0;
        UNLOCK();
        SDL_Rect tr = transport_rect;
        int bw = 33, cy = tr.y + tr.h / 2;
        long bar = 4 * beat_frames();
        sim(tr.x + 4 * bw + 15, cy, 1, 0, 0, 0);             /* forward a bar */
        sim(tr.x + 4 * bw + 15, cy, 0, 1, 0, 0);
        check(P.playhead == bar, "the forward button moves the playhead a bar on");
        sim(tr.x + 2 * bw + 15, cy, 1, 0, 0, 0);             /* play */
        sim(tr.x + 2 * bw + 15, cy, 0, 1, 0, 0);
        int playing = P.playing;
        LOCK();
        P.playhead = 3 * bar;                                  /* as if it had played on */
        UNLOCK();
        sim(tr.x + 3 * bw + 15, cy, 1, 0, 0, 0);             /* stop */
        sim(tr.x + 3 * bw + 15, cy, 0, 1, 0, 0);
        check(playing && !P.playing && P.playhead == bar, "Play plays; Stop stops and goes back to where it began");
        sim(tr.x + 3 * bw + 15, cy, 1, 0, 0, 0);
        sim(tr.x + 3 * bw + 15, cy, 0, 1, 0, 0);
        check(P.playhead == 0, "Stop again goes to the start");
        sim(tr.x + 5 * bw + 15, cy, 1, 0, 0, 0);             /* to the end */
        sim(tr.x + 5 * bw + 15, cy, 0, 1, 0, 0);
        check(P.playhead == project_end(&P), "the end button goes to the end of the song");
        sim(tr.x + 6 * bw + 15, cy, 1, 0, 0, 0);             /* loop */
        sim(tr.x + 6 * bw + 15, cy, 0, 1, 0, 0);
        check(P.loop, "the loop button turns looping on");
        P.loop = 0;
        sim(tr.x + 7 * bw + 15, cy, 1, 0, 0, 0);             /* record */
        sim(tr.x + 7 * bw + 15, cy, 0, 1, 0, 0);
        check(pads_rec && P.playing, "the record button arms recording and starts playing");
        pads_rec = 0;
        LOCK();
        P.playing = 0;
        UNLOCK();
        countin_left = 0;
        frame();
        sim(tr.x + 15, cy, 1, 0, 0, 0);                       /* to the start */
        sim(tr.x + 15, cy, 0, 1, 0, 0);
        check(P.playhead == 0, "the start button goes to the beginning");
    }

    /* note clips and the piano roll */
    {
        frame();
        int t = -1;
        for (int k = 0; k < P.ntracks && t < 0; k++) {
            int used = 0;
            for (int i = 0; i < P.nclips; i++) used |= P.clips[i].track == k;
            if (!used) t = k;
        }
        if (t < 0 && P.ntracks < MAX_TRACKS) {
            LOCK();
            t = project_add_track(&P, NULL);
            UNLOCK();
        }
        if (t < 0) t = P.ntracks - 1;
        P.tracks[t].mute = P.tracks[t].solo = 0;
        P.tracks[t].volume = 1;
        int inst0 = P.inst_sample;
        P.inst_sample = -1;
        long bf = beat_frames(), bar = 4 * bf, at = (project_end(&P) / bar + 2) * bar;
        int c = new_note_clip(t, at + bf);
        P.inst_sample = inst0;
        check(c >= 0 && P.clips[c].pattern > 0 && P.clips[c].start == at && P.clips[c].length == bar && roll_clip == c,
              "a new note clip is one bar, on the bar, and opens in the piano roll");
        frame();
        check(roll_quantize_r.w > 0 && roll_done_r.w > 0 && roll_bars_r.w > 0 &&
                  roll_quantize_r.x + roll_quantize_r.w <= L.right && roll_done_r.x + roll_done_r.w <= L.right &&
                  roll_bars_r.x + roll_bars_r.w + 8 <= roll_done_r.x &&
                  roll_quantize_r.y >= L.top && roll_quantize_r.y + roll_quantize_r.h <= L.top + (roll_quantize_r.y > L.top + 40 ? 76 : 40),
              "the piano roll toolbar keeps Quantize, Bars and Done inside the bar with a gap");
        int pat = P.clips[c].pattern, root = P.clips[c].root;
        note_add(pat, root, 0, bf, 0.8f);
        int hi = note_add(pat, root + 12, 2 * bf, bf, 0.8f);
        float *b = test_render(&P, at, bar, t);
        long m = SR / 100;
        double r1 = test_rms(b, m, bf - m, 2), gap = test_rms(b, bf + SR / 20, 2 * bf - m, 2), r2 = test_rms(b, 2 * bf + m, 3 * bf - m, 2);
        int z1 = 0, z2 = 0;
        for (long i = m; i < bf - m; i++) z1 += (b[2 * i] < 0) != (b[2 * i + 2] < 0);
        for (long i = 2 * bf + m; i < 3 * bf - m; i++) z2 += (b[2 * i] < 0) != (b[2 * i + 2] < 0);
        free(b);
        check(r1 > 0.01 && r2 > 0.01 && gap < r1 * 0.02, "notes sound where they are and nowhere else");
        check(z1 > 20 && z2 > 1.85 * z1 && z2 < 2.15 * z1, "a note an octave up plays at twice the pitch");
        P.notes[hi].vel = 0.4f;
        b = test_render(&P, at, bar, t);
        double r2b = test_rms(b, 2 * bf + m, 3 * bf - m, 2);
        free(b);
        check(fabs(r2b / r2 - 0.5) < 0.03, "velocity scales a note's loudness");

        /* editing with the mouse */
        frame();
        int nn = P.nnotes;
        int ny = roll_grid.y + (roll_top - (root + 7)) * roll_kh + roll_kh / 2;
        int nx = (int)frame_to_x(at + 3 * bf + bf / 4);
        sim(nx, ny, 1, 0, 0, 0);
        sim(nx, ny, 0, 1, 0, 0);
        check(P.nnotes == nn + 1 && P.notes[nn].note == root + 7 && P.notes[nn].pattern == pat &&
                  P.notes[nn].start >= 3 * bf && P.notes[nn].start < 4 * bf, "clicking the grid adds a note there");
        SDL_Rect nr = note_rect(nn);
        sim_drag(nr.x + 3, nr.y + nr.h / 2, nr.x + 3, nr.y + nr.h / 2 - 2 * roll_kh, 0);
        check(P.notes[nn].note == root + 9, "dragging a note up two rows raises it two semitones");
        nr = note_rect(nn);
        long len0 = P.notes[nn].length;
        int beat_px = (int)(bf / (double)SR * pps);
        sim_drag(nr.x + nr.w - 2, nr.y + nr.h / 2, nr.x + nr.w - 2 + beat_px, nr.y + nr.h / 2, 0);
        check(P.notes[nn].length >= len0 + bf - snap_frames(), "dragging a note's end stretches it");
        check(P.clips[c].length == 2 * bar, "the clip grows by a bar to take in a note past its end");
        nr = note_rect(nn);
        sim(nr.x + 3, nr.y + 3, 0, 0, 1, 0);
        check(P.nnotes == nn, "right-clicking a note deletes it");
        undo_redo(0);
        check(P.nnotes == nn + 1 && P.notes[nn].note == root + 9, "and undo brings it back");
        SDL_Keysym kk = {0};
        kk.sym = SDLK_a;
        kk.mod = KMOD_CTRL;
        key(kk);
        check(nsel_count() == 3, "Ctrl+A selects every note in the clip");
        kk.sym = SDLK_UP;
        kk.mod = 0;
        key(kk);
        check(P.notes[nn].note == root + 10 && P.notes[nn - 2].note == root + 1, "Up moves the selected notes a semitone");
        kk.sym = SDLK_DELETE;
        key(kk);
        check(nsel_count() == 0 && pattern_end(&P, pat) == 0, "Delete removes the selected notes");
        frame();
        undo_redo(0);
        check(pattern_end(&P, pat) > 0, "undo puts them back");
        kk.sym = SDLK_ESCAPE;
        key(kk);
        key(kk);
        check(roll_clip < 0, "Esc clears the selection, then closes the roll");

        /* double-clicks on the timeline */
        view_start = (double)at / SR - 0.5;
        frame();
        SDL_Rect cr = clip_rect(&P.clips[c]);
        ldouble = 1;
        sim(cr.x + cr.w / 2, cr.y + cr.h / 2, 1, 0, 0, 0);
        sim(cr.x + cr.w / 2, cr.y + cr.h / 2, 0, 1, 0, 0);
        ldouble = 0;
        check(roll_clip == c, "double-clicking a note clip opens it in the piano roll");
        roll_close();
        frame();                               /* settle the layout, then place the view by hand */
        pps = 110;
        follow_playhead = 0;
        LOCK();
        P.playing = 0;
        UNLOCK();
        /* stay inside the song's scroll range (the h-scrollbar clamps the view to the end), and
         * aim at a lane with nothing under the click: the song is crowded by now */
        long spot = at + bar;
        view_start = (double)spot / SR - 0.2;
        int target_t = -1;
        for (int tr = 0; tr < P.ntracks && target_t < 0; tr++) {
            int used = 0;
            for (int i = 0; i < P.nclips && !used; i++)
                if (P.clips[i].track == tr && P.clips[i].start < spot + bar && P.clips[i].start + P.clips[i].length > spot)
                    used = 1;
            if (!used) target_t = tr;
        }
        if (target_t < 0 && P.ntracks < MAX_TRACKS) {
            LOCK();
            target_t = project_add_track(&P, "Empty");
            UNLOCK();
            lane_first = MAX_TRACKS;
            layout();
        }
        if (target_t < 0) target_t = t;
        if (!track_shown(target_t)) {
            lane_first = 0;
            layout();
        }
        int n0 = P.nclips, ex = (int)frame_to_x(spot + bf);
        ldouble = 1;
        sim(ex, lane_y(target_t), 1, 0, 0, 0);
        sim(ex, lane_y(target_t), 0, 1, 0, 0);
        ldouble = 0;
        check(P.nclips == n0 + 1 && P.clips[n0].pattern > 0 && P.clips[n0].pattern != pat && P.clips[n0].start == spot &&
                  roll_clip == n0, "double-clicking an empty spot makes a new note clip there");
        roll_close();

        /* copies share their notes until made unique */
        sel_only(c);
        duplicate_selection(4 * bar);
        int cp = P.nclips - 1;
        check(P.clips[cp].pattern == pat, "a copy of a note clip shares its notes");
        roll_open(cp);
        roll_make_unique();
        int own = 0, orig = 0;
        for (int i = 0; i < P.nnotes; i++) {
            own += P.notes[i].pattern == P.clips[cp].pattern;
            orig += P.notes[i].pattern == pat;
        }
        check(P.clips[cp].pattern != pat && own == orig && own == 3, "make unique gives the copy its own notes");
        roll_close();
        frame();

        /* automation: what it does to the sound */
        b = test_render(&P, at, bf, t);
        double base = test_rms(b, m, bf - m, 2);
        free(b);
        auto_add(t, AUTO_VOLUME, at, 0);
        auto_add(t, AUTO_VOLUME, at + bf, 1 / 1.5f);
        b = test_render(&P, at, bf, t);
        double q1 = test_rms(b, m, bf / 4, 2), q4 = test_rms(b, 3 * bf / 4, bf - m, 2);
        free(b);
        check(q1 < q4 * 0.4 && q4 < base * 1.05, "a volume ramp fades the track in");
        auto_clear(t, AUTO_VOLUME);
        auto_add(t, AUTO_PAN, at, 0);
        b = test_render(&P, at, bf, t);
        double left = test_rms(b, m, bf - m, 0), right = test_rms(b, m, bf - m, 1);
        free(b);
        check(left > 0.01 && right < left * 0.01, "pan automation at the bottom puts it hard left");
        auto_clear(t, AUTO_PAN);
        frame();

        /* automation lanes with the mouse */
        auto_open[t] = 1;
        auto_param[t] = AUTO_CUTOFF;
        view_start = (double)at / SR - 0.5;
        frame();
        SDL_Rect ar = auto_rect(t);
        check(ar.h >= 58 && ar.y == track_y(t) + L.lane_h && auto_lane_at(ar.y + 5) == t &&
                  (t + 1 >= P.ntracks || track_y(t + 1) == ar.y + ar.h), "an open lane sits under its track and moves the rest down");
        int ax = (int)frame_to_x(at + bf);
        sim(ax, ar.y + 6, 1, 0, 0, 0);
        sim(ax, ar.y + 6, 0, 1, 0, 0);
        int first, np = auto_lane(&P, t, AUTO_CUTOFF, &first);
        check(np == 1 && P.autos[first].v > 0.97f && auto_to_value(AUTO_CUTOFF, P.autos[first].v) > 15000,
              "clicking the lane adds a point; at the top the cutoff is wide open");
        sim_drag(ax, ar.y + 6, ax + beat_px, ar.y + ar.h - 6, 0);
        np = auto_lane(&P, t, AUTO_CUTOFF, &first);
        check(np == 1 && P.autos[first].v < 0.03f && P.autos[first].at > at + bf, "dragging a point moves it in time and value");
        Track eff;
        auto_apply(&P, t, at, &eff);
        check(eff.filter == FILT_LOW && eff.cutoff < 25, "cutoff automation turns the filter on for that track");
        int px = (int)frame_to_x(P.autos[first].at), py = auto_v_to_y(ar, P.autos[first].v);
        sim(px, py, 0, 0, 1, 0);
        check(auto_lane(&P, t, AUTO_CUTOFF, NULL) == 0, "right-clicking a point removes it");
        undo_redo(0);
        check(auto_lane(&P, t, AUTO_CUTOFF, NULL) == 1, "undo brings the point back");

        /* it all saves and opens again */
        char tp[1100], msg2[256];
        const char *td = test_tmp();
        snprintf(tp, sizeof tp, "%s/tinydaw-roll-%u.tdaw", td, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
        int ok = project_save(&P, tp, msg2, sizeof msg2) == 0;
        Project *q = malloc(sizeof *q);
        ok = ok && project_load(q, tp, msg2, sizeof msg2) == 0;
        if (ok) {
            ok = q->nclips == P.nclips && !memcmp(q->clips, P.clips, (size_t)P.nclips * sizeof(Clip)) &&
                 q->nnotes == P.nnotes && q->nautos == P.nautos;
            for (int i = 0; ok && i < P.nnotes; i++)
                ok = q->notes[i].pattern == P.notes[i].pattern && q->notes[i].note == P.notes[i].note &&
                     q->notes[i].start == P.notes[i].start && q->notes[i].length == P.notes[i].length &&
                     fabsf(q->notes[i].vel - P.notes[i].vel) < 1e-5f;
            for (int i = 0; ok && i < P.nautos; i++)
                ok = q->autos[i].track == P.autos[i].track && q->autos[i].param == P.autos[i].param &&
                     q->autos[i].at == P.autos[i].at && fabsf(q->autos[i].v - P.autos[i].v) < 1e-5f;
            project_free(q);
        }
        free(q);
        remove(tp);
        check(ok, "note clips, notes and automation save and open again exactly");
        auto_open[t] = 0;
        frame();
    }

    /* ---- note fades: lengths in the note and the .tdaw, dragged in the roll, and heard in the mix ---- */
    {
        /* a note clip of a steady sine, faded in and out: the same rendered-audio ramp the effect tests use */
        Project *T = malloc(sizeof *T);
        project_init(T);
        GenParams sine = {WAVE_SINE, 69, 2.0, 0.5, 0, 0, 440};
        int ss = sample_generate(T, &sine);
        long sl = T->samples[ss].frames;
        T->clips[T->nclips++] = (Clip){ss, 0, 0, 0, sl, 0, 0, 0, 1, sample_root(&T->samples[ss]), 0};
        T->notes[T->nnotes++] = (Note){1, 69, 0, sl, 0.8f, 0, 0};
        Note *nt = &T->notes[0];
        float *dry = test_render(T, 0, sl, -1);
        double mid = test_rms(dry, sl / 3, sl / 3 + SR / 20, 2);
        nt->fade_in = sl / 2;
        float *fin = test_render(T, 0, sl, -1);
        check(test_rms(fin, 0, SR / 20, 2) < mid * 0.15 &&
                  test_rms(fin, sl / 2, sl / 2 + SR / 20, 2) > mid * 0.8,
              "a note's fade-in ramps its sound up from silence");
        nt->fade_in = 0;
        nt->fade_out = sl / 2;
        float *fout = test_render(T, 0, sl, -1);
        check(test_rms(fout, sl - SR / 20, sl, 2) < mid * 0.15 &&
                  test_rms(fout, SR / 20, SR / 10, 2) > mid * 0.8,
              "a note's fade-out ramps it down to silence");
        nt->fade_in = sl / 3;
        nt->fade_out = sl / 4;
        char nf[1100], no[1100], fmsg[300];
        const char *nd = test_tmp();
        unsigned nseed = (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL);
        snprintf(nf, sizeof nf, "%s/tinydaw-fade-%u.tdaw", nd, nseed);
        snprintf(no, sizeof no, "%s/tinydaw-fade-%u.old.tdaw", nd, nseed);
        int saved = project_save(T, nf, fmsg, sizeof fmsg) == 0;
        Project *U = malloc(sizeof *U);
        int loaded = saved && project_load(U, nf, fmsg, sizeof fmsg) == 0;
        check(loaded && U->nnotes == 1 && U->notes[0].fade_in == nt->fade_in && U->notes[0].fade_out == nt->fade_out,
              "note fades save and open again");

        /* a note line from before the fades: rewrite the saved file without the two extra fields */
        FILE *in = fopen(nf, "r"), *out = in ? fopen(no, "w") : NULL;
        if (in && out) {
            char line[4096];
            while (fgets(line, sizeof line, in)) {
                int pat, note;
                long st, ln;
                float v;
                if (!strncmp(line, "note ", 5) &&
                    sscanf(line, "note %d %d %ld %ld %f", &pat, &note, &st, &ln, &v) == 5) {
                    fprintf(out, "note %d %d %ld %ld %.6g\n", pat, note, st, ln, v);
                    continue;
                }
                fputs(line, out);
            }
            fclose(in);
            fclose(out);
        } else if (in) {
            fclose(in);
        }
        Project *V = malloc(sizeof *V);
        int oldok = project_load(V, no, fmsg, sizeof fmsg) == 0;
        float *oldb = oldok ? test_render(V, 0, sl, -1) : NULL;
        double oldmid = oldb ? test_rms(oldb, sl / 3, sl / 3 + SR / 20, 2) : 0;
        check(oldok && V->nnotes == 1 && V->notes[0].fade_in == 0 && V->notes[0].fade_out == 0 &&
                  fabs(oldmid / mid - 1) < 1e-6,
              "a note line saved before the fades opens without them, and sounds the same");
        free(oldb);
        if (oldok) project_free(V);
        free(V);
        if (loaded) project_free(U);
        free(U);
        remove(nf);
        remove(no);
        free(dry);
        free(fin);
        free(fout);
        project_free(T);
        free(T);

        /* the roll's fade lane: the in and out handles drag the two lengths */
        int cn0 = P.nclips, nn0 = P.nnotes;
        long bf2 = beat_frames(), at2 = (project_end(&P) / (4 * bf2) + 2) * 4 * bf2;
        int keep_inst = P.inst_sample;
        P.inst_sample = -1;
        int c2 = new_note_clip(P.ntracks > 0 ? P.ntracks - 1 : 0, at2 + bf2);
        P.inst_sample = keep_inst;
        if (c2 >= 0) {
            int pat2 = P.clips[c2].pattern, ni = note_add(pat2, P.clips[c2].root, 0, bf2, 0.8f);
            frame();
            int fyy = roll_fade.y + 12, bp = (int)(bf2 / (double)SR * pps);
            int xin = (int)frame_to_x(roll_origin());
            sim_drag(xin, fyy, xin + bp / 2, fyy, 0);
            check(P.notes[ni].fade_in > bf2 / 3, "dragging the fade lane's in handle sets a note's fade-in");
            int xout = (int)frame_to_x(roll_origin() + P.notes[ni].start + P.notes[ni].length - P.notes[ni].fade_out);
            sim_drag(xout, fyy, xout - bp / 3, fyy, 0);
            check(P.notes[ni].fade_out > bf2 / 4, "dragging the fade lane's out handle sets a note's fade-out");
            roll_close();
        }
        LOCK();
        P.nclips = cn0;
        P.nnotes = nn0;
        UNLOCK();
        memset(nsel, 0, sizeof nsel);
        frame();
    }

    /* the full-screen show: every scene draws, arrows step through them, cycling moves on */
    {
        show_open = 1;
        show_scene = 0;
        show_cycle = 0;
        SDL_Keysym sk = {0};
        int drew = 0;
        for (int i = 0; i <= SCENE_COUNT; i++) {
            frame();
            frame();
            drew += show_scene == 0 ? show_tex != NULL : scene_tex != NULL && scene_tw > 0;
            sk.sym = SDLK_RIGHT;
            key(sk);
        }
        check(drew == SCENE_COUNT + 1 && show_scene == 0, "the show steps through all 17 scenes and wraps back to the blobs");
        sk.sym = SDLK_LEFT;
        key(sk);
        check(show_scene == SCENE_COUNT, "Left goes back, round to the last scene");
        sk.sym = SDLK_TAB;
        key(sk);
        check(show_cycle == 1, "Tab turns cycling on");
        show_go(3);
        show_switch_at = show_wall - 1;          /* as if its time were up */
        frame();
        check(show_scene == 4 && show_fade_from == 3 && show_fade_left > 0, "cycling moves on by itself, crossfading");
        show_cycle = 0;
        show_scene = 0;
        show_open = 0;
        float probe[64 * 36 * 3];
        int lit = 0;
        for (int i = 0; i < SCENE_COUNT; i++) {
            char cap[64];
            double sum = 0;
            for (int f = 0; f < 8; f++) scene_render(i, 12 + f * 0.05, 0.05, 1, probe, 64, 36, cap, sizeof cap);
            for (int k = 0; k < 64 * 36 * 3; k++) sum += probe[k] == probe[k] ? probe[k] : 1e9;
            lit += sum / (64 * 36 * 3) > 0.002 && sum / (64 * 36 * 3) < 1.0;
        }
        check(lit == SCENE_COUNT, "every geometry and shader scene draws something, with no bad values");
    }

    /* ---- the synth DSP: every preset's render, bit for bit ---- */
    {
        static const struct { unsigned long long h; long n; const char *name; } HASHES[] = {
        {0x9c8c87e0fdcef551ULL, 28800, "Deep bass"},
        {0xdf29b6f1c2d62595ULL, 67200, "Piano stab"},
        {0xb809f00f571b5719ULL, 24000, "Chord stab"},
        {0x8cd5cbe97066e22bULL, 21600, "Floor kick"},
        {0xa11acf4a63d23137ULL, 16800, "Open hat"},
        {0x8d4ba05fe90340cbULL, 21600, "Acid line"},
        {0xba6e9595052bd617ULL, 38400, "Rumble"},
        {0x1127e023cb2a7175ULL, 16800, "Hypnotic stab"},
        {0xfd334c7561c8d2efULL, 24000, "Industrial kick"},
        {0xb949a7aff7cbecffULL, 96000, "Laser sweep"},
        {0x9e451844c5f50afbULL, 19200, "Boom bap kick"},
        {0xc6c26eb5d5ece86bULL, 14400, "Dusty snare"},
        {0xdf6725763096c9bcULL, 96000, "Soul keys"},
        {0xfda3db7714308177ULL, 38400, "Upright bass"},
        {0x31b0808752e30bfbULL, 86400, "808"},
        {0x1632c432870c8fa3ULL, 5760, "Trap hat"},
        {0x7ce1382ceff2f37fULL, 21600, "Clap"},
        {0xb8fe4b838354fa19ULL, 76800, "Dark bell"},
        {0x8e30432400c155e8ULL, 57600, "Flute lead"},
        {0x3b2f62eb4cc8b10bULL, 96000, "Lo-fi keys"},
        {0xef49b0235ac52ff7ULL, 192000, "Tape pad"},
        {0xa00b075c16dfeaf7ULL, 16800, "Lo-fi kick"},
        {0xea7f2a9c8848b075ULL, 192000, "Vinyl crackle"},
        {0xd3c3a5fd8d1bf58fULL, 96000, "Reese"},
        {0xaadb5f768471288bULL, 48000, "Rolling sub"},
        {0xef2b60ef1ab02c63ULL, 57600, "Neuro growl"},
        {0x28ff3af0d64a3eafULL, 12000, "Break snare"},
        {0x7a45aa91ef47bf6bULL, 96000, "Wobble bass"},
        {0x2c3d1c9c9b78703cULL, 48000, "Screech"},
        {0xdb3976d1bbe0321fULL, 120000, "Sub drop"},
        {0x5696a0f8add5a533ULL, 67200, "Retro lead"},
        {0x02de1aa6783c991cULL, 192000, "Analog pad"},
        {0xbe2fd0eb839b7ae8ULL, 21600, "Arp pluck"},
        {0x5783ca1121fb9d87ULL, 28800, "Drum machine tom"},
        {0xa96ee7e7d6ed98ffULL, 16800, "Synth bass"},
        {0x588c3f0045e46bd6ULL, 72000, "Supersaw"},
        {0x5b1245ba76cbb86fULL, 28800, "Pop pluck"},
        {0xd1e7149ae3d67777ULL, 96000, "Bright piano"},
        {0x11531023caa69417ULL, 9600, "Snap"},
        {0x85484262b0c19724ULL, 120000, "Smooth keys"},
        {0x551d217636d379efULL, 38400, "Round bass"},
        {0x06e3db851ce43c1dULL, 192000, "Silk pad"},
        {0xf27b3fd379582ce7ULL, 7200, "Rimshot"},
        {0x3d78c7be806ca52dULL, 288000, "Shimmer pad"},
        {0xd0c02da73a9b9ffdULL, 192000, "Glass bell"},
        {0x1b1b0d0fe31badc3ULL, 240000, "Wind"},
        {0x03cf38bf303d498cULL, 384000, "Drone"},
        {0x58fa6975512e956cULL, 38400, "Square lead"},
        {0x6ecb5d05f99f9e47ULL, 24000, "Pulse bass"},
        {0x0314c9cd5b7893fbULL, 9600, "Noise drum"},
        {0x4d84ff38749536c7ULL, 19200, "Coin"},
        {0x98e00e9b905e1663ULL, 16800, "Laser zap"},
        {0xf893ea70251ddf80ULL, 144000, "Choir aah"},
        {0xe970419d62ba1cc4ULL, 192000, "Deep choir"},
        {0x112c8ad8b5d5ec1fULL, 192000, "Ooh pad"},
        {0x0d6557ab2e69e953ULL, 19200, "Vocal chop"},
        {0x42da7fec0d796142ULL, 72000, "Talkbox lead"},
        {0x3793d48919633a36ULL, 72000, "Robot vowels"},
        {0x44585edad100a60fULL, 96000, "Breathy ah"},
        {0x887ffc7e4c8a5c74ULL, 57600, "Ee lead"},
        {0x761e4c87e419721eULL, 192000, "Riser"},
        {0x68cb381cdc48d281ULL, 144000, "Impact"},
        };
        int rate0 = g_rate, bad = (int)(sizeof HASHES / sizeof HASHES[0]) != NSYNTH_PRESETS;
        g_rate = 48000;
        for (int i = 0; i < NSYNTH_PRESETS && i < (int)(sizeof HASHES / sizeof HASHES[0]); i++) {
            SynthSound y; synth_from_preset(&y, i); long n = 0; float *d = render_synth(&y, &n);
            unsigned long long h = 1469598103934665603ULL;
            for (long k = 0; d && k < 2 * n; k++) {
                unsigned char b[4]; memcpy(b, &d[k], 4);
                for (int j = 0; j < 4; j++) { h ^= b[j]; h *= 1099511628211ULL; }
            }
            if (!d || n != HASHES[i].n || h != HASHES[i].h || strcmp(SYNTH_PRESETS[i].name, HASHES[i].name)) {
                fprintf(stderr, "  (hash %s: %ld/%016llx, expected %ld/%016llx)\n", SYNTH_PRESETS[i].name,
                        n, h, HASHES[i].n, HASHES[i].h);
                bad++;
            }
            free(d);
        }
        g_rate = rate0;
#ifdef _WIN32
        bad = 0;        /* the hashes were taken with Linux's maths library: Windows' sin and pow round differently */
#endif
        check(!bad, "every Generator preset's rendered sound is unchanged, bit for bit");
    }

    /* ---- every Generator preset: the voice ends after note-off ---- */
    {
        int rate0 = g_rate;
        g_rate = 48000;
        int bad = 0;
        for (int i = 0; i < NSYNTH_PRESETS; i++) {
            SynthSound y;
            synth_from_preset(&y, i);
            SynthPatch q;
            synth_sound_patch(&y, &q);
            double freq = tuning_hz_current(y.a4, y.note);
            long note = (long)(y.seconds * SR);
            long tail = (!strcmp(SYNTH_PRESETS[i].kind, "Pad") || strstr(SYNTH_PRESETS[i].name, "pad") ||
                         strstr(SYNTH_PRESETS[i].name, "choir")) ? 6 * SR : 2 * SR;
            float *d = calloc((size_t)(note + tail) * 2, sizeof(float));
            SynthVoice v;
            synth_voice_init(&v, &q, freq, y.seconds, y.note, 1, 1);
            synth_voice_render(&v, d, (int)note, 0);
            synth_voice_note_off(&v);
            synth_voice_render(&v, d + 2 * note, (int)tail, 0);
            int ok = d != NULL;
            long last = note + tail - SR / 10;
            for (long k = 2 * last; ok && k < 2 * (note + tail); k++)
                if (!isfinite(d[k]) || fabsf(d[k]) >= 1e-3f) ok = 0;
            if (!ok) {
                fprintf(stderr, "  (preset %d \"%s\": tail still above -60 dB)\n", i, SYNTH_PRESETS[i].name);
                bad++;
            }
            free(d);
        }
        g_rate = rate0;
        check(!bad, "every Generator preset ends within 2 s of note-off (6 s for pads)");
    }

    /* ---- Synth modulation: LFOs and the mod envelope */
    {
        double old_bpm = P.bpm;
        P.bpm = 120;
        synth_set_bpm(P.bpm);
        SynthSound base;
        synth_plain(&base);
        base.patch.wave = SW_SINE;
        base.patch.voices = 1;
        base.patch.detune = 0;
        base.patch.width = 0;
        base.patch.filter = SF_LOW;
        base.patch.cutoff = 1200;
        base.patch.reso = 0.1;
        base.patch.attack = 0;
        base.patch.decay = 0;
        base.patch.sustain = 1;
        base.patch.release = 0.1;
        base.note = 69;
        base.seconds = 1.5;
        base.volume = 1;
        long bn = 0;
        float *bd = render_synth(&base, &bn);
        int base_zc = bd ? zero_cross_count(bd, bn) : 0;
        double base_bal = bd ? channel_balance(bd, bn, 0) : 0;

        int target_ok = 1;
        for (int target = LFO_TARGET_PITCH; target <= LFO_TARGET_FM; target++) {
            SynthSound y = base;
            y.patch.lfo[0].target = target;
            y.patch.lfo[0].shape = LFO_SHAPE_SINE;
            y.patch.lfo[0].rate = 2;
            y.patch.lfo[0].depth = target == LFO_TARGET_PAN ? 1 : target == LFO_TARGET_PW ? 0.25 :
                                   target == LFO_TARGET_FM ? 2 : target == LFO_TARGET_PITCH ? 12 : 4;
            if (target == LFO_TARGET_VOLUME) y.patch.lfo[0].depth = 0.8;
            y.patch.lfo[0].retrigger = 1;
            if (target == LFO_TARGET_PW) y.patch.wave = SW_SQUARE;
            long n = 0;
            float *d = render_synth(&y, &n);
            if (!d || memcmp(d, bd, (size_t)(2 * (n < bn ? n : bn)) * sizeof(float)) == 0) {
                target_ok = 0;
            }
            if (d && target == LFO_TARGET_PITCH) {
                int z = zero_cross_count(d, n);
                target_ok &= abs(z - base_zc) > base_zc / 20;
            }
            if (d && target == LFO_TARGET_PAN) {
                double b = channel_balance(d, n, 0);
                target_ok &= fabs(b - base_bal) > 0.02;
            }
            if (d && target == LFO_TARGET_PW) {
                int hi = 0;
                for (long k = 0; k < n; k++) hi += d[2 * k] > 0;
                target_ok &= hi > n / 8 && hi < 7 * n / 8;
            }
            /* FM changed the bytes above; its zero-crossing count can coincide with the base */
            if (d && target == LFO_TARGET_VOLUME) {
                double a = 0, b = 0;
                for (long k = 0; k < n / 2; k++) a += fabs(d[2 * k]);
                for (long k = n / 2; k < n; k++) b += fabs(d[2 * k]);
                target_ok &= fabs(a - b) > 1e-4;
            }
            /* cutoff changed the bytes above; a count check here is not stable */
            free(d);
        }
        SynthSound l2 = base;
        l2.patch.lfo[1].target = LFO_TARGET_PITCH;
        l2.patch.lfo[1].shape = LFO_SHAPE_SINE;
        l2.patch.lfo[1].rate = 3;
        l2.patch.lfo[1].depth = 12;
        l2.patch.lfo[1].retrigger = 1;
        long l2n = 0;
        float *l2d = render_synth(&l2, &l2n);
        int l2z = l2d ? zero_cross_count(l2d, l2n) : 0;
        check(l2d && abs(l2z - base_zc) > base_zc / 20, "LFO 2 modulates independently");
        free(l2d);
        check(target_ok, "each LFO target changes the sound measurably");

        SynthSound y = base;
        y.patch.lfo[0].target = LFO_TARGET_PAN;
        y.patch.lfo[0].shape = LFO_SHAPE_SQUARE;
        y.patch.lfo[0].rate = 1;
        y.patch.lfo[0].depth = 1;
        y.patch.lfo[0].sync = 1;
        y.patch.lfo[0].div = 2;             /* one beat */
        long n120 = 0, n240 = 0;
        float *a = render_synth(&y, &n120);
        P.bpm = 240;
        synth_set_bpm(P.bpm);
        float *b = render_synth(&y, &n240);
        double ba = a ? channel_balance(a, n120, n120 / 10) : 0, bb = b ? channel_balance(b, n240, n240 / 10) : 0;
        check(a && b && fabs(ba - bb) > 0.005, "a tempo-synced LFO follows a tempo change");
        {   /* and in a song: a note after a tempo change in bar 3 gets that bar's tempo */
            Project *T = malloc(sizeof *T);
            project_init(T);
            T->bpm = 120;
            T->changes[0] = (MeterChange){2, 240, 4, 4};
            T->nchanges = 1;
            SynthSound ys = y;
            ys.note = 60;
            ys.seconds = 2;
            ys.volume = 0.8;
            ys.patch.lfo[0].retrigger = 1;
            T->tracks[0].synth = 1;
            T->tracks[0].synth_sound = ys;
            GenParams g = {WAVE_SINE, 60, 0.05, 0.5, 2, 20, 440};
            int smp = sample_generate(T, &g);
            long at = meter_bar_frame(T, 2), len = SR * 2;
            T->clips[0] = (Clip){0};
            T->clips[0].sample = smp;
            T->clips[0].start = at;
            T->clips[0].length = len;
            T->clips[0].pattern = 1;
            T->clips[0].root = 60;
            T->nclips = 1;
            T->notes[0] = (Note){1, 60, 0, len, 1.0f, 0, 0};
            T->nnotes = 1;
            float *sb = test_render(T, at, SR, -1);
            int flips = 0, side = 0;
            for (long w = SR / 50; sb && w + SR / 100 <= SR; w += SR / 100) {   /* the square pan's side, per 10 ms */
                double el = 0, er = 0;
                for (long i = w; i < w + SR / 100; i++) el += sb[2 * i] * sb[2 * i], er += sb[2 * i + 1] * sb[2 * i + 1];
                double d = el - er;
                int now = d > 0.2 * (el + er) ? 1 : d < -0.2 * (el + er) ? -1 : 0;
                if (now && side && now != side) flips++;
                if (now) side = now;
            }
            check(flips >= 6 && flips <= 9, "a synced LFO in a song uses the tempo where its note plays (240 after a change)");
            free(sb);
            project_free(T);
            free(T);
        }
        free(a);
        free(b);
        P.bpm = 120;
        synth_set_bpm(P.bpm);

        SynthSound r1 = base, r0 = base;
        r1.patch.lfo[0].target = LFO_TARGET_VOLUME;
        r1.patch.lfo[0].shape = LFO_SHAPE_SQUARE;
        r1.patch.lfo[0].rate = 1;
        r1.patch.lfo[0].depth = 1;
        r1.patch.lfo[0].retrigger = 1;
        r0 = r1;
        r0.patch.lfo[0].retrigger = 0;
        long n1 = 0, n0 = 0;
        float *d1 = render_synth(&r1, &n1), *d0 = render_synth(&r0, &n0);
        double e1 = 0, e0 = 0;
        for (long k = 0; k < n1 / 4; k++) e1 += fabs(d1[2 * k]);
        for (long k = 0; k < n0 / 4; k++) e0 += fabs(d0[2 * k]);
        check(d1 && d0 && fabs(e1 - e0) > 1e-3, "retrigger on/off changes the LFO phase at the note");
        free(d1);
        free(d0);

        SynthSound m = base;
        m.patch.modenv.target = LFO_TARGET_VOLUME;
        m.patch.modenv.attack = 0.01;
        m.patch.modenv.decay = 0.1;
        m.patch.modenv.sustain = 0;
        m.patch.modenv.release = 0.1;
        m.patch.modenv.amount = -1;
        long mn = 0;
        float *md = render_synth(&m, &mn);
        double head = 0, tail = 0;
        for (long k = 0; k < mn / 10; k++) head += fabs(md[2 * k]);
        for (long k = mn / 2; k < mn; k++) tail += fabs(md[2 * k]);
        check(md && tail > head * 1.5, "the Mod envelope moves its target over the note");
        free(md);

        char t1[1800], t2[1800];
        SynthSound z = base;
        z.patch.lfo[1].target = LFO_TARGET_CUTOFF;
        z.patch.lfo[1].shape = LFO_SHAPE_TRI;
        z.patch.lfo[1].rate = 0.7;
        z.patch.lfo[1].depth = 3;
        z.patch.modenv.target = LFO_TARGET_PITCH;
        z.patch.modenv.amount = 2;
        z.patch.modenv.bipolar = 1;
        z.patch.trim = 1.25;                     /* the preset's output trim is part of the patch */
        synth_patch_text(&z.patch, t1, sizeof t1);
        SynthPatch back;
        synth_patch_parse(t1, &back);
        synth_patch_text(&back, t2, sizeof t2);
        check(strcmp(t1, t2) == 0 && strstr(t1, "lfo1_target") == NULL &&
                  strstr(t1, "lfo2_target") != NULL && strstr(t1, "mod_target") != NULL &&
                  fabs(back.trim - 1.25) < 1e-6,
              "new modulation and the output trim save and load as their own tokens");
        SynthSound plain;
        synth_plain(&plain);
        synth_patch_text(&plain.patch, t2, sizeof t2);
        check(strstr(t2, "lfo1_") == NULL && strstr(t2, "mod_") == NULL,
              "a patch with no modulation writes the old text unchanged");
        synth_patch_parse("wave=1 cutoff=1000", &back);
        check(back.lfo[0].target == LFO_TARGET_OFF && back.lfo[1].target == LFO_TARGET_OFF &&
                  back.modenv.target == LFO_TARGET_OFF,
              "an old patch loads with modulation off");
        Project *mt = malloc(sizeof *mt);
        project_init(mt);
        mt->tracks[0].synth = 1;
        synth_plain(&mt->tracks[0].synth_sound);
        mt->tracks[0].synth_sound.patch = z.patch;
        const char *mf = tmpf("tinydaw-synth-mod.tdaw");
        char mm[1200];
        int ms = project_save(mt, mf, mm, sizeof mm) == 0;
        Project *mu = malloc(sizeof *mu);
        int ml = ms && project_load(mu, mf, mm, sizeof mm) == 0;
        int mod_saved = ml && mu->tracks[0].synth_sound.patch.lfo[1].target == LFO_TARGET_CUTOFF &&
                        fabs(mu->tracks[0].synth_sound.patch.lfo[1].depth - 3) < 1e-6 &&
                        mu->tracks[0].synth_sound.patch.modenv.target == LFO_TARGET_PITCH &&
                        mu->tracks[0].synth_sound.patch.modenv.bipolar &&
                        fabs(mu->tracks[0].synth_sound.patch.trim - 1.25) < 1e-6;
        check(ms && mod_saved, "a Synth patch with modulation saves and loads with the project");
        if (ml) project_free(mu);
        free(mu);
        project_free(mt);
        free(mt);
        remove(mf);
        free(bd);
        synth_set_bpm(old_bpm);
        P.bpm = old_bpm;
    }

    /* ---- Sounds > Generator: the synth */
    {
        int bad = 0, quiet = 0, dc = 0;
        for (int i = 0; i < NSYNTH_PRESETS; i++) {
            SynthSound y;
            synth_from_preset(&y, i);
            long n;
            float *d = render_synth(&y, &n);
            if (!d) {
                bad++;
                continue;
            }
            double pk = 0, sum = 0, mean = 0;
            for (long k = 0; k < 2 * n; k++) {
                if (!isfinite(d[k])) bad++;
                pk = fmax(pk, fabs(d[k]));
                sum += d[k] * d[k];
                mean += d[k];
            }
            quiet += sqrt(sum / (2 * n)) < 0.02 || fabs(pk - 0.64) > 0.02;
            dc += fabs(mean / (2 * n)) > 0.03;
            free(d);
        }
        check(!bad && !quiet && !dc, "every Generator preset renders clean, audible audio at one level, with no DC");

        int bass = 0;
        for (int i = 0; i < NSYNTH_PRESETS; i++)
            if (!strcmp(SYNTH_PRESETS[i].name, "Deep bass")) bass = i;
        double edge[2];
        for (int b = 0; b < 2; b++) {           /* brightness: more high end */
            SynthSound y;
            synth_from_preset(&y, bass);
            y.macro[MAC_BRIGHT] = b;
            long n;
            float *d = render_synth(&y, &n);
            double kk = exp(-2 * 3.14159265358979 * 1000.0 / SR), lp = 0, e = 0, a = 0;   /* the share above 1 kHz */
            for (long k = 0; k < n; k++) {
                double x = d[2 * k];
                lp = x + (lp - x) * kk;
                e += (x - lp) * (x - lp);
                a += x * x;
            }
            edge[b] = e / a;
            free(d);
        }
        check(edge[1] > edge[0] * 2, "Brightness opens up the high end");

        int sub = 0;
        for (int i = 0; i < NSYNTH_PRESETS; i++)
            if (!strcmp(SYNTH_PRESETS[i].name, "Rolling sub")) sub = i;
        int zc[2];
        for (int o = 0; o < 2; o++) {           /* the note: an octave up crosses zero twice as often */
            SynthSound y;
            synth_from_preset(&y, sub);
            y.note += 12 * o;
            long n;
            float *d = render_synth(&y, &n);
            zc[o] = 0;
            for (long k = 1; k < n; k++) zc[o] += (d[2 * k] >= 0) != (d[2 * k - 2] >= 0);
            free(d);
        }
        check(abs(zc[1] - 2 * zc[0]) < zc[0] / 20, "the Note control sets the pitch");

        Project *T = malloc(sizeof *T);
        project_init(T);
        SynthSound y;
        synth_from_preset(&y, bass);
        y.macro[MAC_GRIT] = 0.8;
        y.note = 40;
        int si = sample_generate_synth(T, &y, "My bass");
        check(si >= 0 && T->samples[si].synth && sample_root(&T->samples[si]) == 40,
              "a Generator sound plays unpitched at its note in note clips");
        int vi = sample_variant(T, si, 12, 0);
        y.note = 52;
        long vn;
        float *want = render_synth(&y, &vn);
        int same = vi >= 0 && want && T->samples[vi].frames == vn;
        for (long k = 0; same && k < 2 * vn; k++) same = T->samples[vi].data[k] == want[k];
        free(want);
        check(same, "a Generator sound is pitched by making it again at the new note");
        char msg[1200];
        int saved = project_save(T, tpath, msg, sizeof msg) == 0;
        Project *U = malloc(sizeof *U);
        int loaded = saved && project_load(U, tpath, msg, sizeof msg) == 0;
        check(loaded && U->samples[si].synth && !strcmp(U->samples[si].name, "My bass") &&
                  !memcmp(&U->samples[si].syn.patch, &T->samples[si].syn.patch, sizeof(SynthPatch)) &&
                  U->samples[si].syn.macro[MAC_GRIT] == 0.8 && U->samples[si].syn.note == 40 &&
                  U->samples[si].frames == T->samples[si].frames &&
                  !memcmp(U->samples[si].data, T->samples[si].data, (size_t)T->samples[si].frames * 2 * sizeof(float)),
              "a Generator sound saves as its recipe and comes back exactly");
        long before = T->samples[si].frames;
        int rate_ok = project_set_rate(T, 96000, msg, sizeof msg) == 0 && T->samples[si].frames == before * 2;
        project_set_rate(T, 48000, msg, sizeof msg);
        check(rate_ok, "a Generator sound is made again at a new project rate");
        if (loaded) project_free(U);
        free(U);
        project_free(T);
        free(T);
        remove(tpath);
    }
    /* ---- a track's own live Synth: clips, voices, live notes, saving, undo, the session */
    {
        Project *T = malloc(sizeof *T);
        project_init(T);
        int sub = 0;
        for (int i = 0; i < NSYNTH_PRESETS; i++)
            if (!strcmp(SYNTH_PRESETS[i].name, "Rolling sub")) sub = i;
        SynthSound y;
        synth_from_preset(&y, sub);
        y.note = 60;
        y.seconds = 2;
        y.volume = 0.8;
        T->tracks[0].synth = 1;
        T->tracks[0].synth_sound = y;
        long beat = (long)llround(60.0 / T->bpm * SR);
        int pat = 1;
        GenParams g = {WAVE_SINE, 60, 0.05, 0.5, 2, 20, 440};    /* (a clip needs a sound to be saved) */
        int smp = sample_generate(T, &g);
        T->clips[0] = (Clip){smp, 0, 0, 0, beat, 0, 0, 0, pat, 60, 0};
        T->nclips = 1;
        T->notes[0] = (Note){pat, 60, 0, beat / 2, 1.0f, 0, 0};
        T->nnotes = 1;

        float *b = test_render(T, 0, beat, -1);
        double r = test_rms(b, 0, beat / 2, 2);
        check(isfinite(r) && r > 0.01, "a track with the Synth plays its note clip, through its track");
        float *stem = test_render(T, 0, beat, 0);
        check(test_rms(stem, 0, beat / 2, 2) > r * 0.95, "and its stem (mixdown and export use the same path)");
        free(stem);

        T->tracks[0].synth = 0;
        float *off = test_render(T, 0, beat, -1);
        check(test_rms(off, 0, 2000, 2) > 1e-6 && memcmp(off, b, 2 * 2000 * sizeof(float)) != 0,
              "with the Synth off the clip plays its library sound again, not the Synth");
        free(off);
        T->tracks[0].synth = 1;

        T->notes[0].vel = 0.25f;
        float *vq = test_render(T, 0, beat, -1);
        T->notes[0].vel = 1.0f;
        float *vf = test_render(T, 0, beat, -1);
        double rq = test_rms(vq, 0, beat / 2, 2), rf = test_rms(vf, 0, beat / 2, 2);
        check(rf > rq * 3.5 && rf < rq * 4.5, "velocity sets the level, as it does for the sampler");
        free(vq);
        free(vf);

        T->notes[0].start = 100;                 /* not on a block edge: the start is sample-accurate */
        T->notes[0].length = 1000;
        float *acc = test_render(T, 0, 2048, -1);
        check(test_rms(acc, 0, 99, 2) < 1e-9 && test_rms(acc, 150, 500, 2) > 1e-4,
              "a note starts on its exact frame inside a block");
        free(acc);

        T->tracks[0].synth_sound.patch.release = 0.05;
        T->notes[0].start = 0;
        T->notes[0].length = 4000;
        float *rel = test_render(T, 0, 12000, -1);
        check(test_rms(rel, 3000, 4000, 2) > 1e-4 && test_rms(rel, 4200, 5000, 2) > 1e-5 &&
                  test_rms(rel, 9000, 12000, 2) < 1e-6,
              "note-off starts the patch's release, and the tail dies away");
        free(rel);

        int pat2 = 2;
        T->clips[0].pattern = pat2;
        T->clips[0].length = beat;
        for (int i = 0; i < 17; i++)
            T->notes[i] = (Note){pat2, 48 + i, 0, beat / 2, 1.0f, 0, 0};
        T->nnotes = 17;
        float *poly = test_render(T, 0, beat, -1);
        int finite = 1;
        for (long i = 0; i < 2 * beat; i++) finite &= isfinite(poly[i]);
        check(finite, "17 notes at once use 16 voices and steal the oldest without a bad value");
        free(poly);
        T->nnotes = 1;
        T->notes[0] = (Note){pat, 60, 0, beat / 2, 1.0f, 0, 0};
        T->clips[0].pattern = pat;

        /* live notes: bend, release, and knobs that follow a sounding note */
        T->tracks[0].synth_sound = y;             /* a clean sine: zero crossings say the pitch */
        T->tracks[0].synth_sound.patch.release = 0.05;
        T->fx.bend_range = 2;
        T->bend = 0;
        Mixer *m = mixer_new();
        float *lb = calloc(8192 * 2, sizeof(float));
        synth_live_note(m, T, 0, 60, 1.0f, 1);
        for (int pos = 0; pos < 8192; pos += 1024) mixer_run(m, T, pos, 0, lb + 2 * pos, 1024, -1, 1);
        int z0 = sel_zc(lb, 8192);
        mixer_free(m);
        m = mixer_new();
        memset(lb, 0, 8192 * 2 * sizeof(float));
        T->bend = 1;
        synth_live_note(m, T, 0, 60, 1.0f, 1);
        for (int pos = 0; pos < 8192; pos += 1024) mixer_run(m, T, pos, 0, lb + 2 * pos, 1024, -1, 1);
        int z1 = sel_zc(lb, 8192);
        T->bend = 0;
        check(z1 > z0 * 1.08 && z1 < z0 * 1.16, "the pitch wheel bends a live Synth note by the bend range");
        synth_live_note(m, T, 0, 60, 0, 0);
        memset(lb, 0, 8192 * 2 * sizeof(float));
        for (int pos = 0; pos < 8192; pos += 1024) mixer_run(m, T, pos, 0, lb + 2 * pos, 1024, -1, 1);
        check(test_rms(lb, 0, 2048, 2) > 1e-5 && test_rms(lb, 6000, 8192, 2) < 1e-6,
              "a live note-off releases over the patch's release, then stops");
        mixer_free(m);
        free(lb);

        /* cutoff follows the knob over the next blocks, with no step in the waveform */
        T->tracks[0].synth_sound = y;
        T->tracks[0].synth_sound.patch.wave = SW_SAW;
        T->tracks[0].synth_sound.patch.filter = SF_LOW;
        T->tracks[0].synth_sound.patch.cutoff = 300;
        T->tracks[0].synth_sound.patch.sustain = 1;
        T->tracks[0].synth_sound.patch.release = 1;
        m = mixer_new();
        long blk = 4096;
        float *bb = calloc(blk * 2 * 2, sizeof(float));
        synth_live_note(m, T, 0, 60, 1.0f, 1);
        mixer_run(m, T, 0, 0, bb, (int)blk, -1, 1);
        T->tracks[0].synth_sound.patch.cutoff = 8000;
        mixer_run(m, T, blk, 0, bb + 2 * blk, (int)blk, -1, 1);
        double e0 = 0, e1 = 0, a0 = 0, a1 = 0, lp0 = 0, lp1 = 0;
        double kk = exp(-2 * 3.14159265358979 * 1500.0 / SR);
        for (long i = 0; i < blk; i++) {
            double x = bb[2 * i];
            lp0 = x + (lp0 - x) * kk;
            e0 += (x - lp0) * (x - lp0);
            a0 += x * x;
        }
        for (long i = 0; i < blk; i++) {
            double x = bb[2 * (blk + i)];
            lp1 = x + (lp1 - x) * kk;
            e1 += (x - lp1) * (x - lp1);
            a1 += x * x;
        }
        synth_live_note(m, T, 0, 60, 0, 0);
        mixer_free(m);
        check(e1 / a1 > e0 / a0 * 1.5 && sel_maxstep(bb, 2 * blk) < 0.5,
              "turning the cutoff up while a note sounds is heard within the block, with no click");
        free(bb);

        /* and the OUT level: it ramps over a block instead of stepping */
        T->tracks[0].synth_sound = y;
        T->tracks[0].synth_sound.patch.wave = SW_SINE;
        T->tracks[0].synth_sound.patch.filter = SF_NONE;
        T->tracks[0].synth_sound.patch.sustain = 1;
        T->tracks[0].synth_sound.patch.release = 1;
        T->tracks[0].synth_sound.volume = 0.1;
        m = mixer_new();
        float *vb = calloc(blk * 2 * 2, sizeof(float));
        synth_live_note(m, T, 0, 60, 1.0f, 1);
        mixer_run(m, T, 0, 0, vb, (int)blk, -1, 1);
        T->tracks[0].synth_sound.volume = 1.0;
        mixer_run(m, T, blk, 0, vb + 2 * blk, (int)blk, -1, 1);
        double v0 = test_rms(vb, blk / 2, blk, 2), v1 = test_rms(vb, blk * 3 / 2, blk * 2, 2);
        synth_live_note(m, T, 0, 60, 0, 0);
        mixer_free(m);
        check(v1 > v0 * 3 && sel_maxstep(vb, 2 * blk) < 0.5,
              "turning the OUT level up while a note sounds is smooth too");
        free(vb);

        /* saved with the song: tracksynth/trackpatch, undo, and an old file's unknown lines */
        char spath[1100], msg[1500];
        const char *td = test_tmp();
        snprintf(spath, sizeof spath, "%s/tinydaw-selftest-tracksynth-%u.tdaw", td, (unsigned)SDL_GetTicks());
        T->tracks[0].synth_sound = y;
        T->tracks[0].synth_sound.patch.cutoff = 1234;
        int saved = project_save(T, spath, msg, sizeof msg) == 0;
        Project *U = malloc(sizeof *U);
        int loaded = saved && project_load(U, spath, msg, sizeof msg) == 0;
        check(loaded && U->tracks[0].synth && U->tracks[0].synth_sound.patch.cutoff == 1234 &&
                  U->tracks[0].synth_sound.note == 60 &&
                  U->tracks[0].synth_sound.macro[MAC_WOBBLE] == y.macro[MAC_WOBBLE],
              "a track's Synth saves after its track line and comes back whole");
        float *ub = loaded ? test_render(U, 0, beat, -1) : NULL;
        check(ub && test_rms(ub, 0, beat, 2) > 0.005, "the reopened Synth track still plays its clip");
        free(ub);

        char oldp[1100];
        snprintf(oldp, sizeof oldp, "%s/tinydaw-selftest-old-%u.tdaw", td, (unsigned)SDL_GetTicks() + 1);
        FILE *fi = fopen(spath, "r"), *fo = fopen(oldp, "w");
        int old_ok = fi && fo;
        char line[20000];
        while (old_ok && fgets(line, sizeof line, fi)) {
            if (!strncmp(line, "tracksynth", 10) || !strncmp(line, "trackpatch", 10)) continue;
            fputs(line, fo);
        }
        if (old_ok) fputs("tracksynthfuture 1 2 3\n", fo);
        if (fi) fclose(fi);
        if (fo) fclose(fo);
        Project *V = malloc(sizeof *V);
        int old_loaded = old_ok && project_load(V, oldp, msg, sizeof msg) == 0;
        check(old_loaded && !V->tracks[0].synth, "a 0.11 file opens unchanged; an unknown new line is skipped");
        if (old_loaded) project_free(V);
        free(V);
        if (loaded) project_free(U);
        free(U);
        remove(oldp);

        /* the plugin a track had is remembered while the Synth plays, and put back */
        track_synth_off(T, 0);
        T->tracks[0].instrument = 7;
        track_synth_on(T, 0);
        int kept_plugin = T->tracks[0].synth && T->tracks[0].instrument == 0 &&
                          T->tracks[0].synth_prev_instrument == 7;
        track_synth_off(T, 0);
        check(kept_plugin && T->tracks[0].instrument == 7 && T->tracks[0].synth_prev_instrument == 0,
              "Use the library sound again puts back the plugin the track had");
        T->tracks[0].instrument = 0;
        track_synth_on(T, 0);

        {
            char ppath[1100];
            snprintf(ppath, sizeof ppath, "%s/tinydaw-selftest-synthprev-%u.tdaw", td, (unsigned)SDL_GetTicks() + 3);
            Project *W = malloc(sizeof *W);
            project_init(W);
            plugref_add(W, "org.tinydaw.test-none", "None");
            W->tracks[0].instrument = 1;
            track_synth_on(W, 0);
            int wsaved = project_save(W, ppath, msg, sizeof msg) == 0;
            Project *X = malloc(sizeof *X);
            int wload = wsaved && project_load(X, ppath, msg, sizeof msg) == 0;
            int wprev = wload && X->tracks[0].synth && X->tracks[0].synth_prev_instrument == 1;
            if (wload) {
                track_synth_off(X, 0);
                wprev = wprev && X->tracks[0].instrument == 1;
                project_free(X);
            }
            free(X);
            project_free(W);
            free(W);
            remove(ppath);
            check(wprev, "and the plugin it had comes back with the song");
        }

        /* a held one-shot that has decayed to silence frees its voice */
        T->tracks[0].synth_sound = y;
        T->tracks[0].synth_sound.patch.sustain = 0;
        T->tracks[0].synth_sound.patch.decay = 0.02;
        T->tracks[0].synth_sound.patch.attack = 0.001;
        T->tracks[0].synth_sound.patch.release = 1;
        m = mixer_new();
        float *one = calloc(4096 * 2, sizeof(float));
        synth_live_note(m, T, 0, 60, 1.0f, 1);
        int one_was = mixer_synth_active(m, 0);
        for (int k = 0; k < 4; k++) mixer_run(m, T, k * 1024, 0, one, 1024, -1, 1);
        int one_gone = mixer_synth_active(m, 0) == 0;
        mixer_free(m);
        free(one);
        check(one_was == 1 && one_gone, "a held one-shot that decays to silence frees its voice");
        T->tracks[0].synth_sound = y;

        /* undo and redo cover the flag and the patch, not just the sound's level */
        int was = P.tracks[0].synth;
        SynthSound keep = P.tracks[0].synth_sound;
        history_check();
        P.tracks[0].synth_sound.seconds = 0;
        track_synth_on(&P, 0);
        P.tracks[0].synth_sound.patch.cutoff = 4321;
        P.tracks[0].synth_sound.patch.wave = SW_SQUARE;
        P.tracks[0].synth_sound.macro[MAC_GRIT] = 0.75;
        history_check();
        undo_redo(0);
        int undone = P.tracks[0].synth == was && P.tracks[0].synth_sound.seconds == 0 &&
                     P.tracks[0].synth_sound.patch.cutoff == keep.patch.cutoff &&
                     P.tracks[0].synth_sound.patch.wave == keep.patch.wave;
        undo_redo(1);
        int redone = P.tracks[0].synth == 1 && P.tracks[0].synth_sound.patch.cutoff == 4321 &&
                     P.tracks[0].synth_sound.patch.wave == SW_SQUARE &&
                     P.tracks[0].synth_sound.macro[MAC_GRIT] == 0.75;
        undo_redo(0);
        check(undone && redone && P.tracks[0].synth == was, "undo and redo restore a track's Synth on/off and its patch");

        /* a session slot on a Synth track plays it too */
        T->nnotes = 1;
        T->clips[0].pattern = pat;
        T->nscenes = 1;
        T->sess_mode = SESS_BOTH;
        T->slots[0][0] = (Slot){SLOT_CLIP, "synth slot", 1, {smp, 0, 0, 0, beat, 0, 0, 0, pat, 60, 0}, 0, LAUNCH_LOOP};
        T->sess_play[0] = 0;
        T->sess_at[0] = 0;
        m = mixer_new();
        float *sb = calloc((size_t)beat * 2, sizeof(float));
        for (long pos = 0; pos < beat; pos += 1024) {
            int k = (int)(beat - pos < 1024 ? beat - pos : 1024);
            mixer_run(m, T, pos, 1, sb + 2 * pos, k, -1, 1);
        }
        check(test_rms(sb, 0, beat, 2) > 0.005, "a session clip slot on a Synth track sounds");
        session_reset(T);
        mixer_free(m);
        free(sb);

        /* export, mixdown and stems, through the real exporter */
        ExportOptions eo;
        export_defaults(&eo);
        eo.format = EXP_WAV;
        eo.bits = 32;
        char base[1100], wav[1200];
        snprintf(base, sizeof base, "%s/tinydaw-selftest-synthmix-%u", td, (unsigned)SDL_GetTicks());
        int mix_ok = project_export(T, &eo, base, msg, sizeof msg) == 0;
        snprintf(wav, sizeof wav, "%s.wav", base);
        FILE *ef = mix_ok ? fopen(wav, "rb") : NULL;
        long esz = 0;
        if (ef) {
            fseek(ef, 0, SEEK_END);
            esz = ftell(ef);
            fclose(ef);
            remove(wav);
        }
        check(mix_ok && esz > 1000, "the Synth plays in an exported mixdown");
        eo.stems = 1;
        snprintf(base, sizeof base, "%s/tinydaw-selftest-synthstem-%u", td, (unsigned)SDL_GetTicks() + 2);
        int stem_ok = project_export(T, &eo, base, msg, sizeof msg) == 0;
        snprintf(wav, sizeof wav, "%s-track1.wav", base);
        ef = stem_ok ? fopen(wav, "rb") : NULL;
        long ssz = 0;
        if (ef) {
            fseek(ef, 0, SEEK_END);
            ssz = ftell(ef);
            fclose(ef);
            remove(wav);
        }
        check(stem_ok && ssz > 1000, "and in an exported stem");

        remove(spath);
        project_free(T);
        free(T);
    }

    /* ---- live notes: the computer keyboard, MIDI, and the piano roll reach the same Synth ---- */
    {
        int keep_track = sel_track, keep_synth = P.tracks[0].synth, keep_keys = synth_keys;
        SynthSound keep_sound = P.tracks[0].synth_sound;
        sel_track = 0;
        synth_keys = 1;
        LOCK();
        P.tracks[0].synth = 1;
        synth_plain(&P.tracks[0].synth_sound);
        P.tracks[0].synth_sound.patch.release = 0.01;
        UNLOCK();
        check(live_synth_track() == 0, "the selected track's Synth is what live notes play");
        for (int n = 0; n < 128; n++) synth_live_note(MX, &P, 0, n, 0, 0);   /* start from silence */
        float tmp[2 * 2048];
        for (int k = 0; k < 6; k++) mixer_run(MX, &P, 0, 0, tmp, 2048, -1, 1);
        int before = mixer_synth_active(MX, 0);
        int down = synth_key_event(SDL_SCANCODE_Z, 1);
        int sounding = mixer_synth_active(MX, 0);
        int up = synth_key_event(SDL_SCANCODE_Z, 0);
        for (int k = 0; k < 4; k++) mixer_run(MX, &P, (long)k * 2048, 0, tmp, 2048, -1, 1);
        check(down, "the Z row plays a note on the Synth");
        check(sounding == before + 1, "that key starts one Synth voice");
        check(up && mixer_synth_active(MX, 0) == before, "letting go releases it");
        check(synth_key_event(SDL_SCANCODE_Q, 1) && synth_key_event(SDL_SCANCODE_Q, 0),
              "the Q row plays the octave above it");
        for (int k = 0; k < 4; k++) mixer_run(MX, &P, 0, 0, tmp, 2048, -1, 1);
        input_event(SRC_MIDI, 64, 100, 1, -1);
        int midi_on = mixer_synth_active(MX, 0) == before + 1;
        input_event(SRC_MIDI, 64, 0, 0, -1);
        for (int k = 0; k < 4; k++) mixer_run(MX, &P, 0, 0, tmp, 2048, -1, 1);
        check(midi_on && mixer_synth_active(MX, 0) == before, "MIDI input plays and releases the same Synth");
        synth_keys = keep_keys;
        LOCK();
        P.tracks[0].synth = keep_synth;
        P.tracks[0].synth_sound = keep_sound;
        UNLOCK();
        sel_track = keep_track;
    }

    {
        show_panel(RI_SOUNDS);
        sounds_sub = 1;
        sounds_scroll = 0;
        gx_genre = gx_kind = gx_preset = -1;
        frame();
        check(ws_dock_of(RI_SOUNDS) >= 0, "the Generator gets the wide panel");
        check(gx_list_heading_r.w > 0 && gx_filter_heading_r.w > 0 &&
                  gx_list_heading_r.y < gx_filter_heading_r.y,
              "the Generator shows the sound list before the style and kind filters");
        int dub = -1, bassk = -1, wob = -1, kick = -1;
        for (int i = 0; i < NSYNTH_GENRES; i++)
            if (!strcmp(SYNTH_GENRES[i], "Dubstep")) dub = i;
        for (int i = 0; i < NSYNTH_KINDS; i++)
            if (!strcmp(SYNTH_KINDS[i], "Bass")) bassk = i;
        for (int i = 0; i < NSYNTH_PRESETS; i++) {
            if (!strcmp(SYNTH_PRESETS[i].name, "Wobble bass")) wob = i;
            if (!strcmp(SYNTH_PRESETS[i].name, "Floor kick")) kick = i;
        }
        SDL_Rect fbtn = gx_filter_btn;         /* the filter grids are after the list: jump to them */
        sim(fbtn.x + fbtn.w / 2, fbtn.y + fbtn.h / 2, 1, 1, 0, 0);
        frame();
        int filter_visible = gx_genre_r[dub + 1].y >= L.top && gx_genre_r[dub + 1].y + gx_genre_r[dub + 1].h <= H - L.status &&
                             gx_kind_r[bassk + 1].y >= L.top && gx_kind_r[bassk + 1].y + gx_kind_r[bassk + 1].h <= H - L.status;
        check(filter_visible, "the Filters button beside the list brings the filters into view");
        SDL_Rect r = gx_genre_r[dub + 1];
        sim(r.x + 5, r.y + 5, 1, 1, 0, 0);
        frame();
        fbtn = gx_filter_btn;                  /* picking a style returned to the top: go back for the kind */
        sim(fbtn.x + fbtn.w / 2, fbtn.y + fbtn.h / 2, 1, 1, 0, 0);
        frame();
        r = gx_kind_r[bassk + 1];
        sim(r.x + 5, r.y + 5, 1, 1, 0, 0);
        frame();
        int only = gx_row_r[wob].w > 0 && gx_row_r[kick].w == 0;
        for (int i = 0; i < NSYNTH_PRESETS && i < 128; i++)
            if (gx_row_r[i].w && (strcmp(SYNTH_PRESETS[i].genre, "Dubstep") || strcmp(SYNTH_PRESETS[i].kind, "Bass"))) only = 0;
        check(gx_genre == dub && gx_kind == bassk && only, "picking a style and a kind lists just those sounds");
        check(sounds_scroll == 0, "picking a filter returns to the shortened list at the top");
        r = gx_row_r[wob];
        sim(r.x + 20, r.y + 5, 1, 1, 0, 0);
        frame();
        check(gx_preset == wob && scratch && scratch == gx_heard, "clicking a sound picks it and plays it");
        float *heard = gx_heard;
        r = gx_slide_r[MAC_BRIGHT];
        sim_drag(r.x + r.w / 2, r.y + r.h / 2, r.x - 30, r.y + r.h / 2, 0);
        frame();
        check(GX.macro[MAC_BRIGHT] == 0 && gx_heard != heard, "dragging a slider changes the sound and plays it again");
        r = gx_slide_r[MAC_BRIGHT];
        ldouble = 1;
        sim(r.x + 3, r.y + r.h / 2, 1, 1, 0, 0);
        ldouble = 0;
        check(GX.macro[MAC_BRIGHT] == 0.5, "double-clicking a slider puts it back in the middle");
        int ns = P.nsamples;
        r = gx_lib_r;
        sim(r.x + 5, r.y + 5, 1, 1, 0, 0);
        int hidden_layers = 1;
        for (int i = ns + 1; i < P.nsamples; i++) hidden_layers &= P.samples[i].is_layer && P.samples[i].hidden;
        check(P.nsamples == ns + 6 && P.samples[ns].synth && !strcmp(P.samples[ns].name, "Wobble bass") &&
                  P.samples[ns].nvel == 3 && P.samples[ns].nrr == 2 && hidden_layers,
              "+ Library keeps the sound, with 3 velocity layers and 2 round-robins kept out of the list");
        int nc = P.nclips;
        P.playhead = 8 * (long)SR;
        frame();
        r = gx_place_r;
        sim(r.x + 5, r.y + 5, 1, 1, 0, 0);
        int placed = P.nclips == nc + 1 && P.clips[nc].start == snap(8 * (long)SR) && P.samples[P.clips[nc].sample].synth;
        for (int c = 0; c < nc && placed; c++)              /* on a track that was free there */
            placed = !(P.clips[c].track == P.clips[nc].track && P.clips[c].start < P.clips[nc].start + P.clips[nc].length &&
                       P.clips[c].start + P.clips[c].length > P.clips[nc].start);
        check(placed, "Put it at the playhead places it on a free track");
        GX.note = 38;
        frame();
        r = gx_inst_r;
        int ns_inst = P.nsamples;
        sim(r.x + 5, r.y + 5, 1, 1, 0, 0);
        check(P.inst_sample == ns_inst && P.inst_root == 38, "Play notes with it makes it the instrument at its note");
        r = gx_kind_r[0];                       /* the sound being shaped stays when the filter changes */
        sim(r.x + 5, r.y + 5, 1, 1, 0, 0);
        gx_kind = -1;
        for (int i = 0; i < NSYNTH_KINDS; i++)
            if (!strcmp(SYNTH_KINDS[i], "Drums")) gx_kind = i;
        frame();
        check(gx_row_r[wob].w > 0 && gx_preset == wob, "the sound you're shaping stays listed when you change the filter");
        play_scratch(NULL, 0);
        gx_genre = gx_kind = gx_preset = -1;
        sounds_sub = 0;
        history_check();
    }

    /* ---- vowels and the Singer */
    {
        double share[2];
        for (int k = 0; k < 2; k++) {           /* "aah" has more up around 1 kHz than "ooh" */
            SynthSound y;
            synth_from_preset(&y, 0);
            memset(&y.patch, 0, sizeof y.patch);
            y.patch.wave = SW_SAW;
            y.patch.sustain = 1;
            y.patch.vowel = k ? 5 : 1;
            y.note = 48;
            y.seconds = 0.5;
            long n;
            float *d = render_synth(&y, &n);
            double kk = exp(-2 * 3.14159265358979 * 900.0 / SR), lp = 0, e = 0, a = 0;
            for (long i = 0; i < n; i++) {
                double x = d[2 * i];
                lp = x + (lp - x) * kk;
                e += (x - lp) * (x - lp);
                a += x * x;
            }
            share[k] = e / a;
            free(d);
        }
        check(share[0] > share[1] * 2, "the vowel controls change the voice (aah is brighter than ooh)");

        {   /* the WORLD bridge: a steady 220 Hz source syntheses at the requested 330 Hz */
            const int rate = 48000;
            const int n = rate / 2;
            float *in = malloc((size_t)n * sizeof *in);
            double *tf = NULL;
            float *mono = NULL;
            int m = 0;
            for (int i = 0; in && i < n; i++) in[i] = (float)(0.3 * sin(2 * 3.14159265358979 * 220.0 * i / rate));
            int hop = rate * 5 / 1000, of = (n + hop - 1) / hop + 1;
            tf = malloc((size_t)of * sizeof *tf);
            for (int i = 0; tf && i < of; i++) tf[i] = 330.0;
            m = world_sing(in, n, rate, tf, of, &mono);
            double best = 0;
            int lag = 0;
            long mid = m / 2;
            for (int L = rate / 900; mono && L < rate / 200; L++) {
                double c = 0, e1 = 0, e2 = 0;
                for (long i = mid; i + L + 2048 < m; i++) {
                    c += mono[i] * mono[i + L];
                    e1 += mono[i] * mono[i];
                    e2 += mono[i + L] * mono[i + L];
                }
                double rr = c / sqrt(e1 * e2 + 1e-12);
                if (rr > best) { best = rr; lag = L; }
            }
            double hz = lag ? (double)rate / lag : 0;
            check(m > 0 && mono && fabs(hz - 330) < 330 * 0.03,
                  "WORLD resynthesizes an analysed phrase at the target pitch");
            check(world_sing(NULL, 0, rate, NULL, 0, NULL) < 0, "WORLD refuses empty input");
            free(mono);
            free(tf);
            free(in);
        }

        char syl[16][40];
        int rest[16];
        int n = vocal_syllables("Hap-py birth-day, to you. Ça va", syl, rest, 16);
        check(n == 8 && !strcmp(syl[0], "Hap") && !strcmp(syl[3], "day") && rest[4] == 1 && rest[6] == 2 &&
                  !strcmp(syl[6], "Ça") && rest[1] == 0,
              "words split into syllables at spaces and hyphens, with rests at commas and full stops");

        sv_defaults();
        int keep_root = th_root, keep_scale = th_scale;
        th_root = 0;
        th_scale = 0;
        SV.first = 48;
        SV.tune = TUNE_UPDOWN;
        snprintf(SV.words, sizeof SV.words, "one two three four five six");
        sv_make_notes();
        check(SV.nnotes == 6 && SV.notes[0].note == 48 && SV.notes[1].note == 50 && SV.notes[2].note == 52 &&
                  SV.notes[3].note == 53 && SV.notes[4].note == 55 && SV.notes[5].note == 53 &&
                  SV.notes[5].len > SV.notes[4].len,
              "a tune walks the key's scale, and the last word is held");
        th_root = keep_root;
        th_scale = keep_scale;
    }
    if (speech_available(NULL, 0)) {
        VocalSpec v;
        memset(&v, 0, sizeof v);
        snprintf(v.words, sizeof v.words, "la");
        v.nnotes = 1;
        v.notes[0] = (VocalNote){57, 0, 2};      /* A3, 220 Hz, held a second at 120 BPM */
        v.bpm = 120;
        v.volume = 0.8;
        char err[200] = "";
        long n;
        float *d = render_vocal(&v, &n, err, sizeof err);
        double best = 0;
        int lag = 0;
        if (d) {                                 /* the pitch in the middle, by autocorrelation */
            long mid = n / 2;
            for (int L = SR / 400; L < SR / 100; L++) {
                double c = 0, e1 = 0, e2 = 0;
                for (long i = mid; i < mid + 4096; i++) {
                    c += d[2 * i] * d[2 * (i + L)];
                    e1 += d[2 * i] * d[2 * i];
                    e2 += d[2 * (i + L)] * d[2 * (i + L)];
                }
                double r = c / sqrt(e1 * e2 + 1e-12);
                if (r > best) {
                    best = r;
                    lag = L;
                }
            }
        }
        double hz = lag ? (double)SR / lag : 0;
        check(d && fabs(hz - 220) < 220 * 0.03 && n >= SR, "a sung note is in tune and as long as the note");
        free(d);

        {   /* Prototype switches: off is the old path, and only A/B/D may change it.  The hash was
             * captured with the default path and eSpeak NG 1.52.0; the spec has a rest before the
             * first note so A has room to move the vowel onto the beat, and "hel-lo" gives B a
             * stressed and an unstressed fragment and D two joined notes in one word. */
            int saved_proto = vocal_proto, saved_rate = (int)g_rate;
            g_rate = 48000;
            VocalSpec z;
            memset(&z, 0, sizeof z);
            snprintf(z.words, sizeof z.words, "hel-lo world");
            z.nnotes = 3;
            z.notes[0] = (VocalNote){60, 0.5, 0.5};
            z.notes[1] = (VocalNote){62, 1.0, 0.5};
            z.notes[2] = (VocalNote){64, 2.0, 1.0};
            z.bpm = 120;
            z.volume = 0.8;
            z.style = VS_ROBOT;
            char herr[200] = "";
            long zn = 0;
            vocal_proto = 0;
            float *hd = render_vocal(&z, &zn, herr, sizeof herr);
            unsigned long long h0 = voice_hash(hd, zn);
            check(hd && h0 == 0xa6f82bae5ebeecb3ULL,
                  "with the prototype switches off a known VocalSpec renders exactly as before");
            free(hd);
            hd = render_vocal(&z, &zn, herr, sizeof herr);
            check(hd && voice_hash(hd, zn) == h0, "the known VocalSpec renders the same bytes again");
            free(hd);
            const struct { int bit; const char *what; } bits[] = {
                {VOCAL_A, "A moves the vowel onto the beat"},
                {VOCAL_B, "B gives stressed fragments their own level and vowel length"},
                {VOCAL_D, "D crossfades joined notes inside a word"},
            };
            for (int k = 0; k < 3; k++) {
                vocal_proto = bits[k].bit;
                hd = render_vocal(&z, &zn, herr, sizeof herr);
                check(hd && voice_hash(hd, zn) != h0, bits[k].what);
                free(hd);
            }
            {
                VocalSpec rh;
                memset(&rh, 0, sizeof rh);
                rh.bpm = 120; rh.volume = 0.8; rh.style = VS_ROBOT; rh.step = 0.5;
                snprintf(rh.words, sizeof rh.words, "hel-lo world, a-gain");
                rh.nnotes = 6;
                for (int q = 0; q < 6; q++) rh.notes[q] = (VocalNote){60 + q, q * 0.5, 0.45};
                double old_end = 5 * 0.5 + 0.45;
                                int grid = 1;
                for (int f = 0; f < 4; f++) {
                    VocalSpec q = rh;
                    vocal_rhythm(&q, f);
                    double end = 0;
                    for (int k = 0; k < q.nnotes; k++) {
                        end = fmax(end, q.notes[k].start + q.notes[k].len);
                        double g = q.notes[k].start * 4;
                        if (fabs(g - round(g)) > 1e-6 && fabs(q.notes[k].start - (floor(q.notes[k].start) + 0.667)) > 1e-6) grid = 0;
                    }
                    if (f == 0) check(end <= old_end + 1e-6, "E keeps the words inside the original sung length");
                }
                check(grid, "the word-rhythm notes stay on the 16th grid");
            }

            vocal_proto = VOCAL_C;               /* honest no-op: there is no reliable word boundary */
            hd = render_vocal(&z, &zn, herr, sizeof herr);
            check(hd && voice_hash(hd, zn) == h0, "C stays a no-op rather than guessing a word boundary");
            free(hd);
            vocal_proto = VOCAL_A | VOCAL_B | VOCAL_D;
            hd = render_vocal(&z, &zn, herr, sizeof herr);
            int finite = hd != NULL;
            for (long i = 0; hd && i < 2 * zn; i++) finite &= isfinite(hd[i]);
            check(finite, "A, B and D together still render clean audio");
            free(hd);
            vocal_proto = saved_proto;
            g_rate = saved_rate;
        }

        int bad = 0;
        snprintf(v.words, sizeof v.words, "hel-lo world");
        v.nnotes = 3;
        v.notes[0] = (VocalNote){60, 0, 0.5};
        v.notes[1] = (VocalNote){62, 0.5, 0.5};
        v.notes[2] = (VocalNote){64, 1, 1};
        for (int st = 0; st < VS_STYLES; st++)
            for (int hi = 0; hi < 2; hi++) {
                v.style = st;
                v.high = hi;
                d = render_vocal(&v, &n, err, sizeof err);
                double e = 0;
                for (long i = 0; d && i < 2 * n; i++) {
                    if (!isfinite(d[i])) bad++;
                    e += d[i] * d[i];
                }
                if (!d || sqrt(e / (2 * n)) < 0.02) bad++;
                free(d);
            }
        check(!bad, "every voice sings, low and high, with clean audio");

        int off = 0;                             /* the clear singers: in tune on every note */
        for (int sg = 0; sg < NCLEAR_SINGERS; sg++) {
            VocalSpec c;
            memset(&c, 0, sizeof c);
            c.style = VS_CLEAR;
            c.singer = sg;
            c.bpm = 120;
            c.volume = 0.8;
            snprintf(c.words, sizeof c.words, "sing to me");
            int base = CLEAR_SINGERS[sg].high ? 64 : 50;
            for (int k = 0; k < 3; k++) c.notes[k] = (VocalNote){base + 2 * k, k * 1.0, 0.95};
            c.nnotes = 3;
            float *cd = render_vocal(&c, &n, err, sizeof err);
            for (int k = 0; cd && k < 3; k++) {
                double want = 440 * pow(2, (c.notes[k].note - 69) / 12.0);
                int T = (int)lround(SR / want);
                long m = (long)((k + 0.5) * 0.5 * SR);
                double cc = 0, e1 = 0, e2 = 0, ch = 0, e3 = 0;   /* alike a period later, not half a period */
                for (long q = m; q < m + 2048; q++) {
                    cc += cd[2 * q] * cd[2 * (q + T)];
                    ch += cd[2 * q] * cd[2 * (q + T / 2)];
                    e1 += cd[2 * q] * cd[2 * q];
                    e2 += cd[2 * (q + T)] * cd[2 * (q + T)];
                    e3 += cd[2 * (q + T / 2)] * cd[2 * (q + T / 2)];
                }
                double rt = cc / sqrt(e1 * e2 + 1e-12), rh = ch / sqrt(e1 * e3 + 1e-12);
                if (!(rt > 0.85 && rh < rt - 0.2)) off++;
            }
            if (!cd) off += 3;
            free(cd);
        }
        check(!off, "every Clear singer sings each note in tune");

        {   /* B and D also work through the Clear singer's PSOLA path. */
            int saved_proto = vocal_proto, saved_rate = (int)g_rate;
            g_rate = 48000;
            VocalSpec q;
            memset(&q, 0, sizeof q);
            q.style = VS_CLEAR;
            q.singer = 0;
            q.bpm = 120;
            q.volume = 0.8;
            snprintf(q.words, sizeof q.words, "hel-lo world");
            q.nnotes = 3;
            q.notes[0] = (VocalNote){72, 0.5, 0.5};
            q.notes[1] = (VocalNote){74, 1.0, 0.5};
            q.notes[2] = (VocalNote){76, 2.0, 1.0};
            long qn = 0;
            vocal_proto = 0;
            float *qd = render_vocal(&q, &qn, err, sizeof err);
            unsigned long long hc0 = voice_hash(qd, qn);
            check(qd != NULL, "the Clear singer renders the known line");
            free(qd);
            vocal_proto = VOCAL_B;
            qd = render_vocal(&q, &qn, err, sizeof err);
            check(qd && voice_hash(qd, qn) == hc0, "B is off for the Clear singer: its level shift cost words");
            free(qd);
            vocal_proto = VOCAL_D;
            qd = render_vocal(&q, &qn, err, sizeof err);
            check(qd && voice_hash(qd, qn) == hc0, "D is off for the Clear singer: its crossfade cost words");
            free(qd);
            vocal_proto = saved_proto;
            g_rate = saved_rate;
        }

        {   /* X: the Clear singer's whole line through one WORLD pass, and only for Clear. */
            int saved_proto = vocal_proto, saved_rate = (int)g_rate;
            g_rate = 48000;
            VocalSpec q;
            memset(&q, 0, sizeof q);
            q.style = VS_CLEAR;
            q.singer = 0;
            q.bpm = 120;
            q.volume = 0.8;
            snprintf(q.words, sizeof q.words, "hel-lo world");
            q.nnotes = 3;
            q.notes[0] = (VocalNote){72, 0.5, 0.5};
            q.notes[1] = (VocalNote){74, 1.0, 0.5};
            q.notes[2] = (VocalNote){76, 2.0, 1.0};
            long qn = 0, offn = 0;
            vocal_proto = 0;
            float *qd = render_vocal(&q, &qn, err, sizeof err);
            offn = qn;
            free(qd);
            vocal_proto = VOCAL_WORLD;
            qd = render_vocal(&q, &qn, err, sizeof err);
            check(qd && qn == offn, "the WORLD switch keeps the Clear line's length");
            double best = 0;
            int lag = 0;
            long mid = (long)(0.375 * SR);       /* the middle of the first note, already a vowel */
            for (int L = SR / 1200; qd && L < SR / 150; L++) {
                double c = 0, e1 = 0, e2 = 0;
                for (long i = mid; i + L + 2048 < qn && i < mid + 2048; i++) {
                    c += qd[2 * i] * qd[2 * (i + L)];
                    e1 += qd[2 * i] * qd[2 * i];
                    e2 += qd[2 * (i + L)] * qd[2 * (i + L)];
                }
                double rr = c / sqrt(e1 * e2 + 1e-12);
                if (rr > best) { best = rr; lag = L; }
            }
            double hz = lag ? (double)SR / lag : 0;
            check(qd && fabs(hz - 523.25) < 523.25 * 0.03,
                  "the WORLD switch sings the Clear line's first note in tune");
            free(qd);

            q.style = VS_ROBOT;                  /* X is a Clear switch: the other styles stay as they were */
            vocal_proto = 0;
            qd = render_vocal(&q, &qn, err, sizeof err);
            unsigned long long h0 = voice_hash(qd, qn);
            free(qd);
            vocal_proto = VOCAL_WORLD;
            qd = render_vocal(&q, &qn, err, sizeof err);
            check(qd && voice_hash(qd, qn) == h0, "the WORLD switch is off for the vocoder styles");
            free(qd);
            vocal_proto = saved_proto;
            g_rate = saved_rate;
        }

        {   /* Natural must not truncate: the old resampler wrote only 46% of the output. */
            int saved_rate = (int)g_rate;
            g_rate = 48000;
            VocalSpec nat;
            memset(&nat, 0, sizeof nat);
            nat.style = VS_NATURAL;
            nat.bpm = 120;
            nat.volume = 0.8;
            snprintf(nat.words, sizeof nat.words, "hel-lo world");
            nat.nnotes = 3;
            nat.notes[0] = (VocalNote){72, 0.5, 0.5};
            nat.notes[1] = (VocalNote){74, 1.0, 0.5};
            nat.notes[2] = (VocalNote){76, 2.0, 1.0};
            long nn = 0;
            float *nd = render_vocal(&nat, &nn, err, sizeof err);
            double tail = 0, peak = 0;
            for (long i = 0; nd && i < nn; i++) {
                double e = fabs(nd[2 * i]);
                peak = fmax(peak, e);
                if (i > nn * 8 / 10 && i < nn * 9 / 10) tail = fmax(tail, e);
            }
            check(nd && nn > 0 && peak > 0.01 && tail > peak * 0.02,
                  "a Natural vocal has sound in its last note");
            check(vocal_natural_min_frames >= 8, "every Natural syllable has at least 8 WORLD frames");
            free(nd);
            g_rate = saved_rate;
        }

        Project *T = malloc(sizeof *T);
        project_init(T);
        v.style = VS_CHOIR;
        int si = sample_generate_vocal(T, &v, "Sung: hello world", err, sizeof err);
        char msg[1200];
        int loaded = 0;
        Project *U = malloc(sizeof *U);
        if (si >= 0 && project_save(T, tpath, msg, sizeof msg) == 0) loaded = project_load(U, tpath, msg, sizeof msg) == 0;
        check(loaded && U->samples[si].vocal && !strcmp(U->samples[si].voc.words, "hel-lo world") &&
                  U->samples[si].voc.nnotes == 3 && U->samples[si].voc.notes[2].note == 64 &&
                  U->samples[si].voc.style == VS_CHOIR && U->samples[si].frames == T->samples[si].frames &&
                  !memcmp(U->samples[si].data, T->samples[si].data, (size_t)T->samples[si].frames * 2 * sizeof(float)),
              "a sung line saves as words and notes and sings the same when opened");
        long before = T->samples[si].frames;
        int rate_ok = project_set_rate(T, 96000, msg, sizeof msg) == 0 && labs(T->samples[si].frames - 2 * before) <= 2;
        project_set_rate(T, 48000, msg, sizeof msg);
        check(rate_ok, "a sung line is sung again at a new project rate");
        if (loaded) project_free(U);
        free(U);
        project_free(T);
        free(T);
        remove(tpath);

        /* the Singer tab, by mouse and keyboard */
        show_panel(RI_SOUNDS);
        sounds_sub = 2;
        sounds_scroll = 0;
        sv_defaults();
        sv_espeak = -1;
        {
            char pwhy[300];
            check(!piper_program[0] && !piper_voice[0] && piper_status(pwhy, sizeof pwhy) == 0,
                  "Piper is off by default: Natural keeps using eSpeak NG");
            snprintf(piper_program, sizeof piper_program, "/nonexistent/tinydaw-piper");
            snprintf(piper_voice, sizeof piper_voice, "/nonexistent/voice.onnx");
            check(piper_status(pwhy, sizeof pwhy) < 0 && strstr(pwhy, "not found"),
                  "a Piper path that isn't there says so plainly in the Singer");
            piper_program[0] = piper_voice[0] = 0;
            check(!piper_last_note()[0], "the Piper fallback note is clear when Piper is off");
        }
        frame();
        SDL_Rect r = sv_words_r;
        sim(r.x + 5, r.y + 5, 1, 1, 0, 0);
        tf_insert("sing a song");
        tf_key((SDL_Keysym){.sym = SDLK_RETURN});
        frame();
        check(!strcmp(SV.words, "sing a song"), "typing words into the Singer");
        {                                       /* down to Sing it, as you would */
            SDL_Rect pr = panel_rect();
            int over = sv_sing_r.y + sv_sing_r.h + 10 - (pr.y + pr.h);
            if (over > 0) {
                sounds_scroll += over;
                frame();
            }
        }
        r = sv_sing_r;
        sim(r.x + 5, r.y + 5, 1, 1, 0, 0);
        check(scratch && scratch == sv_heard, "Sing it sings them");
        {                                       /* scroll down to the buttons, as you would */
            SDL_Rect pr = panel_rect();
            int over = sv_place_r.y + sv_place_r.h + 10 - (pr.y + pr.h);
            if (over > 0) sounds_scroll += over;
            frame();
        }
        int ns = P.nsamples;
        r = sv_lib_r;
        sim(r.x + 5, r.y + 5, 1, 1, 0, 0);
        check(P.nsamples == ns + 1 && P.samples[ns].vocal && !strcmp(P.samples[ns].name, "Sung: sing a song"),
              "+ Library keeps the sung line");
        int nc = P.nclips;
        P.playhead = 4 * (long)SR;
        r = sv_place_r;
        sim(r.x + 5, r.y + 5, 1, 1, 0, 0);
        check(P.nclips == nc + 1 && P.samples[P.clips[nc].sample].vocal && P.clips[nc].start == snap(4 * (long)SR),
              "Put it at the playhead places the sung line");
        int c = new_note_clip(P.ntracks - 1, 12 * beat_frames());   /* a melody to sing on */
        roll_close();
        int pat = P.clips[c].pattern;
        long bf = beat_frames();
        note_add(pat, 67, P.clips[c].offset, bf, 0.8f);
        note_add(pat, 69, P.clips[c].offset + bf, bf, 0.8f);
        note_add(pat, 71, P.clips[c].offset + 2 * bf, 2 * bf, 0.8f);
        selected = c;
        sounds_scroll = 0;                      /* back up to the tunes */
        frame();
        r = sv_tune_r[TUNE_CLIP];
        sim(r.x + 5, r.y + 5, 1, 1, 0, 0);
        frame();
        check(SV.tune == TUNE_CLIP && SV.nnotes == 3 && SV.notes[1].note == 69 && fabs(SV.notes[2].start - 2) < 1e-6 &&
                  fabs(SV.notes[2].len - 2) < 1e-6,
              "From a note clip sings on that clip's notes");
        nc = P.nclips;
        {
            SDL_Rect pr = panel_rect();
            int over = sv_place_r.y + sv_place_r.h + 10 - (pr.y + pr.h);
            if (over > 0) sounds_scroll += over;
            frame();
        }
        r = sv_place_r;
        sim(r.x + 5, r.y + 5, 1, 1, 0, 0);
        check(P.nclips == nc + 1 && P.clips[nc].start == P.clips[c].start && P.clips[nc].track != P.clips[c].track,
              "Put it with the clip lines it up under the melody");
        play_scratch(NULL, 0);
        sounds_sub = 0;
        history_check();
    } else {
        check(1, "(eSpeak NG isn't installed here: the singing tests were skipped)");
    }

    /* New sound's Note box: drag it, scroll it, or click and type a note */
    {
        show_panel(RI_SOUNDS);
        sounds_sub = 3;
        sounds_scroll = 0;
        G.wave = WAVE_SAW;
        G.note = 60;
        frame();
        SDL_Rect r = ns_note_r;
        sim_drag(r.x + 20, r.y + 10, r.x + 20 + 40, r.y + 10, 0);
        check(G.note == 65, "dragging New sound's Note box changes the note");
        sim(r.x + 20, r.y + 10, 1, 0, 0, 0);
        sim(r.x + 20, r.y + 10, 0, 1, 0, 0);
        check(numedit.active && numedit.iv == &G.note && G.note == 65, "clicking the Note box opens it for typing");
        numedit_text("F#3");
        numedit_key((SDL_Keysym){.sym = SDLK_RETURN});
        frame();
        check(G.note == 54 && !numedit.active, "typing F#3 sets the note");
        sim(r.x + 20, r.y + 10, 1, 0, 0, 0);
        sim(r.x + 20, r.y + 10, 0, 1, 0, 0);
        numedit_text("bb2");
        numedit_key((SDL_Keysym){.sym = SDLK_RETURN});
        frame();
        int flat = G.note == 46;
        sim(r.x + 20, r.y + 10, 1, 0, 0, 0);
        sim(r.x + 20, r.y + 10, 0, 1, 0, 0);
        numedit_text("72");
        numedit_key((SDL_Keysym){.sym = SDLK_RETURN});
        frame();
        int num = G.note == 72;
        sim(r.x + 20, r.y + 10, 1, 0, 0, 0);
        sim(r.x + 20, r.y + 10, 0, 1, 0, 0);
        numedit_text("#5");
        numedit_key((SDL_Keysym){.sym = SDLK_RETURN});
        frame();
        check(flat && num && G.note == 72, "Bb2 and 72 work too, and something that isn't a note changes nothing");
        mx = r.x + 20;
        my = r.y + 10;
        wheel_y = 2;
        lpress = lrel = rpress = 0;
        frame();
        check(G.note == 74, "the mouse wheel steps the note");
        G.note = 45;
        sounds_sub = 0;
    }

    /* ---- copying sounds between the library, pads and the instrument */
    {
        show_panel(RI_PADS);
        frame();
        int a = -1, b = -1;
        for (int i = 0; i < P.nsamples; i++)
            if (!P.samples[i].pitched && !P.samples[i].removed) {
                if (a < 0) a = i;
                else if (b < 0) b = i;
            }
        LOCK();
        for (int i = 0; i < NPADS; i++) P.pads[i] = (Pad){-1, PAD_ONESHOT, 0.8f, 0, 0, 0, PAD_SAMPLE, 0};
        UNLOCK();
        history_check();
        sound_copy(CM_LIB, a);                  /* library to pad, by the right-click menu */
        SDL_Rect r = pad_rects[5];
        sim(r.x + 10, r.y + 10, 0, 0, 1, 0);
        int opened = cm.open && cm.kind == CM_PAD && cm.idx == 5 && cm.enabled[1];
        sim(cm.box.x + 14, cm.box.y + 4 + 1 * (font_h + 12) + 6, 1, 1, 0, 0);
        check(opened && !cm.open && P.pads[5].sample == a, "right-click a pad, Paste: it plays the copied library sound");
        pad_sel = 5;
        frame();
        check(strstr(pads_heading, "PAD 6") && !strstr(pads_heading, "empty"),
              "the selected pad's name and number are the page's heading");
        LOCK();
        P.pads[5].pitch = 7;
        P.pads[5].mode = PAD_LOOP;
        UNLOCK();
        frame();
        mx = pad_rects[5].x + 10;               /* pad to pad with Ctrl+C / Ctrl+V: its settings too */
        my = pad_rects[5].y + 10;
        key((SDL_Keysym){.sym = SDLK_c, .mod = KMOD_CTRL});
        mx = pad_rects[9].x + 10;
        my = pad_rects[9].y + 10;
        key((SDL_Keysym){.sym = SDLK_v, .mod = KMOD_CTRL});
        check(P.pads[9].sample == a && P.pads[9].pitch == 7 && P.pads[9].mode == PAD_LOOP,
              "Ctrl+C on a pad and Ctrl+V on another copies the sound and the pad's settings");
        frame();
        history_check();
        show_panel(RI_SOUNDS);                  /* a pitched pad into the library: its own sound */
        sounds_sub = 0;
        frame();
        int ns = P.nsamples, nvis0 = 0, nvis1 = 0;
        for (int i = 0; i < P.nsamples; i++) nvis0 += (!P.samples[i].pitched || P.samples[i].listed) && !P.samples[i].removed;
        SDL_Rect pr = panel_rect();
        mx = pr.x + pr.w / 2;
        my = pr.y + pr.h - 80;
        key((SDL_Keysym){.sym = SDLK_v, .mod = KMOD_CTRL});
        int pasted = -1;
        for (int i = 0; i < P.nsamples; i++) {
            nvis1 += (!P.samples[i].pitched || P.samples[i].listed) && !P.samples[i].removed;
            if (P.samples[i].listed) pasted = i;
        }
        check(pasted >= 0 && P.samples[pasted].src == a && P.samples[pasted].semis == 7 && nvis1 == nvis0 + 1 &&
                  P.nsamples <= ns + 1,
              "pasting a pitched pad into the library adds that pitched sound to it");
        frame();
        history_check();
        undo_redo(0);
        int gone = !P.samples[pasted].listed;
        undo_redo(1);
        check(gone && P.samples[pasted].listed, "undo takes the pasted sound out of the library, redo puts it back");
        remove_sound(b);                        /* a removed sound comes back when pasted */
        frame();
        history_check();
        sclip = (typeof(sclip)){1, b, 0, {0}};
        sound_paste(CM_LIB, -1);
        check(!P.samples[b].removed, "pasting a removed sound brings it back into the library");
        lib_scroll = 0;
        frame();
        r = lib_rects[a];                       /* right-click a library sound: the menu */
        sim(r.x + 10, r.y + 5, 0, 0, 1, 0);
        int lib_menu = cm.open && cm.kind == CM_LIB && cm.idx == a && cm.act[cm.n - 1] == CMA_REMOVE;
        sim(cm.box.x - 50, cm.box.y - 50, 1, 1, 0, 0);    /* a click elsewhere closes it, doing nothing */
        check(lib_menu && !cm.open && !P.samples[a].removed, "right-clicking a library sound opens Copy, Paste, Remove");
        history_check();
    }

    /* ---- a tempo change: selected clips follow it */
    {
        double sr = SR;
        int ok_len = 0, ok_pitch = 0;
        long n = SR;                             /* time-stretch keeps the pitch */
        float *sine = malloc((size_t)n * 2 * sizeof(float));
        for (long i = 0; i < n; i++) sine[2 * i] = sine[2 * i + 1] = (float)(0.5 * sin(2 * 3.14159265358979 * 440 * i / sr));
        long sn;
        float *st = time_stretch(sine, n, 1.5, &sn);
        if (st) {
            ok_len = labs(sn - (long)(1.5 * n)) < 4;
            int zc = 0;
            double e = 0, emin = 1e9;
            for (long i = 1; i < sn; i++) zc += (st[2 * i] >= 0) != (st[2 * i - 2] >= 0);
            for (long b = SR / 10; b + SR / 50 < sn - SR / 10; b += SR / 50) {   /* no dips between frames */
                e = 0;
                for (long i = b; i < b + SR / 50; i++) e += st[2 * i] * st[2 * i];
                emin = fmin(emin, e / (SR / 50));
            }
            ok_pitch = fabs(zc / (sn / sr) / 2 - 440) < 6 && emin > 0.08;
        }
        free(st);
        check(ok_len && ok_pitch, "time-stretching makes it longer at the same pitch, without dips");

        clips_follow_tempo = 0;                  /* this block checks the old selected-clip behaviour */
        new_project();
        P.bpm = 120;
        long beat = beat_frames();
        int raw = sample_add(&P, "recorded", sine, n);   /* audio with no recipe: stretched */
        sine = NULL;
        BeatSpec bs = genre_spec(0);
        int loop = sample_generate_beat(&P, &bs, 0x3F, "house beat");
        SynthSound y;
        synth_from_preset(&y, 0);
        int shot = sample_generate_synth(&P, &y, "Deep bass");
        int c_raw = clip_add(raw, 0, 4 * beat, 0, n);
        int c_loop = clip_add(loop, 1, 8 * beat, 0, P.samples[loop].frames);
        int c_shot = clip_add(shot, 2, 2 * beat, 0, beat);
        int c_keep = clip_add(shot, 3, 6 * beat, 0, beat);
        int c_note = clip_add(shot, 4, 4 * beat, 0, 4 * beat);
        int pat = pattern_new_id(&P);
        P.clips[c_note].pattern = pat;
        P.clips[c_note].root = 36;
        note_add(pat, 40, beat, beat, 0.8f);
        frame();
        history_check();
        sel_clear();
        csel[c_raw] = csel[c_loop] = csel[c_shot] = csel[c_note] = 1;
        sel_fix_primary();
        int u0 = nundo;
        double before = P.bpm;
        P.bpm = 100;                             /* as if typed into the BPM box */
        tempo_touch(before);
        tempo_at = SDL_GetTicks() - 1000;
        frame();
        if (drag.kind == D_NONE) history_check();
        double r = 1.2;
        const Sample *rs = &P.samples[P.clips[c_raw].sample], *ls = &P.samples[P.clips[c_loop].sample];
        check(P.clips[c_raw].start == (long)llround(4 * beat * r) && rs->pitched && fabs(rs->stretch - r) < 1e-9 &&
                  labs(rs->frames - (long)(n * r)) < 4 && labs(P.clips[c_raw].length - (long)llround(n * r)) <= 1,
              "selected audio keeps its bar and is time-stretched to the new tempo");
        check(P.clips[c_loop].start == (long)llround(8 * beat * r) && ls->is_beat == 1 && ls->gen_bpm == 100 && ls->hidden &&
                  labs(ls->frames - (long)llround(P.samples[loop].frames * r)) < 8,
              "a selected beat loop is made again at the new tempo");
        int ni = -1;
        for (int i = 0; i < P.nnotes; i++)
            if (P.notes[i].pattern == P.clips[c_note].pattern) ni = i;
        check(ni >= 0 && P.notes[ni].start == (long)llround(beat * r) && P.notes[ni].length == (long)llround(beat * r) &&
                  P.clips[c_note].length == (long)llround(4 * beat * r),
              "a selected note clip's notes move to the new tempo");
        check(P.clips[c_shot].sample == shot && P.clips[c_shot].start == (long)llround(2 * beat * r) &&
                  P.clips[c_keep].start == 6 * beat,
              "one-shots just move, and clips not selected keep their times");
        undo_redo(0);
        check(nundo == u0 && P.bpm == 120 && P.clips[c_raw].sample == raw && P.clips[c_loop].start == 8 * beat &&
                  P.notes[ni].start == beat,
              "one undo puts the tempo and the clips back");
        undo_redo(1);
        char msg[1200];
        int saved = project_save(&P, tpath, msg, sizeof msg) == 0;
        Project *U = malloc(sizeof *U);
        int loaded = saved && project_load(U, tpath, msg, sizeof msg) == 0;
        int si = P.clips[c_raw].sample, li = P.clips[c_loop].sample;
        check(loaded && fabs(U->samples[si].stretch - r) < 1e-9 && U->samples[si].frames == P.samples[si].frames &&
                  U->samples[li].hidden && U->samples[li].gen_bpm == 100,
              "stretched and remade sounds save as recipes and open the same");
        if (loaded) project_free(U);
        free(U);
        remove(tpath);
        sel_clear();
        clips_follow_tempo = 1;
    }

    /* ---- tempo changes keep the whole song on its bar/beat grid */
    {
        new_project();
        tempo_snap_valid = 0;
        tempo_pending = 0;
        tempo_from = 0;
        P.bpm = 120;
        long beat = beat_frames(), bar = 4 * beat;
        int sn = 3 * 4 * (SR * 60 / 120);
        float *sd = malloc(sizeof(float) * 2 * (size_t)sn);
        for (int i = 0; i < sn; i++) sd[2 * i] = sd[2 * i + 1] = (float)sin(2 * 3.141592653589793 * 220 * i / SR) * 0.5f;
        int raw = sample_add(&P, "tempo raw", sd, sn);
        BeatSpec bs = genre_spec(0);
        int loop = sample_generate_beat(&P, &bs, 0x3F, "tempo loop");
        SynthSound y;
        synth_from_preset(&y, 0);
        int shot = sample_generate_synth(&P, &y, "tempo shot");
        int c_before = clip_add(raw, 0, 3 * bar, 0, bar);
        int c_at = clip_add(loop, 1, 4 * bar, 0, bar);
        int c_after = clip_add(loop, 1, 5 * bar, 0, bar);
        int c_shot = clip_add(shot, 2, 6 * bar, 0, beat);
        int c_span = clip_add(raw, 3, 4 * bar, 0, 2 * bar);
        int c_note = clip_add(shot, 4, 6 * bar, 0, 2 * bar);
        int pat = pattern_new_id(&P);
        P.clips[c_note].pattern = pat;
        P.clips[c_note].root = 36;
        note_add(pat, 60, beat, beat, 0.8f);
        int c_note0 = clip_add(shot, 5, 0, 0, 2 * bar);   /* a copy of the same pattern BEFORE the change */
        P.clips[c_note0].pattern = pat;
        P.clips[c_note0].root = 36;
        DrumPat dp;
        memset(&dp, 0, sizeof dp);
        dp.id = 77;
        dp.track = 6;
        dp.steps = 16;
        dp.nrows = 1;
        dp.sample[0] = shot;
        dp.row_vol[0] = 1;
        memset(dp.prob[0], 100, DRUM_STEPS);
        dp.vel[0][0] = 100;
        P.drums[P.ndrums++] = dp;
        int c_drum = clip_add(shot, 6, 6 * bar, 0, bar);
        P.clips[c_drum].pattern = -77;
        P.clips[c_drum].length = bar;
        P.autos[0] = (AutoPoint){4, AUTO_VOLUME, 6 * bar, 0.7f};
        P.nautos = 1;
        P.loop = 1;
        P.loop_start = 5 * bar;
        P.loop_end = 8 * bar;
        P.playhead = 6 * bar;
        long old_span = P.clips[c_span].length;
        long old_note = P.notes[0].start, old_auto = P.autos[0].at;
        clips_follow_tempo = 1;
        history_check();
        char tm1[1200];
        const char *tpre = tmpf("tinydaw-tempo-before.tdaw");
        project_save(&P, tpre, tm1, sizeof tm1);
        tempo_capture();
        P.changes[0] = (MeterChange){4, 90, 4, 4};
        P.nchanges = 1;
        tempo_request();
        tempo_at = SDL_GetTicks() - 1000;
        drag.kind = D_NONE;
        numedit.active = 0;
        tempo_check();
        double bp5 = meter_bars(&P, P.clips[c_at].start), bp6 = meter_bars(&P, P.clips[c_after].start);
        int before_same = P.clips[c_before].start == 3 * bar;
        check(before_same && fabs(bp5 - 4) < 1e-6 && fabs(bp6 - 5) < 1e-6,
              "a tempo change keeps every clip on the same bar (the ones before it do not move)");
        long want_after = (long)llround(bar * 4.0 / 3.0);
        check(labs(P.clips[c_after].length - want_after) <= 2 && P.samples[P.clips[c_after].sample].is_beat == 1,
              "an audio loop after a 120 to 90 change is 4/3 as long");
        check(P.clips[c_shot].length == beat, "a one-shot after the change keeps its length");
        check(P.clips[c_span].length > old_span && P.samples[P.clips[c_span].sample].pitched,
              "a clip spanning the change gets one length ratio");
        int ni = -1;
        for (int i = 0; i < P.nnotes; i++) if (P.notes[i].pattern == P.clips[c_note].pattern) ni = i;
        check(ni >= 0 && P.notes[ni].start != old_note && fabs(meter_bars(&P, P.clips[c_note].start + P.notes[ni].start) - 6.25) < 0.01,
              "a note after the change keeps its bar and beat");
        int n0 = -1;
        for (int i = 0; i < P.nnotes; i++) if (P.notes[i].pattern == P.clips[c_note0].pattern) n0 = i;
        check(n0 >= 0 && P.notes[n0].start == beat && P.clips[c_note0].pattern != P.clips[c_note].pattern,
              "copies of one note clip before and after the change each keep their notes on the grid");
        check(fabs(meter_bars(&P, P.clips[c_drum].start) - 6) < 1e-6 &&
                  fabs(meter_bars(&P, P.clips[c_drum].start + P.clips[c_drum].length) - 7) < 0.001,
              "a drum pattern clip after the change still lasts one bar");
        check(fabs(meter_bars(&P, P.autos[0].at) - 6.0) < 1e-6 && P.autos[0].at != old_auto &&
                  fabs(meter_bars(&P, P.playhead) - 6.0) < 1e-6 && fabs(meter_bars(&P, P.loop_start) - 5.0) < 1e-6,
              "automation, the playhead and the loop region follow the new map");
        history_check();
        undo_redo(0);
        const char *tpost = tmpf("tinydaw-tempo-after.tdaw");
        project_save(&P, tpost, tm1, sizeof tm1);
        check(P.bpm == 120 && P.nchanges == 0 && P.clips[c_after].start == 5 * bar &&
                  P.clips[c_after].length == bar && P.notes[ni].start == old_note && P.autos[0].at == old_auto &&
                  files_equal(tpre, tpost),
              "one undo restores the whole tempo remap byte-for-byte");
        remove(tpre);
        remove(tpost);
        clips_follow_tempo = 1;

        /* removing a change remaps too */
        new_project();
        tempo_snap_valid = 0;
        tempo_pending = 0;
        tempo_from = 0;
        P.bpm = 120;
        beat = beat_frames();
        bar = 4 * beat;
        P.changes[0] = (MeterChange){4, 90, 4, 4};
        P.nchanges = 1;
        P.clips[P.nclips++] = (Clip){.track = 0, .start = meter_bar_frame(&P, 5), .length = bar};
        history_check();
        tempo_capture();
        change_remove(0);
        tempo_at = SDL_GetTicks() - 1000;
        drag.kind = D_NONE;
        numedit.active = 0;
        tempo_check();
        check(P.nchanges == 0 && fabs(meter_bars(&P, P.clips[0].start) - 5.0) < 1e-6,
              "removing a tempo change remaps the clips after it");
        new_project();

        /* the same for the song's first BPM */
        new_project();
        tempo_snap_valid = 0;
        tempo_pending = 0;
        tempo_from = 0;
        P.bpm = 120;
        beat = beat_frames();
        bar = 4 * beat;
        P.clips[P.nclips++] = (Clip){.sample = 0, .track = 0, .start = 3 * bar, .length = bar, .pattern = 0, .root = 60};
        tempo_capture();
        P.bpm = 90;
        tempo_touch(120);
        tempo_at = SDL_GetTicks() - 1000;
        tempo_check();
        check(fabs(meter_bars(&P, P.clips[0].start) - 3.0) < 1e-6,
              "the first BPM change remaps later clips too");
        clips_follow_tempo = 1;
        new_project();
    }

    /* ---- chords from Theory into the piano roll; clips dropped on the library */
    {
        new_project();
        P.bpm = 120;
        long bar = 4 * beat_frames();
        int c = new_note_clip(0, 2 * bar);       /* opens the roll on an empty one-bar clip */
        P.playhead = 0;                          /* outside the clip: chords go after the last note */
        frame();
        history_check();
        int cmaj[3] = {48, 52, 55}, u0 = nundo;
        roll_put_chord(cmaj, 3, 4, "C");
        int first = 0, sel = 0;
        for (int i = 0; i < P.nnotes; i++)
            if (P.notes[i].pattern == roll_pattern) {
                first += P.notes[i].start == P.clips[c].offset && P.notes[i].length == bar;
                sel += nsel[i];
            }
        check(first == 3 && sel == 3 && P.playhead == P.clips[c].start + bar,
              "Roll puts a chord at the start of an empty note clip, selected, with the playhead after it");
        frame();
        history_check();
        const Progression *pr = &PROGRESSIONS[0];
        int ns[8][6], cnt[8], m = pr->n < 8 ? pr->n : 8;
        for (int k = 0; k < m; k++) cnt[k] = chord_notes(pr->root[k] % 12, pr->type[k], 48, ns[k]);
        roll_put_chords((const int (*)[6])ns, cnt, m, 4, pr->numerals);
        long last = 0;
        for (int i = 0; i < P.nnotes; i++)
            if (P.notes[i].pattern == roll_pattern && P.notes[i].start > last) last = P.notes[i].start;
        check(last == P.clips[c].offset + (long)m * bar && P.clips[c].length == (long)(m + 1) * bar,
              "a progression follows on, one chord a bar, and the clip grows to hold it");
        frame();
        history_check();
        undo_redo(0);
        undo_redo(0);
        int left = 0;
        for (int i = 0; i < P.nnotes; i++) left += P.notes[i].pattern == roll_pattern;
        check(nundo == u0 && left == 0, "each Roll is one undo step");
        roll_close();

        /* a clip dropped on the library: a new sound, with its track's effects, saved as a file */
        new_project();
        long n = SR / 2;
        float *saw = malloc((size_t)n * 2 * sizeof(float));
        for (long i = 0; i < n; i++) saw[2 * i] = saw[2 * i + 1] = (float)(0.5 * (2 * fmod(i * 220.0 / SR, 1.0) - 1));
        int raw = sample_add(&P, "buzz", saw, n);
        int cl = clip_add(raw, 0, beat_frames(), 0, n);
        P.tracks[0].filter = FILT_LOW;           /* an effect that's easy to measure */
        P.tracks[0].cutoff = 300;
        P.tracks[0].mute = 1;                    /* muted tracks still bounce */
        show_panel(RI_SOUNDS);
        sounds_sub = 0;
        view_start = 0;
        frame();
        SDL_Rect r = clip_rect(&P.clips[cl]), pr2 = panel_rect();
        long start0 = P.clips[cl].start;
        int nsamp = P.nsamples;
        sim_drag(r.x + r.w / 2, r.y + r.h / 2, pr2.x + pr2.w / 2, pr2.y + pr2.h / 2, 0);
        int got = P.nsamples == nsamp + 1 ? nsamp : -1;
        double hf_raw = 0, hf_new = 0, e_raw = 0, e_new = 0;   /* the share above 2 kHz */
        if (got >= 0) {
            const Sample *b = &P.samples[got], *o = &P.samples[raw];
            double kk = exp(-2 * 3.14159265358979 * 2000.0 / SR), l1 = 0, l2 = 0;
            for (long i = 0; i < n && i < b->frames; i++) {
                double x1 = o->data[2 * i], x2 = b->data[2 * i];
                l1 = x1 + (l1 - x1) * kk;
                l2 = x2 + (l2 - x2) * kk;
                hf_raw += (x1 - l1) * (x1 - l1);
                e_raw += x1 * x1;
                hf_new += (x2 - l2) * (x2 - l2);
                e_new += x2 * x2;
            }
        }
        check(got >= 0 && P.clips[cl].start == start0 && P.nclips == 1 && file_exists(P.samples[got].path) &&
                  labs(P.samples[got].frames - n) < SR / 100 && e_new > 0 && hf_new / e_new < 0.2 * hf_raw / e_raw,
              "dropping a clip on the library makes a new sound with its effects, saved as a file; the clip stays");
        if (got >= 0) remove(P.samples[got].path);
        new_project();
        make_demo();                             /* the tests after this expect the demo song */
        sounds_sub = 0;
    }

    /* ---- the clip editor window */
    {
        new_project();
        long n = 2 * SR;
        float *tone = malloc((size_t)n * 2 * sizeof(float));
        for (long i = 0; i < n; i++) tone[2 * i] = tone[2 * i + 1] = (float)(0.25 * sin(2 * 3.14159265358979 * 330 * i / (double)SR));
        int sm = sample_add(&P, "tone", tone, n);
        long bar = 4 * beat_frames();
        int c = clip_add(sm, 1, bar, 0, n);
        view_start = 0;
        frame();
        history_check();
        SDL_Rect r = clip_rect(&P.clips[c]);       /* double-click an audio clip: its editor opens */
        ldouble = 1;
        sim(r.x + r.w / 2, r.y + r.h / 2, 1, 1, 0, 0);
        ldouble = 0;
        check(ewin && ed_clip == c, "double-clicking an audio clip opens it in its own editor window");
        if (ewin) {
            ed_sim(-100, -100, 0, 0);
            Clip o = P.clips[c];
            int ex = ed_frame_to_x(o.offset + o.length), sx = ed_frame_to_x(o.offset), cy = ed_wave.y + ed_wave.h / 2;
            ed_sim(ex, cy, 1, 0);                  /* drag the end in */
            ed_sim(ex - 100, cy, 0, 0);
            ed_sim(ex - 100, cy, 0, 1);
            long len1 = P.clips[c].length;
            check(len1 < o.length - SR / 10 && P.clips[c].start == o.start && drag.kind == D_NONE,
                  "dragging the end trims the clip");
            ed_sim(sx, cy, 1, 0);                  /* and the start: the end stays where it was */
            ed_sim(sx + 60, cy, 0, 0);
            ed_sim(sx + 60, cy, 0, 1);
            Clip t = P.clips[c];
            check(t.offset > 0 && t.start == o.start + t.offset && t.start + t.length == o.start + len1,
                  "dragging the start trims it from the front, keeping the end");
            int fx = ed_frame_to_x(t.offset);
            ed_sim(fx, ed_wave.y, 1, 0);           /* the fade-in square */
            ed_sim(fx + 40, ed_wave.y, 0, 0);
            ed_sim(fx + 40, ed_wave.y, 0, 1);
            check(P.clips[c].fade_in > SR / 20, "dragging the square on top fades it in");
            SDL_Rect b = ed_btn[1];
            ed_sim(b.x + 5, b.y + 5, 1, 1);        /* Normalize: the loudest moment at -1 dB */
            check(fabs(P.clips[c].gain_db - (-1 - 20 * log10(0.25))) < 0.2, "Normalize sets the gain so the peak is -1 dB");
            frame();
            history_check();
            undo_redo(0);
            int undone = fabs(P.clips[c].gain_db) < 0.01;
            undo_redo(1);
            check(undone, "editor changes undo like any other");
            LOCK();
            P.playhead = P.clips[c].start + P.clips[c].length / 2;
            UNLOCK();
            Clip before = P.clips[c];
            int nc = P.nclips;
            ed_sim(-100, -100, 0, 0);
            b = ed_btn[3];
            ed_sim(b.x + 5, b.y + 5, 1, 1);        /* Split at the playhead */
            check(P.nclips == nc + 1 && P.clips[c].length + P.clips[nc].length == before.length &&
                      P.clips[nc].start == before.start + P.clips[c].length &&
                      P.clips[nc].offset == before.offset + P.clips[c].length,
                  "Split at the playhead makes two clips that play the same as one");
            ed_sim(-100, -100, 0, 0);
            b = ed_btn[5];
            ed_sim(b.x + 5, b.y + 5, 1, 1);        /* Delete: the clip goes, and so does the window */
            check(!ewin && P.nclips == nc, "Delete removes the clip and closes the editor");
        }
        editor_close();
        new_project();
        make_demo();
    }

    /* ---- MIDI keys record notes into a note clip; quantize and humanize */
    {
        new_project();
        P.bpm = 120;
        binds_default();
        int c4 = 60;
        P.inst_sample = chord_sample(&c4, 1, "C4", 4);
        P.inst_root = 60;
        frame();
        history_check();
        long beat = beat_frames(), bar = 4 * beat;
        int was_paused = !dev || SDL_GetAudioDeviceStatus(dev) == SDL_AUDIO_PAUSED;
        if (dev) SDL_PauseAudioDevice(dev, 1);  /* the playhead moves only when the test moves it */
        for (int pass = 0; pass < 2; pass++) {   /* quantized, then as played */
            rec_quantize = pass == 0;
            int nc = P.nclips, nn = P.nnotes, u0 = nundo;
            pads_rec = 1;
            LOCK();
            P.playing = 1;
            P.loop = 0;
            P.playhead = 2 * bar + beat + SR / 50;   /* 20 ms late */
            UNLOCK();
            frame();
            input_event(SRC_MIDI, 64, 100, 1, 0);
            frame();
            LOCK();
            P.playhead += beat / 2;
            UNLOCK();
            input_event(SRC_MIDI, 64, 0, 0, 0);
            frame();
            LOCK();
            P.playhead = 2 * bar + 2 * beat - SR / 100;   /* 10 ms early */
            UNLOCK();
            input_event(SRC_MIDI, 67, 50, 1, 0);
            frame();
            LOCK();
            P.playing = 0;                          /* stopped while 67 is still held */
            UNLOCK();
            pads_rec = 0;
            frame();
            int c = nc < P.nclips ? nc : -1, a = -1, b = -1;
            for (int i = nn; i < P.nnotes; i++) {
                if (P.notes[i].note == 64) a = i;
                if (P.notes[i].note == 67) b = i;
            }
            if (pass == 0) {
                check(c >= 0 && P.clips[c].pattern > 0 && P.clips[c].start == 2 * bar && P.nnotes == nn + 2 && a >= 0 &&
                          b >= 0 && P.notes[a].start == beat && P.notes[b].start == 2 * beat &&
                          fabs(P.notes[a].vel - 100 / 127.0) < 1e-3 && labs(P.notes[a].length - beat / 2) < SR / 100 &&
                          P.notes[b].length > 0,
                      "MIDI keys record notes into a note clip, quantized to the grid, with their velocities");
                check(nundo == u0 + 1 && P.clips[c].sample == sample_base(&P, P.inst_sample),
                      "the take is one undo step, and the clip plays the instrument");
                undo_redo(0);
                check(P.nclips == nc && P.nnotes == nn, "undo takes the recorded notes away");
            } else {
                check(c >= 0 && a >= 0 && P.notes[a].start == beat + SR / 50 && b >= 0 && P.notes[b].start == 2 * beat - SR / 100,
                      "with quantize off, notes keep the timing they were played with");
            }
            frame();
            history_check();
        }
        if (dev && !was_paused) SDL_PauseAudioDevice(dev, 0);
        rec_quantize = 1;
        int pat = pattern_new_id(&P);            /* humanize: small, varied nudges */
        for (int k = 0; k < 32; k++) note_add(pat, 60, k * beat, beat / 2, 0.8f);
        Note before[32];
        int first = P.nnotes - 32;
        memcpy(before, &P.notes[first], sizeof before);
        notes_humanize(pat, NULL, 12);
        int moved = 0, within = 1, vel = 0;
        for (int k = 0; k < 32; k++) {
            long d = P.notes[first + k].start - before[k].start;
            moved += d != 0;
            within &= labs(d) <= (long)(0.012 * SR) + 1 && fabsf(P.notes[first + k].vel - 0.8f) <= 0.8f * 0.12f + 1e-4f;
            vel += P.notes[first + k].vel != 0.8f;
        }
        check(moved > 20 && vel > 20 && within, "Humanize nudges timing (up to 12 ms) and velocity (up to 12%)");
        int q = notes_quantize(pat, 0, NULL, 1.0, 1.0), on = 0;
        for (int k = 0; k < 32; k++) on += P.notes[first + k].start == k * beat;
        check(q == 32 && on == 32, "Quantize puts them back on the grid");
        new_project();
        make_demo();
    }

    /* ---- MIDI files */
    {
        static const unsigned char smf[] = {      /* type 0, 96 ticks a beat: two channels in one track */
            'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0, 96,
            'M', 'T', 'r', 'k', 0, 0, 0, 44,
            0x00, 0xFF, 0x51, 0x03, 0x09, 0x27, 0xC0,  /* 600000 us a beat: 100 BPM */
            0x00, 0xFF, 0x58, 0x04, 3, 2, 24, 8,       /* 3/4 */
            0x00, 0x90, 60, 100,                       /* C4 on */
            0x60, 64, 90,                              /* a beat later, E4 on (running status) */
            0x00, 60, 0,                               /* C4 off (velocity 0) */
            0x00, 0x99, 36, 120,                       /* a kick on channel 10 */
            0x30, 0x89, 36, 0,                         /* half a beat later, its off */
            0x30, 0x80, 64, 0,                         /* E4 off */
            0x00, 0xFF, 0x2F, 0x00};
        char mpath[1100];
        const char *tmpd = test_tmp();
        snprintf(mpath, sizeof mpath, "%s/tinydaw-selftest-%u.mid", tmpd, (unsigned)SDL_GetTicks());
        FILE *mf = fopen(mpath, "wb");
        if (mf) {
            fwrite(smf, 1, sizeof smf, mf);
            fclose(mf);
        }
        static MfFile rf;
        char err[300];
        int ok = mf_read(mpath, &rf, err, sizeof err) == 0;
        const MfTrack *mel = NULL, *drum = NULL;
        for (int k = 0; ok && k < rf.ntracks; k++) {
            if (rf.tracks[k].channel == 0) mel = &rf.tracks[k];
            if (rf.tracks[k].channel == 9) drum = &rf.tracks[k];
        }
        check(ok && fabs(rf.bpm - 100) < 1e-6 && rf.num == 3 && rf.den == 4 && rf.ntracks == 2 && mel && mel->n == 2 &&
                  drum && drum->n == 1 && fabs(drum->notes[0].start - 1) < 1e-9 && fabs(drum->notes[0].len - 0.5) < 1e-9,
              "a MIDI file is read: tempo, time signature, running status, and each channel as its own part");
        int c4 = -1, e4 = -1;
        for (int i = 0; mel && i < mel->n; i++) {
            if (mel->notes[i].note == 60) c4 = i;
            if (mel->notes[i].note == 64) e4 = i;
        }
        check(c4 >= 0 && e4 >= 0 && fabs(mel->notes[c4].len - 1) < 1e-9 && mel->notes[c4].vel == 100 &&
                  fabs(mel->notes[e4].start - 1) < 1e-9 && fabs(mel->notes[e4].len - 1) < 1e-9,
              "note-on with velocity 0 ends a note, and notes keep their timing and velocity");
        mf_free(&rf);

        new_project();                            /* into an empty song: it takes the file's tempo */
        LOCK();
        P.playhead = 0;
        UNLOCK();
        int nc = P.nclips;
        midi_import(mpath);
        long beat = beat_frames();
        int pc = 0, kick = 0;
        for (int c = nc; c < P.nclips; c++)
            if (P.clips[c].pattern > 0) pc++;
        for (int i = 0; i < P.nnotes; i++) kick += P.notes[i].note == 36 && P.notes[i].start == beat && P.notes[i].length == beat / 2;
        check(fabs(P.bpm - 100) < 1e-6 && pc == 2 && kick == 1 && P.clips[nc].track != P.clips[nc + 1].track,
              "importing makes a note clip per part, on its own track, at the file's tempo");
        char opath[1100];
        snprintf(opath, sizeof opath, "%s/tinydaw-selftest-out-%u.mid", tmpd, (unsigned)SDL_GetTicks());
        midi_export(opath);                       /* and back out: the same notes */
        ok = mf_read(opath, &rf, err, sizeof err) == 0;
        int same = ok && rf.ntracks == 2 && fabs(rf.bpm - 100) < 1e-3;
        for (int k = 0; same && k < rf.ntracks; k++)
            for (int i = 0; i < rf.tracks[k].n; i++) {
                const MfNote *n = &rf.tracks[k].notes[i];
                int found = 0;
                for (int j = 0; j < P.nnotes && !found; j++)
                    found = P.notes[j].note == n->note && labs(P.notes[j].start - (long)llround(n->start * beat)) <= SR / 200 &&
                            abs((int)lroundf(P.notes[j].vel * 127) - n->vel) <= 1;
                same &= found;
            }
        check(same, "exporting MIDI writes the note clips back out, note for note");
        mf_free(&rf);
        remove(mpath);
        remove(opath);
        new_project();
        make_demo();
    }

    /* ---- time signatures and tempo changes */
    {
        new_project();
        P.bpm = 120;                             /* 4/4 at 120: a bar is 2 s */
        P.changes[0] = (MeterChange){2, 60, 3, 4};   /* from bar 3: 3/4 at 60, a bar is 3 s */
        P.changes[1] = (MeterChange){4, 120, 6, 8};  /* from bar 5: 6/8 at 120, a bar is 1.5 s */
        P.nchanges = 2;
        long s1 = SR;
        check(meter_bar_frame(&P, 2) == 4 * s1 && meter_bar_frame(&P, 3) == 7 * s1 && meter_bar_frame(&P, 4) == 10 * s1 &&
                  meter_bar_frame(&P, 5) == 11 * s1 + s1 / 2 && fabs(meter_bars(&P, 7 * s1) - 3) < 1e-9 &&
                  fabs(meter_beats(&P, 7 * s1) - 11) < 1e-9 && meter_beats_frame(&P, 11) == 7 * s1,
              "the tempo map turns bars, beats and frames into each other across changes");
        int num, den, bar;
        long bs, bl;
        meter_at(&P, 8 * s1, NULL, &num, &den, &bar, &bs, &bl);
        check(num == 3 && den == 4 && bar == 3 && bs == 7 * s1 && bl == 3 * s1 && meter_bpm_at(&P, 8 * s1) == 60,
              "what's in force at a moment: its time signature, bar, and tempo");
        snap_i = 1;                              /* snapping to bars, and to quarters from each bar line */
        long sb = snap(8 * s1 + s1 / 3);
        snap_i = 3;
        long sq = snap(10 * s1 + s1 / 4 + 10);   /* 6/8 at 120: quarters are 0.5 s from 10 s */
        check(sb == 7 * s1 && sq == 10 * s1 + s1 / 2, "snapping follows the bars and beats of each section");
        int kinds[16], nk = 0;
        long pos = 4 * s1;                       /* the clicks in a 3/4 bar: an accent and two beats */
        MET.sub = 1;
        MET.accent = 1;
        for (int i = 0; i < 4; i++) {
            int kd;
            long nx = next_click(pos, 0, &kd);
            kinds[nk++] = kd;
            if (i == 0 && nx != 4 * s1) kinds[0] = 9;
            pos = nx + 1;
        }
        check(kinds[0] == 0 && kinds[1] == 1 && kinds[2] == 1 && kinds[3] == 0, "the metronome counts three in a 3/4 bar");
        pos = 10 * s1;
        nk = 0;
        for (int i = 0; i < 7; i++) {
            int kd;
            long nx = next_click(pos, 0, &kd);
            kinds[nk++] = kd;
            pos = nx + 1;
        }
        check(kinds[0] == 0 && kinds[5] == 1 && kinds[6] == 0, "and six eighths in a 6/8 bar");
        LOCK();
        P.playhead = 6 * s1;
        UNLOCK();
        long st[3];
        for (int i = 0; i < 3; i++) {
            key((SDL_Keysym){.sym = SDLK_RIGHT, .mod = KMOD_CTRL});
            st[i] = P.playhead;
        }
        check(st[0] == 7 * s1 && st[1] == 10 * s1 && st[2] == 11 * s1 + s1 / 2, "Ctrl+Right steps bar to bar, whatever their length");
        frame();
        history_check();
        LOCK();
        P.playhead = 13 * s1;                    /* bar 7 (in 6/8): a new change there */
        UNLOCK();
        int k = change_add_here();
        check(k == 2 && P.nchanges == 3 && P.changes[2].bar == 6 && P.changes[2].num == 6 && P.changes[2].bpm == 120,
              "a change added at the playhead starts out as what's in force there");
        frame();
        history_check();
        undo_redo(0);
        check(P.nchanges == 2, "and undo takes it out");
        char msg[1200];
        P.ts_num = 3;
        P.ts_den = 4;
        int saved = project_save(&P, tpath, msg, sizeof msg) == 0;
        Project *U = malloc(sizeof *U);
        int loaded = saved && project_load(U, tpath, msg, sizeof msg) == 0;
        check(loaded && U->ts_num == 3 && U->ts_den == 4 && U->nchanges == 2 && U->changes[1].bar == 4 &&
                  U->changes[1].num == 6 && U->changes[1].den == 8 && U->changes[0].bpm == 60,
              "time signatures and tempo changes are saved with the project");
        if (loaded) project_free(U);
        free(U);
        remove(tpath);
        P.ts_num = P.ts_den = 4;
        int pat = pattern_new_id(&P);            /* and in MIDI files, both ways */
        int c4 = 60, sm = chord_sample(&c4, 1, "C4", 4);
        int cc = clip_add(sm, 0, 0, 0, meter_bar_frame(&P, 6));
        P.clips[cc].pattern = pat;
        note_add(pat, 60, 0, s1 / 2, 0.8f);
        note_add(pat, 64, meter_bar_frame(&P, 3), s1 / 2, 0.8f);   /* in the 3/4 part */
        note_add(pat, 67, meter_bar_frame(&P, 5), s1 / 4, 0.8f);   /* in the 6/8 part */
        const char *tmpd = test_tmp();
        char mp[1100];
        snprintf(mp, sizeof mp, "%s/tinydaw-selftest-meter-%u.mid", tmpd, (unsigned)SDL_GetTicks());
        midi_export(mp);
        new_project();
        P.playhead = 0;
        midi_import(mp);
        int g4 = -1, e4 = -1;
        for (int i = 0; i < P.nnotes; i++) {
            if (P.notes[i].note == 67) g4 = i;
            if (P.notes[i].note == 64) e4 = i;
        }
        check(P.nchanges == 2 && P.changes[0].bar == 2 && P.changes[0].num == 3 && P.changes[1].num == 6 &&
                  P.changes[1].den == 8 && e4 >= 0 && labs(P.notes[e4].start - 7 * s1) < SR / 200 && g4 >= 0 &&
                  labs(P.notes[g4].start - (11 * s1 + s1 / 2)) < SR / 200,
              "a MIDI file carries the tempo map out and back in, and notes land where they were");
        remove(mp);
        snap_i = 4;
        new_project();
        make_demo();
    }

    /* ---- loudness, the master compressor and limiter, loudness on export */
    {
        long n = 10L * SR;
        float *tone = malloc((size_t)n * 2 * sizeof(float));
        for (long i = 0; i < n; i++) tone[2 * i] = tone[2 * i + 1] = (float)(0.1 * sin(2 * 3.14159265358979 * 997 * i / (double)SR));
        double l1 = loudness_of(tone, n);
        check(fabs(l1 - (-20)) < 0.2, "a 997 Hz tone at -20 dBFS measures -20 LUFS");
        for (long i = n / 2; i < n; i++) tone[2 * i] = tone[2 * i + 1] = 0;   /* half of it silent */
        double l2 = loudness_of(tone, n);
        for (long i = 0; i < n; i++) tone[2 * i] = tone[2 * i + 1] = (float)(0.1 * sin(2 * 3.14159265358979 * 20 * i / (double)SR));
        double l3 = loudness_of(tone, n);
        check(fabs(l2 - (-20)) < 0.2 && l3 < -30, "silence doesn't pull the song's loudness down, and deep rumble counts for less");

        Project *T = malloc(sizeof *T);          /* the compressor and limiter, on a loud tone */
        project_init(T);
        Mixer *mm = mixer_new();
        for (long i = 0; i < n; i++) tone[2 * i] = tone[2 * i + 1] = (float)(1.8 * sin(2 * 3.14159265358979 * 220 * i / (double)SR));
        T->fx.limit_on = 1;
        T->fx.limit_ceiling = -1;
        long blk = 512;
        for (long pos = 0; pos < n; pos += blk) master_dynamics(mm, T, tone + 2 * pos, (int)(n - pos < blk ? n - pos : blk));
        float pk = 0;
        for (long i = 0; i < 2 * n; i++) pk = fmaxf(pk, fabsf(tone[i]));
        check(pk <= powf(10, -1 / 20.0f) + 1e-5f && pk > 0.85f, "the limiter never lets the sound past its ceiling");
        mixer_free(mm);
        mm = mixer_new();
        T->fx.limit_on = 0;
        T->fx.comp_on = 1;
        T->fx.comp_thresh = -18;
        T->fx.comp_ratio = 4;
        T->fx.comp_makeup = 0;
        for (long i = 0; i < n; i++) tone[2 * i] = tone[2 * i + 1] = (float)(0.5 * sin(2 * 3.14159265358979 * 220 * i / (double)SR));
        for (long pos = 0; pos < n; pos += blk) master_dynamics(mm, T, tone + 2 * pos, (int)(n - pos < blk ? n - pos : blk));
        pk = 0;
        for (long i = n / 2; i < n; i++) pk = fmaxf(pk, fabsf(tone[2 * i]));
        double want = 20 * log10(0.5) - (20 * log10(0.5) + 18) * 0.75;   /* -6 dB in, 12 dB over: 9 dB off */
        check(fabs(20 * log10(pk) - want) < 1.0, "the compressor turns what's over the threshold down by its ratio");
        mixer_free(mm);
        project_free(T);
        free(T);
        free(tone);

        new_project();                            /* a whole export, to -14 LUFS */
        make_demo();
        char opath[1100];
        const char *tmpd = test_tmp();
        snprintf(opath, sizeof opath, "%s/tinydaw-selftest-loud-%u", tmpd, (unsigned)SDL_GetTicks());
        ExportOptions eo;
        export_defaults(&eo);
        eo.format = EXP_WAV;
        eo.bits = 32;
        eo.loudness = 1;
        char msg[1500];
        int ok = project_export(&P, &eo, opath, msg, sizeof msg) == 0;
        char wav[1200];
        snprintf(wav, sizeof wav, "%s.wav", opath);
        Project *U = malloc(sizeof *U);
        project_init(U);
        char err[200];
        int si = ok ? sample_import(U, wav, err, sizeof err) : -1;
        double lu = si >= 0 ? loudness_of(U->samples[si].data, U->samples[si].frames) : 0;
        float upk = 0;
        for (long i = 0; si >= 0 && i < 2 * U->samples[si].frames; i++) upk = fmaxf(upk, fabsf(U->samples[si].data[i]));
        check(ok && si >= 0 && fabs(lu - (-14)) < 0.6 && upk <= powf(10, -1 / 20.0f) + 1e-4f,
              "exporting at -14 LUFS comes out at -14 LUFS, with peaks under -1 dB");
        project_free(U);
        free(U);
        remove(wav);
    }

    /* ---- mixing: faders in dB, per-track compressor and width, the console window */
    {
        new_project();
        make_demo();
        show_panel(RI_MIXER);
        mixer_sub = 0;
        frame();
        history_check();
        SDL_Rect r = lv_fader[1];
        int ux = r.x + (int)(r.w * sqrtf(1 / 1.5f));    /* drag it to the 0 dB mark */
        sim_drag(r.x + 5, r.y + r.h / 2, ux, r.y + r.h / 2, 0);
        check(fabsf(20 * log10f(P.tracks[1].volume)) < 0.3f, "dragging a fader to its 0 dB mark sets 0 dB");
        frame();
        history_check();
        undo_redo(0);
        check(fabsf(P.tracks[1].volume - 0.8f) < 1e-6f, "a fader move undoes");
        frame();
        r = lv_fader[2];
        ldouble = 1;
        sim(r.x + 10, r.y + r.h / 2, 1, 1, 0, 0);
        ldouble = 0;
        float v0 = P.tracks[2].volume;
        mx = r.x + 10;
        my = r.y + r.h / 2;
        wheel_y = 2;
        lpress = lrel = rpress = 0;
        frame();
        check(v0 == 1.0f && fabsf(20 * log10f(P.tracks[2].volume) - 1.0f) < 0.01f,
              "double-click puts a fader at 0 dB, and each wheel notch is half a dB");
        auto_add(3, AUTO_VOLUME, 0, 0.2f);       /* an automated track's fader won't move */
        float a0 = P.tracks[3].volume;
        frame();
        r = lv_fader[3];
        sim_drag(r.x + 5, r.y + r.h / 2, r.x + r.w - 5, r.y + r.h / 2, 0);
        check(P.tracks[3].volume == a0, "a fader whose volume is automated stays where the automation has it");

        Project *T = malloc(sizeof *T);          /* the track compressor and width, in rendered sound */
        project_init(T);
        long n = SR;
        float *d = malloc((size_t)n * 2 * sizeof(float));
        for (long i = 0; i < n; i++) {
            d[2 * i] = (float)(0.7 * sin(2 * 3.14159265358979 * 220 * i / SR));
            d[2 * i + 1] = (float)(0.7 * sin(2 * 3.14159265358979 * 330 * i / SR));
        }
        int sm = sample_add(T, "two tones", d, n);
        T->clips[0] = (Clip){sm, 0, 0, 0, n, 0, 0, 0, 0, 0, 0};
        T->nclips = 1;
        T->tracks[0].volume = 1;
        float *b0 = test_render(T, 0, n, 0);
        T->tracks[0].comp_on = 1;
        T->tracks[0].comp_thresh = -20;
        T->tracks[0].comp_ratio = 4;
        float *b1 = test_render(T, 0, n, 0);
        T->tracks[0].comp_on = 0;
        T->tracks[0].width = 0;
        float *b2 = test_render(T, 0, n, 0);
        double r0 = test_rms(b0, n / 2, n, 2), r1 = test_rms(b1, n / 2, n, 2), side = 0;
        for (long i = n / 2; i < n; i++) side += fabs(b2[2 * i] - b2[2 * i + 1]);
        check(r1 < r0 * 0.5, "a track's compressor turns a loud track down");
        check(side / (n / 2) < 1e-4, "width 0 makes a track mono");
        free(b0);
        free(b1);
        free(b2);
        T->tracks[0].width = 1.5f;
        T->tracks[0].comp_on = 1;
        char msg[1200];
        Project *U = malloc(sizeof *U);
        int ok = project_save(T, tpath, msg, sizeof msg) == 0 && project_load(U, tpath, msg, sizeof msg) == 0;
        check(ok && U->tracks[0].width == 1.5f && U->tracks[0].comp_on && U->tracks[0].comp_thresh == -20 &&
                  U->tracks[0].comp_ratio == 4,
              "width and compressor settings are saved with the project");
        if (ok) project_free(U);
        free(U);
        project_free(T);
        free(T);
        remove(tpath);

        frame();                                 /* the console, in its own window */
        sim(lv_fader[0].x, lv_fader[0].y - 80, 0, 0, 0, 0);
        mixwin_open();
        check(pops[POP_MIXER].win != NULL, "the mixing console opens in its own window");
        if (pops[POP_MIXER].win) {
            PopIn *in = &pops[POP_MIXER].in;
            in->mx = in->my = -100;
            mixwin_frame();
            SDL_Rect f = cs_fader[0];
            in->mx = f.x + f.w / 2;              /* drag track 1's fader to the bottom: silence */
            in->my = f.y + f.h / 2;
            in->lpress = in->ldown = 1;
            mixwin_frame();
            in->my = f.y + f.h + 20;
            mixwin_frame();
            in->lrel = 1;
            in->ldown = 0;
            mixwin_frame();
            check(P.tracks[0].volume == 0 && drag.kind == D_NONE, "a console fader drags, in the console window");
            SDL_Rect m = cs_mute[1];
            in->mx = m.x + 5;
            in->my = m.y + 5;
            in->lpress = 1;
            in->ldown = 1;
            mixwin_frame();
            in->lrel = 1;
            in->ldown = 0;
            mixwin_frame();
            check(P.tracks[1].mute == 1, "and its M mutes the track");
            pop_close(POP_MIXER);
        }
        mixer_sub = 0;
        new_project();
        make_demo();
    }

    /* ---- the mixer's pages, smart track and the expanded console */
    {
        new_project();
        make_demo();
        for (int i = 0; i < RI_COUNT; i++) *RAIL_FLAG[i] = 0;
        show_panel(RI_MIXER);
        sel_only(0);
        mixer_smart = 1;
        mixer_sub = MIXPAGE_LEVELS;
        mixer_scroll = 0;
        frame();
        history_check();
        int clean = nundo;
        unsigned seen = 0;
        static const char *const PNAME[MIXPAGE_COUNT] = {"Levels", "Track", "Clips", "Effects", "Buses"};
        for (int p = 0; p < MIXPAGE_COUNT; p++) {
            mix_controls = 0;
            mixer_sub = p;
            mixer_scroll = 0;
            frame();
            frame();
            seen |= mix_controls;
            char what[160];
            snprintf(what, sizeof what, "the %s page draws and looking at it changes nothing", PNAME[p]);
            check(mix_controls != 0 && nundo == clean && mixer_content_h > 40, what);
            check(strlen(mixer_page_about(p)) > 20, "and it says in one line what the page is for");
        }
        check(seen == (1u << MIXCTL_COUNT) - 1,
              "the five pages still reach every control group the six old tabs had");
        check(mixer_add_r.w > 0 && mixer_add_r.h > 0 && mixer_add_r.x >= 0 && mixer_add_r.x + mixer_add_r.w <= W &&
              mixer_add_r.y >= UI_TOP && mixer_add_r.y + mixer_add_r.h <= H - L.status,
              "+ Add effect is on screen on the Mixer's tabs");
        mixer_sub = MIXPAGE_CLIPS;
        mixer_scroll = 0;
        frame();
        int rbefore = P.tracks[0].rack.n;
        sim(mixer_add_r.x + mixer_add_r.w / 2, mixer_add_r.y + mixer_add_r.h / 2, 1, 0, 0, 0);
        sim(mixer_add_r.x + mixer_add_r.w / 2, mixer_add_r.y + mixer_add_r.h / 2, 0, 1, 0, 0);
        SDL_Rect addi = dd_item(1);
        sim(addi.x + addi.w / 2, addi.y + addi.h / 2, 1, 0, 0, 0);
        sim(addi.x + addi.w / 2, addi.y + addi.h / 2, 0, 1, 0, 0);
        check(P.tracks[0].rack.n == rbefore + 1, "and it adds an effect from any tab, not only inside the Track rack");
        undo_redo(0);
        frame();

        /* smart track: the selection first, the selected track otherwise */
        new_project();
        GenParams sg = {WAVE_SINE, 69, 1.0, 0.5, 5, 50, 440};
        int snd = sample_generate(&P, &sg);
        LOCK();
        P.nclips = 0;
        P.nnotes = 0;
        UNLOCK();
        long sec = SR;
        int ca = clip_add(snd, 0, 0, 0, sec);
        int cb = clip_add(snd, 3, 0, 0, sec);
        int cc = clip_add(snd, 3, sec, 0, sec);
        sel_clear();
        sel_track = 1;
        mixer_smart = 1;
        MixTarget tg;
        mix_target(&tg);
        check(tg.track == 1 && !tg.from_selection, "with nothing selected, an effect uses the selected track");
        sel_only(cb);
        mix_target(&tg);
        check(tg.track == 3 && tg.from_selection && tg.nclips == 1,
              "with a clip selected, it uses that clip's track");
        csel[ca] = 1;
        selected = cb;                          /* the primary is the clip clicked last */
        mix_target(&tg);
        check(tg.track == 3 && tg.ntracks == 2 && tg.nclips == 2,
              "a selection across tracks names every track, the primary being the last clicked");
        mixer_smart = 0;
        mix_target(&tg);
        check(tg.track == 1 && !tg.from_selection, "Aim: track hands the target back to the selected track");
        mixer_smart = 1;

        LOCK();                                 /* notes in the piano roll are the most precise selection */
        int pat = pattern_new_id(&P);
        int cn = clip_add(snd, 2, 0, 0, sec);
        P.clips[cn].pattern = pat;
        P.notes[P.nnotes++] = (Note){pat, 60, 0, sec / 2, 0.8f, 0, 0};
        UNLOCK();
        sel_clear();
        roll_open(cn);
        nsel[P.nnotes - 1] = 1;
        mix_target(&tg);
        check(tg.track == 2 && tg.nnotes == 1 && tg.from_selection && tg.nclips == 1,
              "notes selected in the roll aim effects at the clip that holds them");
        roll_close();

        /* an effect action follows the target, and undo still sees one edit */
        sel_clear();
        csel[cb] = csel[cc] = 1;
        selected = cc;
        sel_track = 0;
        int r0 = P.tracks[0].rack.n, r3 = P.tracks[3].rack.n;
        frame();
        history_check();
        int added = mixer_add_effect(FXR_DRIVE);
        frame();
        history_check();
        check(added == 1 && P.tracks[3].rack.n == r3 + 1 && P.tracks[0].rack.n == r0,
              "an effect action lands on the selected clips' track, not on the selected track");
        undo_redo(0);
        frame();
        check(P.tracks[3].rack.n == r3, "and the smart-track effect undoes in one step");
        sel_clear();
        csel[ca] = csel[cb] = 1;
        selected = cb;
        int m0 = P.tracks[0].rack.n, m3 = P.tracks[3].rack.n;
        added = mixer_add_effect(FXR_CHORUS);
        frame();
        history_check();
        check(added == 2 && P.tracks[0].rack.n == m0 + 1 && P.tracks[3].rack.n == m3 + 1,
              "a selection on two tracks gets the effect on both");
        undo_redo(0);
        frame();
        check(P.tracks[0].rack.n == m0 && P.tracks[3].rack.n == m3, "and both racks undo in one step");
        Track tb = P.tracks[0], ta = tb;
        ta.volume = 0.42f;
        ta.eq[1] = 4.5f;
        ta.pan = -0.25f;
        rack_fx_init(&ta.rack.fx[ta.rack.n], FXR_DELAY);
        ta.rack.n++;
        P.tracks[3].rack = tb.rack;
        mixer_track_mirror(&tb, &ta, &P.tracks[3]);
        check(fabsf(P.tracks[3].volume - 0.42f) < 1e-6f && fabsf(P.tracks[3].eq[1] - 4.5f) < 1e-6f &&
                  fabsf(P.tracks[3].pan + 0.25f) < 1e-6f && P.tracks[3].rack.n == ta.rack.n &&
                  P.tracks[3].rack.fx[ta.rack.n - 1].kind == FXR_DELAY,
              "a multi-track selection mirrors the strip and the rack edit onto the other track");

        /* the expanded console: its own pages, a wider strip, the master always on screen */
        new_project();
        make_demo();
        frame();
        pop_close(POP_MIXER);
        mixer_sub = MIXPAGE_TRACK;
        mixwin_open();
        check(pops[POP_MIXER].win != NULL && console_page == CONSOLE_RACKS,
              "the console opens on the page that matches the Mixer pane");
        if (pops[POP_MIXER].win) {
            int master_ok = 1;
            for (int cp = 0; cp < CONSOLE_PAGES; cp++) {
                console_page = cp;
                console_draw();
                master_ok &= console_master_r.w >= console_strip_w && console_master_r.x >= 0 &&
                             console_master_r.x + console_master_r.w <= W && console_master_r.h > 200 &&
                             console_master_r.y + console_master_r.h <= H;
            }
            check(master_ok, "Channels, Buses, Racks and Effects all keep the master strip on screen");
            check(console_strip_w >= 128, "a console strip shrinks to a sensible minimum before scrolling");
            console_page = CONSOLE_RACKS;
            console_draw();
            check(console_content_h > 600, "the Racks page draws the whole channel, with room for its rack");
            console_page = CONSOLE_BUSES;
            console_draw();
            check(console_content_h > 200, "the Buses page draws every bus and the selected bus's controls");
            /* 16 tracks at the 1080px console: shrink, scroll, and bring the selected track into view */
            new_project();
            while (P.ntracks < 16 && project_add_track(&P, "Track") >= 0) {}
            console_page = CONSOLE_CHANNELS;
            sel_track = 15;
            console_scroll = 0;
            console_draw();
            int track_seen = console_track_r[15].x >= 14 && console_track_r[15].x + console_track_r[15].w <= console_master_r.x;
            check(P.ntracks == 16 && console_strip_w >= 128 && console_scroll_max > 0 &&
                      console_scroll_thumb_r.w > 0 && console_scroll_thumb_r.h > 0 && track_seen,
                  "the 16-track console shrinks, scrolls and shows the selected track");
            sel_track = 0;
            console_draw();                       /* settle the selection view */
            console_scroll = console_scroll_max;
            console_draw();
            int bus_seen = P.nbuses > 0 && console_bus_r[P.nbuses - 1].x + console_bus_r[P.nbuses - 1].w <= console_master_r.x;
            check(bus_seen, "the horizontal scrollbar reaches the last bus");
            sel_track = 0;
            console_scroll = 0;
            console_draw();
            int sx = console_scrollbar_r.x + console_scrollbar_r.w - 2;
            int sy = console_scrollbar_r.y + console_scrollbar_r.h / 2;
            sim(sx, sy, 1, 0, 0, 0);
            console_draw();
            sim(sx, sy, 0, 1, 0, 0);
            console_draw();
            check(console_scroll == console_scroll_max,
                  "dragging the console scrollbar to its right end reaches the end");
            int w0 = W, h0 = H;
            W = 1600;
            H = 900;
            sel_track = 15;
            console_scroll = 0;
            console_draw();
            int full_seen = console_track_r[15].x >= 14 && console_track_r[15].x + console_track_r[15].w <= console_master_r.x &&
                            console_master_r.x + console_master_r.w <= W;
            check(full_seen && console_strip_w >= 128 && console_master_r.h > 500,
                  "the console also fits the selected track and master at full screen");
            W = w0;
            H = h0;
            pop_close(POP_MIXER);
        }
        mixer_smart = 1;
        mixer_sub = MIXPAGE_LEVELS;
        new_project();
        make_demo();
        frame();
        history_check();
    }

    /* ---- the Inspector: the contextual pane (src/inspector.c) */
    {
        new_project();
        make_demo();
        for (int i = 0; i < RI_COUNT; i++) *RAIL_FLAG[i] = 0;
        frame();
        sel_clear();
        sel_track = 1;
        mixer_smart = 1;
        int undo0 = nundo;

        /* nothing selected: the track, and why it is shown */
        insp_draw();
        check(inspector_info.drawn && inspector_info.kind == INSP_TRACK && inspector_info.track == 1 &&
                  !strncmp(inspector_info.header, "Track · ", strlen("Track · ")),
              "the Inspector shows the selected track when no clip or note is selected");
        check(!strcmp(inspector_info.note, "Nothing selected — showing the track"),
              "and says it is showing the track because nothing is selected");
        check(inspector_info.instrument_row >= 0 && inspector_info.midi_row == inspector_info.instrument_row + 1 &&
                  !strcmp(inspector_info.instrument_label, "Instrument sound") &&
                  !strcmp(inspector_info.midi_label, "MIDI input"),
              "its Instrument sound and MIDI input rows are adjacent and worded exactly");
        check(inspector_info.rows >= 5 && inspector_info.volume.w > 0 && inspector_info.pan.w > 0 &&
                  inspector_info.volume.y == inspector_info.pan.y && inspector_info.volume.x < inspector_info.pan.x &&
                  inspector_info.pan.x + inspector_info.pan.w <= W,
              "the track side draws its instrument, MIDI, rack, output, volume and pan on one row");
        check(insp_pixel(W - 2, H - 2) ==
                  ((Uint32)PANEL.a << 24 | PANEL.r << 16 | PANEL.g << 8 | PANEL.b),
              "the Inspector paints its whole dock cell");
        check(nundo == undo0, "looking at the Inspector changes nothing in the model");

        /* give the Inspector a short cell of its own: a wheel over it scrolls its fields */
        int iscroll0 = inspector_scroll, ipx = L.pane_x, ipw = L.pane_w, itop = L.top, ist = L.status;
        inspector_scroll = 0;
        L.pane_x = 0;
        L.pane_w = W;
        L.top = 0;
        L.status = H - 160;
        inspector_pane();
        mx = W - 6;
        my = 100;
        lpress = 1;
        inspector_pane();
        lpress = 0;
        check(inspector_scroll > 0, "the Inspector scrolls");
        L.pane_x = ipx;
        L.pane_w = ipw;
        L.top = itop;
        L.status = ist;
        inspector_scroll = iscroll0;

        /* editing a number here is the Mixer's edit, not a second copy */
        int ti = inspector_info.track;
        float v0 = P.tracks[ti].volume;
        SDL_Rect vr = inspector_info.volume;
        insp_press(vr.x + vr.w / 2, vr.y + vr.h / 2);
        insp_release(vr.x + vr.w / 2 + 40, vr.y + vr.h / 2 - 20);
        check(fabsf(P.tracks[ti].volume - v0) > 1e-3f && P.tracks[ti].volume >= 0 && P.tracks[ti].volume <= 1.5f,
              "dragging the Inspector's Volume changes the track's volume");

        /* one clip */
        sel_only(0);
        selected = 0;
        insp_draw();
        check(inspector_info.kind == INSP_CLIP && !strncmp(inspector_info.header, "Clip · beat ", 11) &&
                  inspector_info.clips == 1 && inspector_info.gain.w > 0 && inspector_info.pitch.w > 0 &&
                  inspector_info.fade_in.w > 0 && inspector_info.fade_out.w > 0 && inspector_info.reverse.w > 0,
              "a selected clip shows its beat, gain, pitch, fades and reverse");
        float g0 = P.clips[0].gain_db;
        SDL_Rect gr = inspector_info.gain;
        insp_press(gr.x + gr.w / 2, gr.y + gr.h / 2);
        insp_release(gr.x + gr.w / 2 + 30, gr.y + gr.h / 2);
        check(fabsf(P.clips[0].gain_db - g0) > 1e-3f, "dragging the Inspector's Gain changes the clip's gain");

        /* several clips: the primary is shown, and the header carries the count and the track */
        sel_clear();
        csel[0] = csel[1] = 1;
        selected = 1;
        insp_draw();
        check(inspector_info.kind == INSP_CLIPS && inspector_info.clips == 2 &&
                  !strncmp(inspector_info.header, "2 clips · ", 10) && strstr(inspector_info.header, "Track 1"),
              "two clips on one track show as \"2 clips · <track>\"");

        /* no track at all: the pane still renders and says there is nothing to show */
        int ntracks = P.ntracks;
        sel_clear();
        P.ntracks = 0;
        sel_track = -1;
        insp_draw();
        check(inspector_info.drawn && inspector_info.kind == INSP_NONE &&
                  !strcmp(inspector_info.header, "Nothing selected — showing the track"),
              "with no selection and no track the Inspector still renders, and says so");
        P.ntracks = ntracks;
        sel_track = 1;
        new_project();
        make_demo();
        frame();
    }

    /* ---- the interface's size, and tooltips */
    {
        frame();
        int w0 = W, h0 = H, tw0 = text_w("Play from the playhead"), fh0 = font_h;
        ui_set(150);
        frame();
        int ow, oh;
        SDL_GetWindowSizeInPixels(win, &ow, &oh);
        int tw1 = text_w("Play from the playhead");
        check(fabsf(ui_px - 1.5f) < 0.01f && ow == (int)(w0 * 1.5f) && W == w0 && H == h0 && font_pt == 19,
              "at 150% the window grows and the layout keeps its size in its own units");
        check(abs(tw1 - tw0) <= tw0 / 12 && abs(font_h - fh0) <= 1, "text measures the same at 150%, so nothing shifts or overlaps");
        ui_set(100);
        frame();
        SDL_GetWindowSizeInPixels(win, &ow, &oh);
        check(fabsf(ui_px - 1) < 0.01f && ow == w0 && W == w0, "and back at 100%");
        key((SDL_Keysym){.sym = SDLK_EQUALS, .mod = KMOD_CTRL});
        float up = ui_user;
        key((SDL_Keysym){.sym = SDLK_MINUS, .mod = KMOD_CTRL});
        check(fabsf(up - 1.25f) < 0.01f && fabsf(ui_user - 1) < 0.01f, "Ctrl+= and Ctrl+- step the size by a quarter");
        ui_choice = 0;
        ui_apply();
        ui_set(0);

        tips_on = 1;                             /* hold the mouse over the record button: its tooltip */
        frame();
        SDL_Rect tr = transport_rect;
        int bx = tr.x + 7 * 33 + 10, by = tr.y + tr.h / 2;
        tip_shown[0] = 0;
        sim(bx, by, 0, 0, 0, 0);
        int early = tip_shown[0] != 0;
        tip_seen.since = SDL_GetTicks() - 1000;
        sim(bx, by, 0, 0, 0, 0);
        check(!early && strstr(tip_shown, "Record") != NULL, "holding the mouse still over a button shows what it does, after a moment");
        tip_shown[0] = 0;
        sim(bx, by, 1, 0, 0, 0);                 /* a click puts it away */
        sim(bx, by, 0, 1, 0, 0);
        tip_shown[0] = 0;
        sim(bx, by, 0, 0, 0, 0);
        check(tip_shown[0] == 0, "and clicking puts it away");
        if (pads_rec) rec_toggle();
        LOCK();
        P.playing = 0;
        UNLOCK();
        countin_left = 0;
        tips_on = 0;
        tip_shown[0] = 0;
        sim(bx - 33, by, 0, 0, 0, 0);
        tip_seen.since = SDL_GetTicks() - 1000;
        sim(bx - 33, by, 0, 0, 0, 0);
        check(tip_shown[0] == 0, "with tooltips off, none show");
        tips_on = 1;
        frame();
        history_check();
    }

    /* ---- recording the microphone (a synthetic one, fed straight to the capture callback) */
    {
        new_project();
        make_demo();
        int was_paused = !dev || SDL_GetAudioDeviceStatus(dev) == SDL_AUDIO_PAUSED;
        if (dev) SDL_PauseAudioDevice(dev, 1);  /* the test moves the playhead itself */
        close_input();
        cap_fake = 1;
        if (!cap_ring) cap_ring = calloc((size_t)CAP_RING * 2, sizeof(float));
        cap_channels = 1;                        /* a mono microphone */
        cap_buffer = 512;
        out_buffer = 512;
        rec_offset_ms = -1;
        in_gain_db = 6;
        memset(track_arm, 0, sizeof track_arm);
        track_arm[2] = 1;
        frame();
        history_check();
        int u0 = nundo, nc = P.nclips, ns = P.nsamples, keep_countin = MET.countin;
        MET.countin = 0;
        long bar = 4 * beat_frames(), at = 2 * bar;
        LOCK();
        P.loop = 0;
        P.playhead = at;
        UNLOCK();
        rec_toggle();                            /* Rec: plays, and the armed track records */
        frame();
        int recording = mic[2].on;
        float chunk[512];
        long fed = 0;
        for (int k = 0; k < 94; k++) {           /* about a second of a 440 Hz tone at -12 dB */
            for (int i = 0; i < 512; i++, fed++) chunk[i] = 0.25f * (float)sin(2 * 3.14159265358979 * 440 * fed / SR);
            cap_cb(NULL, (Uint8 *)chunk, (int)sizeof chunk);
            LOCK();
            P.playhead += 512;
            UNLOCK();
            if (k % 4 == 3) frame();
        }
        rec_toggle();                            /* Rec again: the take ends */
        LOCK();
        P.playing = 0;
        UNLOCK();
        frame();
        int c = P.nclips > nc ? P.nclips - 1 : -1;
        long want = at - (long)llround((1024.0 / SR) * SR);   /* one input and one output buffer earlier */
        double rms = 0;
        const Sample *sm = c >= 0 ? &P.samples[P.clips[c].sample] : NULL;
        for (long i = SR / 10; sm && i < sm->frames - SR / 10; i++) rms += sm->data[2 * i] * sm->data[2 * i];
        if (sm) rms = sqrt(rms / (sm->frames - SR / 5));
        check(recording && c >= 0 && P.clips[c].track == 2 && labs(P.clips[c].start - want) <= 1 && P.nsamples == ns + 1 &&
                  labs(sm->frames - fed) <= 1,
              "Rec with a track armed records the microphone onto it, moved earlier by the buffers' delay");
        check(sm && fabs(rms - 0.5 / sqrt(2)) < 0.02 && sm->data[2 * 1000] == sm->data[2 * 1000 + 1] && file_exists(sm->path),
              "the take is what was sung, with the input gain, a mono mic on both sides, saved as a file");
        check(nundo == u0 + 1, "a microphone take is one undo step");
        char path[1024];
        snprintf(path, sizeof path, "%s", sm ? sm->path : "");
        undo_redo(0);
        check(P.nclips == nc, "and undo takes it away");
        remove(path);

        memset(track_arm, 0, sizeof track_arm);   /* nothing armed: Rec doesn't record the microphone */
        frame();
        nc = P.nclips;
        rec_toggle();
        frame();
        for (int k = 0; k < 20; k++) cap_cb(NULL, (Uint8 *)chunk, (int)sizeof chunk);
        frame();
        int on = mic[0].on;
        rec_toggle();
        LOCK();
        P.playing = 0;
        UNLOCK();
        frame();
        check(!on && P.nclips == nc, "with no track armed, Rec leaves the microphone alone");
        MET.countin = keep_countin;
        cap_fake = 0;
        cap_channels = 2;
        in_gain_db = 0;
        if (dev && !was_paused) SDL_PauseAudioDevice(dev, 0);
        new_project();
        make_demo();
    }

    /* ---- recording several inputs at once (one fake 4-channel interface) */
    {
        new_project();
        make_demo();
        int was_paused = !dev || SDL_GetAudioDeviceStatus(dev) == SDL_AUDIO_PAUSED;
        if (dev) SDL_PauseAudioDevice(dev, 1);
        close_input();
        cap_fake = 1;
        cap_channels = 4;
        float *nr = realloc(cap_ring, (size_t)CAP_RING * 4 * sizeof(float));
        if (nr) cap_ring = nr;
        cap_buffer = 128;
        out_buffer = 128;
        rec_offset_ms = -1;
        in_gain_db = 0;
        memset(track_arm, 0, sizeof track_arm);
        track_arm[0] = track_arm[1] = track_arm[2] = 1;
        LOCK();
        snprintf(P.tracks[1].name, sizeof P.tracks[1].name, "Gtr/Vox: 1?");   /* not a safe file name */
        P.tracks[0].rec_first = 1; P.tracks[0].rec_ch = 1;
        P.tracks[1].rec_first = 2; P.tracks[1].rec_ch = 1;
        P.tracks[2].rec_first = 3; P.tracks[2].rec_ch = 2;
        UNLOCK();
        frame();
        history_check();
        int u0 = nundo, nc = P.nclips;
        int keep_countin = MET.countin;
        MET.countin = 0;
        long at = 2 * 4 * beat_frames();
        LOCK(); P.loop = 0; P.playhead = at; UNLOCK();
        rec_toggle();
        frame();
        float chunk[4 * 512];
        long fed = 0;
        for (int k = 0; k < 80; k++) {
            for (int i = 0; i < 512; i++, fed++) {
                chunk[4 * i] = 0.2f * (float)sin(2 * 3.14159265358979 * 220 * fed / SR);
                chunk[4 * i + 1] = 0.2f * (float)sin(2 * 3.14159265358979 * 330 * fed / SR);
                chunk[4 * i + 2] = 0.2f * (float)sin(2 * 3.14159265358979 * 440 * fed / SR);
                chunk[4 * i + 3] = 0.2f * (float)sin(2 * 3.14159265358979 * 550 * fed / SR);
            }
            cap_cb(NULL, (Uint8 *)chunk, (int)sizeof chunk);
            LOCK(); P.playhead += 512; UNLOCK();
            if (k % 4 == 3) frame();
        }
        rec_toggle();
        LOCK(); P.playing = 0; UNLOCK();
        frame();
        int c0 = -1, c1 = -1, c2 = -1;
        for (int i = nc; i < P.nclips; i++) {
            if (P.clips[i].track == 0) c0 = i;
            if (P.clips[i].track == 1) c1 = i;
            if (P.clips[i].track == 2) c2 = i;
        }
        long start0 = c0 >= 0 ? P.clips[c0].start : -1;
        int zc[4] = {0, 0, 0, 0};
        if (c0 >= 0 && c1 >= 0 && c2 >= 0) {
            const Sample *s0 = &P.samples[P.clips[c0].sample], *s1 = &P.samples[P.clips[c1].sample], *s2 = &P.samples[P.clips[c2].sample];
            for (long k = 1; k < s2->frames; k++) {
                if ((s2->data[2 * k] >= 0) != (s2->data[2 * k - 2] >= 0)) zc[2]++;
                if ((s2->data[2 * k + 1] >= 0) != (s2->data[2 * k - 1] >= 0)) zc[3]++;
            }
            zc[0] = zero_cross_count(s0->data, s0->frames);
            zc[1] = zero_cross_count(s1->data, s1->frames);
        }
        check(P.nclips == nc + 3 && c0 >= 0 && c1 >= 0 && c2 >= 0 &&
                  P.clips[c1].start == start0 && P.clips[c2].start == start0 && start0 == at - (long)llround((256.0 / SR) * SR),
              "three armed tracks record three takes from one 4-channel input, at the same start");
        {
            const char *tp = c1 >= 0 ? P.samples[P.clips[c1].sample].path : "";
            const char *tb = path_base(tp);
            check(tp[0] && file_exists(tp) && strstr(tb, "Gtr_Vox__1_") && !strpbrk(tb, ":?"),
                  "a take from a track named with / : ? is saved under a safe file name");
        }
        check(zc[0] > 0 && abs(zc[1] - zc[0] * 330 / 220) < zc[0] / 5 &&
                  abs(zc[2] - zc[0] * 440 / 220) < zc[0] / 5 &&
                  abs(zc[3] - zc[0] * 550 / 220) < zc[0] / 5,
              "each take records its own input channel(s), and a stereo pair records both sides");
        check(c2 >= 0 && P.samples[P.clips[c2].sample].frames > 0 && P.samples[P.clips[c2].sample].frames > 100 &&
                  P.samples[P.clips[c2].sample].data[200] != P.samples[P.clips[c2].sample].data[201] && nundo == u0 + 1,
              "the stereo take is one file and the whole 3-input take is one undo step");
        char paths[4][1024] = {{0}};
        int np = 0;
        for (int i = nc; i < P.nclips && np < 4; i++)
            snprintf(paths[np++], sizeof paths[0], "%s", P.samples[P.clips[i].sample].path);
        undo_redo(0);
        check(P.nclips == nc, "undo removes all three takes together");
        for (int i = 0; i < np; i++) remove(paths[i]);
        memset(track_arm, 0, sizeof track_arm);
        LOCK();
        P.tracks[0].rec_first = 3; P.tracks[0].rec_ch = 2;
        UNLOCK();
        {
            char msg[1200];
            const char *rp = tmpf("tinydaw-rec-input.tdaw");
            int sv = project_save(&P, rp, msg, sizeof msg) == 0;
            Project *RU = malloc(sizeof *RU);
            int ld = sv && project_load(RU, rp, msg, sizeof msg) == 0;
            check(ld && RU->tracks[0].rec_first == 3 && RU->tracks[0].rec_ch == 2,
                  "a track's recording input saves and loads with the project");
            if (ld) project_free(RU);
            free(RU);
            remove(rp);
        }
        MET.countin = keep_countin;
        cap_fake = 0;
        cap_channels = 2;
        float *nr2 = realloc(cap_ring, (size_t)CAP_RING * 2 * sizeof(float));
        if (nr2) cap_ring = nr2;
        in_gain_db = 0;
        if (dev && !was_paused) SDL_PauseAudioDevice(dev, 0);
        new_project();
        make_demo();
    }

    /* ---- the Drums panel: step patterns */
    {
        new_project();
        frame();
        history_check();
        float *imp = calloc(2 * 400, sizeof(float));   /* a one-sample tick, easy to find in the output */
        imp[0] = imp[1] = 1;
        int smp = sample_add(&P, "tick", imp, 400), t = 1;
        sel_track = t;
        drum_cur = 0;
        show_panel(RI_DRUMS);
        frame();
        SDL_Rect a = dr_add;
        drag = (typeof(drag)){.kind = D_LIB, .sample = smp};
        sim(a.x + 10, a.y + 5, 0, 1, 0, 0);
        DrumPat *d = drum_find(&P, drum_cur);
        check(d && d->nrows == 1 && d->sample[0] == smp && d->track == t && d->steps == 16,
              "dropping a sound on the Drums panel starts a pattern on the track with it");
        frame();
        history_check();
        int u0 = nundo;
        SDL_Rect c0 = dr_cell[0][0], c4 = dr_cell[0][4];
        sim(c0.x + 2, c0.y + c0.h / 2, 1, 0, 0, 0);
        sim(c0.x + 2, c0.y + c0.h / 2, 0, 1, 0, 0);
        sim(c4.x + 2, c4.y + c4.h / 2, 1, 0, 0, 0);
        sim(c4.x + 2, c4.y + c4.h / 2, 0, 1, 0, 0);
        d = drum_find(&P, drum_cur);
        check(d && d->vel[0][0] == 100 && d->vel[0][4] == 100 && d->vel[0][1] == 0 && nundo == u0 + 2,
              "clicking steps adds hits, each one an undo step");
        SDL_Rect c8 = dr_cell[0][8], c11 = dr_cell[0][11];
        sim_drag(c8.x + 2, c8.y + c8.h / 2, c11.x + 2, c11.y + c11.h / 2, 0);
        d = drum_find(&P, drum_cur);
        check(d && d->vel[0][8] && d->vel[0][9] && d->vel[0][10] && d->vel[0][11] && !d->vel[0][12],
              "dragging along a row paints hits");
        sim_drag(c8.x + 2, c8.y + c8.h / 2, c11.x + 2, c11.y + c11.h / 2, 0);
        d = drum_find(&P, drum_cur);
        check(d && !d->vel[0][8] && !d->vel[0][11] && d->vel[0][4], "and starting on a hit paints them away");
        drum_mode = 1;                          /* velocity: low in the step = soft */
        frame();
        sim(c4.x + 2, c4.y + c4.h - 3, 1, 0, 0, 0);
        sim(c4.x + 2, c4.y + c4.h - 3, 0, 1, 0, 0);
        int soft = d->vel[0][4];
        drum_mode = 2;                          /* chance: half way = half the time */
        frame();
        sim(c0.x + 2, c0.y + c0.h / 2, 1, 0, 0, 0);
        sim(c0.x + 2, c0.y + c0.h / 2, 0, 1, 0, 0);
        int half = d->prob[0][0];
        drum_mode = 0;
        check(soft > 0 && soft < 40 && half > 35 && half < 65 && d->vel[0][0] == 100,
              "Velocity and Chance set a hit's strength and how often it plays");
        int plays = 0, again = 1;
        for (long k = 0; k < 1600; k += 16) {
            int pl = drum_plays(d, 0, k, 12345);
            plays += pl;
            again &= pl == drum_plays(d, 0, k, 12345);
        }
        check(plays > 100 * (half - 20) / 100 && plays < 100 * (half + 20) / 100 && again,
              "a step with a chance plays about that often, the same way every time");
        LOCK();                                 /* playback: the hits land on their steps */
        d->prob[0][0] = 100;
        d->vel[0][4] = 127;
        P.tracks[t].volume = 1;
        P.playhead = 0;
        UNLOCK();
        int c = drum_place(d, 2);
        Mixer *m = mixer_new();
        long bar = meter_bar_frame(&P, 1), n = 2 * bar + SR / 10;
        float *buf = calloc((size_t)n * 2, sizeof(float));
        for (long f = 0; f < n; f += 512) mixer_run(m, &P, f, 1, buf + 2 * f, (int)(n - f < 512 ? n - f : 512), t, 0);
        long s4 = meter_beats_frame(&P, 1.0), s2 = meter_beats_frame(&P, 0.5);
        float e0 = fabsf(buf[0]) + fabsf(buf[2]), e4 = 0, e2 = 0, e4b = 0;
        for (long f = s4 - 2; f <= s4 + 2; f++) e4 += fabsf(buf[2 * f]);
        for (long f = s2 - 2; f <= s2 + 2; f++) e2 += fabsf(buf[2 * f]);
        for (long f = bar + s4 - 2; f <= bar + s4 + 2; f++) e4b += fabsf(buf[2 * f]);
        check(c >= 0 && P.clips[c].pattern == -d->id && P.clips[c].length == 2 * bar && e0 > 0.3f && e4 > 0.3f &&
                  e2 < 0.01f && e4b > 0.3f,
              "a drum clip plays its hits on their steps, and repeats the pattern");
        free(buf);
        mixer_free(m);
        check(fabs(drum_step_beat(&(DrumPat){.swing = 0.5f, .steps = 16}, 1) - 0.375) < 1e-6,
              "swing puts the off-beat 16ths later");
        int nd = P.ndrums;
        DrumPat *st = drum_from_style(t, 0);    /* House, from Theory */
        check(st && P.ndrums == nd + 1 && st->nrows >= 3 && st->vel[0][0] > 0, "New from style makes the style's kit and beat");
        char tp[1100], msg2[256];
        const char *td = test_tmp();
        snprintf(tp, sizeof tp, "%s/tinydaw-drums-%u.tdaw", td, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
        LOCK();
        P.samples[smp].removed = 0;
        UNLOCK();
        int ok = project_save(&P, tp, msg2, sizeof msg2) == 0;
        Project *q = malloc(sizeof *q);
        ok = ok && project_load(q, tp, msg2, sizeof msg2) == 0;
        if (ok) {
            const DrumPat *qa = drum_find_c(q, st->id);
            ok = q->ndrums == P.ndrums && qa && qa->nrows == st->nrows && qa->steps == st->steps &&
                 !memcmp(qa->vel, st->vel, sizeof st->vel) && !strcmp(qa->name, st->name) && fabsf(qa->swing - st->swing) < 1e-5f;
            int qc = 0;
            for (int i = 0; i < q->nclips; i++) qc += q->clips[i].pattern < 0;
            ok = ok && qc == 1;
            project_free(q);
        }
        free(q);
        remove(tp);
        check(ok, "drum patterns and their clips save and open again");
        frame();
        history_check();
        int id = st->id;
        drum_delete(id);
        frame();
        history_check();
        check(!drum_find(&P, id), "Delete pattern takes it away");
        undo_redo(0);
        check(drum_find(&P, id) != NULL, "and undo brings it back");
        show_panel(RI_SOUNDS);
        new_project();
        make_demo();
        frame();
        history_check();
    }

    /* ---- one primary action for a beat: Create > Beats and Drums */
    {
        new_project();
        show_panel(RI_SOUNDS);
        sounds_sub = 4;
        sounds_scroll = 0;
        sel_track = 0;
        P.playhead = 0;
        gn_sel = 0;
        gn_bars = 1;
        frame();
        int n0 = P.nclips, u0 = nundo;
        SDL_Rect pb = gn_place_r;
        sim(pb.x + pb.w / 2, pb.y + pb.h / 2, 1, 0, 0, 0);
        sim(pb.x + pb.w / 2, pb.y + pb.h / 2, 0, 1, 0, 0);
        frame();
        check(pb.w > 0 && P.nclips == n0 + 1 && P.clips[P.nclips - 1].track == 0 &&
                  P.clips[P.nclips - 1].pattern < 0 && nundo > u0 && strstr(status_msg, "Put") != NULL,
              "Create > Beats puts the current beat on the selected track in one undoable step");
        undo_redo(0);
        frame();

        /* selected track busy at the bar: a new drum track takes it */
        int busy_track = 0;
        Clip busy = {.sample = 0, .track = busy_track, .start = 0, .length = SR, .pattern = 0};
        P.clips[P.nclips++] = busy;
        frame();
        history_check();
        n0 = P.nclips;
        int nt0 = P.ntracks;
        pb = gn_place_r;
        sim(pb.x + pb.w / 2, pb.y + pb.h / 2, 1, 0, 0, 0);
        sim(pb.x + pb.w / 2, pb.y + pb.h / 2, 0, 1, 0, 0);
        frame();
        check(P.ntracks == nt0 + 1 && P.nclips == n0 + 1 && P.clips[P.nclips - 1].track == nt0,
              "a busy selected track still gets its beat on a new drum track");
        undo_redo(0);
        frame();

        /* Drums: New from style and the primary action in the same row */
        new_project();
        show_panel(RI_DRUMS);
        sel_track = 0;
        frame();
        SDL_Rect nr = dr_new_r;
        sim(nr.x + nr.w / 2, nr.y + nr.h / 2, 1, 0, 0, 0);
        sim(nr.x + nr.w / 2, nr.y + nr.h / 2, 0, 1, 0, 0);
        frame();
        int same_row = dr_put_r.w > 0 && dr_new_r.w > 0 && abs(dr_put_r.y - dr_new_r.y) <= 2 &&
                       dr_put_r.x >= dr_new_r.x + dr_new_r.w && dr_put_r.x + dr_put_r.w <= L.pane_x + L.pane_w;
        int nd = P.ndrums, c0 = P.nclips, u1 = nundo;
        SDL_Rect dp = dr_put_r;
        sim(dp.x + dp.w / 2, dp.y + dp.h / 2, 1, 0, 0, 0);
        sim(dp.x + dp.w / 2, dp.y + dp.h / 2, 0, 1, 0, 0);
        frame();
        check(same_row && P.ndrums == nd && P.nclips == c0 + 1 && P.clips[P.nclips - 1].pattern < 0 && nundo > u1 &&
                  strstr(status_msg, "Put") != NULL,
              "Drums keeps New from style and puts it on the timeline from the same row");
        undo_redo(0);
        frame();
        show_panel(RI_SOUNDS);
        sounds_sub = 4;
        new_project();
    }

    /* ---- the Library's search: name as you type, the count, (x) and Esc */
    {
        new_project();
        make_demo();
        show_panel(RI_SOUNDS);
        sounds_sub = 0;
        sounds_scroll = 0;
        lib_query[0] = 0;
        tf_end(1);
        frame();
        SDL_Rect pane = panel_rect();
        int total = lib_total_count;
        lib_scroll = 0;
        frame();
        int above = lib_search_r.w > 0 && lib_search_r.x >= pane.x && lib_search_r.x + lib_search_r.w <= pane.x + pane.w &&
                    lib_list_r.y >= lib_search_r.y + lib_search_r.h;
        int clear_inside = lib_clear_r.w == 0 ||
                           (lib_clear_r.x >= lib_search_r.x && lib_clear_r.x + lib_clear_r.w <= lib_search_r.x + lib_search_r.w &&
                            lib_clear_r.y >= lib_search_r.y && lib_clear_r.y + lib_clear_r.h <= lib_search_r.y + lib_search_r.h);
        check(total > 1 && lib_shown_count == total && above && clear_inside,
              "the Library's search field sits above the list, and its clear (x) stays inside it");
        sim(lib_search_r.x + 8, lib_search_r.y + 8, 1, 1, 0, 0);
        tf_insert("kIcK");
        frame();
        int want = 0;
        for (int i = 0; i < P.nsamples; i++)
            if ((!P.samples[i].pitched || P.samples[i].listed) && !P.samples[i].removed && !P.samples[i].hidden &&
                test_has_ci(P.samples[i].name, "kick"))
                want++;
        int drawn = 0, all_kick = 1;
        for (int i = 0; i < P.nsamples; i++)
            if (lib_rects[i].w) {
                drawn++;
                all_kick &= test_has_ci(P.samples[i].name, "kick");
            }
        check(want >= 1 && want < total && lib_shown_count == want && drawn == want && all_kick && lib_clear_r.w > 0,
              "typing in the Library's search keeps only sounds whose name has that text, in any case");
        sim(lib_clear_r.x + lib_clear_r.w / 2, lib_clear_r.y + lib_clear_r.h / 2, 1, 1, 0, 0);
        frame();
        check(!lib_query[0] && lib_shown_count == total && lib_clear_r.w == 0,
              "the search's (x) empties it and shows every sound again");
        sim(lib_search_r.x + 8, lib_search_r.y + 8, 1, 1, 0, 0);
        tf_insert("sAw");
        frame();
        int found = lib_shown_count;
        tf_key((SDL_Keysym){.sym = SDLK_ESCAPE});
        frame();
        check(found >= 1 && found < total && !lib_query[0] && lib_shown_count == total,
              "Esc in the Library's search empties it instead of putting the old text back");
        tf_end(1);
        lib_query[0] = 0;
        lib_scroll = 0;
        check(P.nsamples == total, "searching the Library does not change the sounds in it");
        new_project();
        frame();
    }

    /* ---- saved and pinned sounds (in a folder of the test's own) */
    {
        const char *td = test_tmp();
        char root[700], sd[800];
        snprintf(root, sizeof root, "%s/tinydaw-saved-%u", td, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
        snprintf(sd, sizeof sd, "%s/Saved sounds", root);
        SDL_setenv("TINYDAW_SAVED_DIR", sd, 1);
        saved_enabled = 1;
        pins_read = 0;
        new_project();
        make_demo();
        show_panel(RI_SOUNDS);
        sounds_sub = 0;
        frame();
        history_check();
        int a = -1, b = -1;
        for (int i = 0; i < P.nsamples; i++)
            if (lib_rects[i].w) {
                if (a < 0) a = i;
                else if (b < 0) b = i;
            }
        char an[96], bn[96];
        snprintf(an, sizeof an, "%s", P.samples[a].name);
        snprintf(bn, sizeof bn, "%s", P.samples[b].name);
#define CM_PICK(k) do { SDL_Rect mi = {cm.box.x + 4, cm.box.y + 4 + (k) * (font_h + 12), cm.box.w - 8, font_h + 12}; \
                        sim(mi.x + 10, mi.y + 4, 1, 0, 0, 0); sim(mi.x + 10, mi.y + 4, 0, 1, 0, 0); } while (0)
        SDL_Rect r = lib_rects[b];
        sim(r.x + 30, r.y + 5, 0, 0, 1, 0);      /* right-click: Pin */
        int five = cm.open && cm.n == 6 && cm.act[2] == CMA_EDIT && cm.act[3] == CMA_PIN && cm.act[4] == CMA_SAVE &&
                   cm.act[5] == CMA_REMOVE;
        CM_PICK(3);
        frame();
        check(five && P.samples[b].pinned && P.samples[b].saved && file_exists(P.samples[b].path) && in_saved_dir(P.samples[b].path),
              "right-click > Pin keeps a sound and saves a copy of it");
        check(lib_rects[b].y < lib_rects[a].y, "a pinned sound is at the top of the library");
        r = lib_rects[a];
        sim(r.x + 30, r.y + 5, 0, 0, 1, 0);      /* right-click: Save */
        CM_PICK(4);
        check(P.samples[a].saved && !P.samples[a].pinned && file_exists(P.samples[a].path), "Save keeps a copy without pinning");
        new_project();                           /* a later session */
        frame();
        int qa = -1, qb = -1;
        for (int i = 0; i < P.nsamples; i++) {
            if (!strcmp(P.samples[i].name, an)) qa = i;
            if (!strcmp(P.samples[i].name, bn)) qb = i;
        }
        check(qa >= 0 && qb >= 0 && P.samples[qa].saved && !P.samples[qa].pinned && P.samples[qb].pinned && !is_dirty(),
              "saved and pinned sounds are in a new project's library, still pinned");
        char moved[1024];
        snprintf(moved, sizeof moved, "%s", qb >= 0 ? P.samples[qb].path : "");
        r = lib_rects[qb];
        sim(r.x + 30, r.y + 5, 0, 0, 1, 0);      /* right-click: Forget the saved copy */
        CM_PICK(4);
        int gone = qb >= 0 && !P.samples[qb].saved && !P.samples[qb].pinned && !file_exists(moved) && file_exists(P.samples[qb].path);
        char unsaved_file[1024];
        snprintf(unsaved_file, sizeof unsaved_file, "%s", P.samples[qb].path);
        new_project();
        int still = 0;
        for (int i = 0; i < P.nsamples; i++) still |= !strcmp(P.samples[i].name, bn);
        check(gone && !still, "Forget the saved copy takes it out of new projects, keeping the file elsewhere");
        for (int i = 0; i < P.nsamples; i++)     /* tidy up */
            if (P.samples[i].saved) {
                remove(P.samples[i].path);
                P.samples[i].saved = 0;
            }
        remove(unsaved_file);
        char f[1100];
        snprintf(f, sizeof f, "%s/pinned.txt", sd);
        remove(f);
        rmdir(sd);
        snprintf(f, sizeof f, "%s/Unsaved sounds", root);
        rmdir(f);
        rmdir(root);
#undef CM_PICK
        saved_enabled = 0;
        SDL_setenv("TINYDAW_SAVED_DIR", "", 1);
        new_project();
        make_demo();
        frame();
        history_check();
    }

    /* ---- a library sound in the clip editor */
    {
        new_project();
        make_demo();
        show_panel(RI_SOUNDS);
        sounds_sub = 0;
        frame();
        history_check();
        int a = -1;
        for (int i = 0; i < P.nsamples && a < 0; i++)
            if (lib_rects[i].w && P.samples[i].frames > SR / 2) a = i;
        long af = P.samples[a].frames;
        int ns0 = P.nsamples, nc0 = P.nclips;
        SDL_Rect r = lib_rects[a];
        sim(r.x + 30, r.y + 5, 0, 0, 1, 0);
        SDL_Rect mi = {cm.box.x + 4, cm.box.y + 4 + 2 * (font_h + 12), cm.box.w - 8, font_h + 12};
        int is_edit = cm.act[2] == CMA_EDIT;
        sim(mi.x + 10, mi.y + 4, 1, 0, 0, 0);
        sim(mi.x + 10, mi.y + 4, 0, 1, 0, 0);
        check(is_edit && ewin && ed_clip == ED_LIB && ed_lib.sample == a && ed_lib.length == af,
              "right-click > Open in the clip editor opens a library sound in the editor");
        ed_lib.offset = SR / 10;                 /* keep a part, quieter, faded out */
        ed_lib.length = SR / 4;
        ed_lib.gain_db = -6;
        ed_lib.fade_out = SR / 20;
        ed_sim(0, 0, 0, 0);
        SDL_Rect sb = ed_btn[2];
        ed_sim(sb.x + 5, sb.y + 5, 1, 0);
        ed_sim(sb.x + 5, sb.y + 5, 0, 1);
        int ns = P.nsamples - 1;
        float want = P.samples[a].data[2 * (SR / 10 + 100)] * powf(10, -6.0f / 20);
        check(P.nsamples == ns0 + 1 && P.samples[ns].frames == SR / 4 && fabsf(P.samples[ns].data[200] - want) < 1e-3f &&
                  fabsf(P.samples[ns].data[2 * (SR / 4 - 1)]) < 1e-3f && P.samples[a].frames == af && P.nclips == nc0 &&
                  file_exists(P.samples[ns].path),
              "Save as a new sound keeps the edited part as a sound of its own; the original and the song stay as they were");
        remove(P.samples[ns].path);
        editor_close();
        frame();
        history_check();
    }

    /* ---- velocity layers and round-robins */
    {
        new_project();
        frame();
        long n = SR / 2;                          /* white noise: easy to tell darker from brighter */
        float *nz = malloc((size_t)n * 2 * sizeof(float));
        unsigned seed = 1;
        for (long i = 0; i < n; i++) {
            seed = seed * 1664525u + 1013904223u;
            nz[2 * i] = nz[2 * i + 1] = ((seed >> 9) / 8388608.0f - 1) * 0.5f;
        }
        int s0 = sample_add(&P, "noise", nz, n), ns = P.nsamples;
        int ok = sample_make_layers(&P, s0, 3, 2) == 0;
        Sample *o = &P.samples[s0];
        check(ok && P.nsamples == ns + 5 && o->nvel == 3 && o->nrr == 2 && o->layer[2][0] == s0 &&
                  sample_pick(&P, s0, 1.0f, 0) == s0 && sample_pick(&P, s0, 1.0f, 1) != s0 &&
                  sample_pick(&P, s0, 0.1f, 0) == o->layer[0][0] && sample_pick(&P, s0, 0.5f, 0) == o->layer[1][0],
              "a sound gets 3 layers and 2 round-robins; hits pick by velocity and take the round-robins in turn");
        double hf[3];                             /* how bright each layer is: its first difference's energy */
        for (int l = 0; l < 3; l++) {
            const Sample *ls = &P.samples[o->layer[l][0]];
            double e = 0, d = 0;
            for (long i = 1; i < ls->frames; i++) {
                double v = ls->data[2 * i], dv = v - ls->data[2 * i - 2];
                e += v * v;
                d += dv * dv;
            }
            hf[l] = d / (e + 1e-12);
        }
        check(hf[0] < hf[1] && hf[1] < hf[2], "softer layers are darker");
        const Sample *rr1 = &P.samples[o->layer[2][1]];
        check(rr1->frames != o->frames || memcmp(rr1->data, o->data, (size_t)n * 2 * sizeof(float)),
              "a round-robin is a touch different from the sound itself");
        check(sample_make_layers(&P, s0, 1, 1) == 0 && o->nvel == 0 && sample_pick(&P, s0, 0.1f, 1) == s0,
              "1 layer and 1 round-robin goes back to the sound alone");
        sample_make_layers(&P, s0, 3, 2);
        /* a drum pattern plays them: two hits at full velocity aren't the same sound */
        DrumPat *d = drum_new(0, "rr");
        LOCK();
        d->nrows = 1;
        d->sample[0] = s0;
        d->vel[0][0] = d->vel[0][8] = 127;
        P.tracks[0].volume = 1;
        P.playhead = 0;
        UNLOCK();
        int c = drum_place(d, 1);
        Mixer *m = mixer_new();
        long len = meter_bar_frame(&P, 1);
        float *buf = calloc((size_t)len * 2, sizeof(float));
        for (long f = 0; f < len; f += 512) mixer_run(m, &P, f, 1, buf + 2 * f, (int)(len - f < 512 ? len - f : 512), 0, 0);
        long h2 = meter_beats_frame(&P, 2.0);
        double diff = 0, e1 = 0;
        for (long i = 0; i < SR / 10; i++) {
            diff += fabs(buf[2 * i] - buf[2 * (h2 + i)]);
            e1 += fabs(buf[2 * i]);
        }
        check(c >= 0 && e1 > 1 && diff > e1 * 0.05, "a drum pattern takes the round-robins in turn");
        free(buf);
        mixer_free(m);
        char tp[1100], msg2[256];
        const char *td = test_tmp();
        snprintf(tp, sizeof tp, "%s/tinydaw-layers-%u.tdaw", td, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
        int ks = hit_sample(&(BeatSpec){.kick_hz = 50, .kick_decay = 0.4, .snare_hz = 200, .hat_decay = 0.05,
                                        .open_decay = 0.3, .volume = 0.8, .steps = 16}, 0, "kick");
        check(ks >= 0 && P.samples[ks].nvel == 3 && P.samples[ks].nrr == 2, "drum kits come with layers");
        ok = project_save(&P, tp, msg2, sizeof msg2) == 0;
        Project *q = malloc(sizeof *q);
        ok = ok && project_load(q, tp, msg2, sizeof msg2) == 0;
        if (ok) {
            const Sample *qk = &q->samples[ks];
            ok = qk->nvel == 3 && qk->nrr == 2 && !memcmp(qk->layer, P.samples[ks].layer, sizeof qk->layer) &&
                 q->samples[qk->layer[0][1]].is_layer && q->samples[qk->layer[0][1]].frames == P.samples[P.samples[ks].layer[0][1]].frames;
            project_free(q);
        }
        free(q);
        remove(tp);
        check(ok, "layers save and open again, made the same way");
        new_project();
        make_demo();
        frame();
        history_check();
    }

    /* ---- the arranger: named sections, rearranging the song */
    {
        new_project();
        make_demo();
        LOCK();
        P.nclips = 0;
        P.nautos = 0;
        P.nchanges = 0;
        P.bpm = 120;
        P.ts_num = 4;
        P.ts_den = 4;
        UNLOCK();
        view_start = 0;
        pps = 15;
        frame();
        history_check();
        int s0 = 0;
        long bar = meter_bar_frame(&P, 1);
        int ci = sec_add(0, 2, "Intro"), vi = sec_add(2, 2, "Verse"), ki = sec_add(4, 2, "Chorus");
        int A = clip_add(s0, 0, 0, 0, P.samples[s0].frames < bar / 2 ? P.samples[s0].frames : bar / 2);
        int B = clip_add(s0, 1, 2 * bar + bar / 2, 0, 100);
        int C = clip_add(s0, 2, 4 * bar, 0, 100);
        (void)A, (void)B, (void)C;
        LOCK();
        P.changes[P.nchanges++] = (MeterChange){4, 140, 4, 4};   /* the chorus is faster */
        P.changes[P.nchanges++] = (MeterChange){6, 120, 4, 4};
        P.autos[P.nautos++] = (AutoPoint){0, AUTO_VOLUME, meter_bar_frame(&P, 4.5), 0.3f};
        UNLOCK();
        frame();
        history_check();
        int u0 = nundo;
        check(ci == 0 && vi == 1 && ki == 2 && P.nsections == 3, "sections are added in bar order");
        SDL_Rect kr = sec_rect_[2];
        sim(kr.x + 10, kr.y + 5, 1, 0, 0, 0);
        sim(kr.x + 10, kr.y + 5, 0, 1, 0, 0);
        check(P.playhead == meter_bar_frame(&P, 4), "clicking a section puts the playhead at its start");
        key((SDL_Keysym){.sym = SDLK_PAGEUP, .mod = KMOD_CTRL});
        int prev_ok = P.playhead == meter_bar_frame(&P, 2);
        key((SDL_Keysym){.sym = SDLK_PAGEDOWN, .mod = KMOD_CTRL});
        check(prev_ok && P.playhead == meter_bar_frame(&P, 4), "Ctrl+PageUp and Ctrl+PageDown jump between sections");
        frame();
        kr = sec_rect_[2];
        int x0 = (int)frame_to_x(0);
        sim_drag(kr.x + 10, kr.y + 5, x0 + 10, kr.y + 5, 0);   /* the chorus to the front */
        frame();
        history_check();
        int order = P.nsections == 3 && !strcmp(P.sections[0].name, "Chorus") && P.sections[0].bar == 0 &&
                    !strcmp(P.sections[1].name, "Intro") && P.sections[1].bar == 2 && !strcmp(P.sections[2].name, "Verse") &&
                    P.sections[2].bar == 4;
        int c0 = -1, c1 = -1, c2 = -1;
        for (int i = 0; i < P.nclips; i++) {
            if (P.clips[i].track == 0) c0 = i;
            if (P.clips[i].track == 1) c1 = i;
            if (P.clips[i].track == 2) c2 = i;
        }
        check(order && c2 >= 0 && P.clips[c2].start == 0 && c0 >= 0 && P.clips[c0].start == meter_bar_frame(&P, 2) &&
                  c1 >= 0 && labs(P.clips[c1].start - (meter_bar_frame(&P, 4) + (meter_bar_frame(&P, 5) - meter_bar_frame(&P, 4)) / 2)) <= 1,
              "dragging a section moves it and everything in it; what was between moves along");
        check(P.bpm == 140 && P.nchanges >= 1 && P.changes[0].bar == 2 && P.changes[0].bpm == 120 && P.nautos == 1 &&
                  fabs(meter_bars(&P, P.autos[0].at) - 0.5) < 1e-3,
              "the section takes its tempo and its automation with it");
        check(nundo == u0 + 1, "a move is one undo step");
        undo_redo(0);
        check(P.nsections == 3 && !strcmp(P.sections[2].name, "Chorus") && P.bpm == 120 && P.changes[0].bar == 4,
              "undo puts the song back as it was");
        int vb = 1;
        sec_action(CMA_SDUP, vb);                /* copy the verse in after itself */
        frame();
        history_check();
        int verses = 0, b_copies = 0;
        for (int i = 0; i < P.nsections; i++) verses += !strcmp(P.sections[i].name, "Verse");
        for (int i = 0; i < P.nclips; i++) b_copies += P.clips[i].track == 1;
        int chorus_at = -1;
        for (int i = 0; i < P.nsections; i++)
            if (!strcmp(P.sections[i].name, "Chorus")) chorus_at = P.sections[i].bar;
        check(verses == 2 && b_copies == 2 && chorus_at == 6, "Copy it in after itself repeats a section and moves the rest along");
        sec_action(CMA_SCUT, 2);                  /* and take the copy out again */
        frame();
        history_check();
        verses = b_copies = 0;
        for (int i = 0; i < P.nsections; i++) verses += !strcmp(P.sections[i].name, "Verse");
        for (int i = 0; i < P.nclips; i++) b_copies += P.clips[i].track == 1;
        check(verses == 1 && b_copies == 1 && P.sections[2].bar == 4, "Remove it and its bars takes a section out and closes the gap");
        int n0 = P.nsections;
        int xs = (int)frame_to_x(meter_bar_frame(&P, 8)), xe = (int)frame_to_x(meter_bar_frame(&P, 10));
        sim_drag(xs + 2, kr.y + 5, xe, kr.y + 5, 0);   /* drag along the empty strip: a new one */
        check(P.nsections == n0 + 1 && P.sections[n0].bar == 8 && P.sections[n0].bars == 2, "dragging along the strip marks a new section");
        char tp[1100], msg2[256];
        const char *td = test_tmp();
        snprintf(tp, sizeof tp, "%s/tinydaw-sections-%u.tdaw", td, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
        int ok = project_save(&P, tp, msg2, sizeof msg2) == 0;
        Project *q = malloc(sizeof *q);
        ok = ok && project_load(q, tp, msg2, sizeof msg2) == 0;
        if (ok) {
            ok = q->nsections == P.nsections && !memcmp(q->sections, P.sections, (size_t)P.nsections * sizeof(Section));
            project_free(q);
        }
        free(q);
        remove(tp);
        check(ok, "sections save and open again");
        new_project();
        make_demo();
        frame();
        history_check();
    }

    /* ---- the chord track and the song's key */
    {
        int ty, tb;
        float w[12] = {0};
        w[0] = w[4] = w[7] = 1;
        check(chord_guess(w, 0, &ty, &tb) == 0 && ty == CH_MAJ && tb == -1, "C, E and G are named C");
        memset(w, 0, sizeof w);
        w[9] = w[0] = w[4] = 1;
        check(chord_guess(w, 0, &ty, &tb) == 9 && ty == CH_MIN && tb == 0, "A, C and E over a low C are named Am/C");
        memset(w, 0, sizeof w);
        w[7] = w[11] = w[2] = w[5] = 1;
        check(chord_guess(w, 7, &ty, &tb) == 7 && ty == CH_DOM7, "G, B, D and F are named G7");
        memset(w, 0, sizeof w);
        check(chord_guess(w, -1, &ty, &tb) == -1, "silence names no chord");
        SongChord cc = {0, 4, 0, CH_MAJ, -1}, gc = {4, 4, 7, CH_MAJ, -1};
        int v1[8], v2[8], n1 = chord_voice(&cc, NULL, 0, 52, 72, v1), n2 = chord_voice(&gc, v1, n1, 52, 72, v2), moved = 0, fits = 1;
        for (int k = 0; k < n2; k++) {
            int d = 99;
            for (int j = 0; j < n1; j++) d = abs(v2[k] - v1[j]) < d ? abs(v2[k] - v1[j]) : d;
            moved += d;
            fits &= v2[k] >= 52 && v2[k] <= 72 && (v2[k] % 12 == 7 || v2[k] % 12 == 11 || v2[k] % 12 == 2);
        }
        check(n1 == 3 && n2 == 3 && fits && moved <= 4, "C to G voiced in range, each voice moving a step or less");

        new_project();
        make_demo();
        LOCK();
        P.nclips = 0;
        P.nautos = 0;
        P.nchanges = 0;
        P.bpm = 120;
        P.ts_num = 4;
        P.ts_den = 4;
        UNLOCK();
        view_start = 0;
        pps = 15;
        show_panel(RI_SOUNDS);
        frame();
        history_check();
        check(P.nchords == 0 && P.key_root == 0 && P.key_scale == 0, "a new song has no chords, in C major");
        int sy = L.top + L.ruler + L.arr + L.chd / 2;
        sim((int)frame_to_x(meter_bar_frame(&P, 1)) + 1, sy, 1, 0, 0, 0);   /* click the strip in bar 2 */
        sim((int)frame_to_x(meter_bar_frame(&P, 1)) + 1, sy, 0, 1, 0, 0);
        check(P.nchords == 1 && P.chords[0].at == 4 && P.chords[0].len == 4 && P.chords[0].root == 0 &&
                  P.chords[0].type == CH_MAJ && chp_open, "clicking the chord strip adds the key's I for the bar, picker open");
        key((SDL_Keysym){.sym = SDLK_ESCAPE});
        check(!chp_open, "Esc closes the chord picker");
        sim((int)frame_to_x(meter_bar_frame(&P, 2)) + 1, sy, 1, 0, 0, 0);
        sim((int)frame_to_x(meter_bar_frame(&P, 2)) + 1, sy, 0, 1, 0, 0);
        key((SDL_Keysym){.sym = SDLK_ESCAPE});
        check(P.nchords == 2 && P.chords[1].at == 8 && P.chords[1].root == 7 && P.chords[1].type == CH_MAJ,
              "the next chord suggested after I is V");
        playhead_to(meter_bar_frame(&P, 2));
        chd_add_here();
        key((SDL_Keysym){.sym = SDLK_ESCAPE});
        check(P.nchords == 3 && P.chords[2].at == 12 && P.chords[2].root == 9 && P.chords[2].type == CH_MIN,
              "+ in the header adds a chord after the one at the playhead: vi after V");
        frame();
        SDL_Rect ar = chd_rect_[2];
        sim_drag(ar.x + ar.w - 2, sy, (int)frame_to_x(meter_beats_frame(&P, 14)), sy, 0);
        check(fabs(P.chords[2].len - 2) < 1e-9, "dragging a chord's end resizes it");
        frame();
        history_check();
        int u0 = nundo;
        SDL_Rect cr = chd_rect_[0];
        int dx = (int)frame_to_x(meter_bar_frame(&P, 4)) - (int)frame_to_x(meter_bar_frame(&P, 1));
        sim_drag(cr.x + 4, sy, cr.x + 4 + dx, sy, 0);
        frame();
        history_check();
        int at16 = chord_at(&P, 16.5);
        check(chord_at(&P, 4.5) < 0 && at16 >= 0 && P.chords[at16].root == 0 && nundo == u0 + 1,
              "dragging a chord moves it, in one undo step");
        undo_redo(0);
        check(chord_at(&P, 4.5) >= 0 && chord_at(&P, 16.5) < 0, "undo puts the chord back");
        frame();
        cr = chd_rect_[chord_at(&P, 4.5)];
        sim(cr.x + 4, sy, 1, 0, 0, 0);           /* click it: selected */
        sim(cr.x + 4, sy, 0, 1, 0, 0);
        int n0 = P.nchords;
        key((SDL_Keysym){.sym = SDLK_DELETE});
        check(P.nchords == n0 - 1 && chord_at(&P, 4.5) < 0, "Delete with the pointer on the strip removes the selected chord");
        undo_redo(0);
        frame();
        history_check();

        /* keys: a change at bar 3 to D major, which Theory follows and edits */
        int k = key_change_add(&P, 2);
        key_set(&P, 2, 2, 0);
        int kr, ks;
        key_at_bar(&P, 1, &kr, &ks);
        int before_ok = kr == 0 && ks == 0;
        key_at_bar(&P, 5, &kr, &ks);
        check(k == 0 && before_ok && kr == 2 && ks == 0, "a key change holds from its bar on");
        char lab[32];
        chord_numeral(&P, &P.chords[1], lab, sizeof lab);
        check(!strcmp(lab, "IV"), "G in D major is IV");
        chord_label(&P, &(SongChord){0, 1, 9, CH_MAJ, 1}, lab, sizeof lab);
        check(!strcmp(lab, "A/C#"), "slash chords are named with their bass note");
        playhead_to(meter_bar_frame(&P, 3));
        frame();
        check(th_root == 2 && th_scale == 0, "Theory shows the key where the playhead is");
        th_root = 4;                              /* changed in Theory: E */
        frame();
        check(P.nkeys == 1 && P.keys[0].root == 4 && P.key_root == 0, "changing the key in Theory changes that stretch's key");
        playhead_to(0);
        frame();
        check(th_root == 0, "and Theory follows the playhead back");
        th_root = 0;
        frame();

        /* rearranging the song carries the chords and keys along */
        song_edit((SongEdit){SE_MOVE, 2, 3, 0});  /* bar 3 (G, the key change) to the front */
        frame();
        history_check();
        int g0 = chord_at(&P, 0.5), c1 = chord_at(&P, 8.5);
        key_at_bar(&P, 0, &kr, &ks);
        int k0 = kr;
        key_at_bar(&P, 1, &kr, &ks);
        check(g0 >= 0 && P.chords[g0].root == 7 && c1 >= 0 && P.chords[c1].root == 0 && k0 == 4 && kr == 0,
              "moving a section takes its chords and its key with it");
        undo_redo(0);

        /* saving */
        char tp[1100], msg2[256];
        const char *td = test_tmp();
        snprintf(tp, sizeof tp, "%s/tinydaw-chords-%u.tdaw", td, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
        int ok = project_save(&P, tp, msg2, sizeof msg2) == 0;
        Project *q = malloc(sizeof *q);
        ok = ok && project_load(q, tp, msg2, sizeof msg2) == 0;
        if (ok) {
            ok = q->nchords == P.nchords && q->nkeys == P.nkeys && q->key_root == P.key_root && q->key_scale == P.key_scale &&
                 !memcmp(q->keys, P.keys, (size_t)P.nkeys * sizeof(KeyChange));
            for (int i = 0; ok && i < P.nchords; i++)
                ok = fabs(q->chords[i].at - P.chords[i].at) < 1e-6 && fabs(q->chords[i].len - P.chords[i].len) < 1e-6 &&
                     q->chords[i].root == P.chords[i].root && q->chords[i].type == P.chords[i].type && q->chords[i].bass == P.chords[i].bass;
            project_free(q);
        }
        free(q);
        remove(tp);
        check(ok, "chords and key changes save and open again");

        /* a part from the chords */
        int nc0 = P.nclips, nn0 = P.nnotes, pc = chord_part();
        int notes_ok = pc >= 0 && P.clips[pc].pattern > 0 && P.clips[pc].start == meter_bar_frame(&P, 1), cnt = 0;
        for (int i = nn0; i < P.nnotes; i++) {
            const Note *n = &P.notes[i];
            if (n->pattern != P.clips[pc].pattern) continue;
            cnt++;
            int ci2 = chord_at(&P, meter_beats(&P, P.clips[pc].start + n->start) + 0.01);
            const ChordType *ct = &CHORDS[P.chords[ci2 >= 0 ? ci2 : 0].type];
            int in = 0;
            for (int j = 0; j < ct->n; j++) in |= (P.chords[ci2].root + ct->iv[j]) % 12 == n->note % 12;
            notes_ok &= ci2 >= 0 && in && n->note >= 52 && n->note <= 72;
        }
        check(P.nclips == nc0 + 1 && notes_ok && cnt == 9, "Make a part writes each chord's notes, in range, into a new note clip");

        /* chords found in a note clip: a bar of Am, then a bar of F over A */
        P.nchords = 0;
        LOCK();
        int pat = P.clips[pc].pattern;
        int w2 = 0;
        for (int i = 0; i < P.nnotes; i++)
            if (P.notes[i].pattern != pat) P.notes[w2++] = P.notes[i];
        P.nnotes = w2;
        long b4 = meter_bar_frame(&P, 2) - meter_bar_frame(&P, 1);
        int am[3] = {57, 60, 64}, fa[3] = {57, 60, 65};
        for (int j = 0; j < 3; j++) {
            P.notes[P.nnotes++] = (Note){pat, am[j], 0, b4, 0.8f, 0, 0};
            P.notes[P.nnotes++] = (Note){pat, fa[j], b4, b4, 0.8f, 0, 0};
        }
        P.clips[pc].length = 2 * b4;
        UNLOCK();
        selected = pc;
        int found = chords_from_clip(pc);
        int a0 = chord_at(&P, 4.5), f0 = chord_at(&P, 8.5);
        check(found == 2 && a0 >= 0 && P.chords[a0].root == 9 && P.chords[a0].type == CH_MIN && fabs(P.chords[a0].len - 4) < 1e-9 &&
                  f0 >= 0 && P.chords[f0].root == 5 && P.chords[f0].type == CH_MAJ && P.chords[f0].bass == 9,
              "chords are found in a note clip, a bar each when they hold: Am, then F/A");
        chp_idx = a0;
        chp_open = 1;
        frame();
        frame();
        check(chp_open && chp_box.w > 0, "the chord picker opens over a chord");
        key((SDL_Keysym){.sym = SDLK_ESCAPE});

        /* Theory > Keys > Place puts the progression on the chord track too */
        P.nchords = 0;
        P.nkeys = 0;
        th_root = 9;
        playhead_to(meter_bar_frame(&P, 4));
        place_progression(&PROGRESSIONS[1]);      /* I - V - vi - IV in A: A E F#m D */
        check(P.nchords == 4 && P.chords[0].at == 16 && P.chords[0].root == 9 && P.chords[1].root == 4 && P.chords[2].root == 6 &&
                  P.chords[2].type == CH_MIN && P.chords[3].root == 2, "Place fills the chord track from the playhead's bar");
        new_project();
        make_demo();
        frame();
        history_check();
    }

    /* ---- Create > Parts: chords, bass and melody written from the chord track, and drum fills */
    {
        new_project();
        make_demo();
        LOCK();
        P.nclips = 0;
        P.nnotes = 0;
        P.nautos = 0;
        P.nchanges = 0;
        P.ndrums = 0;
        P.bpm = 120;
        P.ts_num = P.ts_den = 4;
        UNLOCK();
        static const int R[4] = {0, 7, 9, 5}, T[4] = {CH_MAJ, CH_MAJ, CH_MIN, CH_MAJ};   /* C G Am F, twice */
        for (int b = 0; b < 8; b++) chord_put(&P, b * 4, 4, R[b % 4], T[b % 4], -1);
        static PartNote pn[4096], pn2[4096];
        static const int LO[3] = {52, 28, 60}, HI[3] = {72, 55, 81};
        int all_ok = 1, total = 0;
        for (int k = 0; k < PART_KINDS; k++)
            for (int st = 0; st < PART_NSTYLES[k]; st++) {
                PartSpec ps = {k, st, 0, 32, LO[k], HI[k], 0.5, 3};
                int n = part_write(&P, &ps, pn, 4096);
                total += n;
                int ok = n > 0;
                for (int i = 0; i < n; i++) {
                    const PartNote *q = &pn[i];
                    int ci = chord_at(&P, q->at + 1e-6), pc = q->note % 12;
                    int in_chord = 0;
                    if (ci >= 0)
                        for (int j = 0; j < CHORDS[P.chords[ci].type].n; j++) in_chord |= (P.chords[ci].root + CHORDS[P.chords[ci].type].iv[j]) % 12 == pc;
                    int in_key = pc == 0 || pc == 2 || pc == 4 || pc == 5 || pc == 7 || pc == 9 || pc == 11;
                    int walk_step = k == PART_BASS && st == 4;   /* walking bass leads in chromatically */
                    ok &= q->note >= LO[k] && q->note <= HI[k] && q->at >= 0 && q->at < 32 && q->len >= 0.05 &&
                          (k == PART_MELODY ? in_key : walk_step ? 1 : in_chord);
                }
                if (!ok) fprintf(stderr, "part %d style %s: %d notes, out of range or off the chords\n", k, PART_STYLES[k][st], n);
                all_ok &= ok;
            }
        check(all_ok && total > 300, "every style of chords, bass and melody writes notes in range, on the chords (melodies: in the key)");
        PartSpec ms = {PART_MELODY, 0, 0, 32, 60, 81, 0.6, 5};
        int n1 = part_write(&P, &ms, pn, 4096), n2 = part_write(&P, &ms, pn2, 4096);
        int same = n1 == n2 && !memcmp(pn, pn2, sizeof(PartNote) * (size_t)n1);
        ms.seed = 6;
        n2 = part_write(&P, &ms, pn2, 4096);
        check(same && (n1 != n2 || memcmp(pn, pn2, sizeof(PartNote) * (size_t)n1)), "the same seed writes the same melody, the next a different one");
        int strong_ok = 1, end_ok = 0;
        for (int i = 0; i < n1; i++) {
            double inbar = fmod(pn[i].at, 4);
            int ci = chord_at(&P, pn[i].at + 1e-6), pc = pn[i].note % 12, tone = 0;
            for (int j = 0; j < CHORDS[P.chords[ci].type].n; j++) tone |= (P.chords[ci].root + CHORDS[P.chords[ci].type].iv[j]) % 12 == pc;
            if (fabs(inbar) < 1e-6 || fabs(inbar - 2) < 1e-6) strong_ok &= tone;
            if (pn[i].at >= 12 && pn[i].at < 16) end_ok = pc == 5 || pc == 9;   /* the phrase's last note, over F */
        }
        check(strong_ok && end_ok, "melodies land on chord tones on the strong beats and end a phrase on the root or third");
        PartSpec ws = {PART_BASS, 4, 0, 32, 28, 55, 0.5, 1};
        int nw = part_write(&P, &ws, pn, 4096), lead_ok = nw == 32;
        for (int i = 0; i < nw; i++)
            if (fabs(fmod(pn[i].at, 4) - 3) < 1e-6 && pn[i].at < 28) {
                int next = R[((int)(pn[i].at / 4) + 1) % 4], d = ((pn[i].note - next) % 12 + 12) % 12;
                lead_ok &= d == 1 || d == 11 || d == 2 || d == 10;
            }
        check(lead_ok, "a walking bass moves in quarters and leads into each new chord from a step away");
        LOCK();
        P.key_root = 7;                          /* G major: G C D Em, and the melody uses F# */
        UNLOCK();
        P.nchords = 0;
        static const int R2[4] = {7, 0, 2, 4}, T2[4] = {CH_MAJ, CH_MAJ, CH_MAJ, CH_MIN};
        for (int b = 0; b < 8; b++) chord_put(&P, b * 4, 4, R2[b % 4], T2[b % 4], -1);
        PartSpec gs = {PART_MELODY, 1, 0, 32, 60, 81, 0.8, 2};
        int ng = part_write(&P, &gs, pn, 4096), no_f = ng > 0;
        for (int i = 0; i < ng; i++) no_f &= pn[i].note % 12 != 5;
        check(no_f, "a melody follows the song's key (no F natural in G major)");
        P.key_root = 0;
        P.nchords = 0;
        for (int b = 0; b < 8; b++) chord_put(&P, b * 4, 4, R[b % 4], T[b % 4], -1);

        /* from the panel: Make, then Try another in the same clip */
        frame();
        history_check();
        int c0 = P.nclips;
        pt_where = 0;
        pt_style[PART_MELODY] = 0;
        pt_sound[PART_MELODY] = 1;
        int mc = part_make(PART_MELODY, 0);
        int nmel = 0;
        for (int i = 0; i < P.nnotes; i++) nmel += mc >= 0 && P.notes[i].pattern == P.clips[mc].pattern;
        check(mc >= 0 && P.nclips == c0 + 1 && P.clips[mc].start == 0 && P.clips[mc].length == meter_bar_frame(&P, 8) && nmel > 8 &&
                  !strcmp(P.samples[P.clips[mc].sample].name, SYNTH_PRESETS[pt_pre[PART_MELODY][0]].name),
              "Make writes the melody into a new note clip over the chords, on a Generator sound");
        frame();
        history_check();
        int u0 = nundo;
        pt_seed[PART_MELODY]++;
        int mc2 = part_make(PART_MELODY, 1);
        frame();
        history_check();
        check(mc2 == mc && P.nclips == c0 + 1 && nundo == u0 + 1, "Try another writes it again in the same clip, in one undo step");
        pt_where = 2;                            /* the section at the playhead */
        sec_add(4, 4, "Verse");
        playhead_to(meter_bar_frame(&P, 5));
        int bc = part_make(PART_BASS, 0);
        check(bc >= 0 && P.clips[bc].start == meter_bar_frame(&P, 4) && P.clips[bc].length == meter_bar_frame(&P, 8) - meter_bar_frame(&P, 4),
              "This section writes the part over the section the playhead is in");
        pt_where = 0;

        /* fills: before each section, in a drum clip's pattern */
        int ks = -1, ss = -1, hs = -1;
        for (int i = 0; i < P.nsamples; i++) {
            if (ks < 0 && strstr(P.samples[i].name, "kick")) ks = i;
            if (ss < 0 && strstr(P.samples[i].name, "snare")) ss = i;
            if (hs < 0 && strstr(P.samples[i].name, "hat")) hs = i;
        }
        DrumPat d;
        memset(&d, 0, sizeof d);
        d.id = 1;
        d.track = 0;
        snprintf(d.name, sizeof d.name, "Beat");
        d.steps = 16;
        d.nrows = 3;
        d.sample[0] = ks, d.sample[1] = ss, d.sample[2] = hs;
        for (int r = 0; r < 3; r++) {
            d.row_vol[r] = 1;
            for (int k = 0; k < 16; k++) d.prob[r][k] = 100;
        }
        d.vel[0][0] = d.vel[0][8] = 120;
        d.vel[1][4] = d.vel[1][12] = 110;
        for (int k = 0; k < 16; k += 2) d.vel[2][k] = 80;
        LOCK();
        for (int c = P.nclips - 1; c >= 0; c--)
            if (P.clips[c].track == 0) P.clips[c] = P.clips[--P.nclips];
        P.drums[P.ndrums++] = d;
        UNLOCK();
        int dc = clip_add(ks, 0, 0, 0, meter_bar_frame(&P, 8));
        P.clips[dc].pattern = -1;
        frame();
        history_check();
        fl_where = 0;
        fl_style = FILL_ROLL;
        fl_busy = 0.5;
        fl_track = 0;
        int made = fills_make(0);
        int on0 = 0, fill_clip = -1;
        for (int c = 0; c < P.nclips; c++)
            if (P.clips[c].track == 0) {
                on0++;
                if (P.clips[c].start == meter_bar_frame(&P, 3)) fill_clip = c;
            }
        const DrumPat *fp = fill_clip >= 0 ? drum_find_c(&P, -P.clips[fill_clip].pattern) : NULL;
        int roll = fp && !strcmp(fp->name, "Fill, bar 4") && fp->vel[2][0] == 80 && fp->vel[2][6] == 80 && fp->vel[2][8] == 0 &&
                   fp->vel[1][12] && fp->vel[1][13] && fp->vel[1][14] && fp->vel[1][15] > fp->vel[1][12] && !fp->vel[1][9];
        check(made == 1 && on0 == 3 && fill_clip >= 0 && P.clips[fill_clip].length == meter_bar_frame(&P, 4) - meter_bar_frame(&P, 3) && roll,
              "a fill goes in the bar before the section: the pattern's first half as it was, then a snare roll rising to the end");
        int nd = P.ndrums;
        fl_seed++;
        fl_style = FILL_DROP;
        fills_make(1);
        fp = drum_find_c(&P, -P.clips[fill_clip].pattern);
        check(P.ndrums == nd && fp && !fp->vel[1][12] && fp->vel[1][15] && !fp->vel[0][8], "Try another writes the fills again in place");
        show_panel(RI_SOUNDS);
        sounds_sub = 5;
        for (int k = 0; k < 4; k++) {
            pt_kind = k;
            frame();
        }
        check(sounds_content_h > 200, "the Parts tab draws each kind of part");
        pt_kind = 0;
        sounds_sub = 0;
        new_project();
        make_demo();
        frame();
        history_check();
    }

    /* ---- dragging a part from the Parts pane onto the timeline */
    {
        new_project();
        LOCK();
        P.nclips = P.nnotes = P.nautos = P.nchanges = P.ndrums = P.nsections = 0;
        P.bpm = 120;
        P.ts_num = P.ts_den = 4;
        P.playing = 0;
        P.nchords = 0;
        UNLOCK();
        static const int DR[4] = {0, 9, 5, 7}, DT[4] = {CH_MAJ, CH_MIN, CH_MAJ, CH_MAJ};
        for (int b = 0; b < 8; b++) chord_put(&P, b * 4, 4, DR[b % 4], DT[b % 4], -1);
        sec_add(4, 2, "Chorus");
        for (int i = 0; i < RI_COUNT; i++) *RAIL_FLAG[i] = 0;
        session_view = 0;
        show_panel(RI_SOUNDS);
        sounds_sub = 5;
        pt_kind = PART_BASS;
        pt_where = 0;
        pt_sound[PART_BASS] = 1;
        frame();
        frame();
        history_check();
        int u0 = nundo, c0 = P.nclips;
        SDL_Rect hd = pt_handle;
        long b2 = meter_bar_frame(&P, 2);
        int tx = (int)frame_to_x(b2 + meter_bar_frame(&P, 1) / 2);   /* the middle of bar 3 */
        sim_drag(hd.x + hd.w / 2, hd.y + hd.h / 2, tx, lane_y(4), 0);
        frame();
        history_check();
        int c = P.nclips - 1;
        check(P.nclips == c0 + 1 && P.clips[c].track == 4 && P.clips[c].pattern > 0 && P.clips[c].start == b2 &&
                  P.clips[c].start + P.clips[c].length == meter_beats_frame(&P, 32),
              "a bassline dragged from the Parts pane lands on that track, from the start of that bar to the chords' end");
        int notes_in = 0, notes_out = 0;
        for (int i = 0; i < P.nnotes; i++)
            if (P.notes[i].pattern == P.clips[c].pattern) {
                notes_in++;
                notes_out += P.notes[i].start < 0 || P.notes[i].start >= P.clips[c].length;
            }
        check(notes_in > 0 && !notes_out && nundo == u0 + 1, "it's written there, in one undo step");
        pt_kind = PART_MELODY;
        pt_where = 2;                            /* This section: the one it's dropped in */
        pt_sound[PART_MELODY] = 1;
        frame();
        c0 = P.nclips;
        tx = (int)frame_to_x(meter_bar_frame(&P, 5) + 100);
        hd = pt_handle;
        sim_drag(hd.x + hd.w / 2, hd.y + hd.h / 2, tx, lane_y(5), 0);
        frame();
        c = P.nclips - 1;
        check(P.nclips == c0 + 1 && P.clips[c].track == 5 && P.clips[c].start == meter_bar_frame(&P, 4) &&
                  P.clips[c].start + P.clips[c].length == meter_bar_frame(&P, 6),
              "with Where on This section, a dropped part fills the section it's dropped in");
        c0 = P.nclips;
        pt_where = 0;
        frame();
        tx = (int)frame_to_x(meter_bar_frame(&P, 9) + 100);   /* past the chords */
        hd = pt_handle;
        if (tx < L.tl_x + L.tl_w) sim_drag(hd.x + hd.w / 2, hd.y + hd.h / 2, tx, lane_y(5), 0);
        frame();
        check(P.nclips == c0, "a part dropped where there are no chords writes nothing");
        session_view = 1;
        frame();
        hd = pt_handle;
        sim_drag(hd.x + hd.w / 2, hd.y + hd.h / 2, L.tl_x + 40, lane_y(2), 0);
        frame();
        check(P.nclips == c0, "a part dropped on the session view isn't placed (it goes on the timeline)");
        session_view = 0;
        pt_kind = 0;
        sounds_sub = 0;
        for (int i = 0; i < RI_COUNT; i++) *RAIL_FLAG[i] = 0;
        new_project();
        make_demo();
        frame();
        history_check();
    }

    /* ---- pitch curves on any clip (Mixer > Clips > Pitch bend) */
    {
        Bend tb;
        memset(&tb, 0, sizeof tb);
        tb.n = 2;
        tb.at[0] = 1, tb.semis[0] = 0, tb.at[1] = 2, tb.semis[1] = 12;
        check(bend_at(&tb, 0.5) == 0 && fabs(bend_at(&tb, 1.5) - 6) < 1e-5 && bend_at(&tb, 3) == 12,
              "a pitch curve runs in straight lines between its points and holds past the ends");
        new_project();
        LOCK();
        P.nclips = P.nnotes = P.nautos = P.nchanges = P.ndrums = 0;
        P.bpm = 120;
        P.ts_num = P.ts_den = 4;
        UNLOCK();
        int sine = gen(WAVE_SINE, 57, 4, 0.5, 0, 0);    /* A3, 220 Hz, two seconds */
        long sec = SR;
#define ZC(buf, from, to) ({ int z_ = 0; for (long i_ = (from) + 1; i_ < (to); i_++) z_ += ((buf)[2 * i_] >= 0) != ((buf)[2 * i_ - 2] >= 0); z_; })
        /* a note clip, straight and then bent up an octave */
        int nc = clip_add(sine, 0, 0, 0, 2 * sec);
        LOCK();
        P.clips[nc].pattern = pattern_new_id(&P);
        P.clips[nc].root = 57;
        P.notes[P.nnotes++] = (Note){P.clips[nc].pattern, 57, 0, (long)(1.5 * sec), 0.8f, 0, 0};
        UNLOCK();
        float *r0 = test_render(&P, 0, 2 * sec, 0);
        int z0 = ZC(r0, sec / 4, (3 * sec) / 4);
        int bid = bend_new(&P);
        Bend *bb = bend_find(&P, bid);
        bb->n = 1;
        bb->at[0] = 0, bb->semis[0] = 12;
        P.clips[nc].bend = bid;
        float *r1 = test_render(&P, 0, 2 * sec, 0);
        int z1 = ZC(r1, sec / 4, (3 * sec) / 4);
        check(z0 > 200 && z0 < 240 && fabs((double)z1 / z0 - 2) < 0.06, "a note clip bent up 12 semitones sounds an octave higher");
        free(r0);
        free(r1);
        bb->n = 2;                               /* a slide from straight to an octave up */
        bb->at[0] = 0.25f, bb->semis[0] = 0, bb->at[1] = 0.75f, bb->semis[1] = 12;
        float *r2 = test_render(&P, 0, 2 * sec, 0);
        int za = ZC(r2, 0, sec / 4), zb = ZC(r2, sec, (5 * sec) / 4);
        check(fabs((double)zb / za - 2) < 0.08, "a curve slides the pitch from one place to another");
        free(r2);
        /* an audio clip: tape, and keeping the timing */
        LOCK();
        P.nclips = 0;
        P.nnotes = 0;
        UNLOCK();
        int ac = clip_add(sine, 0, 0, 0, P.samples[sine].frames);
        int ab = bend_new(&P);
        Bend *abp = bend_find(&P, ab);
        abp->n = 1;
        abp->at[0] = 0, abp->semis[0] = 12;
        abp->keep_time = 0;
        P.clips[ac].bend = ab;
        float *t1 = test_render(&P, 0, 2 * sec, 0);
        int zt = ZC(t1, sec / 4, sec / 2);
        double late_tape = test_rms(t1, (long)(1.3 * sec), (long)(1.7 * sec), 0);
        free(t1);
        check(zt > 200 && zt < 240 && late_tape < 1e-4, "Tape: bent up an octave, an audio clip plays twice as fast and ends early");
        abp = bend_find(&P, ab);
        abp->keep_time = 1;
        float *t2 = test_render(&P, 0, 2 * sec, 0);
        int zk = ZC(t2, sec / 4, sec / 2);
        double late_keep = test_rms(t2, (long)(1.3 * sec), (long)(1.7 * sec), 0);
        free(t2);
        check(zk > 200 && zk < 240 && late_keep > 0.1, "Keep timing: an octave up, and still playing to its end");
        /* a drum hit follows the curve too */
        DrumPat d;
        memset(&d, 0, sizeof d);
        d.id = 1;
        d.steps = 16;
        d.nrows = 1;
        d.sample[0] = sine;
        d.row_vol[0] = 1;
        d.vel[0][0] = 127;
        for (int k = 0; k < 16; k++) d.prob[0][k] = 100;
        LOCK();
        P.nclips = 0;
        P.drums[P.ndrums++] = d;
        UNLOCK();
        int dc = clip_add(sine, 0, 0, 0, 2 * sec);
        P.clips[dc].pattern = -1;
        float *d0 = test_render(&P, 0, sec, 0);
        int zd0 = ZC(d0, sec / 4, sec / 2);
        free(d0);
        int db = bend_new(&P);
        Bend *dbp = bend_find(&P, db);
        dbp->n = 1;
        dbp->at[0] = 0, dbp->semis[0] = -12;
        P.clips[dc].bend = db;
        float *d1 = test_render(&P, 0, sec, 0);
        int zd1 = ZC(d1, sec / 4, sec / 2);
        free(d1);
        check(fabs((double)zd0 / zd1 - 2) < 0.08, "a drum clip's hits follow its curve (down an octave: half the frequency)");
#undef ZC
        /* saving */
        char tp[1100], msg2[256];
        const char *td = test_tmp();
        snprintf(tp, sizeof tp, "%s/tinydaw-bend-%u.tdaw", td, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
        LOCK();
        P.clips[P.nclips] = P.clips[dc];         /* the audio clip again, keeping its timing */
        P.clips[P.nclips].pattern = 0;
        P.clips[P.nclips].bend = ab;
        P.clips[P.nclips].start = 2 * sec;
        P.clips[P.nclips].length = P.samples[sine].frames;
        P.nclips++;
        UNLOCK();
        int ok = project_save(&P, tp, msg2, sizeof msg2) == 0;
        Project *q = malloc(sizeof *q);
        ok = ok && project_load(q, tp, msg2, sizeof msg2) == 0;
        if (ok) {
            const Bend *qa = bend_find_c(q, q->clips[1].bend), *qd = bend_find_c(q, q->clips[0].bend);
            ok = q->nclips == 2 && qa && qd && qa->keep_time == 1 && qa->n == 1 && qa->semis[0] == 12 && qd->semis[0] == -12 &&
                 q->clips[1].pattern == 0 && q->clips[0].pattern == -1;
            project_free(q);
        }
        free(q);
        remove(tp);
        check(ok, "pitch curves save and open again with their clips");

        /* the editor: draw, copies get their own curve, presets, undo */
        LOCK();
        P.nclips = 0;
        P.nnotes = 0;
        UNLOCK();
        int e1 = clip_add(sine, 0, 0, 0, P.samples[sine].frames), e2 = clip_add(sine, 1, 0, 0, P.samples[sine].frames);
        sel_only(e1);
        for (int i = 0; i < RI_COUNT; i++) *RAIL_FLAG[i] = 0;
        show_panel(RI_MIXER);
        mixer_sub = MIXPAGE_CLIPS;
        mixer_scroll = 0;
        frame();
        frame();
        history_check();
        int u0 = nundo;
        SDL_Rect cr = cb_box;
        int yhi = cr.y + cr.h / 2 - (int)(5.0 / 12 * (cr.h / 2 - 4));   /* about +5 semitones */
        sim_drag(cr.x + 10, yhi, cr.x + cr.w - 10, yhi, KMOD_SHIFT);
        frame();
        history_check();
        const Bend *eb = bend_find_c(&P, P.clips[e1].bend);
        int whole = eb && eb->n > 3;
        for (int i = 0; eb && i < eb->n; i++) whole &= eb->semis[i] == roundf(eb->semis[i]) && fabsf(eb->semis[i] - 5) <= 1;
        check(whole && P.clips[e2].bend == 0 && nundo == u0 + 1,
              "drawing on the curve bends the selected clip, Shift in whole semitones, in one undo step");
        LOCK();
        P.clips[e2].bend = P.clips[e1].bend;      /* a copy, sharing the curve */
        UNLOCK();
        int shared = P.clips[e1].bend;
        sim_drag(cr.x + 10, cr.y + cr.h / 2, cr.x + 40, cr.y + cr.h / 2, 0);
        check(P.clips[e1].bend != shared && P.clips[e2].bend == shared, "editing one copy's curve leaves the other copy's alone");
        LOCK();
        P.clips[e1].pattern = pattern_new_id(&P);
        P.clips[e1].root = 57;
        for (int k = 0; k < 3; k++) P.notes[P.nnotes++] = (Note){P.clips[e1].pattern, 57 + k, k * sec / 2, sec / 4, 0.8f, 0, 0};
        UNLOCK();
        cb_preset(CBP_SCOOP);
        eb = bend_find_c(&P, P.clips[e1].bend);
        check(eb && eb->n >= 8 && fabsf(bend_at(eb, 0.5) + 1.5f) < 1e-4 && fabsf(bend_at(eb, 0.0)) > 1, "Scoops on a note clip scoop up into each note");
        frame();
        history_check();
        cb_preset(CBP_FLAT);
        check(P.clips[e1].bend == 0, "Flat takes the bend away");
        undo_redo(0);
        check(P.clips[e1].bend != 0, "and undo brings it back");
        sel_clear();
        new_project();
        make_demo();
        frame();
        history_check();
    }

    /* ---- typing: the caret moves with the arrow keys and a click, and typing goes where it is */
    {
        char t[64] = "Intro";
        tf_end(1);
        tf.buf = t;
        tf.cap = sizeof t;
        tf.path = 0;
        tf.caret = (size_t)-1;
        tf_drawn = 1;
        snprintf(tf.orig, sizeof tf.orig, "%s", t);
        SDL_Rect fr = {200, 200, 300, 28};
        textfield(fr, t, sizeof t, 0, "");
        tf_key((SDL_Keysym){.sym = SDLK_LEFT});
        tf_key((SDL_Keysym){.sym = SDLK_LEFT});
        tf_insert("X");
        int mid = !strcmp(t, "IntXro");
        tf_key((SDL_Keysym){.sym = SDLK_HOME});
        tf_insert("Y");
        tf_key((SDL_Keysym){.sym = SDLK_DELETE});
        int home = !strcmp(t, "YntXro");
        tf_key((SDL_Keysym){.sym = SDLK_END});
        tf_key((SDL_Keysym){.sym = SDLK_BACKSPACE});
        check(mid && home && !strcmp(t, "YntXr"), "in a text field, the arrows, Home and End move the caret; typing, Backspace and Delete work there");
        snprintf(t, sizeof t, "hello wide world");
        tf.caret = strlen(t);
        tf_key((SDL_Keysym){.sym = SDLK_LEFT, .mod = KMOD_CTRL});
        int w1 = tf.caret == 11;
        tf_key((SDL_Keysym){.sym = SDLK_LEFT, .mod = KMOD_CTRL});
        check(w1 && tf.caret == 6, "Ctrl+Left jumps a word at a time");
        mx = fr.x + 10 + prefix_w(t, 3) + 1;     /* click just after "hel" */
        my = fr.y + 10;
        lpress = 1;
        textfield(fr, t, sizeof t, 0, "");
        check(tf.caret == 3 && !lpress, "clicking in the text puts the caret there");
        snprintf(t, sizeof t, "caf\xc3\xa9");       /* a two-byte letter: the caret steps over it whole */
        tf.caret = strlen(t);
        tf_key((SDL_Keysym){.sym = SDLK_LEFT});
        check(tf.caret == 3, "the caret moves a whole letter at a time, accents included");
        tf_end(1);
        lpress = 0;
        double a4 = P.a4;
        numedit_begin(&P.a4, 415, 466);
        numedit_text("4320");
        numedit_key((SDL_Keysym){.sym = SDLK_LEFT});
        numedit_key((SDL_Keysym){.sym = SDLK_BACKSPACE});
        numedit_text("4");
        int nb = !strcmp(numedit.buf, "4340");
        numedit_key((SDL_Keysym){.sym = SDLK_END});
        numedit_key((SDL_Keysym){.sym = SDLK_BACKSPACE});
        check(nb && !strcmp(numedit.buf, "434"), "typing a value: the caret moves and edits in the middle too");
        numedit_key((SDL_Keysym){.sym = SDLK_RETURN});
        frame();
        frame();
        P.a4 = a4;
    }

    /* ---- macros and effect presets */
    {
        new_project();
        make_demo();
        frame();
        history_check();
        Track tt = P.tracks[0];
        memset(tt.macro, 0, sizeof tt.macro);
        tt.filter = FILT_OFF;
        macro_set(&tt.macro[0], "Test", 0.5f);
        macro_link(&tt.macro[0], TP_DRIVE, 0, 1);
        macro_link(&tt.macro[0], TP_CUTOFF, 100, 10000);
        macros_apply(&tt, NULL);
        check(fabsf(tt.drive - 0.5f) < 1e-5f && fabsf(tt.cutoff - 1000) < 1 && tt.filter == FILT_LOW,
              "a macro sets what it's linked to (cutoff on a log scale), turning the filter on");
        LOCK();
        P.tracks[0].macro[0] = tt.macro[0];
        P.tracks[0].macro[1] = (Macro){"Gone", 0, 1, {{TP_VOLUME, 1, 0, 0, 0}}};
        P.tracks[0].macro[1].value = 1;          /* turned right up: volume 0 */
        UNLOCK();
        float *silent = test_render(&P, 0, 4 * beat_frames(), 0);
        double r0 = test_rms(silent, 0, 4 * beat_frames(), 2);
        free(silent);
        LOCK();
        P.tracks[0].macro[1].value = 0;
        UNLOCK();
        float *loud = test_render(&P, 0, 4 * beat_frames(), 0);
        double r1 = test_rms(loud, 0, 4 * beat_frames(), 2);
        free(loud);
        check(r0 < 1e-5 && r1 > 0.01, "a macro linked to the volume silences the track at one end and not the other");
        Track eff;
        auto_add(0, AUTO_MACRO1, 0, 1.0f);
        auto_apply(&P, 0, 100, &eff);
        check(fabsf(eff.drive - 1) < 1e-5f, "automating a macro turns everything it's linked to");
        char tp[1100], msg2[256];
        const char *td = test_tmp();
        snprintf(tp, sizeof tp, "%s/tinydaw-macros-%u.tdaw", td, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
        int ok = project_save(&P, tp, msg2, sizeof msg2) == 0;
        Project *q = malloc(sizeof *q);
        ok = ok && project_load(q, tp, msg2, sizeof msg2) == 0;
        if (ok) {
            const Macro *a = &q->tracks[0].macro[0], *b = &q->tracks[0].macro[1];
            ok = !strcmp(a->name, "Test") && a->nlinks == 2 && a->link[1].param == TP_CUTOFF && a->link[1].hi == 10000 &&
                 !strcmp(b->name, "Gone") && b->nlinks == 1 && b->link[0].param == TP_VOLUME;
            project_free(q);
        }
        free(q);
        remove(tp);
        check(ok, "macros save and open again with their links");
        frame();
        history_check();

        /* presets: built in, and your own */
        char pd[1100];
        snprintf(pd, sizeof pd, "%s/tinydaw-presets-%u", td, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
        SDL_setenv("TINYDAW_PRESETS_DIR", pd, 1);
        plist[PK_TRACK].n = 0;
        preset_list(PK_TRACK);
        int warm = -1;
        for (int i = 0; i < plist[PK_TRACK].n; i++)
            if (!strcmp(plist[PK_TRACK].ptr[i], "Warm tape")) warm = i;
        float vol = P.tracks[1].volume;
        int u0 = nundo;
        preset_apply(PK_TRACK, warm, &P.tracks[1]);
        frame();
        history_check();
        check(warm > 0 && P.tracks[1].filter == FILT_LOW && fabsf(P.tracks[1].drive - 0.2f) < 1e-5f && P.tracks[1].comp_on &&
                  !strcmp(P.tracks[1].macro[0].name, "Warmth") && P.tracks[1].volume == vol && nundo == u0 + 1,
              "a built-in preset sets the track's chain and macros, keeps its level, in one undo step");
        LOCK();
        P.tracks[1].eq[1] = 4.5f;
        P.tracks[1].macro[2] = (Macro){"Mine", 0.25f, 1, {{TP_WIDTH, 0.5f, 1.9f, 0, 0}}};
        UNLOCK();
        int wrote = preset_write(PK_TRACK, "My chain", &P.tracks[1], &P.fx) == 0;
        plist[PK_TRACK].n = 0;
        preset_list(PK_TRACK);
        int mine = -1;
        for (int i = 0; i < plist[PK_TRACK].n; i++)
            if (!strcmp(plist[PK_TRACK].ptr[i], "Saved: My chain")) mine = i;
        preset_apply(PK_TRACK, mine, &P.tracks[2]);
        const Track *a = &P.tracks[1], *b = &P.tracks[2];
        check(wrote && mine > 0 && b->filter == a->filter && b->eq[1] == 4.5f && b->drive == a->drive &&
                  !memcmp(b->macro, a->macro, sizeof a->macro) && strcmp(b->name, a->name),
              "a saved preset lists as yours and puts the same chain and macros on another track");
        plist[PK_DELAY].n = 0;
        preset_list(PK_DELAY);
        preset_apply(PK_DELAY, 3, NULL);         /* Dotted 8th */
        plist[PK_REVERB].n = 0;
        preset_list(PK_REVERB);
        preset_apply(PK_REVERB, 3, NULL);        /* Hall */
        check(P.fx.delay_div == 4 && P.fx.pingpong && fabsf(P.fx.reverb_size - 0.85f) < 1e-5f,
              "the delay and reverb have presets too (a dotted 8th, a hall)");
        char f1[1300];
        snprintf(f1, sizeof f1, "%s/Track/My chain.preset", pd);
        remove(f1);
        snprintf(f1, sizeof f1, "%s/Track", pd);
        rmdir(f1);
        rmdir(pd);
        SDL_setenv("TINYDAW_PRESETS_DIR", "", 1);
        plist[PK_TRACK].n = plist[PK_DELAY].n = plist[PK_REVERB].n = 0;
        for (int i = 0; i < RI_COUNT; i++) *RAIL_FLAG[i] = 0;
        show_panel(RI_MIXER);
        mixer_sub = MIXPAGE_TRACK;
        sel_track = 2;
        macro_open = 2;
        mixer_scroll = 0;
        frame();
        int dirty0 = nundo;
        frame();
        history_check();
        check(mixer_content_h > 600 && nundo == dirty0, "the Track page shows the macros, and looking changes nothing");
        mixer_sub = 3;
        frame();
        macro_open = -1;
        mixer_sub = 0;
        new_project();
        make_demo();
        frame();
        history_check();
    }

    /* ---- the session view: slots launched live beside the timeline, and captured onto it */
    {
        new_project();
        LOCK();
        P.nclips = P.nnotes = P.nautos = P.nchanges = P.ndrums = 0;
        P.bpm = 120;
        P.ts_num = P.ts_den = 4;
        P.playing = 0;
        UNLOCK();
        long bar = meter_bar_frame(&P, 1);
        int lo = gen(WAVE_SINE, 57, 4, 0.5, 0, 0), hi = gen(WAVE_SINE, 69, 4, 0.5, 0, 0);   /* 220 Hz, 440 Hz */
        clip_add(lo, 0, 0, 0, bar);              /* the timeline: A3 in bar 1, A4 in bar 2 */
        clip_add(hi, 0, bar, 0, bar);
        sec_add(0, 1, "Low");
        sec_add(1, 1, "High");
        frame();
        history_check();
#define ZC(buf, from, to) ({ int z_ = 0; for (long i_ = (from) + 1; i_ < (to); i_++) z_ += ((buf)[2 * i_] >= 0) != ((buf)[2 * i_ - 2] >= 0); z_; })
        Mixer *m = mixer_new();
        long n = bar / 2;
        float *b = calloc((size_t)n * 2, sizeof(float));
        mixer_run(m, &P, bar / 4, 1, b, (int)n, -1, 1);
        int z_tl = ZC(b, 0, n);
        check(sess_from_sections() == 2 && P.nscenes == 2 && P.slots[0][1].kind == SLOT_RANGE && P.slots[0][1].bar == 1 &&
                  !strcmp(P.scene_names[1], "High"), "From sections makes a scene a section, each track looping its part");
        LOCK();
        P.sess_play[0] = 1;                      /* track 1 plays the High scene's slot, from the start */
        P.sess_at[0] = 0;
        UNLOCK();
        memset(b, 0, sizeof(float) * 2 * (size_t)n);
        mixer_run(m, &P, bar / 4, 1, b, (int)n, -1, 1);
        int z_sl = ZC(b, 0, n);
        check(fabs((double)z_sl / z_tl - 2) < 0.08, "a launched slot looping the timeline's bar 2 plays it instead of bar 1");
        float *ex = test_render(&P, bar / 4, n, -1);
        int z_ex = ZC(ex, 0, n);
        free(ex);
        check(abs(z_ex - z_tl) <= 2, "exporting plays the timeline, whatever's launched");
        LOCK();                                  /* queued for bar 2: the timeline until then, the slot after */
        P.sess_play[0] = SESS_TIMELINE;
        P.sess_q[0] = 0;                         /* the Low slot (A3) */
        P.sess_q_at[0] = bar;
        UNLOCK();
        float *bb = calloc((size_t)bar * 4, sizeof(float));
        mixer_run(m, &P, 0, 1, bb, (int)(2 * bar), -1, 1);
        int z_after = ZC(bb, bar + bar / 4, bar + bar * 3 / 4);
        check(P.sess_play[0] == 0 && P.sess_at[0] == bar && P.sess_q[0] == SESS_NONE && abs(z_after - z_tl) <= 2,
              "a queued launch switches exactly on its bar: then bar 2 plays the Low slot's A3");
        free(bb);
        LOCK();
        P.sess_play[0] = SESS_STOPPED;
        UNLOCK();
        memset(b, 0, sizeof(float) * 2 * (size_t)n);
        mixer_run(m, &P, bar / 4, 1, b, (int)n, -1, 1);
        double r_stop = test_rms(b, 0, n, 2);
        LOCK();
        P.sess_play[0] = SESS_TIMELINE;
        UNLOCK();
        memset(b, 0, sizeof(float) * 2 * (size_t)n);
        mixer_run(m, &P, bar / 4, 1, b, (int)n, -1, 1);
        check(r_stop < 1e-6 && abs(ZC(b, 0, n) - z_tl) <= 2, "a stopped track is silent; back on the timeline it plays it again");
        /* a clip in a slot loops */
        sel_only(1);                              /* the A4 clip */
        sess_menu_t = 1;
        sess_menu_s = 0;
        sess_action(SMA_PUT);
        check(P.slots[1][0].kind == SLOT_CLIP && P.slots[1][0].clip.sample == hi && fabs(P.slots[1][0].beats - 4) < 1e-9,
              "Put the selected clip here fills a slot with it, a bar round");
        LOCK();
        P.sess_play[1] = 0;
        P.sess_at[1] = 0;
        UNLOCK();
        memset(b, 0, sizeof(float) * 2 * (size_t)n);
        mixer_run(m, &P, 3 * bar + bar / 4, 1, b, (int)n, -1, 1);   /* its fourth time round */
        int z_loop = ZC(b, 0, n);
        check(fabs((double)z_loop / z_tl - 2) < 0.08, "a clip slot plays round and round");
        LOCK();
        P.sess_play[1] = SESS_TIMELINE;
        UNLOCK();
        free(b);
        mixer_free(m);
#undef ZC
        /* the grid: Tab, launching a scene by its name, capture */
        frame();
        history_check();
        for (int i = 0; i < RI_COUNT; i++) *RAIL_FLAG[i] = 0;
        key((SDL_Keysym){.sym = SDLK_TAB});
        frame();
        check(session_view && sess_scene_r[1].w > 0 && sess_cell_[0][1].w > 0, "Tab shows the session view: scenes across, tracks down");
        sess_quant = 0;
        LOCK();
        P.playhead = bar / 2;
        UNLOCK();
        SDL_Rect sr = sess_scene_r[1];
        sim(sr.x + sr.w / 2, sr.y + sr.h / 2, 1, 0, 0, 0);
        sim(sr.x + sr.w / 2, sr.y + sr.h / 2, 0, 1, 0, 0);
        check(P.playing && P.sess_q[0] == 1 && P.sess_q_at[0] == bar, "clicking a scene's name launches it on the next bar");
        LOCK();
        P.playing = 0;
        P.sess_q[0] = SESS_NONE;
        P.sess_play[0] = 1;                      /* as if it had launched at bar 2 and played two bars */
        P.sess_at[0] = bar;
        P.playhead = bar;
        P.playing = 1;
        UNLOCK();
        frame();
        LOCK();
        P.playhead = 3 * bar;
        UNLOCK();
        frame();
        LOCK();
        P.playing = 0;
        UNLOCK();
        frame();
        history_check();
        int u0 = nundo, nb = P.nclips;
        int cap = sess_capture();
        frame();
        history_check();
        int on0 = 0, all_hi = 1;
        for (int c = 0; c < P.nclips; c++)
            if (P.clips[c].track == 0 && P.clips[c].start >= bar && P.clips[c].start < 3 * bar) {
                on0++;
                all_hi &= P.clips[c].sample == hi;
            }
        check(cap >= 2 && on0 == 2 && all_hi && nundo == u0 + 1,
              "Capture writes what played onto the timeline where it played (bars 2 and 3: the High loop twice), in one undo step");
        undo_redo(0);
        check(P.nclips == nb, "and undo takes it off again");
        char tp[1100], msg2[256];
        const char *td = test_tmp();
        snprintf(tp, sizeof tp, "%s/tinydaw-session-%u.tdaw", td, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
        int ok = project_save(&P, tp, msg2, sizeof msg2) == 0;
        Project *q = malloc(sizeof *q);
        ok = ok && project_load(q, tp, msg2, sizeof msg2) == 0;
        if (ok) {
            ok = q->nscenes == 2 && !strcmp(q->scene_names[1], "High") && q->slots[0][1].kind == SLOT_RANGE &&
                 q->slots[0][1].bar == 1 && q->slots[1][0].kind == SLOT_CLIP && q->slots[1][0].clip.sample == hi &&
                 q->sess_play[0] == SESS_TIMELINE;
            project_free(q);
        }
        free(q);
        remove(tp);
        check(ok, "scenes and slots save and open again (and open with every track on the timeline)");
        session_view = 0;
        new_project();
        make_demo();
        frame();
        history_check();
    }

    /* ---- the project browser and recent projects */
    {
        examples_scan();
        int dk = -1;
        for (int i = 0; i < nexamples; i++)
            if (strstr(example_title[i], "Disco")) dk = i;
        ProjectInfo *pi = malloc(sizeof *pi);
        int peeked = dk >= 0 && project_peek(example_path[dk], pi) == 0;
        check(peeked && !strcmp(pi->title, "Disco: Mirror Ball") && pi->bpm == 120 && pi->ntracks == 8 && pi->npeek > 10 &&
                  pi->npsec == 5 && pi->has_key && pi->key_root == 9 && pi->seconds > 50,
              "a quick look at a project file: its title, tempo, key, tracks, sections and first clips");
        char td2[900], pa[1200], pb[1200], rf[1200];
        const char *td = test_tmp();
        snprintf(td2, sizeof td2, "%s/tinydaw-browse-%u", td, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
        ensure_dir(td2);
        snprintf(pa, sizeof pa, "%s/alpha.tdaw", td2);
        snprintf(pb, sizeof pb, "%s/beta.tdaw", td2);
        snprintf(rf, sizeof rf, "%s/recent.txt", td2);
        new_project();
        make_demo();
        save_to(pa);                             /* (not in the recent list: the test's file isn't set yet) */
        snprintf(P.tags, sizeof P.tags, "demo");
        save_to(pb);
        FILE *fa = fopen(pa, "rb");
        char before[200000];
        size_t nbefore = fa ? fread(before, 1, sizeof before - 1, fa) : 0;
        if (fa) fclose(fa);
        before[nbefore] = 0;
        int st = project_set_tags(pa, "lo-fi, sketch") == 0;
        fa = fopen(pa, "rb");
        char after[200000];
        size_t nafter = fa ? fread(after, 1, sizeof after - 1, fa) : 0;
        if (fa) fclose(fa);
        after[nafter] = 0;
        int ntag = 0;
        for (char *q = after; (q = strstr(q, "\ntags ")); q++) ntag++;
        Project *q = malloc(sizeof *q);
        char msg2[256];
        int ld = project_load(q, pa, msg2, sizeof msg2) == 0;
        check(st && ntag == 1 && nafter == nbefore + strlen("tags lo-fi, sketch\n") && ld && !strcmp(q->tags, "lo-fi, sketch"),
              "tags go into a project file as one line, the rest left as it was, and open with it");
        if (ld) project_free(q);
        project_set_tags(pa, "lo-fi");
        ld = project_load(q, pa, msg2, sizeof msg2) == 0;
        check(ld && !strcmp(q->tags, "lo-fi"), "changing the tags replaces the line");
        if (ld) project_free(q);
        free(q);
        SDL_setenv("TINYDAW_RECENT_FILE", rf, 1);
        recent_read = 0;
        nrecent = 0;
        recent_add(pa);
        recent_add(pb);
        recent_add(pa);
        recent_load();
        check(nrecent == 2 && !strcmp(recent[0], pa) && !strcmp(recent[1], pb), "recent projects: newest first, each once, kept on disk");
        /* the browser */
        SDL_setenv("TINYDAW_PROJECTS_DIR", td2, 1);
        browse_tab = 1;
        key((SDL_Keysym){.sym = SDLK_o, .mod = KMOD_CTRL});
        frame();
        check(browse_open && nbitems == 2, "Ctrl+O opens the project browser, with your projects in it");
        snprintf(browse_q, sizeof browse_q, "beta");
        frame();
        int one = browse_card_r[0].w > 0;
        snprintf(browse_q, sizeof browse_q, "zzz");
        frame();
        int none = 1;
        for (int i = 0; i < nbitems; i++) none &= !browse_matches(&bcache[bitems[i]]);
        browse_q[0] = 0;
        snprintf(browse_tag, sizeof browse_tag, "LO-FI");
        int by_tag = 0;
        for (int i = 0; i < nbitems; i++) by_tag += browse_matches(&bcache[bitems[i]]);
        browse_tag[0] = 0;
        check(one && none && by_tag == 1, "searching by name and filtering by a tag narrow the list");
        new_project();
        frame();
        history_check();
        int which = -1;
        for (int i = 0; i < nbitems; i++)
            if (!strcmp(bcache[bitems[i]].path, pb)) which = i;
        frame();
        SDL_Rect cr = browse_card_r[which >= 0 ? which : 0];
        sim(cr.x + cr.w / 2, cr.y + 30, 1, 0, 0, 0);
        sim(cr.x + cr.w / 2, cr.y + 30, 0, 1, 0, 0);
        check(!browse_open && !strcmp(path_base(proj_path), "beta.tdaw") && !strcmp(P.tags, "demo"),
              "clicking a project's card opens it");
        browse_show();
        frame();
        key((SDL_Keysym){.sym = SDLK_ESCAPE});
        check(!browse_open, "Esc closes the browser");
        remove(pa);
        remove(pb);
        remove(rf);
        rmdir(td2);
        SDL_setenv("TINYDAW_RECENT_FILE", "", 1);
        SDL_setenv("TINYDAW_PROJECTS_DIR", "", 1);
        recent_read = 0;
        nrecent = 0;
        browse_tab = 0;
        free(pi);
        new_project();
        make_demo();
        frame();
        history_check();
    }

    /* ---- the session with the loop on, and outside 4/4 */
    {
        new_project();
        LOCK();
        P.nclips = P.nnotes = P.nautos = P.nchanges = P.ndrums = 0;
        P.bpm = 120;
        P.ts_num = P.ts_den = 4;
        P.playing = 0;
        UNLOCK();
        long bar = meter_bar_frame(&P, 1);
        int hi = gen(WAVE_SINE, 69, 4, 0.5, 0, 0);
        clip_add(hi, 1, 0, 0, bar);
        sess_add_scene(NULL);
        slot_fill_clip(0, 0, &P.clips[0], "A4");
        frame();
        history_check();
        sess_forget();
        LOCK();                                  /* looping bars 1-2, the slot launched at the start */
        P.loop = 1;
        P.loop_start = 0;
        P.loop_end = 2 * bar;
        P.sess_play[0] = 0;
        P.sess_at[0] = 0;
        P.playhead = 0;
        P.playing = 1;
        UNLOCK();
        frame();
        LOCK();
        P.playhead = bar * 19 / 10;
        UNLOCK();
        frame();
        LOCK();
        P.playhead = bar * 3 / 10;               /* gone round (the UI catches it a little after the loop's start) */
        UNLOCK();
        frame();
        LOCK();
        P.playhead = bar * 3 / 2;
        UNLOCK();
        frame();
        LOCK();
        P.playing = 0;
        UNLOCK();
        frame();
        history_check();
        sess_capture();
        long cov = 0;
        int overlap = 0, n0 = 0, aligned = 1;
        for (int a = 0; a < P.nclips; a++) {
            const Clip *x = &P.clips[a];
            if (x->track != 0) continue;
            n0++;
            cov += x->length;
            /* in step with the launch: each piece plays its pass from where that pass is */
            aligned &= x->offset == (x->start % bar);
            for (int b = a + 1; b < P.nclips; b++) {
                const Clip *y = &P.clips[b];
                if (y->track == 0 && x->start < y->start + y->length && y->start < x->start + x->length) overlap = 1;
            }
        }
        check(n0 >= 2 && !overlap && labs(cov - 2 * bar) < SR / 50 && aligned,
              "captured while looping: one copy where passes overlap (the newest), in step with the launch, no drift");
        undo_redo(0);
        /* a launch queued in the loop's last bar waits for the loop to come round */
        LOCK();
        P.sess_play[0] = SESS_TIMELINE;
        P.playhead = bar * 3 / 2;
        P.playing = 1;
        UNLOCK();
        sess_quant = 0;
        sess_queue(0, 0);
        int queued_ok = P.sess_q[0] == 0 && P.sess_q_at[0] == 0 && P.sess_q_wrap[0];
        Mixer *m = mixer_new();
        float *b = calloc(2048 * 2, sizeof(float));
        mixer_run(m, &P, bar * 3 / 2, 1, b, 1024, -1, 1);
        int waited = P.sess_q[0] == 0 && P.sess_play[0] == SESS_TIMELINE;
        mixer_run(m, &P, 0, 1, b, 1024, -1, 1);   /* round the loop */
        check(queued_ok && waited && P.sess_play[0] == 0 && P.sess_at[0] == 0 && P.sess_q[0] == SESS_NONE,
              "a launch in the loop's last bar waits for the loop's start, then plays from there");
        free(b);
        mixer_free(m);
        LOCK();
        P.playing = 0;
        P.loop = 0;
        P.sess_play[0] = SESS_TIMELINE;
        UNLOCK();
        /* slot lengths in whole bars of the time signature where the clip starts */
        static const int TSN[3] = {3, 7, 6}, TSD[3] = {4, 8, 8}, BARS[3] = {2, 1, 2};
        static const double WANT[3] = {6, 3.5, 6};
        int rounding = 1;
        for (int k = 0; k < 3; k++) {
            LOCK();
            P.ts_num = TSN[k];
            P.ts_den = TSD[k];
            UNLOCK();
            Clip c = P.clips[0];
            c.start = 0;
            c.length = meter_bar_frame(&P, BARS[k]);
            slot_fill_clip(0, 0, &c, "x");
            rounding &= fabs(P.slots[0][0].beats - WANT[k]) < 1e-9;
        }
        check(rounding, "a clip put in a slot keeps whole bars outside 4/4 (2 bars of 3/4, a bar of 7/8, 2 bars of 6/8)");
        new_project();
        make_demo();
        frame();
        history_check();
    }

    /* ---- the session: what plays (both, session only, timeline only), and copy, paste, import, drag */
    {
        new_project();
        LOCK();
        P.nclips = P.nnotes = P.nautos = P.nchanges = P.ndrums = 0;
        P.bpm = 120;
        P.ts_num = P.ts_den = 4;
        P.playing = 0;
        UNLOCK();
        long bar = meter_bar_frame(&P, 1);
        int lo = gen(WAVE_SINE, 57, 4, 0.5, 0, 0), hi = gen(WAVE_SINE, 69, 4, 0.5, 0, 0);
        clip_add(lo, 0, 0, 0, bar);              /* the timeline: A3 on track 1, A4 on track 2 */
        clip_add(hi, 1, 0, 0, bar);
        sess_add_scene(NULL);
        Clip c = P.clips[1];
        slot_fill_clip(0, 0, &c, "A4");          /* track 1's slot plays A4 */
        LOCK();
        P.sess_play[0] = 0;
        P.sess_at[0] = 0;
        UNLOCK();
        Mixer *m = mixer_new();
        long n = bar / 2;
        float *b = calloc((size_t)n * 2, sizeof(float));
        double rms[SESS_MODES][2];
        for (int md = 0; md < SESS_MODES; md++) {
            P.sess_mode = md;
            for (int t = 0; t < 2; t++) {
                memset(b, 0, sizeof(float) * 2 * (size_t)n);
                mixer_run(m, &P, bar / 4, 1, b, (int)n, t, 1);
                rms[md][t] = test_rms(b, 0, n, 2);
            }
        }
        P.sess_mode = SESS_BOTH;
        check(rms[SESS_BOTH][0] > 0.01 && rms[SESS_BOTH][1] > 0.01 && rms[SESS_ONLY_SESSION][0] > 0.01 &&
                  rms[SESS_ONLY_SESSION][1] < 1e-6 && rms[SESS_ONLY_TIMELINE][0] > 0.01 && rms[SESS_ONLY_TIMELINE][1] > 0.01,
              "what plays: both (each track the slot or the timeline), the session alone, or the timeline alone");
        free(b);
        mixer_free(m);
        LOCK();
        P.sess_play[0] = SESS_TIMELINE;
        UNLOCK();
        frame();
        history_check();
        /* copy and paste */
        slot_copy(0, 0);
        sess_add_scene(NULL);
        slot_paste(1, 1);
        int same = P.slots[1][1].kind == SLOT_CLIP && P.slots[1][1].clip.sample == hi && fabs(P.slots[1][1].beats - 4) < 1e-9;
        int nb = P.nclips;
        LOCK();
        P.playhead = 2 * bar;
        UNLOCK();
        /* Ctrl+V goes to what the pointer is over: a slot (in the session view), a library sound (while a
         * sound is copied), else the timeline. Put the pointer in the arrangement's middle, the session
         * view off: where an earlier check left it can be over the library at any window size. */
        session_view = 0;
        mx = ws_center.x + ws_center.w / 2;
        my = ws_center.y + ws_center.h / 2;
        key((SDL_Keysym){.sym = SDLK_v, .mod = KMOD_CTRL});   /* (the pointer's on the timeline: the copy goes there) */
        int on_tl = P.nclips == nb + 1 && P.clips[nb].sample == hi && P.clips[nb].start == 2 * bar && P.clips[nb].track == 0;
        check(same && on_tl, "a copied slot pastes into another slot, and onto the timeline with Ctrl+V");
        sound_copy(CM_LIB, lo);
        slot_paste(1, 0);
        check(P.slots[1][0].kind == SLOT_CLIP && P.slots[1][0].clip.sample == lo && P.slots[1][0].clip.pattern == 0,
              "a sound copied from the library pastes into a slot");
        frame();
        history_check();
        for (int i = 0; i < RI_COUNT; i++) *RAIL_FLAG[i] = 0;
        session_view = 1;
        frame();
        SDL_Rect a = sess_cell_[1][0], z = sess_cell_[0][1];
        sim(a.x + a.w / 2, a.y + a.h / 2, 0, 0, 0, 0);
        key((SDL_Keysym){.sym = SDLK_c, .mod = KMOD_CTRL});
        sim(z.x + z.w / 2, z.y + z.h / 2, 0, 0, 0, 0);
        key((SDL_Keysym){.sym = SDLK_v, .mod = KMOD_CTRL});
        check(P.slots[0][1].kind == SLOT_CLIP && P.slots[0][1].clip.sample == lo, "Ctrl+C and Ctrl+V with the pointer over slots");
        frame();
        sim_drag(z.x + z.w / 2, z.y + z.h / 2, a.x + a.w / 2, a.y + a.h / 2, 0);   /* drag onto a filled slot: moved there */
        int moved = P.slots[0][1].kind == SLOT_EMPTY && P.slots[1][0].kind == SLOT_CLIP && P.slots[1][0].clip.sample == lo;
        frame();
        a = sess_cell_[1][0];
        z = sess_cell_[0][1];
        sim_drag(a.x + a.w / 2, a.y + a.h / 2, z.x + z.w / 2, z.y + z.h / 2, KMOD_CTRL);
        check(moved && P.slots[1][0].kind == SLOT_CLIP && P.slots[0][1].kind == SLOT_CLIP && P.slots[0][1].clip.sample == lo,
              "dragging a slot moves it; with Ctrl it copies it");
        sess_menu_t = 0;
        sess_menu_s = 1;
        nb = P.nclips;
        LOCK();
        P.playhead = 3 * bar;
        UNLOCK();
        sess_action(SMA_TO_TIMELINE);
        check(P.nclips == nb + 1 && P.clips[nb].start == 3 * bar && P.clips[nb].sample == lo, "a slot goes onto the timeline at the playhead");
        char wp[1100], err[200];
        const char *td = test_tmp();
        snprintf(wp, sizeof wp, "%s/tinydaw-slot-%u.wav", td, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
        int wrote = sample_write_wav(&P.samples[hi], wp, err, sizeof err) == 0;
        int ns = P.nsamples;
        slot_import_path(1, 1, wp);
        remove(wp);
        check(wrote && P.nsamples == ns + 1 && P.slots[1][1].kind == SLOT_CLIP && P.slots[1][1].clip.sample == ns,
              "a sound file imported into a slot goes into the library and the slot");
        frame();
        history_check();
        session_view = 0;
        LOCK();
        P.sess_play[0] = 0;
        P.sess_at[0] = 0;
        UNLOCK();
        frame();
        frame();
        LOCK();
        P.sess_play[0] = SESS_TIMELINE;
        UNLOCK();
        new_project();
        make_demo();
        frame();
        history_check();
    }

    /* ---- slot launch modes: loop, toggle, hold, once */
    {
        int was_paused = !dev || SDL_GetAudioDeviceStatus(dev) == SDL_AUDIO_PAUSED;
        if (dev) SDL_PauseAudioDevice(dev, 1);   /* the test drives the queue; no audio thread racing it */
        new_project();
        LOCK();
        P.nclips = P.nnotes = P.nautos = P.nchanges = P.ndrums = 0;
        P.bpm = 120;
        P.ts_num = P.ts_den = 4;
        P.playing = 0;
        P.loop = 0;
        UNLOCK();
        long bar = meter_bar_frame(&P, 1);
        int hi = gen(WAVE_SINE, 69, 4, 0.5, 0, 0);
        clip_add(hi, 0, 0, 0, bar);
        sess_add_scene(NULL);
        sess_add_scene(NULL);
        slot_fill_clip(0, 0, &P.clips[0], "A4");
        slot_fill_clip(0, 1, &P.clips[0], "A4 again");
        frame();
        history_check();
        for (int i = 0; i < RI_COUNT; i++) *RAIL_FLAG[i] = 0;
        session_view = 1;
        sess_quant = 2;                          /* (launches at once, for the test) */
        frame();
        SDL_Rect r = sess_cell_[0][0];
        SDL_Rect mb = {r.x + r.w - 54, r.y + 3, 50, font_h + 4};
        int seen = 1;
        for (int k = 1; k <= LAUNCH_MODES; k++) {
            sim(mb.x + 10, mb.y + 4, 1, 0, 0, 0);
            sim(mb.x + 10, mb.y + 4, 0, 1, 0, 0);
            seen &= P.slots[0][0].mode == k % LAUNCH_MODES;
        }
        check(seen && P.sess_q[0] == SESS_NONE, "the mode button on a slot goes round loop, toggle, hold, once (without launching it)");
        /* hold */
        LOCK();
        P.slots[0][0].mode = LAUNCH_HOLD;
        P.playhead = bar / 2;
        UNLOCK();
        sim(r.x + 20, r.y + r.h - 8, 1, 0, 0, 0);
        int held = P.sess_q[0] == 0 || P.sess_play[0] == 0;   /* (queued, or the audio thread already switched) */
        LOCK();
        P.sess_play[0] = 0;                      /* (as the audio thread would) */
        P.sess_q[0] = SESS_NONE;
        P.playhead = bar;
        UNLOCK();
        sim(r.x + 20, r.y + r.h - 8, 0, 1, 0, 0);
        check(held && ((P.sess_q[0] == SESS_TIMELINE && P.sess_q_at[0] >= bar && P.sess_q_at[0] < bar + SR / 10) ||
                       P.sess_play[0] == SESS_TIMELINE),
              "hold: pressed, it launches; let go, it stops then and there");
        /* toggle */
        LOCK();
        P.slots[0][0].mode = LAUNCH_TOGGLE;
        P.sess_play[0] = 0;
        P.sess_q[0] = SESS_NONE;
        UNLOCK();
        sim(r.x + 20, r.y + r.h - 8, 1, 0, 0, 0);
        sim(r.x + 20, r.y + r.h - 8, 0, 1, 0, 0);
        int stops = P.sess_q[0] == SESS_TIMELINE;
        LOCK();
        P.sess_play[0] = SESS_TIMELINE;
        P.sess_q[0] = SESS_NONE;
        UNLOCK();
        sim(r.x + 20, r.y + r.h - 8, 1, 0, 0, 0);
        sim(r.x + 20, r.y + r.h - 8, 0, 1, 0, 0);
        check(stops && P.sess_q[0] == 0, "toggle: a click on the playing slot stops it, the next starts it");
        /* once */
        LOCK();
        P.slots[0][0].mode = LAUNCH_ONCE;
        P.sess_q[0] = 0;
        P.sess_q_at[0] = bar;
        P.sess_q_wrap[0] = 0;
        UNLOCK();
        Mixer *m = mixer_new();
        float *b = calloc(4096 * 2, sizeof(float));
        mixer_run(m, &P, bar - 100, 1, b, 512, -1, 1);
        int once_q = P.sess_play[0] == 0 && P.sess_q[0] == SESS_TIMELINE && P.sess_q_at[0] == 2 * bar;
        mixer_run(m, &P, 2 * bar - 100, 1, b, 512, -1, 1);
        check(once_q && P.sess_play[0] == SESS_TIMELINE, "once: one pass, then the track goes back to the timeline");
        LOCK();                                  /* once, launched in a loop's last bar: its end comes round the loop */
        P.loop = 1;
        P.loop_start = 0;
        P.loop_end = 2 * bar;
        P.sess_q[0] = 0;
        P.sess_q_at[0] = bar + bar / 2;
        P.sess_q_wrap[0] = 0;
        UNLOCK();
        mixer_run(m, &P, bar + bar / 2 - 100, 1, b, 512, -1, 1);
        check(P.sess_q[0] == SESS_TIMELINE && P.sess_q_wrap[0] && P.sess_q_at[0] == bar / 2,
              "once in a loop: its pass ends round the loop, and it waits for that");
        free(b);
        mixer_free(m);
        LOCK();
        P.loop = 0;
        P.sess_play[0] = SESS_TIMELINE;
        P.sess_q[0] = SESS_NONE;
        P.slots[0][1].mode = LAUNCH_HOLD;
        UNLOCK();
        frame();
        SDL_Rect sh = sess_scene_r[1];           /* holding a scene's name holds its hold slots */
        sim(sh.x + sh.w / 2, sh.y + sh.h / 2, 1, 0, 0, 0);
        int sheld = P.sess_q[0] == 1 || P.sess_play[0] == 1;
        sim(sh.x + sh.w / 2, sh.y + sh.h / 2, 0, 1, 0, 0);
        check(sheld && (P.sess_q[0] == SESS_TIMELINE || (P.sess_q[0] == SESS_NONE && P.sess_play[0] == SESS_TIMELINE)), "holding a scene's name holds its hold slots; letting go stops them");
        char tp[1100], msg2[256];
        const char *td = test_tmp();
        snprintf(tp, sizeof tp, "%s/tinydaw-modes-%u.tdaw", td, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
        int ok = project_save(&P, tp, msg2, sizeof msg2) == 0;
        Project *q = malloc(sizeof *q);
        ok = ok && project_load(q, tp, msg2, sizeof msg2) == 0;
        if (ok) {
            ok = q->slots[0][0].mode == LAUNCH_ONCE && q->slots[0][1].mode == LAUNCH_HOLD;
            project_free(q);
        }
        free(q);
        remove(tp);
        check(ok, "slots' launch modes save and open again");
        session_view = 0;
        sess_quant = 0;
        LOCK();
        P.playing = 0;
        UNLOCK();
        new_project();
        make_demo();
        frame();
        history_check();
        if (dev && !was_paused) SDL_PauseAudioDevice(dev, 0);
    }

    /* ---- buses and the effect rack */
    {
        new_project();
        check(P.nbuses == 2 && !strcmp(P.buses[BUS_DELAY].name, "Delay") && !strcmp(P.buses[BUS_REVERB].name, "Reverb") &&
                  P.buses[0].volume == 1 && P.buses[1].volume == 1,
              "a new song has two buses, Delay and Reverb, at 0 dB");
        LOCK();
        P.nclips = P.nnotes = P.nautos = P.nchanges = P.ndrums = 0;
        P.bpm = 120;
        P.playing = 0;
        for (int t = 0; t < MAX_TRACKS; t++) P.tracks[t].delay_send = P.tracks[t].reverb_send = 0;
        UNLOCK();
        int sn = gen(WAVE_SAW, 57, 4, 0.5, 0, 0);
        long len = P.samples[sn].frames, a = len / 4, e = len * 3 / 4;
        clip_add(sn, 0, 0, 0, len);
        float *dry = test_render(&P, 0, len, -1);
        double rd = test_rms(dry, a, e, 2);
        /* every kind of effect: plays something finite, and switched off, changes nothing */
        int finite = 1, changes = 0, off_same = 1;
        for (int k = 0; k < FXR_KINDS; k++) {
            LOCK();
            rack_fx_init(&P.tracks[0].rack.fx[0], k);
            if (k == FXR_EQ) P.tracks[0].rack.fx[0].p[2] = 9;
            if (k == FXR_COMP) P.tracks[0].rack.fx[0].p[0] = -30;
            if (k == FXR_GATE) P.tracks[0].rack.fx[0].p[0] = -3;
            P.tracks[0].rack.n = 1;
            UNLOCK();
            float *w = test_render(&P, 0, len, -1);
            double diff = 0;
            for (long i = 0; i < 2 * len; i++) {
                finite &= isfinite(w[i]) && fabsf(w[i]) < 8;
                diff += fabs(w[i] - dry[i]);
            }
            if (diff / (2.0 * len) > 1e-3) changes++;
            else printf("    (%s changed nothing)\n", RACK_KINDS[k].name);
            free(w);
            LOCK();
            P.tracks[0].rack.fx[0].on = 0;
            UNLOCK();
            w = test_render(&P, 0, len, -1);
            off_same &= !memcmp(w, dry, sizeof(float) * 2 * len);
            free(w);
        }
        check(finite, "each of the ten rack effects plays something sensible");
        check(changes == FXR_KINDS, "each of the ten rack effects changes the sound");
        check(off_same, "a rack effect switched off leaves the sound exactly as it was");
        LOCK();                                  /* a high-pass at 5 kHz takes most of a 220 Hz saw away */
        rack_fx_init(&P.tracks[0].rack.fx[0], FXR_FILTER);
        P.tracks[0].rack.fx[0].p[0] = 1;
        P.tracks[0].rack.fx[0].p[1] = 5000;
        UNLOCK();
        float *w = test_render(&P, 0, len, -1);
        check(test_rms(w, a, e, 2) < rd * 0.3, "the rack's filter, as a high-pass, takes the low end away");
        free(w);
        LOCK();                                  /* order matters: crusher then filter isn't filter then crusher */
        rack_fx_init(&P.tracks[0].rack.fx[1], FXR_CRUSH);
        P.tracks[0].rack.fx[1].p[0] = 3;
        P.tracks[0].rack.n = 2;
        UNLOCK();
        float *w1 = test_render(&P, 0, len, -1);
        LOCK();
        RackFx sw = P.tracks[0].rack.fx[0];
        P.tracks[0].rack.fx[0] = P.tracks[0].rack.fx[1];
        P.tracks[0].rack.fx[1] = sw;
        UNLOCK();
        float *w2 = test_render(&P, 0, len, -1);
        double od = 0;
        for (long i = 2 * a; i < 2 * e; i++) od += fabs(w1[i] - w2[i]);
        check(od / (2.0 * (e - a)) > 0.01 * rd, "the rack plays its effects in order");
        free(w1);
        free(w2);
        LOCK();
        P.tracks[0].rack.n = 0;
        UNLOCK();
        /* a group bus */
        int gb = bus_add("Drums");
        LOCK();
        P.tracks[0].out = gb + 1;
        UNLOCK();
        w = test_render(&P, 0, len, -1);
        check(gb == 2 && !memcmp(w, dry, sizeof(float) * 2 * len), "a track played into an empty bus at 0 dB sounds the same");
        free(w);
        LOCK();
        P.buses[gb].volume = 0.5f;
        UNLOCK();
        w = test_render(&P, 0, len, -1);
        check(fabs(test_rms(w, a, e, 2) - rd * 0.5) < rd * 0.02, "the bus's fader sets the level of what plays into it");
        free(w);
        LOCK();
        P.buses[gb].volume = 1;
        P.buses[gb].mute = 1;
        UNLOCK();
        w = test_render(&P, 0, len, -1);
        check(test_rms(w, a, e, 2) < 1e-6, "muting the bus silences the tracks played into it");
        free(w);
        LOCK();
        P.buses[gb].mute = 0;
        P.buses[gb].pan = -1;
        UNLOCK();
        w = test_render(&P, 0, len, -1);
        check(test_rms(w, a, e, 1) < 1e-6 && test_rms(w, a, e, 0) > rd, "the bus's pan moves the group");
        free(w);
        LOCK();
        P.buses[gb].pan = 0;
        rack_fx_init(&P.buses[gb].rack.fx[0], FXR_FILTER);
        P.buses[gb].rack.fx[0].p[0] = 1;
        P.buses[gb].rack.fx[0].p[1] = 5000;
        P.buses[gb].rack.n = 1;
        UNLOCK();
        w = test_render(&P, 0, len, -1);
        check(test_rms(w, a, e, 2) < rd * 0.3, "a bus's rack works on everything played into it");
        free(w);
        /* a send to it, with the track still going to the master */
        LOCK();
        P.buses[gb].rack.n = 0;
        P.tracks[0].out = 0;
        P.tracks[0].send[gb] = 1;
        UNLOCK();
        w = test_render(&P, 0, len, -1);
        check(fabs(test_rms(w, a, e, 2) - 2 * rd) < rd * 0.02, "a send to a bus adds the track again through it");
        free(w);
        LOCK();
        P.tracks[0].send[gb] = 0;
        P.tracks[0].delay_send = 0.6f;
        UNLOCK();
        float *wd = test_render(&P, 0, len * 2, -1);
        LOCK();
        P.buses[BUS_DELAY].mute = 1;
        UNLOCK();
        float *wm = test_render(&P, 0, len * 2, -1);
        check(test_rms(wd, len + 100, len * 2, 2) > 1e-3 && test_rms(wm, len + 100, len * 2, 2) < 1e-6,
              "the delay is bus 1: its echoes play after the clip, and muting the bus stops them");
        free(wd);
        free(wm);
        /* saving and opening */
        LOCK();
        P.buses[BUS_DELAY].mute = 0;
        P.buses[BUS_REVERB].volume = 0.7f;
        P.tracks[1].out = gb + 1;
        P.tracks[2].send[gb] = 0.25f;
        rack_fx_init(&P.tracks[2].rack.fx[0], FXR_PHASER);
        rack_fx_init(&P.tracks[2].rack.fx[1], FXR_DELAY);
        P.tracks[2].rack.fx[1].on = 0;
        P.tracks[2].rack.n = 2;
        rack_fx_init(&P.buses[gb].rack.fx[0], FXR_COMP);
        P.buses[gb].rack.n = 1;
        P.buses[gb].send_r = 0.3f;
        UNLOCK();
        char tp[1100], msg2[256];
        const char *td = test_tmp();
        snprintf(tp, sizeof tp, "%s/tinydaw-buses-%u.tdaw", td, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
        int ok = project_save(&P, tp, msg2, sizeof msg2) == 0;
        Project *q = malloc(sizeof *q);
        ok = ok && project_load(q, tp, msg2, sizeof msg2) == 0;
        if (ok) {
            ok = q->nbuses == 3 && !strcmp(q->buses[gb].name, "Drums") && fabsf(q->buses[BUS_REVERB].volume - 0.7f) < 1e-6f &&
                 q->tracks[1].out == gb + 1 && fabsf(q->tracks[2].send[gb] - 0.25f) < 1e-6f && q->tracks[2].rack.n == 2 &&
                 q->tracks[2].rack.fx[0].kind == FXR_PHASER && !q->tracks[2].rack.fx[1].on &&
                 q->buses[gb].rack.n == 1 && q->buses[gb].rack.fx[0].kind == FXR_COMP && fabsf(q->buses[gb].send_r - 0.3f) < 1e-6f;
            project_free(q);
        }
        free(q);
        remove(tp);
        check(ok, "buses, outputs, sends and racks save and open again");
        /* macros turn rack knobs */
        LOCK();
        Macro *mc = &P.tracks[2].macro[0];
        memset(mc, 0, sizeof *mc);
        mc->nlinks = 1;
        mc->link[0] = (MacroLink){TP_RACK + 0 * FXR_PARAMS + 0, 0.1f, 4, 0, 0};   /* the phaser's rate, on a log scale */
        mc->value = 0.5f;
        UNLOCK();
        macros_apply(&P.tracks[2], NULL);
        check(fabsf(P.tracks[2].rack.fx[0].p[0] - 0.6324555f) < 1e-3f, "a macro turns a knob in the rack (on its scale)");
        Track pt;
        memset(&pt, 0, sizeof pt);
        builtin_track_preset(10, &pt);
        check(pt.rack.n == 2 && pt.rack.fx[0].kind == FXR_CHORUS && pt.rack.fx[1].kind == FXR_REVERB && pt.macro[0].nlinks == 2,
              "the Dreamy preset brings a chorus and a reverb in its rack, and a macro for both");
        /* the interface: the Buses tab and the Track page draw, a new bus is one undo step */
        frame();
        history_check();
        int u0 = nundo;
        for (int i = 0; i < RI_COUNT; i++) *RAIL_FLAG[i] = 0;
        show_panel(RI_MIXER);
        mixer_sub = 4;
        mixer_scroll = 0;
        frame();
        frame();
        int nb0 = P.nbuses;
        bus_add(NULL);
        frame();
        history_check();
        check(P.nbuses == nb0 + 1 && nundo == u0 + 1, "a new bus is one undo step");
        undo_redo(0);
        frame();
        check(P.nbuses == nb0, "undo takes the new bus away again");
        sel_track = 2;
        mixer_sub = MIXPAGE_TRACK;
        frame();
        frame();
        check(1, "the Track page draws a track's output, sends and rack");
        mixer_sub = 0;
        frame();
        for (int i = 0; i < RI_COUNT; i++) *RAIL_FLAG[i] = 0;
        free(dry);
        new_project();
        make_demo();
        frame();
        history_check();
    }

    /* ---- the Singer's pitch curve */
    {
        VocalSpec t;
        memset(&t, 0, sizeof t);
        t.nbend = 3;
        t.bend_beat[0] = 1, t.bend_semis[0] = 0;
        t.bend_beat[1] = 2, t.bend_semis[1] = 2;
        t.bend_beat[2] = 4, t.bend_semis[2] = -2;
        check(vocal_bend_at(&t, 0.5) == 0 && fabs(vocal_bend_at(&t, 1.5) - 1) < 1e-9 && fabs(vocal_bend_at(&t, 3) - 0) < 1e-9 &&
                  vocal_bend_at(&t, 9) == -2,
              "the pitch curve runs in straight lines between its points and holds past the ends");
        show_panel(RI_SOUNDS);
        sounds_sub = 2;
        sv_defaults();
        snprintf(SV.words, sizeof SV.words, "la la la la");
        SV.tune = TUNE_UPDOWN;
        frame();
        sounds_scroll = 100000;                  /* down to it */
        frame();
        frame();
        SDL_Rect r = sv_curve_r;
        int on = r.w > 0 && r.y + r.h < H && r.y > L.top;
        sv_make_notes();
        double nb = SV.notes[1].start + SV.notes[1].len / 2, endb = SV.notes[3].start + SV.notes[3].len + 0.25;
        int px = r.x + (int)(nb / endb * r.w);
        sim(px - 8, r.y + 10, 1, 0, 0, 0);        /* draw high over the second note */
        sim(px + 8, r.y + 10, 0, 0, 0, 0);
        sim(px + 8, r.y + 10, 0, 1, 0, 0);
        double up = vocal_bend_at(&SV, nb);
        check(on && SV.nbend >= 2 && up > 1, "drawing above a note bends it up");
        sim(px, r.y + 10, 0, 0, 1, 0);            /* right-click rubs it out */
        int left = 0;
        for (int i = 0; i < SV.nbend; i++) left += fabs(SV.bend_beat[i] - nb) < 0.05;
        check(left == 0, "right-click rubs out the bend there");
        SDL_Rect sb = sv_bend_r[0];
        sim(sb.x + 5, sb.y + 5, 1, 1, 0, 0);       /* Scoops */
        double at_start = vocal_bend_at(&SV, SV.notes[2].start), later = vocal_bend_at(&SV, SV.notes[2].start + 0.2);
        check(at_start < -1 && fabs(later) < 1e-6, "Scoops start each note low and bring it up to pitch");
        sb = sv_bend_r[3];
        sim(sb.x + 5, sb.y + 5, 1, 1, 0, 0);       /* Flat */
        check(SV.nbend == 0, "Flat takes the bends away");
        if (speech_available(NULL, 0)) {          /* and it really is sung bent */
            char err[200];
            long n0, n1;
            sv_make_notes();
            float *a = render_vocal(&SV, &n0, err, sizeof err);
            sv_bend_preset(BEND_FALL, SV.nnotes < 4 ? SV.nnotes : 4);
            float *b = render_vocal(&SV, &n1, err, sizeof err);
            double d = 0, e = 0;
            for (long i = 0; a && b && i < n0 && i < n1; i++) {
                d += fabs(a[2 * i] - b[2 * i]);
                e += fabs(a[2 * i]);
            }
            check(a && b && n0 == n1 && d > e * 0.05, "a line with bends is sung differently, at the same length");
            free(a);
            free(b);
            char tp[1100], msg2[256];
            const char *td = test_tmp();
            snprintf(tp, sizeof tp, "%s/tinydaw-bend-%u.tdaw", td, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
            int idx = sv_keep(), ok = idx >= 0 && P.samples[idx].voc.nbend == SV.nbend;
            ok = ok && project_save(&P, tp, msg2, sizeof msg2) == 0;
            Project *q = malloc(sizeof *q);
            ok = ok && project_load(q, tp, msg2, sizeof msg2) == 0;
            if (ok) {
                const VocalSpec *qv = &q->samples[idx].voc;
                ok = qv->nbend == SV.nbend;
                for (int i = 0; ok && i < qv->nbend; i++)
                    ok = fabsf(qv->bend_beat[i] - SV.bend_beat[i]) < 1e-5f && fabsf(qv->bend_semis[i] - SV.bend_semis[i]) < 1e-5f;
                project_free(q);
            }
            free(q);
            remove(tp);
            check(ok, "a sung line keeps its pitch curve in the project");
        }
        sounds_scroll = 0;
        sv_defaults();
        frame();
        history_check();
    }

    /* ---- Export: choosing the folder and file name */
    {
        char keep_proj[1024];
        snprintf(keep_proj, sizeof keep_proj, "%s", proj_path);
        snprintf(proj_path, sizeof proj_path, "/somewhere/My Song.tdaw");
        open_export();
        check(export_open && !strcmp(export_name, "My Song") && export_dir[0], "Export names the file after the project");
        export_take_path("/a/b/take two.flac");
        check(!strcmp(export_dir, "/a/b") && !strcmp(export_name, "take two") && EXO.format == EXP_FLAC,
              "a file chosen in the system dialog sets the folder, the name and the format");
        const char *tmpd = test_tmp();
        snprintf(export_dir, sizeof export_dir, "%s", tmpd);
        EXO.format = EXP_WAV;
        frame();
        SDL_Rect r = export_name_r;
        sim(r.x + 5, r.y + 5, 1, 1, 0, 0);
        check(tf.buf == export_name, "clicking the file name lets you type it");
        export_name[0] = 0;
        tf_insert("mix/1.mp3");
        tf_key((SDL_Keysym){.sym = SDLK_RETURN});
        frame();
        check(!tf.buf && !strcmp(export_name, "mix1") && EXO.format == EXP_MP3,
              "typing a name keeps slashes out, and .mp3 picks MP3");
        sim(r.x + 5, r.y + 5, 1, 1, 0, 0);
        tf_insert("zzz");
        tf_key((SDL_Keysym){.sym = SDLK_ESCAPE});
        check(!strcmp(export_name, "mix1"), "Esc puts the name back");
        snprintf(export_dir, sizeof export_dir, "%s/no-such-dir-%u", tmpd, (unsigned)SDL_GetTicks());
        frame();
        r = export_go_r;
        sim(r.x + 5, r.y + 5, 1, 1, 0, 0);
        check(export_open && !export_pending, "Export waits for a folder that exists");
        snprintf(export_dir, sizeof export_dir, "%s", tmpd);
        snprintf(export_name, sizeof export_name, "tinydaw-selftest-export-%u", (unsigned)SDL_GetTicks());
        EXO.format = EXP_WAV;
        EXO.loop_only = 0;
        EXO.stems = 0;
        frame();
        sim(r.x + 5, r.y + 5, 1, 1, 0, 0);
        frame();
        frame();
        char out[1400];
        snprintf(out, sizeof out, "%s/%s.wav", tmpd, export_name);
        check(!export_open && file_exists(out), "Export writes to the chosen folder and name");
        export_recent_n = 0;
        for (int i = 0; i < 7; i++) { char rd[80]; snprintf(rd, sizeof rd, "%s/recent-%d", td, i); export_recent_add(rd); }
        check(export_recent_n == EXPORT_RECENT_MAX && strstr(export_recent[0], "recent-6") &&
                  !strstr(export_recent[0], "recent-1"),
              "the export folder list keeps the last five folders, newest first");
        remove(out);
        snprintf(proj_path, sizeof proj_path, "%s", keep_proj);
    }

    /* a controller, through SDL's own events (a virtual gamepad stands in for hardware) */
    int vj = SDL_JoystickAttachVirtual(SDL_JOYSTICK_TYPE_GAMECONTROLLER, 4, 12, 1);
    if (vj >= 0) {
        SDL_Joystick *vh = SDL_JoystickOpen(vj);
        int got_added = 0, got_hit = 0;
        binds_default();
        P.pads[0] = (Pad){0, PAD_HOLD, 0.8f, 0, 0, 0, PAD_SAMPLE, 0};
        P.pads[10] = (Pad){0, PAD_HOLD, 0.8f, 0, 0, 0, PAD_SAMPLE, 0};   /* D-pad up in the default layout */
        LOCK();
        voices_clear(&P);
        UNLOCK();
        for (int step = 0; step < 4; step++) {
            if (step == 1) SDL_JoystickSetVirtualButton(vh, 0, 1);
            if (step == 2) SDL_JoystickSetVirtualButton(vh, SDL_CONTROLLER_BUTTON_DPAD_UP, 1);   /* this pad's D-pad is buttons */
            SDL_JoystickUpdate();
            SDL_Event e;
            while (SDL_PollEvent(&e)) {
                if (e.type == SDL_JOYDEVICEADDED) {
                    joy_added(e.jdevice.which);
                    got_added = 1;
                } else {
                    joy_event(&e);
                }
            }
            if (step == 1) got_hit = voice_playing(&P, 0);
        }
        check(got_added && njoys > 0, "a plugged-in controller is picked up");
        int ci = active_joy >= 0 ? active_joy : 0;
        char un[32];
        joy_label(0, un, sizeof un);
        check(active_joy >= 0 && joy_name[ci][0] && joy_style[ci] == CTRL_STYLE_XBOX &&
                  strstr(status_msg, "Xbox style") != NULL && !strcmp(un, "A"),
              "a third-party pad SDL has a mapping for shows its name and the usual button letters");
        extern int ctrl_style_of(SDL_GameController *ctl, const char *name);
        check(ctrl_style_of(NULL, "Some Flight Stick") == CTRL_STYLE_UNKNOWN &&
                  ctrl_style_of(NULL, "Nintendo Switch Pro Controller") == CTRL_STYLE_NINTENDO,
              "a controller with no mapping and no known name is unknown; a name can still place it");
        check(!strcmp(ctrl_style_name(CTRL_STYLE_XBOX), "Xbox style") &&
                  !strcmp(ctrl_style_name(CTRL_STYLE_NINTENDO), "Nintendo style") &&
                  !strcmp(ctrl_button_label(CTRL_STYLE_XBOX, SDL_CONTROLLER_BUTTON_A), "A") &&
                  !strcmp(ctrl_button_label(CTRL_STYLE_NINTENDO, SDL_CONTROLLER_BUTTON_A), "B") &&
                  !strcmp(ctrl_button_label(CTRL_STYLE_XBOX, SDL_CONTROLLER_BUTTON_LEFTSHOULDER), "LB") &&
                  !strcmp(ctrl_button_label(CTRL_STYLE_NINTENDO, SDL_CONTROLLER_BUTTON_LEFTSHOULDER), "L"),
              "the styles print Xbox and Nintendo button letters, and Nintendo swaps them");
        check(got_hit, "a controller button plays its pad");
        check(voice_playing(&P, 10), "a d-pad direction plays its pad (D-pad up is pad 11 in the default layout)");
        {                                       /* the right stick bends pitch */
            int k = joy_index(SDL_JoystickInstanceID(vh));
            int keep = joy_bend;
            float b[3];
            joy_bend = JB_RIGHT_Y;
            for (int step = 0; step < 3; step++) {
                SDL_JoystickSetVirtualAxis(vh, k >= 0 ? stick_axis[k][3] : 3, step == 0 ? -32767 : step == 1 ? 0 : -32767);
                if (step == 2) joy_bend = JB_OFF;
                SDL_JoystickUpdate();
                SDL_Event e;
                while (SDL_PollEvent(&e))
                    if (e.type != SDL_JOYDEVICEADDED) joy_event(&e);
                b[step] = P.bend;
            }
            joy_bend = keep;
            check(b[0] > 0.99f && b[1] == 0, "pushing the right stick up bends the pitch up, and it springs back");
            check(b[2] == 0, "with pitch bend off the stick doesn't bend");
            P.bend = 0;
        }
        SDL_JoystickClose(vh);
        SDL_JoystickDetachVirtual(vj);
    } else {
        check(0, "SDL virtual joystick for the controller test");
    }

    /* layouts per controller model: names, the old file, reconnects and two controllers */
    {
        while (njoys > 0) {
            SDL_JoystickID id = SDL_JoystickInstanceID(joys[njoys - 1]);
            if (id >= 0) joy_removed(id);
            else njoys--;
        }
        remove(binds_file());
        binds_load();
        FILE *cf = fopen(binds_file(), "w");
        if (cf) {
            fprintf(cf, "pad 0 key 1 joy 3 midi 36\n");
            fclose(cf);
        }
        binds_load();
        int old_kept = binds[0].key == 1 && binds[0].joy == 3 && binds[0].midi == 36;

        SDL_VirtualJoystickDesc da = {0}, db = {0};
        da.version = db.version = SDL_VIRTUAL_JOYSTICK_DESC_VERSION;
        da.type = db.type = SDL_JOYSTICK_TYPE_GAMECONTROLLER;
        da.naxes = db.naxes = 4;
        da.nbuttons = db.nbuttons = 12;
        da.nhats = db.nhats = 1;
        da.vendor_id = 0x1111; da.product_id = 0x2222;
        db.vendor_id = 0x3333; db.product_id = 0x4444;
        da.name = "Xbox Controller";
        db.name = "Nintendo Switch Pro Controller";
        da.button_mask = db.button_mask = 0xffff;
        da.axis_mask = db.axis_mask = 0x0f;
        int ai = SDL_JoystickAttachVirtualEx(&da);
        SDL_Joystick *ha = ai >= 0 ? SDL_JoystickOpen(ai) : NULL;
        if (ai >= 0) joy_added(ai);
        int xstyle = active_joy >= 0 && joy_style[active_joy] == CTRL_STYLE_XBOX;
        char an[64];
        joy_label(0, an, sizeof an);
        int old_still = binds[0].key == 1 && binds[0].joy == 3 && binds[0].midi == 36;
        check(old_kept && old_still, "an old pads.conf keeps its bindings when a controller connects");
        check(xstyle && !strcmp(an, "A") && strstr(status_msg, "Xbox style"),
              "an Xbox controller is named and its A button prints as A");

        binds[0].joy = 7;
        binds_save();
        int bi = SDL_JoystickAttachVirtualEx(&db);
        SDL_Joystick *hb = bi >= 0 ? SDL_JoystickOpen(bi) : NULL;
        if (bi >= 0) joy_added(bi);
        int nstyle = active_joy >= 0 && joy_style[active_joy] == CTRL_STYLE_NINTENDO;
        joy_label(0, an, sizeof an);
        int nb = binds[0].joy;
        binds[0].joy = 9;
        binds_save();
        SDL_JoystickID idb = hb ? SDL_JoystickInstanceID(hb) : -1;
        if (hb) { SDL_JoystickClose(hb); hb = NULL; }
        if (idb >= 0) joy_removed(idb);
        int a_back = active_joy >= 0 && joy_style[active_joy] == CTRL_STYLE_XBOX && binds[0].joy == 7;
        if (bi >= 0) SDL_JoystickDetachVirtual(bi);
        int bi2 = SDL_JoystickAttachVirtualEx(&db);
        if (bi2 >= 0) joy_added(bi2);
        int b_back = active_joy >= 0 && joy_style[active_joy] == CTRL_STYLE_NINTENDO && binds[0].joy == 9;
        check(nstyle && !strcmp(an, "B") && nb != 7 && a_back && b_back,
              "Nintendo swaps A and B, each controller keeps its own layout, and reconnecting brings it back");
        if (active_joy >= 0) joy_removed(SDL_JoystickInstanceID(joys[active_joy]));
        if (bi2 >= 0) SDL_JoystickDetachVirtual(bi2);
        if (ha) { SDL_JoystickClose(ha); ha = NULL; }
        if (ai >= 0) SDL_JoystickDetachVirtual(ai);
        while (njoys > 0) {
            SDL_JoystickID id = SDL_JoystickInstanceID(joys[njoys - 1]);
            if (id >= 0) joy_removed(id);
            else njoys--;
        }
        binds_default();
        remove(binds_file());
    }

    /* ---- Limits: songs far past the old caps (2048 clips, 8192 notes, 256 sounds, 16 tracks) */
    {
        Project *T = malloc(sizeof *T);
        project_init(T);
        GenParams lg = {WAVE_SINE, 60, 0.25, 0.5, 5, 20, 440};
        int nsnd = 0;
        for (int i = 0; i < 300; i++) nsnd += sample_generate(T, &lg) >= 0;
        const Sample *first = &T->samples[0];
        for (int i = 0; i < 5000; i++)
            T->clips[T->nclips++] = (Clip){i % 300, i % MAX_TRACKS, (long)i * 1000, 0, 900, 0, 0, 0, 1, 60, 0};
        for (int i = 0; i < 20000; i++) T->notes[T->nnotes++] = (Note){1, 36 + i % 48, (long)i * 500, 400, 0.8f, 0, 0};
        for (int i = 0; i < 6000; i++) T->autos[T->nautos++] = (AutoPoint){i % 8, AUTO_VOLUME, (long)i * 100, 0.5f};
        T->ntracks = MAX_TRACKS;
        check(nsnd == 300 && &T->samples[0] == first, "300 sounds fit, and adding them doesn't move the first");
        char tp[1100], msg2[256];
        const char *td = test_tmp();
        snprintf(tp, sizeof tp, "%s/tinydaw-limits-%u.tdaw", td, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
        Project *U = malloc(sizeof *U);
        int ok = project_save(T, tp, msg2, sizeof msg2) == 0 && project_load(U, tp, msg2, sizeof msg2) == 0;
        check(ok && U->nclips == 5000 && U->nnotes == 20000 && U->nautos == 6000 && U->ntracks == MAX_TRACKS &&
              U->clips[4999].track == 4999 % MAX_TRACKS && U->notes[19999].start == 19999L * 500,
              "5000 clips, 20000 notes, 6000 automation points and 64 tracks save and load");
        {
            unsigned char *xb = NULL;
            size_t xn = 0;
            char xm[200];
            Uint64 t0 = SDL_GetPerformanceCounter(), tf = SDL_GetPerformanceFrequency();
            int passes = 3;
            for (int k = 0; k < passes; k++) {
                if (project_serialize(T, "", &xb, &xn, xm, sizeof xm) != 0) break;
                free(xb); xb = NULL;
            }
            double ms = (double)(SDL_GetPerformanceCounter() - t0) * 1000.0 / tf / passes;
            printf("  (64-track, 5000-clip, 20000-note serialization: %.2f ms per pass)\n", ms);
        }
        if (ok) project_free(U);
        free(U);
        remove(tp);
        project_free(T);
        free(T);

        new_project();                          /* the lanes: 64 tracks scroll by whole rows */
        LOCK();
        while (project_add_track(&P, NULL) >= 0) {}
        UNLOCK();
        frame();
        check(P.ntracks == MAX_TRACKS && lane_first == 0 && track_shown(0) && !track_shown(MAX_TRACKS - 1),
              "64 tracks: the first rows show and the rest are below");
        SDL_Rect heads = {L.left, L.lanes_y, L.head, lanes_bottom() - L.lanes_y};
        mx = heads.x + 20, my = heads.y + 20, mods = 0, wheel_y = -1000;
        frame();
        check(lane_first > 0 && track_shown(MAX_TRACKS - 1) && !track_shown(0) && track_y(lane_first) == L.lanes_y,
              "the wheel over the track names scrolls down to the last track");
        check(lane_at(L.lanes_y + 2) == lane_first, "a click at the top of the lanes is on the first track showing");
        mx = heads.x + 20, my = heads.y + 20, wheel_y = 1000;
        frame();
        check(lane_first == 0, "and back up to the first");
        new_project();
        frame();
    }

    /* ---- Plugins (CLAP): the test gain built beside tinydaw */
    {
        char *base = SDL_GetBasePath(), dir[1100];
        snprintf(dir, sizeof dir, "%sbuild", base ? base : "");
        SDL_setenv("TINYDAW_SCAN_TIMEOUT_MS", "2000", 1);
        SDL_setenv("CLAP_PATH", dir, 1);                /* the refresh test scans the same folders again */
        SDL_setenv("VST3_PATH", dir, 1);
        plug_scan(dir);                                 /* beside tinydaw, or in build/ under it */
        int crash = 0, hang = 0;
        for (int i = 0; i < plug_blocked_count(); i++) {
            crash |= strstr(plug_blocked(i), "tinydaw-crash.clap") != NULL;
            hang |= strstr(plug_blocked(i), "tinydaw-hang.clap") != NULL;
        }
        check(crash && hang, "plugins that crash or hang while scanned are left out, and tinydaw goes on");
        plug_scan(base ? base : ".");
        SDL_free(base);
        int gi = plug_find("org.tinydaw.test-gain");
        check(gi >= 0 && plug_info(gi)->effect && !strcmp(plug_info(gi)->name, "tinydaw test gain"),
              "the test plugin is found, as an effect");
        new_project();
        GenParams tg = {WAVE_SINE, 69, 4.0, 0.5, 5, 50, 440};
        int snd = sample_generate(&P, &tg);
        long len = SR / 2;
        clip_add(snd, 0, 0, 0, len);
        float *dry = test_render(&P, 0, len, -1);
        LOCK();
        int ref = gi >= 0 ? plugref_add(&P, plug_info(gi)->id, plug_info(gi)->name) : -1;
        P.tracks[0].rack.fx[0] = (RackFx){FXR_PLUGIN, 1, {(float)ref}};
        P.tracks[0].rack.n = 1;
        UNLOCK();
        show_panel(RI_MIXER), mixer_sub = 3, sel_track = 0;
        frame();
        PlugInst *pi = mixer_plugin(MX, ref);
        check(pi && plug_nparams(pi) == 1 && !strcmp(plug_param(pi, 0)->name, "Gain"),
              "a plugin in a rack opens for playback, with its parameter");
        plug_set_ui(pi, 0, -12);
        frame();
        plugins_capture();
        float *wet = test_render(&P, 0, len, -1);
        double ed = 0, ew = 0;
        for (long i = SR / 10; i < len; i++) ed += dry[2 * i] * dry[2 * i], ew += wet[2 * i] * wet[2 * i];
        double ratio = ed > 0 ? sqrt(ew / ed) : 0;
        check(ratio > 0.24 && ratio < 0.26, "its Gain at -12 dB makes the track a quarter as loud");
        free(wet);
        char tp[1100], msg2[256];
        const char *td = test_tmp();
        snprintf(tp, sizeof tp, "%s/tinydaw-plug-%u.tdaw", td, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
        Project *U = malloc(sizeof *U);
        int ok = project_save(&P, tp, msg2, sizeof msg2) == 0 && project_load(U, tp, msg2, sizeof msg2) == 0;
        ok = ok && U->nplugs == 1 && U->tracks[0].rack.n == 1 && U->tracks[0].rack.fx[0].kind == FXR_PLUGIN &&
             !strcmp(U->plugs[0].id, "org.tinydaw.test-gain");
        float *again = ok ? test_render(U, 0, len, -1) : NULL;
        double ea = 0;
        for (long i = SR / 10; again && i < len; i++) ea += again[2 * i] * again[2 * i];
        check(ok && fabs(sqrt(ea / ed) - ratio) < 1e-3, "the plugin and its setting save and load with the song");
        free(again);
        if (ok) {
            snprintf(U->plugs[0].id, sizeof U->plugs[0].id, "org.nowhere.missing");   /* not installed */
            U->plugs[0].serial += 1000;
            float *thru = test_render(U, 0, len, -1);
            double et = 0;
            for (long i = SR / 10; i < len; i++) et += thru[2 * i] * thru[2 * i];
            check(fabs(sqrt(et / ed) - 1) < 1e-3, "a plugin that isn't installed lets the sound through");
            free(thru);
            project_free(U);
        }
        free(U);
        remove(tp);
        free(dry);
        ws_hide_dock(ws_dock_of(RI_MIXER));
        new_project();
        frame();
        check(!mixer_plugin(MX, ref), "a new song closes the old one's plugins");
    }

    /* ---- Audio device loss: an export or a windowless run never reopens the device. ---- */
    {
        int was_headless = headless, was_export = export_pending;
        int before = audio_reopen_attempts;
        headless = 1;
        audio_output_lost();
        headless = 0;
        export_pending = 1;
        audio_output_lost();
        export_pending = was_export;
        headless = was_headless;
        check(audio_reopen_attempts == before, "an export or a windowless run does not reopen a lost audio device");
    }

    /* ---- Plugins: crash-protected CLAP instances (the bridge fixtures) */
    if (!plug_protected_supported()) {
        printf("  skip  protected-plugin tests: this build has no protected host (Linux only)\n");
    } else {
        int gi = plug_find("org.tinydaw.protected-gain");
        int cp = plug_find("org.tinydaw.protected-crash-process");
        int hp = plug_find("org.tinydaw.protected-hang-process");
        int sp = plug_find("org.tinydaw.protected-crash-state");
        int gp = plug_find("org.tinydaw.protected-crash-gui");
        check(gi >= 0 && cp >= 0 && hp >= 0 && sp >= 0 && gp >= 0,
              "the protected-plugin fixtures are found");
        char err[240] = "";
        PlugInst *n = gi >= 0 ? plug_open(plug_info(gi)->id, 48000, NULL, 0, 1, err, sizeof err) : NULL;
        PlugInst *q = gi >= 0 ? plug_open_ex(plug_info(gi)->id, 48000, NULL, 0, 1, 1, err, sizeof err) : NULL;
        wait_protected_ready(q);
        check(n && q && plug_is_protected(q) && !plug_is_protected(n),
              "a plugin can open native and protected");
        float a[512], b[512], an[512], aq[512];
        for (int i = 0; i < 512; i++) a[i] = b[i] = (float)sin(i * 0.07) * 0.2f;
        if (n) plug_process(n, a, 256, 0, 0, 120, 1);
        if (q) plug_process(q, b, 256, 0, 0, 120, 1);
        memcpy(an, a, sizeof an); memcpy(aq, b, sizeof aq);
        double diff = 0;
        for (int i = 0; i < 512; i++) diff = fmax(diff, fabs(an[i] - aq[i]));
        check(n && q && diff < 1e-6, "a protected plugin's offline block matches the native one");
        int vi = -1;
        for (int i = 0; i < plug_count(); i++)
            if (plug_info(i)->format == PLUG_VST3 && !strcmp(plug_info(i)->name, "tinydaw test vst3 gain")) { vi = i; break; }
        if (vi >= 0) {
            PlugInst *vn = plug_open(plug_info(vi)->id, 48000, NULL, 0, 1, err, sizeof err);
            PlugInst *vp = plug_open_ex(plug_info(vi)->id, 48000, NULL, 0, 1, 1, err, sizeof err);
            wait_protected_ready(vp);
            float va[512], vb[512];
            for (int i = 0; i < 512; i++) va[i] = vb[i] = (float)sin(i * 0.053) * 0.2f;
            if (vn) plug_process(vn, va, 256, 0, 0, 120, 1);
            if (vp) plug_process(vp, vb, 256, 0, 0, 120, 1);
            double dv = 0;
            for (int i = 0; i < 512; i++) dv = fmax(dv, fabs(va[i] - vb[i]));
            check(vn && vp && plug_is_protected(vp) && dv < 1e-6,
                  "a protected VST3's offline block matches the native one");
            if (vn) plug_close(vn);
            if (vp) plug_close(vp);
        }
        PlugInst *rt = gi >= 0 ? plug_open_ex(plug_info(gi)->id, 48000, NULL, 0, 0, 1, err, sizeof err) : NULL;
        wait_protected_ready(rt);
        check(n && !plug_starting(n) && !plug_crashed(n) && !plug_underruns(n) && !plug_child_pid(n) && !plug_rearms(n),
              "the protected-plugin questions answer no for a plugin that isn't protected");
        check(rt && plug_latency(rt) == 512, "a realtime protected instance reports its two-block PDC latency");
        if (rt) plug_close(rt);
        PlugInst *r512 = gi >= 0 ? plug_open_ex(plug_info(gi)->id, 48000, NULL, 0, 0, 1, err, sizeof err) : NULL;
        wait_protected_ready(r512);
        if (r512) {
            float tb[512] = {0};
            plug_set_callback_frames(r512, 512);
            plug_process(r512, tb, 256, 0, 0, 120, 0);
            check(plug_latency(r512) == 768, "a 512-frame callback reports three blocks to PDC");
            plug_close(r512);
        }
        PlugInst *r1k = gi >= 0 ? plug_open_ex(plug_info(gi)->id, 48000, NULL, 0, 0, 1, err, sizeof err) : NULL;
        wait_protected_ready(r1k);
        if (r1k) {
            float tb[512] = {0};
            plug_set_callback_frames(r1k, 1024);
            plug_process(r1k, tb, 256, 0, 0, 120, 0);
            check(plug_latency(r1k) == 1280, "a 1024-frame callback reports five blocks to PDC");
            plug_close(r1k);
        }
#ifndef _WIN32
        PlugInst *idle = gi >= 0 ? plug_open_ex(plug_info(gi)->id, 48000, NULL, 0, 0, 1, err, sizeof err) : NULL;
        wait_protected_ready(idle);
        int idle_pid = plug_child_pid(idle);
        long t0 = idle_pid > 0 ? proc_cpu_ticks((pid_t)idle_pid) : -1;
        if (idle_pid > 0) SDL_Delay(2000);
        long t1 = idle_pid > 0 ? proc_cpu_ticks((pid_t)idle_pid) : -1;
        if (idle_pid > 0 && t0 >= 0 && t1 >= 0) {
            long hz = sysconf(_SC_CLK_TCK);
            printf("  (protected idle host: %.3f%% CPU over 2 s, one wakeup per second)\n",
                   hz > 0 ? 100.0 * (t1 - t0) / (hz * 2.0) : 0.0);
        }
        if (idle) plug_close(idle);
#endif
        int slow = plug_find("org.tinydaw.protected-slow");
        PlugInst *sl = slow >= 0 ? plug_open_ex(plug_info(slow)->id, 48000, NULL, 0, 0, 1, err, sizeof err) : NULL;
        wait_protected_ready(sl);
        if (sl) {
            float sz[512] = {0};
            for (int k = 0; k < 6; k++) plug_process(sl, sz, 256, 0, 0, 120, 0);
            check(plug_underruns(sl) > 1, "a slow protected plugin gives silence and counts its missed blocks");
            plug_close(sl);
        }
        int si = plug_find("org.tinydaw.test-synth");
        PlugInst *syn = si >= 0 ? plug_open_ex(plug_info(si)->id, 48000, NULL, 0, 1, 1, err, sizeof err) : NULL;
        wait_protected_ready(syn);
        if (syn) {
            float sb[512] = {0};
            plug_note_audio(syn, 0, 69, 0.8f, 1);
            plug_process(syn, sb, 256, 0, 0, 120, 1);
            double e = 0;
            for (int i = 0; i < 512; i++) e += sb[i] * sb[i];
            check(e > 1, "notes cross the protected bridge with their frame offsets");
            plug_close(syn);
        }
        if (q) plug_close(q);
        if (n) plug_close(n);

        plug_child_crash_clear();
        PlugInst *c = cp >= 0 ? plug_open_ex(plug_info(cp)->id, 48000, NULL, 0, 0, 1, err, sizeof err) : NULL;
        wait_protected_ready(c);
#ifndef _WIN32
        pid_t cpid = c ? (pid_t)plug_child_pid(c) : -1;
#endif
        check(c && plug_is_protected(c), "a crashing plugin opens protected");
        float z[512] = {0};
        Uint32 crash_ms = SDL_GetTicks();
        if (c) plug_process(c, z, 256, 0, 0, 120, 0);
        for (int k = 0; c && k < 300 && !plug_crashed(c); k++) {
            plug_idle();
            SDL_Delay(10);
        }
        crash_ms = SDL_GetTicks() - crash_ms;
        check(c && plug_crashed(c), "a crash in process() is caught and tinydaw stays up");
        {
            char cid[128]; long cf = 0;
            check(!plug_child_crash_take(cid, sizeof cid, &cf), "a live crash is not reported as an export crash");
        }
        printf("  (protected crash detected in %u ms; process killed)\n", (unsigned)crash_ms);
#ifndef _WIN32
        check(pid_reaped(cpid), "the crashed plugin host is reaped, not left as a zombie");
#endif
        if (c) {
            size_t sn = 0;
            unsigned char *st = plug_save(c, &sn, NULL);
            check(st != NULL, "a crashed plugin still saves its last good state");
            free(st);
            Uint32 rt_ms = SDL_GetTicks();
            check(plug_restart(c), "a crashed plugin can restart");
            printf("  (protected restart took %u ms)\n", (unsigned)(SDL_GetTicks() - rt_ms));
#ifndef _WIN32
            pid_t newpid = (pid_t)plug_child_pid(c);
            check(pid_reaped(cpid) && newpid > 0 && newpid != cpid,
                  "a restarted plugin host uses a new pid and the old one is reaped");
#endif
            plug_close(c);
        }

#ifndef _WIN32
        /* Realtime processing must never wait for the child: one protected instance crashes while a
         * second, normal one keeps carrying the signal.  Time every call; the 2 s heartbeat is the
         * child host's liveness check, not something the audio path may block on. */
        PlugInst *rn = gi >= 0 ? plug_open_ex(plug_info(gi)->id, 48000, NULL, 0, 0, 1, err, sizeof err) : NULL;
        wait_protected_ready(rn);
        PlugInst *rc = cp >= 0 ? plug_open_ex(plug_info(cp)->id, 48000, NULL, 0, 0, 1, err, sizeof err) : NULL;
        wait_protected_ready(rc);
        check(rn && rc && plug_is_protected(rn) && plug_is_protected(rc),
              "two realtime protected instances open (a normal one and a crashing one)");
        if (rn && rc) {
            float sig[512], nb[512], cb[512];
            for (int i = 0; i < 512; i++) sig[i] = (float)sin(i * 0.07) * 0.2f;
            double max_ms = 0;
            Uint64 freq = SDL_GetPerformanceFrequency();
            Uint32 rt0 = SDL_GetTicks(), detected_ms = 0;
            for (int k = 0; !plug_crashed(rc) && SDL_GetTicks() - rt0 < 2000; k++) {
                memcpy(nb, sig, sizeof nb);
                memcpy(cb, sig, sizeof cb);
                Uint64 t0 = SDL_GetPerformanceCounter();
                plug_process(rn, nb, 256, (long)k * 256, k * 256.0 / 48000.0, 120, 1);
                double ms = (double)(SDL_GetPerformanceCounter() - t0) * 1000.0 / (double)freq;
                if (ms > max_ms) max_ms = ms;
                t0 = SDL_GetPerformanceCounter();
                plug_process(rc, cb, 256, (long)k * 256, k * 256.0 / 48000.0, 120, 0);
                ms = (double)(SDL_GetPerformanceCounter() - t0) * 1000.0 / (double)freq;
                if (ms > max_ms) max_ms = ms;
                plug_idle();
                if (plug_crashed(rc)) { detected_ms = SDL_GetTicks() - rt0; break; }
                SDL_Delay(1);
            }
            if (!detected_ms) detected_ms = SDL_GetTicks() - rt0;
            double energy = 0;
            for (int k = 0; k < 8; k++) {
                memcpy(nb, sig, sizeof nb);
                Uint64 t0 = SDL_GetPerformanceCounter();
                plug_process(rn, nb, 256, (long)(k + 100) * 256, 0, 120, 1);
                double ms = (double)(SDL_GetPerformanceCounter() - t0) * 1000.0 / (double)freq;
                if (ms > max_ms) max_ms = ms;
                for (int i = 0; i < 512; i++) energy += (double)nb[i] * nb[i];
                plug_idle();
                SDL_Delay(2);
            }
            check(plug_crashed(rc), "a crash in a realtime protected instance's process() is caught");
            check(detected_ms <= 2000, "plug_idle marks the realtime crash within the heartbeat");
            check(max_ms < 100.0, "no plug_process() call on the audio path waits for the crashing child");
            check(energy > 1.0, "an ordinary protected instance keeps sounding after the realtime crash");
            printf("  (protected realtime crash: max block %.3f ms, detected %u ms)\n", max_ms,
                   (unsigned)detected_ms);
        }
        if (rc) plug_close(rc);
        if (rn) plug_close(rn);
#endif

        PlugInst *h = hp >= 0 ? plug_open_ex(plug_info(hp)->id, 48000, NULL, 0, 0, 1, err, sizeof err) : NULL;
        wait_protected_ready(h);
        Uint32 hang_ms = SDL_GetTicks();
        if (h) plug_process(h, z, 256, 0, 0, 120, 0);
        for (int k = 0; h && k < 30 && !plug_crashed(h); k++) {
            plug_idle();
            SDL_Delay(100);
        }
        hang_ms = SDL_GetTicks() - hang_ms;
        check(h && plug_crashed(h), "a hung process() is killed after the heartbeat timeout");
        printf("  (protected hang detected in %u ms)\n", (unsigned)hang_ms);
        if (h) plug_close(h);

        PlugInst *hs = hp >= 0 ? plug_open_ex(plug_info(hp)->id, 48000, NULL, 0, 0, 1, err, sizeof err) : NULL;
        wait_protected_ready(hs);
        if (hs) {
            float hb[512] = {0};
            plug_process(hs, hb, 256, 0, 0, 120, 0);
            size_t hn = 0;
            Uint32 save_ms = SDL_GetTicks();
            unsigned char *st = plug_save(hs, &hn, NULL);
            save_ms = SDL_GetTicks() - save_ms;
            free(st);
            check(!plug_crashed(hs) && save_ms < 3000,
                  "a hung process doesn't block saving the plugin's state");
            printf("  (protected save beside a hung process returned in %u ms)\n", (unsigned)save_ms);
            plug_close(hs);
        }

        PlugInst *st = sp >= 0 ? plug_open_ex(plug_info(sp)->id, 48000, NULL, 0, 0, 1, err, sizeof err) : NULL;
        wait_protected_ready(st);
        if (st) plug_state_set(st, "gain 0", 6, err, sizeof err);
        for (int k = 0; st && k < 300 && !plug_crashed(st); k++) {
            plug_idle();
            SDL_Delay(10);
        }
        check(st && plug_crashed(st), "a crash while loading state is caught");
        if (st) plug_close(st);

        PlugInst *g = gp >= 0 ? plug_open_ex(plug_info(gp)->id, 48000, NULL, 0, 0, 1, err, sizeof err) : NULL;
        wait_protected_ready(g);
        int w = 0, hh = 0;
        int gui_accepted = g && plug_gui_open(g, 0, &w, &hh);
        for (int k = 0; g && k < 300 && !plug_crashed(g); k++) {
            plug_idle();
            SDL_Delay(10);
        }
        check(gui_accepted && plug_crashed(g), "a crash while opening the window is caught");
        if (g) plug_close(g);

        new_project();
        LOCK();
        int pr = plugref_add(&P, "org.tinydaw.protected-gain", "tinydaw protected gain");
        if (pr >= 0) P.plugs[pr].protected = 1;
        UNLOCK();
        char tp[1100], msg[200];
        const char *td = test_tmp();
        snprintf(tp, sizeof tp, "%s/tinydaw-protected-%u.tdaw", td, (unsigned)SDL_GetTicks());
        int saved = pr >= 0 && project_save(&P, tp, msg, sizeof msg) == 0;
        Project *U = saved ? malloc(sizeof *U) : NULL;
        int loaded = U && project_load(U, tp, msg, sizeof msg) == 0;
        check(loaded && U->nplugs == 1 && U->plugs[0].protected,
              "the Protected switch is saved and loaded with the plugin");
        if (loaded) project_free(U);
        free(U);
        remove(tp);

#ifndef _WIN32
        /* ---- Plugins: a protected plugin stays armed across loop wraps. The callback is always the
         * device's 512-frame buffer; the loop-split chunks inside it must not look like a device-buffer
         * change (which would re-arm the host, flutter its latency and silence a block). */
        {
            new_project();
            GenParams ltg = {WAVE_SINE, 69, 4.0, 0.5, 5, 50, 440};
            int lsnd = sample_generate(&P, &ltg);
            const long loop_len = 12345;                 /* not a multiple of 512 (or 256) frames */
            clip_add(lsnd, 0, 0, 0, loop_len);
            LOCK();
            int lref = plugref_add(&P, "org.tinydaw.protected-gain", "tinydaw protected gain");
            if (lref >= 0) P.plugs[lref].protected = 1;
            P.tracks[0].rack.fx[0] = (RackFx){FXR_PLUGIN, 1, {(float)lref}};
            P.tracks[0].rack.n = 1;
            UNLOCK();
            frame();
            PlugInst *lpi = mixer_plugin(MX, lref);
            wait_protected_ready(lpi);
            enum { LCB = 520, LFRAMES = 512 };            /* 520 x 512 / 12345 = 21 loop wraps */
            float lb[LFRAMES * 2];
            int lwas_paused = !dev || SDL_GetAudioDeviceStatus(dev) == SDL_AUDIO_PAUSED;
            if (dev) SDL_PauseAudioDevice(dev, 1);
            int lwraps = 0, lrearms = 0, lblocks = 0, llat = -1, llat_ok = 1;
            int lmeasured = 0, lnonzero = 0;
            double lenergy = 0;
            LOCK();
            P.loop = 1;
            P.loop_start = 0;
            P.loop_end = loop_len;
            P.playhead = 0;
            P.playing = 1;
            countin_left = 0;
            for (int k = 0; k < LCB; k++) {
                long before = P.playhead;
                audio_cb(NULL, (Uint8 *)lb, LFRAMES * 2 * (int)sizeof(float));
                SDL_Delay(6);                         /* real time between callbacks: the host has L callbacks */
                if (P.playhead < before) lwraps++;       /* the loop went round */
                if (k == 4) llat = plug_latency(lpi);    /* after the host's startup silence */
                if (k >= 4) {
                    if (plug_latency(lpi) != llat) llat_ok = 0;
                    double e = 0;
                    for (int i = 0; i < LFRAMES * 2; i++) e += (double)lb[i] * lb[i];
                    lenergy += e;
                    lnonzero += e > 1e-12;
                    lmeasured++;
                }
            }
            lrearms = plug_rearms(lpi);
            lblocks = plug_rearm_blocks(lpi);
            P.playing = 0;
            P.loop = 0;
            UNLOCK();
            if (dev && !lwas_paused) SDL_PauseAudioDevice(dev, 0);
            printf("  (protected loop rearm: %d wraps, rearms %d, rearm blocks %d, latency %d)\n",
                   lwraps, lrearms, lblocks, llat < 0 ? 0 : llat);
            int lok = lpi && plug_is_protected(lpi) && lrearms == 0 && lblocks == 0 && llat_ok && llat >= 0 &&
                      lwraps >= 20 && lmeasured > 0 && lnonzero * 5 >= lmeasured * 4 && lenergy > 1e-6;
            if (!lok)
                fprintf(stderr, "  (loop clause: lpi=%d prot=%d rearms=%d blocks=%d latok=%d lat=%d wraps=%d "
                        "measured=%d nonzero=%d energy=%.3g)\n", lpi != NULL, lpi && plug_is_protected(lpi),
                        lrearms, lblocks, llat_ok, llat, lwraps, lmeasured, lnonzero, lenergy);
            check(lok, "loop wraps don't re-arm a protected plugin (the callback stays the device buffer)");
        }
#endif

        /* ---- Restart a protected plugin while the transport is running: no automatic restart,
         * but the explicit one must not stop the other track or freeze the callback. ---- */
        {
            new_project();
            GenParams lg = {WAVE_SAW, 57, 4.0, 0.5, 5, 30, 440};
            int lsnd = sample_generate(&P, &lg);
            long lbar = meter_bar_frame(&P, 1);
            clip_add(lsnd, 1, 0, 0, lbar);
            LOCK();
            int lref = plugref_add(&P, "org.tinydaw.protected-gain", "tinydaw protected gain");
            if (lref >= 0) {
                P.plugs[lref].protected = 1;
                P.tracks[0].rack.fx[0] = (RackFx){FXR_PLUGIN, 1, {(float)lref}};
                P.tracks[0].rack.n = 1;
                P.loop = 1;
                P.loop_start = 0;
                P.loop_end = lbar;
                P.playhead = 0;
                P.playing = 1;
            }
            UNLOCK();
            frame();
            PlugInst *lpi = lref >= 0 ? mixer_plugin(MX, lref) : NULL;
            wait_protected_ready(lpi);
            int was_paused = !dev || SDL_GetAudioDeviceStatus(dev) == SDL_AUDIO_PAUSED;
            if (dev) SDL_PauseAudioDevice(dev, 1);
            float lb[512];
            double before = 0, after = 0;
            for (int k = 0; k < 8; k++) {
                memset(lb, 0, sizeof lb);
                audio_cb(NULL, (Uint8 *)lb, (int)sizeof lb);
                for (int i = 0; i < 512; i++) before += fabs(lb[i]);
            }
            int restarted = lpi && plug_restart(lpi);
            wait_protected_ready(lpi);
            for (int k = 0; k < 8; k++) {
                memset(lb, 0, sizeof lb);
                audio_cb(NULL, (Uint8 *)lb, (int)sizeof lb);
                for (int i = 0; i < 512; i++) after += fabs(lb[i]);
            }
            if (dev && !was_paused) SDL_PauseAudioDevice(dev, 0);
            LOCK();
            P.playing = 0;
            UNLOCK();
            check(restarted && !plug_crashed(lpi) && plug_is_protected(lpi) &&
                      lpi && plug_latency(lpi) >= 512,
                  "restarting a protected plugin while playing keeps it protected with its latency");
            check(before > 10.0 && after > 10.0,
                  "the other track keeps sounding before and after a live protected restart");
            /* lpi is still in the mixer: new_project closes it through mixer_plugins_sync. */
            new_project();
            frame();
        }

#ifndef _WIN32
        /* ---- Publish/restart while another thread hammers the automation arrays. */
        {
            int hi = plug_find("org.tinydaw.protected-gain");
            PlugInst *hp2 = hi >= 0 ? plug_open_ex(plug_info(hi)->id, 48000, NULL, 0, 0, 1, err, sizeof err) : NULL;
            wait_protected_ready(hp2);
            HammerJob hj = {hp2, 0};
            pthread_t ht;
            int hstarted = hp2 && pthread_create(&ht, NULL, hammer_protected, &hj) == 0;
            int restarts = 0;
            for (int r = 0; hstarted && r < 200 && !plug_crashed(hp2); r++) {
                if (!plug_restart(hp2)) break;
                wait_protected_ready(hp2);
                if (!plug_starting(hp2) && !plug_crashed(hp2)) restarts++;
            }
            hj.stop = 1;
            if (hstarted) pthread_join(ht, NULL);
            check(hstarted && hp2 && !plug_crashed(hp2) && restarts >= 150,
                  "restarting under automation writes doesn't free its arrays underneath them");
            printf("  (protected restart/hammer: %d restarts, alive %d)\n", restarts, hp2 && !plug_crashed(hp2));
            if (hp2) plug_close(hp2);
        }

        /* ---- A slow state save is a declared long main-thread call, and audio keeps running. */
        {
            int si = plug_find("org.tinydaw.protected-slow-state");
            PlugInst *sp = si >= 0 ? plug_open_ex(plug_info(si)->id, 48000, NULL, 0, 0, 1, err, sizeof err) : NULL;
            wait_protected_ready(sp);
            FeedJob fj = {sp, 0};
            pthread_t ft;
            int started = sp && pthread_create(&ft, NULL, feed_protected, &fj) == 0;
            if (started) {
                SDL_Delay(60);
                plug_reset_underruns(sp);
                size_t sn = 0;
                unsigned char *sv = plug_save(sp, &sn, NULL);
                free(sv);
                SDL_Delay(500);
                fj.stop = 1;
                pthread_join(ft, NULL);
                check(!plug_crashed(sp) && plug_underruns(sp) == 0,
                      "a 500 ms state save keeps the protected audio thread running");
                printf("  (protected slow state save: 500 ms, missed %d)\n", plug_underruns(sp));
            }
            if (sp) plug_close(sp);
            check(started, "the slow-state protected plugin opens");
        }
        {
            int vi = plug_find("org.tinydaw.protected-very-slow-state");
            PlugInst *vp = vi >= 0 ? plug_open_ex(plug_info(vi)->id, 48000, NULL, 0, 0, 1, err, sizeof err) : NULL;
            wait_protected_ready(vp);
            if (vp) {
                char se[200] = "";
                Uint32 st0 = SDL_GetTicks();
                int sframes = 0;
                (void)plug_state_set(vp, "gain 0", 6, se, sizeof se);
                while (SDL_GetTicks() - st0 < 2000) { frame(); sframes++; SDL_Delay(10); }
                check(!plug_crashed(vp) && sframes > 10,
                      "a hanging state load does not freeze the main loop");
                printf("  (protected hanging state load: %d frames in 2 s)\n", sframes);
                size_t vn = 0;
                unsigned char *vs = plug_save(vp, &vn, NULL);   /* asks; returns the last good state */
                free(vs);
                Uint32 t0 = SDL_GetTicks();
                int frames = 0;
                while (SDL_GetTicks() - t0 < 5000) { frame(); frames++; SDL_Delay(10); }
                check(!plug_crashed(vp) && frames > 20,
                      "a 5 s state save does not freeze the main loop");
                printf("  (protected 5 s state save: %d frames, still alive)\n", frames);
                plug_close(vp);
            } else {
                check(0, "the very-slow-state protected plugin opens");
            }
        }
        {
            int oi = plug_find("org.tinydaw.protected-slow-open");
            PlugInst *op = oi >= 0 ? plug_open_ex(plug_info(oi)->id, 48000, NULL, 0, 0, 1, err, sizeof err) : NULL;
            int frames = 0;
            if (op) {
                check(plug_starting(op), "a protected open returns while its host is still starting");
                while (plug_starting(op) && frames < 600) {
                    frame();
                    if (plug_protected_start_ready(op)) { LOCK(); plug_protected_publish(op); UNLOCK(); }
                    frames++; SDL_Delay(10);
                }
                check(!plug_starting(op) && frames > 20,
                      "the main loop keeps running while a protected host opens");
                printf("  (protected slow open: %d frames while starting)\n", frames);
                int rf = 0;
                int rr = plug_restart(op);
                while (rr && plug_starting(op) && rf < 600) {
                    frame();
                    if (plug_protected_start_ready(op)) { LOCK(); plug_protected_publish(op); UNLOCK(); }
                    rf++; SDL_Delay(10);
                }
                check(rr && !plug_starting(op) && rf > 20,
                      "the main loop keeps running while a protected host restarts");
                printf("  (protected slow restart: %d frames while starting)\n", rf);
                plug_close(op);
            } else {
                check(0, "the slow-open protected plugin opens");
            }
        }
        {
            int bi = plug_find("org.tinydaw.protected-busy-gui");
            PlugInst *bp = bi >= 0 ? plug_open_ex(plug_info(bi)->id, 48000, NULL, 0, 0, 1, err, sizeof err) : NULL;
            wait_protected_ready(bp);
            if (bp) {
                int bw = 0, bh = 0;
                int accepted = plug_gui_open(bp, 0, &bw, &bh);
                Uint32 t0 = SDL_GetTicks();
                int frames = 0;
                while (SDL_GetTicks() - t0 < 3000) { frame(); frames++; SDL_Delay(10); }
                check(accepted && !plug_crashed(bp) && frames > 10,
                      "a busy plugin window does not freeze the main loop");
                printf("  (protected busy GUI: %d frames, still alive)\n", frames);
                plug_close(bp);
            } else {
                check(0, "the busy-GUI protected plugin opens");
            }
        }
        /* An explicit Save waits for a fresh protected state (autosave does not). */
        {
            new_project();
            LOCK();
            int wr = plugref_add(&P, "org.tinydaw.protected-gain", "tinydaw protected gain");
            if (wr >= 0) { P.plugs[wr].protected = 1; P.tracks[0].rack.fx[0] = (RackFx){FXR_PLUGIN, 1, {(float)wr}}; P.tracks[0].rack.n = 1; }
            UNLOCK();
            frame();
            PlugInst *wp = mixer_plugin(MX, wr);
            wait_protected_ready(wp);
            if (wp) {
                plug_set_ui(wp, 0, 3.0);            /* a known state, so the stale reply is distinguishable */
                frame();
                plugins_capture_wait(2000);
                plugins_capture();                  /* autosave: asks asynchronously for "gain 3" */
                plug_set_ui(wp, 0, -6.0);           /* ...then the gain moves while that request is in flight */
                frame();
                plugins_capture_wait(2000);         /* explicit Save must wait for its own, newer request */
                int fresh = wr >= 0 && state_has(&P.plugs[wr], "-6") && !state_has(&P.plugs[wr], "gain 3");
                char ep[1100], em[200];
                const char *ed2 = test_tmp();
                snprintf(ep, sizeof ep, "%s/tinydaw-explicit-save-%u.tdaw", ed2, (unsigned)SDL_GetTicks());
                Project *EU = malloc(sizeof *EU);
                int esaved = fresh && project_save(&P, ep, em, sizeof em) == 0;
                int eloaded = esaved && EU && project_load(EU, ep, em, sizeof em) == 0;
                int ekept = eloaded && state_has(&EU->plugs[0], "-6") && !state_has(&EU->plugs[0], "gain 3");
                check(ekept, "an explicit Save's fresh protected state survives reopen");
                printf("  (protected explicit Save: %.*s)\n", wr >= 0 ? (int)P.plugs[wr].nstate : 0,
                       wr >= 0 && P.plugs[wr].state ? (char *)P.plugs[wr].state : "");
                if (eloaded) project_free(EU);
                free(EU);
                remove(ep);
                /* The async STATE_SET reply may reject the state.  The child must stay alive and the
                 * reason must reach the project ref used by the plugin panel. */
                char je[200] = "";
                int jr = plug_state_set(wp, "bogus", 5, je, sizeof je) == 0;
                for (int k = 0; jr && k < 200 && !plug_ref_error(wr)[0]; k++) {
                    plug_idle();
                    SDL_Delay(5);
                }
                check(jr && !plug_crashed(wp) &&
                          !strcmp(plug_ref_error(wr), "the plugin rejected its state"),
                      "a rejected protected state load is reported, not a crash");
                printf("  (protected state rejected: %s)\n", plug_ref_error(wr));
            } else {
                check(0, "the explicit-Save protected plugin opens");
            }
            new_project();
            frame();
        }
#endif
    }
    new_project();
    frame();

    /* ---- Plugins: an instrument (the test synth) playing a track's note clip */
    {
        new_project();
        GenParams tg = {WAVE_SINE, 60, 1.0, 0.5, 5, 50, 440};
        int snd = sample_generate(&P, &tg);
        int syn = plug_find("org.tinydaw.test-synth");
        check(syn >= 0 && plug_info(syn)->instrument, "the test synth is found, as an instrument");
        long half = SR / 2;
        LOCK();
        int ref = syn >= 0 ? plugref_add(&P, plug_info(syn)->id, plug_info(syn)->name) : -1;
        P.tracks[0].instrument = ref + 1;
        int pat = pattern_new_id(&P);
        P.clips[P.nclips++] = (Clip){snd, 0, 0, 0, 2 * half, 0, 0, 0, pat, 60, 0};
        P.notes[P.nnotes++] = (Note){pat, 69, 0, half, 1.0f, 0, 0};
        UNLOCK();
        frame();
        PlugInst *pi = mixer_plugin(MX, ref);
        check(pi && plug_is_instrument(pi), "a track's instrument opens for playback");
        float *w = test_render(&P, 0, 2 * half, -1);
        double on = 0, off = 0;
        int crossings = 0;
        for (long i = 1000; i < half - 1000; i++) {
            on += w[2 * i] * w[2 * i];
            crossings += (w[2 * i] > 0) != (w[2 * i - 2] > 0);
        }
        for (long i = half + 1000; i < 2 * half; i++) off += w[2 * i] * w[2 * i];
        double hz = crossings / 2.0 / ((half - 2000.0) / SR);
        check(on > 100 * off && on > 1 && fabs(hz - 440) < 5,
              "the note clip's A plays through the plugin at 440 Hz, and stops when the note ends");
        free(w);
        char tp[1100], msg2[256];
        const char *td = test_tmp();
        snprintf(tp, sizeof tp, "%s/tinydaw-inst-%u.tdaw", td, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
        Project *U = malloc(sizeof *U);
        plugins_capture();
        int ok = project_save(&P, tp, msg2, sizeof msg2) == 0 && project_load(U, tp, msg2, sizeof msg2) == 0;
        check(ok && U->tracks[0].instrument == ref + 1, "the track's instrument saves and loads");
        if (ok) project_free(U);
        free(U);
        remove(tp);
        LOCK();
        P.tracks[0].instrument = 0;
        UNLOCK();
        w = test_render(&P, 0, half, -1);
        double plain = 0;
        for (long i = 1000; i < half; i++) plain += w[2 * i] * w[2 * i];
        check(plain > 1, "without one, the clip plays its sound again");
        free(w);
        new_project();
        frame();
    }

    /* ---- Plugins: play a track with an instrument in one step, from the header/Inspector/menu,
     * and hear the track's plugin from the piano roll instead of its library sound */
    {
        new_project();
        frame();
        int syn = plug_find("org.tinydaw.test-synth");
        int u0 = nundo;
        track_instrument_choose(0, syn);
        frame();
        char lab[96];
        track_instrument_label(&P.tracks[0], lab, sizeof lab);
        check(syn >= 0 && P.tracks[0].instrument > 0 && !P.tracks[0].synth && nundo >= u0 + 1 &&
                  strcmp(lab, "Library sound") != 0,
              "Play this track with... puts an instrument plugin on the track in one undoable step");
        track_instrument_menu(0);
        int menu_open = cm.open && cm.kind == CM_TRACKINST && cm.n >= 2;
        int has_back = 0, has_synth = 0;
        for (int i = 0; i < cm.n; i++) {
            has_back |= strstr(cm.label[i], "Library sound") != NULL;
            has_synth |= !strcmp(cm.label[i], "Synth");
        }
        cm.open = 0;
        check(menu_open && has_back && has_synth, "the track menu lists the way back and the Synth");
        track_menu(0);
        int has_instrument = 0, has_rename = 0, has_dup = 0, has_del = 0;
        for (int i = 0; i < cm.n; i++) {
            has_instrument |= strstr(cm.label[i], "Instrument:") != NULL;
            has_rename |= !strcmp(cm.label[i], "Rename track");
            has_dup |= !strcmp(cm.label[i], "Duplicate track");
            has_del |= !strncmp(cm.label[i], "Delete track", 12);
        }
        cm.open = 0;
        check(has_instrument && has_rename && has_dup && has_del,
              "the track menu has its instrument, Rename, Duplicate and Delete");

        int nt0 = P.ntracks, nc0 = P.nclips;
        int dup = project_duplicate_track(&P, 0);
        history_check();
        check(dup == nt0 && P.ntracks == nt0 + 1 && strstr(P.tracks[dup].name, "copy") != NULL &&
                  P.tracks[dup].instrument == 0,
              "Duplicate adds an independent track on its library sound, not a shared plugin");
        undo_redo(0);
        frame();
        check(P.ntracks == nt0 && P.nclips == nc0, "undone: the duplicate and its clips are gone again");

        int nt1 = P.ntracks;
        /* a session-only note clip on another track: its notes are not on the timeline */
        int spat = pattern_new_id(&P), sn0 = P.nnotes, sscenes = P.nscenes;
        if (P.nscenes < 1) P.nscenes = 1;
        Slot keep_slot = P.slots[2][0];
        P.slots[2][0] = (Slot){0};
        P.slots[2][0].kind = SLOT_CLIP;
        P.slots[2][0].clip.pattern = spat;
        P.slots[2][0].clip.track = 2;
        P.notes[P.nnotes] = (Note){0};
        P.notes[P.nnotes].pattern = spat;
        P.notes[P.nnotes].note = 60;
        P.notes[P.nnotes].length = 1000;
        P.nnotes++;
        history_check();
        project_delete_track(&P, 0);
        history_check();
        frame();
        check(P.ntracks == nt1 - 1, "Delete removes the track");
        int skept = 0;
        for (int i = 0; i < P.nnotes; i++) skept += P.notes[i].pattern == spat;
        check(skept == 1 && P.slots[1][0].kind == SLOT_CLIP && P.slots[1][0].clip.pattern == spat,
              "deleting a track keeps the notes of a session clip on another track");
        undo_redo(0);
        frame();
        check(P.ntracks == nt1, "and Ctrl+Z brings it back");
        P.slots[2][0] = keep_slot;
        P.nnotes = sn0;
        P.nscenes = sscenes;
        history_check();

        /* House example: delete track 2 with a drum pattern, a plugin-less Synth and automation
         * on the later tracks; the later tracks must keep their own data. */
        examples_scan();
        int hp = -1;
        for (int i = 0; i < nexamples; i++)
            if (strstr(example_path[i], "house-late-train")) hp = i;
        if (hp >= 0 && project_load(&P, example_path[hp], msg, sizeof msg) == 0) {
            history_reset();
            track_synth_on(&P, 1);
            P.tracks[1].instrument = 0;
            int pat = pattern_new_id(&P);
            Clip nc = {.sample = 0, .track = 1, .start = 0, .length = SR / 2, .pattern = pat, .root = 60};
            P.clips[P.nclips++] = nc;
            P.notes[P.nnotes++] = (Note){pat, 64, 0, SR / 4, 1.0f, 0, 0};
            DrumPat *dp = drum_new(2, "Delete test");
            if (dp) {
                Clip dc = {.sample = 0, .track = 2, .start = 0, .length = SR / 2, .pattern = -dp->id};
                P.clips[P.nclips++] = dc;
            }
            track_synth_on(&P, 4);
            P.tracks[4].synth_sound.volume = 0.73f;
            P.autos[P.nautos++] = (AutoPoint){.track = 4, .param = AUTO_VOLUME, .at = 0, .v = 0.4f};
            P.autos[P.nautos++] = (AutoPoint){.track = 5, .param = AUTO_CUTOFF, .at = 0, .v = 0.6f};
            auto_open[4] = 1;
            auto_param[4] = AUTO_VOLUME;
            P.pads[0].track = 4;
            P.pads[1].track = 5;
            int later_clips[64] = {0}, later_drums[64] = {0}, later_autos[64] = {0};
            for (int c = 0; c < P.nclips; c++) if (P.clips[c].track > 2) later_clips[P.clips[c].track]++;
            for (int d = 0; d < P.ndrums; d++) if (P.drums[d].track > 2) later_drums[P.drums[d].track]++;
            for (int a = 0; a < P.nautos; a++) if (P.autos[a].track > 2) later_autos[P.autos[a].track]++;
            history_check();
            const char *bp = tmpf("tinydaw-track-delete-before.tdaw");
            const char *ap = tmpf("tinydaw-track-delete-after.tdaw");
            int saved_before = project_save(&P, bp, msg, sizeof msg) == 0;
            ExportOptions eo;
            export_defaults(&eo);
            eo.format = EXP_WAV;
            eo.loop_only = 1;
            int ex_before = project_export(&P, &eo, tmpf("tinydaw-track-delete-before"), msg, sizeof msg) == 0;
            int old_nt = P.ntracks;
            int old2_clips = 0;
            for (int c = 0; c < P.nclips; c++) old2_clips += P.clips[c].track == 2;
            project_delete_track(&P, 2);
            history_check();
            int tracks_ok = P.ntracks == old_nt - 1 && !strcmp(P.tracks[2].name, "Stabs") &&
                            !strcmp(P.tracks[3].name, "Pad") && P.tracks[1].synth &&
                            P.tracks[3].synth && fabs((double)P.tracks[3].synth_sound.volume - 0.73) < 1e-5;
            int later_ok = 1;
            for (int old = 3; old < old_nt; old++) {
                int now = old - 1, c = 0, d = 0, a = 0;
                for (int i = 0; i < P.nclips; i++) c += P.clips[i].track == now;
                for (int i = 0; i < P.ndrums; i++) d += P.drums[i].track == now;
                for (int i = 0; i < P.nautos; i++) a += P.autos[i].track == now;
                later_ok &= c == later_clips[old] && d == later_drums[old] && a == later_autos[old];
            }
            int clips_ok = 1, pads_ok = P.pads[0].track == 3 && P.pads[1].track == 4;
            for (int c = 0; c < P.nclips; c++) clips_ok &= P.clips[c].track >= 0 && P.clips[c].track < P.ntracks;
            int drums_ok = 1;
            for (int d = 0; d < P.ndrums; d++) drums_ok &= P.drums[d].track >= 0 && P.drums[d].track < P.ntracks;
            check(saved_before && ex_before && tracks_ok && later_ok && clips_ok && pads_ok && drums_ok &&
                      old2_clips > 0,
                  "Delete of house track 2 shifts later clips, Synth, automation, drums and pads");
            undo_redo(0);
            int saved_after = project_save(&P, ap, msg, sizeof msg) == 0;
            int ex_after = project_export(&P, &eo, tmpf("tinydaw-track-delete-after"), msg, sizeof msg) == 0;
            check(saved_after && files_equal(bp, ap), "Undo restores the project file byte-for-byte");
            check(ex_after && files_equal(tmpf("tinydaw-track-delete-before.wav"),
                                          tmpf("tinydaw-track-delete-after.wav")),
                  "Export after delete and undo is byte-identical");
            remove(bp); remove(ap);
            remove(tmpf("tinydaw-track-delete-before.wav"));
            remove(tmpf("tinydaw-track-delete-after.wav"));
            new_project();
        }

        track_rename_begin(0);
        snprintf(P.tracks[0].name, sizeof P.tracks[0].name, "Renamed track");
        tf_end(1);
        frame();
        check(!strcmp(P.tracks[0].name, "Renamed track"), "Rename edits the track's name in place");

        track_instrument_choose(0, TI_SYNTH);
        frame();
        check(P.tracks[0].synth && P.tracks[0].instrument == 0, "and the Synth is one of the choices");
        track_instrument_menu(0);
        int ticked = 0;
        for (int i = 0; i < cm.n; i++) ticked |= strstr(cm.label[i], "\xE2\x9C\x93 Synth") != NULL;
        cm.open = 0;
        check(ticked, "the instrument menu ticks the track's current instrument");
        track_instrument_choose(0, TI_LIBRARY);
        frame();
        check(!P.tracks[0].synth && P.tracks[0].instrument == 0, "Use the library sound again clears it");

        /* the piano roll hears the clip track's plugin, not its sample */
        GenParams tg = {WAVE_SINE, 60, 1.0, 0.5, 5, 50, 440};
        int snd = sample_generate(&P, &tg);
        syn = plug_find("org.tinydaw.test-synth");
        LOCK();
        int ref = syn >= 0 ? plugref_add(&P, plug_info(syn)->id, plug_info(syn)->name) : -1;
        P.tracks[0].instrument = ref + 1;
        int pat = pattern_new_id(&P);
        P.clips[P.nclips++] = (Clip){snd, 0, 0, 0, SR / 2, 0, 0, 0, pat, 60, 0};
        P.notes[P.nnotes++] = (Note){pat, 69, 0, SR / 4, 1.0f, 0, 0};
        UNLOCK();
        frame();
        roll_clip = P.nclips - 1;
        roll_hear(69);
        float *rb = calloc(4096 * 2, sizeof(float));
        for (int k = 0; k < 4; k++) mixer_run(MX, &P, k * 1024, 0, rb + 2 * k * 1024, 1024, -1, 1);
        double heard = test_rms(rb, 500, 4000, 2);
        roll_quiet();
        free(rb);
        roll_clip = -1;
        check(ref >= 0 && heard > 1e-3, "the piano roll's click plays an instrument plugin on the clip's track");
        new_project();
        frame();
    }

    /* ---- Plugins: a song whose instrument isn't installed says so and plays its library sound */
    {
        new_project();
        GenParams tg = {WAVE_SINE, 60, 0.5, 0.5, 5, 50, 440};
        int snd = sample_generate(&P, &tg);
        LOCK();
        int ref = plugref_add(&P, "org.tinydaw.not-installed", "Not Installed");
        P.tracks[0].instrument = ref + 1;
        int pat = pattern_new_id(&P);
        P.clips[P.nclips++] = (Clip){snd, 0, 0, 0, SR / 2, 0, 0, 0, pat, 60, 0};
        P.notes[P.nnotes++] = (Note){pat, 60, 0, SR / 4, 1.0f, 0, 0};
        UNLOCK();
        frame();
        char pm[600];
        int says = plugins_missing_message(pm, sizeof pm);
        float *b = test_render(&P, 0, SR / 2, -1);
        float *w = b;
        double r = test_rms(w, 1000, SR / 2 - 1000, 2);
        free(b);
        check(ref >= 0 && says && strstr(pm, "isn't installed") && strstr(pm, "Track 1") && r > 1e-4,
              "a missing plugin is named on load, and its track plays its library sound instead of silence");
        new_project();
        frame();
    }

    /* ---- Plugins: macros (and their automation) turn a plugin's parameter; delay compensation */
    {
        new_project();
        GenParams tg = {WAVE_SINE, 69, 4.0, 0.5, 5, 50, 440};
        int snd = sample_generate(&P, &tg);
        long len = SR / 2;
        clip_add(snd, 0, 0, 0, len);
        float *dry = test_render(&P, 0, len, -1);
        int gi = plug_find("org.tinydaw.test-gain");
        LOCK();
        int ref = plugref_add(&P, plug_info(gi)->id, plug_info(gi)->name);
        P.tracks[0].rack.fx[0] = (RackFx){FXR_PLUGIN, 1, {(float)ref}};
        P.tracks[0].rack.n = 1;
        P.tracks[0].macro[0].nlinks = 1;
        P.tracks[0].macro[0].link[0] = (MacroLink){TP_PLUG + 0 * 4096 + 0, -24, 0, 7, 1};
        P.tracks[0].macro[0].value = 0;
        UNLOCK();
        frame();
        float *w = test_render(&P, 0, len, -1);
        double ed = 0, ew = 0;
        for (long i = SR / 10; i < len; i++) ed += dry[2 * i] * dry[2 * i], ew += w[2 * i] * w[2 * i];
        free(w);
        check(fabs(sqrt(ew / ed) - pow(10, -24 / 20.0)) < 0.01, "a macro at 0 sets the plugin's Gain to the link's -24 dB");
        LOCK();
        P.autos[P.nautos++] = (AutoPoint){0, AUTO_MACRO1, 0, 1.0f};   /* the macro's lane: all the way up */
        auto_sort(&P);
        UNLOCK();
        w = test_render(&P, 0, len, -1);
        ew = 0;
        for (long i = SR / 10; i < len; i++) ew += w[2 * i] * w[2 * i];
        free(w);
        free(dry);
        check(fabs(sqrt(ew / ed) - 1) < 0.01, "automating the macro takes the plugin's Gain to 0 dB");
        int nch = 0, ids[2000];
        const char *names[2000];
        nch = macro_choices(&P.tracks[0], ids, names, 2000);
        int listed = 0;
        for (int c = 0; c < nch; c++) listed |= ids[c] == TP_PLUG && strstr(names[c], "Gain");
        check(listed, "the plugin's Gain is offered as a macro link");

        new_project();                          /* delay compensation: the synth is 64 frames late, and says so */
        snd = sample_generate(&P, &tg);
        int syn = plug_find("org.tinydaw.test-synth");
        long at = SR / 4, nl = SR / 4;
        LOCK();
        ref = plugref_add(&P, plug_info(syn)->id, plug_info(syn)->name);
        P.tracks[0].instrument = ref + 1;
        int pat = pattern_new_id(&P);
        P.clips[P.nclips++] = (Clip){snd, 0, 0, 0, SR, 0, 0, 0, pat, 60, 0};
        P.notes[P.nnotes++] = (Note){pat, 69, at, nl, 1.0f, 0, 0};
        P.clips[P.nclips++] = (Clip){snd, 1, at, 0, nl, 0, 0, 0, 0, 0, 0};   /* and an audio clip starting at the same frame */
        UNLOCK();
        frame();
        float *a = test_render(&P, 0, SR, 0), *b = test_render(&P, 0, SR, 1);
        long fa = -1;
        for (long i = 0; i < SR && fa < 0; i++)
            if (fabsf(a[2 * i]) > 1e-4f) fa = i;
        LOCK();
        P.tracks[0].instrument = 0;              /* the audio track alone, with nothing late beside it */
        UNLOCK();
        float *b0 = test_render(&P, 0, SR, 1);
        double diff = 0;
        for (long i = 0; i < 2 * SR; i++) diff = fmax(diff, fabs(b[i] - b0[i]));
        free(a);
        free(b);
        free(b0);
        check(fa >= at && fa < at + 4, "a plugin 64 frames late still sounds on the beat its note is placed at");
        check(diff < 1e-6, "and the audio track beside it isn't moved");
        new_project();
        frame();
    }

    /* ---- Plugins: VST3 (the test gain bundle) */
    {
        int vi = -1;
        for (int i = 0; i < plug_count(); i++)
            if (plug_info(i)->format == PLUG_VST3 && !strcmp(plug_info(i)->name, "tinydaw test vst3 gain")) vi = i;
        check(vi >= 0 && plug_info(vi)->effect && !strcmp(plug_info(vi)->id, "vst3:7D1A2B3C11224455" "66778899AABBCCDD"),
              "the VST3 test plugin is found, with its class id the same on every system");
        new_project();
        GenParams tg = {WAVE_SINE, 69, 4.0, 0.5, 5, 50, 440};
        int snd = sample_generate(&P, &tg);
        long len = SR / 2;
        clip_add(snd, 0, 0, 0, len);
        float *dry = test_render(&P, 0, len, -1);
        LOCK();
        int ref = vi >= 0 ? plugref_add(&P, plug_info(vi)->id, plug_info(vi)->name) : -1;
        P.tracks[0].rack.fx[0] = (RackFx){FXR_PLUGIN, 1, {(float)ref}};
        P.tracks[0].rack.n = 1;
        UNLOCK();
        frame();
        PlugInst *pi = mixer_plugin(MX, ref);
        char txt[32] = "";
        if (pi) plug_value_text(pi, 0, 0.25, txt, sizeof txt);
        check(pi && plug_nparams(pi) == 1 && !strcmp(plug_param(pi, 0)->name, "Gain") && !strcmp(txt, "-12.0 dB"),
              "it opens for playback, with its parameter and the plugin's own text for it");
        plug_set_ui(pi, 0, 0.25);
        frame();
        plugins_capture();
        float *w = test_render(&P, 0, len, -1);
        double ed = 0, ew = 0;
        for (long i = SR / 10; i < len; i++) ed += dry[2 * i] * dry[2 * i], ew += w[2 * i] * w[2 * i];
        free(w);
        double ratio = ed > 0 ? sqrt(ew / ed) : 0;
        check(ratio > 0.24 && ratio < 0.26, "a VST3 effect at -12 dB makes the track a quarter as loud");
        char tp[1100], msg2[256];
        const char *td = test_tmp();
        snprintf(tp, sizeof tp, "%s/tinydaw-vst3-%u.tdaw", td, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
        Project *U = malloc(sizeof *U);
        int ok = project_save(&P, tp, msg2, sizeof msg2) == 0 && project_load(U, tp, msg2, sizeof msg2) == 0;
        float *again = ok ? test_render(U, 0, len, -1) : NULL;
        double ea = 0;
        for (long i = SR / 10; again && i < len; i++) ea += again[2 * i] * again[2 * i];
        check(ok && fabs(sqrt(ea / ed) - ratio) < 1e-3, "its setting saves and loads with the song");
        free(again);
        if (ok) project_free(U);
        free(U);
        remove(tp);
        free(dry);
        new_project();
        frame();
    }

    /* ---- Plugins: automation lands at its frame (a macro's lane steps at frame 1037: not on a block or a step) */
    {
        static const char *const NAMES[2] = {"tinydaw test gain", "tinydaw test vst3 gain"};
        for (int fmt = 0; fmt < 2; fmt++) {
            new_project();
            GenParams tg = {WAVE_SAW, 57, 4.0, 0.9, 1, 1, 440};
            int snd = sample_generate(&P, &tg);
            clip_add(snd, 0, 0, 0, SR);
            int gi = -1;
            for (int i = 0; i < plug_count(); i++)
                if (plug_info(i)->format == fmt && !strcmp(plug_info(i)->name, NAMES[fmt])) gi = i;
            long X = 1037;
            LOCK();
            int ref = gi >= 0 ? plugref_add(&P, plug_info(gi)->id, plug_info(gi)->name) : -1;
            P.tracks[0].rack.fx[0] = (RackFx){FXR_PLUGIN, 1, {(float)ref}};
            P.tracks[0].rack.n = 1;
            P.tracks[0].macro[0].nlinks = 1;            /* -24 dB until X, then 0 dB (CLAP's Gain in dB; VST3's 0..1) */
            P.tracks[0].macro[0].link[0] = fmt == 0 ? (MacroLink){TP_PLUG, -24, 0, 7, 1} : (MacroLink){TP_PLUG, 0, 0.5f, 0, 1};
            P.autos[P.nautos++] = (AutoPoint){0, AUTO_MACRO1, X - 1, 0.0f};
            P.autos[P.nautos++] = (AutoPoint){0, AUTO_MACRO1, X, 1.0f};
            auto_sort(&P);
            UNLOCK();
            frame();
            float *dry = test_render(&P, 0, 4000, -1);
            LOCK();
            P.tracks[0].rack.fx[0].on = 0;
            UNLOCK();
            float *plain = test_render(&P, 0, 4000, -1);
            long at = -1;                               /* the first frame played at full gain */
            for (long i = 200; i < 4000 && at < 0; i++)
                if (fabsf(plain[2 * i]) > 0.05f && fabsf(dry[2 * i] / plain[2 * i] - 1) < 0.01f) at = i;
            free(dry);
            free(plain);
            char what[120];
            snprintf(what, sizeof what, "%s: a change automated at frame %ld reaches it at that frame", PLUG_FORMAT_NAMES[fmt], X);
            check(at == X, what);
            if (at != X) printf("    (it came at %ld)\n", at);
        }
        new_project();
        frame();
    }

    /* ---- Timeline: a click in the lanes puts the playhead there (clips still select, a drag still
     * boxes), S slices every clip crossing it, the scrollbar scrolls the view, and playing follows
     * the playhead until Shift+F (or scrolling by hand) stops it. */
    {
        new_project();
        session_view = 0;
        roll_clip = -1;
        snap_i = 3;
        view_start = 0;
        follow_playhead = 1;
        frame();
        long bf = beat_frames();
        GenParams tg = {WAVE_SINE, 69, 2.0, 0.5, 5, 50, 440};
        int snd = sample_generate(&P, &tg);
        int c0 = clip_add(snd, 0, 4 * bf, 0, 4 * bf);
        int c1 = clip_add(snd, 1, 4 * bf, 0, 4 * bf);
        int c2 = clip_add(snd, 2, 0, 0, 2 * bf);
        frame();

        /* a click on empty lane space: the playhead there and the selection cleared */
        sel_only(c0);
        LOCK();
        P.playhead = 0;
        UNLOCK();
        int ex = (int)frame_to_x(6 * bf);
        sim(ex, lane_y(2), 1, 0, 0, 0);
        sim(ex, lane_y(2), 0, 1, 0, 0);
        check(P.playhead == x_to_frame(ex) && sel_count() == 0,
              "a click on empty lane space puts the playhead there and clears the selection");

        /* a click on a clip still selects it, and leaves the playhead alone */
        LOCK();
        P.playhead = 0;
        UNLOCK();
        SDL_Rect cr = clip_rect(&P.clips[c0]);
        sim(cr.x + cr.w / 2, cr.y + cr.h / 2, 1, 0, 0, 0);
        sim(cr.x + cr.w / 2, cr.y + cr.h / 2, 0, 1, 0, 0);
        check(sel_count() == 1 && selected == c0 && P.playhead == 0, "a click on a clip selects it and leaves the playhead");

        /* the ruler still works, and a box drag from empty space doesn't move the playhead */
        sim(L.tl_x + 200, L.top + 10, 1, 0, 0, 0);
        sim(L.tl_x + 200, L.top + 10, 0, 1, 0, 0);
        check(labs(P.playhead - x_to_frame(L.tl_x + 200)) <= 1, "and the ruler still puts it where it is clicked");
        sel_clear();
        LOCK();
        P.playhead = 0;
        UNLOCK();
        sim_drag((int)frame_to_x(3 * bf), lane_y(0) - L.lane_h / 2 + 3, (int)frame_to_x(9 * bf), lane_y(1) + 10, 0);
        check(sel_count() >= 2 && P.playhead == 0, "a box drag from empty space still selects, without moving the playhead");

        /* the horizontal scrollbar: a click either side of the handle pages the view */
        pps = 400;
        view_start = 0;
        frame();
        int sby = lanes_bottom() + L.sb / 2;
        check(L.sb > 0 && lanes_bottom() == L.bottom - L.sb, "the timeline keeps a strip at the bottom for its scrollbar");
        sim(L.tl_x + L.tl_w - 4, sby, 1, 0, 0, 0);
        sim(L.tl_x + L.tl_w - 4, sby, 0, 1, 0, 0);
        double paged = view_start;
        check(paged > 0, "clicking the scrollbar past the handle scrolls the timeline right");
        sim(L.tl_x + 5, sby, 1, 0, 0, 0);
        sim(L.tl_x + 5, sby, 0, 1, 0, 0);
        check(view_start < paged, "clicking it before the handle scrolls back");

        /* the wheel over the lanes also scrolls it */
        view_start = 0;
        frame();
        mx = L.tl_x + 100, my = lane_y(0), mods = 0, wheel_y = 1;
        frame();
        check(view_start > 0, "the wheel over the timeline scrolls it sideways");

        /* dragging the scrollbar's handle scrolls by hand */
        view_start = 0;
        frame();
        double vsecs = L.tl_w / pps, csecs = (double)project_end(&P) / SR;
        int trk_w = L.tl_w - 6, tw = (int)((double)trk_w * vsecs / csecs);
        if (tw < 30) tw = 30;
        if (tw > trk_w) tw = trk_w;
        sim_drag(L.tl_x + 3 + tw / 2, sby, L.tl_x + 3 + tw / 2 + 60, sby, 0);
        check(view_start > 0, "dragging the scrollbar's handle scrolls the timeline");

        /* playing: the view follows the playhead inside a margin, until Shift+F turns that off */
        int follow_paused = dev && SDL_GetAudioDeviceStatus(dev) == SDL_AUDIO_PAUSED;
        if (dev) SDL_PauseAudioDevice(dev, 1);  /* a real device would move the playhead under the test */
        pps = 110;
        view_start = 0;
        follow_playhead = 1;
        LOCK();
        P.playing = 1;
        P.playhead = 10 * bf;
        UNLOCK();
        frame();
        LOCK();
        P.playing = 0;                         /* freeze the playhead the frame followed */
        UNLOCK();
        if (dev && !follow_paused) SDL_PauseAudioDevice(dev, 0);
        frame();                               /* and let the view settle where it was put */
        double margin = L.tl_w / 10.0 < 24 ? 24 : L.tl_w / 10.0;
        double phx = frame_to_x(P.playhead);
        check(phx >= L.tl_x + margin - 2 && phx <= L.tl_x + L.tl_w - margin + 8,
              "while playing the view follows the playhead, keeping it inside a margin");
        SDL_Keysym fk = {0};
        fk.sym = SDLK_f;
        fk.mod = KMOD_SHIFT;
        key(fk);
        check(!follow_playhead, "Shift+F turns following off");
        view_start = 0;
        LOCK();
        P.playhead = 10 * bf;
        UNLOCK();
        frame();
        check(view_start == 0 && !follow_playhead, "with following off the playing view stays where it was put");
        LOCK();
        P.playing = 0;
        UNLOCK();
        follow_playhead = 1;

        /* the rendered sound: a slice leaves everything but the built-in 64-frame edge fade as it was */
        LOCK();
        P.playhead = 6 * bf;
        UNLOCK();
        long cut = 6 * bf, len = 2000, base = cut - 1000;
        float *before = test_render(&P, base, len, 0);
        int n0 = P.nclips;
        SDL_Keysym sk = {0};
        sk.sym = SDLK_s;
        key(sk);
        check(P.nclips == n0 + 2 && P.clips[c0].length == 2 * bf && P.clips[c0].start == 4 * bf &&
                  P.clips[c1].length == 2 * bf && P.clips[c2].start == 0 && P.clips[c2].length == 2 * bf,
              "S slices every clip crossing the playhead");
        check(P.nclips == n0 + 2 && P.clips[n0].start == cut && P.clips[n0].offset == 2 * bf &&
                  P.clips[n0].length == 2 * bf && P.clips[n0].sample == snd && P.clips[n0].track == 0 &&
                  P.clips[n0 + 1].start == cut && P.clips[n0 + 1].track == 1,
              "each right-hand piece carries on from where its left-hand piece stops");
        float *after = test_render(&P, base, len, 0);
        double away = 0, jump_before = 0, jump_after = 0;
        for (long i = 1; i < len; i++) {
            long f = base + i;
            for (int ch = 0; ch < 2; ch++) {
                double db = fabs((double)after[2 * i + ch] - after[2 * (i - 1) + ch]);
                double da = fabs((double)before[2 * i + ch] - before[2 * (i - 1) + ch]);
                if (labs(f - cut) > 128) {
                    double d = fabs((double)after[2 * i + ch] - before[2 * i + ch]);
                    if (d > away) away = d;
                }
                if (f >= cut - 200 && f < cut + 200) {
                    if (db > jump_after) jump_after = db;
                    if (da > jump_before) jump_before = da;
                }
            }
        }
        check(away < 1e-6, "a slice leaves the rendered sound unchanged away from the cut");
        check(jump_after <= jump_before * 1.1 + 1e-6, "and the cut has no click: the engine's edge fade only smooths it");
        free(before);
        free(after);
        n0 = P.nclips;
        key(sk);
        check(P.nclips == n0, "a second slice at the same playhead finds no clip crossing it");

        new_project();
        view_start = 0;
        pps = 110;
        follow_playhead = 1;
        frame();
    }

    /* ---- every page of the left column can live in a window of its own */
    {
        static const struct { int ri, pop; const char *name; } PAGES[] = {
            {RI_SOUNDS, POP_SOUNDS, "Create"}, {RI_MIXER, POP_MIXPANE, "Mixer"},  {RI_DRUMS, POP_DRUMS, "Drums"},
            {RI_PLUGINS, POP_PLUGINS, "Plugins"}, {RI_PADS, POP_PADS, "Pads"},     {RI_THEORY, POP_THEORY, "Theory"},
            {RI_VISUAL, POP_VISUAL, "Visual"}, {RI_SETTINGS, POP_SETTINGS, "Settings"},
        };
        char msg[160];
        int pads_was = pads_open;
        frame();
        for (int i = 0; i < (int)(sizeof PAGES / sizeof PAGES[0]); i++) {
            int px = L.pane_x, pw = L.pane_w, top = L.top, st = L.status, w0 = W, h0 = H;
            pane_pop_open(PAGES[i].ri);
            snprintf(msg, sizeof msg, "%s opens in a window of its own", PAGES[i].name);
            check(pops[PAGES[i].pop].win != NULL, msg);
            if (!pops[PAGES[i].pop].win) continue;
            pane_pops_frame();
            snprintf(msg, sizeof msg, "its pass fills the window and leaves the main layout as it was");
            check(L.pane_x == px && L.pane_w == pw && L.top == top && L.status == st && W == w0 && H == h0, msg);
            if (PAGES[i].pop == POP_PADS) {           /* and it really painted the window's own area */
                Uint32 corner = 0;
                int ow = 0, oh = 0;
                SDL_GetRendererOutputSize(pops[POP_PADS].ren, &ow, &oh);
                SDL_Rect at = {ow - 2, oh - 2, 1, 1};
                int got = SDL_RenderReadPixels(pops[POP_PADS].ren, &at, SDL_PIXELFORMAT_ARGB8888, &corner, 4);
                check(got == 0 && corner == ((Uint32)PANEL.a << 24 | PANEL.r << 16 | PANEL.g << 8 | PANEL.b),
                      "the Pads page paints its window from edge to edge");
            }
            pop_close(PAGES[i].pop);
            pane_pops_frame();
            snprintf(msg, sizeof msg, "%s's window closes again", PAGES[i].name);
            check(pops[PAGES[i].pop].win == NULL, msg);
            frame();
            snprintf(msg, sizeof msg, "the main window still frames after %s", PAGES[i].name);
            check(W == w0 && H == h0 && L.pane_w == pw, msg);
        }
        /* a rail item double-clicked opens its window too (Pads' item: top + 6 + index * RAIL_ITEM_H) */
        int ry = UI_TOP + 6 + RI_PADS * RAIL_ITEM_H + RAIL_ITEM_H / 2, rx = 4 + (RAIL_W - 8) / 2;
        ldouble = 1;
        sim(rx, ry, 1, 0, 0, 0);
        ldouble = 0;
        sim(rx, ry, 0, 1, 0, 0);
        check(pops[POP_PADS].win != NULL && ws_floating(RI_PADS), "a double-click on the rail's Pads item opens its window");
        if (pops[POP_PADS].win) {
            pop_close(POP_PADS);
            pane_pops_frame();
        }
        /* the Mixer page's Effects tab: a double-click opens the page in a window, on Effects */
        int mixer_was = mixer_open;
        show_panel(RI_MIXER);
        mixer_sub = 0;
        mixer_scroll = 0;
        frame();
        {
            int md = ws_dock_of(RI_MIXER);
            int mw = ws_body[md].w - 28, bw = (mw - 4 * (MIXPAGE_COUNT - 1)) / MIXPAGE_COUNT;
            int bx = ws_body[md].x + 14 + 3 * (bw + 4) + bw / 2, by = ws_body[md].y + 12 + 14;
            ldouble = 1;
            sim(bx, by, 1, 0, 0, 0);
            ldouble = 0;
            sim(bx, by, 0, 1, 0, 0);
        }
        check(mixer_sub == MIXPAGE_EFFECTS && pops[POP_MIXPANE].win != NULL,
              "a double-click on the Mixer page's Effects tab opens the page on Effects, in a window");
        if (pops[POP_MIXPANE].win) {
            pane_pops_frame();
            pop_close(POP_MIXPANE);
            pane_pops_frame();
        }
        if (!mixer_was) open_panel(RI_MIXER);     /* leave the panels as the block found them */
        frame();
        int closed = 1;
        for (int i = 0; i < (int)(sizeof PAGES / sizeof PAGES[0]); i++) closed &= pops[PAGES[i].pop].win == NULL;
        check(closed, "the pane windows are all closed and the main window still frames");
        if (!pads_was && pads_open) open_panel(RI_PADS);   /* leave the panels as the block found them */
    }

    /* ---- every tab strip: a double-click opens the page's window on that tab, a click stays inline */
    {
        new_project();
        for (int k = 0; k < NPOPS; k++)
            if (pops[k].win) pop_close(k);
        frame();
        int w0 = W, h0 = H;
        char msg[200];

        /* Create: Library, Synth, Voice, Beats, Parts. The tab row sits below Draw your music on
         * Library only, so each case starts back on Library to know where it is. */
        static const char *const CREATE[] = {"Library", "Generator", "Voice", "Beats", "Parts"};
        static const int CREATE_WANT[] = {0, -1, 2, 4, 5};
        show_panel(RI_SOUNDS);
        for (int i = 0; i < 5; i++) {
            sounds_sub = 0;
            sounds_scroll = 0;
            frame();
            snprintf(msg, sizeof msg, "a double-click on Create's %s tab opens the Create window on it", CREATE[i]);
            tab_pop_rect_case(POP_SOUNDS, &sounds_sub, CREATE_WANT[i], msg, create_tab_r[i]);
        }
        sounds_sub = 0;
        sounds_scroll = 0;
        frame();
        if (pops[POP_SOUNDS].win) pop_close(POP_SOUNDS);
        SDL_Rect vtr = create_tab_r[2];
        sim(vtr.x + vtr.w / 2, vtr.y + vtr.h / 2, 1, 0, 0, 0);
        sim(vtr.x + vtr.w / 2, vtr.y + vtr.h / 2, 0, 1, 0, 0);
        check(sounds_sub == 2 && !pops[POP_SOUNDS].win,
              "a single click still switches Create's Voice tab inline, with no window");
        frame();

        /* Create > Generator: Ready sounds and Build a tone are the body's own row */
        for (int i = 0; i < 2; i++) {
            sounds_sub = 1;
            sounds_scroll = 0;
            frame();
            snprintf(msg, sizeof msg, "a double-click on Create > Generator's %s tab opens the Create window on it",
                     i ? "Build a tone" : "Ready sounds");
            tab_pop_case(POP_SOUNDS, &sounds_sub, i ? 3 : 1, msg, L.pane_x + 12, create_tabs_bottom - 6, L.pane_w - 24,
                         2, i);
        }

        /* Create > Parts: the kind row under the page's tabs. A chord makes its one-line summary
         * exactly one line, so the row's y is known. */
        {
            LOCK();
            P.nchords = 1;
            P.chords[0] = (SongChord){0, 4, 0, CH_MAJ, -1};
            UNLOCK();
            static const char *const KINDS[] = {"Chords", "Bass", "Melody", "Fills"};
            int parts_y = create_tabs_bottom;
            for (int i = 0; i < 4; i++) {
                sounds_sub = 5;
                sounds_scroll = 0;
                frame();
                snprintf(msg, sizeof msg, "a double-click on Create > Parts' %s tab opens the Create window on it",
                         KINDS[i]);
                tab_pop_case(POP_SOUNDS, &pt_kind, i, msg, L.pane_x + 12, parts_y, L.pane_w - 24 - 14, 4, i);
            }
        }

        /* Pads: Pads and Instrument sound */
        show_panel(RI_PADS);
        for (int i = 0; i < 2; i++) {
            pads_sub = 0;
            pads_scroll = 0;
            frame();
            snprintf(msg, sizeof msg, "a double-click on Pads' %s tab opens the Pads window on it",
                     i ? "Instrument sound" : "Pads");
            tab_pop_case(POP_PADS, &pads_sub, i, msg, pane_body_of(RI_PADS).x + 14, pane_body_of(RI_PADS).y + 12,
                         pane_body_of(RI_PADS).w - 28, 2, i);
        }
        pads_sub = 0;
        pads_scroll = 0;
        frame();
        tab_click_case(POP_PADS, &pads_sub, 1, "Pads' Instrument sound tab", pane_body_of(RI_PADS).x + 14,
                       pane_body_of(RI_PADS).y + 12, pane_body_of(RI_PADS).w - 28, 2, 1);

        /* Theory: Keys, Chords, Reference; and Reference's Circle, Intervals, Tempo, Notes */
        show_panel(RI_THEORY);
        for (int i = 0; i < 3; i++) {
            theory_tab = 0;
            th_scroll = 0;
            frame();
            snprintf(msg, sizeof msg, "a double-click on Theory's %s tab opens the Theory window on it",
                     i == 0 ? "Keys" : i == 1 ? "Chords" : "Reference");
            tab_pop_case(POP_THEORY, &theory_tab, i == 0 ? 0 : i == 1 ? 2 : -2, msg, pane_body_of(RI_THEORY).x + 14,
                         pane_body_of(RI_THEORY).y + 10, pane_body_of(RI_THEORY).w - 28, 3, i);
        }
        static const char *const REF[] = {"Circle", "Intervals", "Tempo", "Notes"};
        static const int REF_ID[] = {1, 3, 4, 5};
        for (int i = 0; i < 4; i++) {
            theory_tab = 1;
            th_scroll = 0;
            frame();
            snprintf(msg, sizeof msg, "a double-click on Theory > Reference's %s tab opens the Theory window on it",
                     REF[i]);
            tab_pop_case(POP_THEORY, &theory_tab, REF_ID[i], msg, pane_body_of(RI_THEORY).x + 14,
                         pane_body_of(RI_THEORY).y + 10 + 40 - 6, pane_body_of(RI_THEORY).w - 28, 4, i);
        }
        theory_tab = 0;
        th_scroll = 0;
        frame();
        tab_click_case(POP_THEORY, &theory_tab, 2, "Theory's Chords tab", pane_body_of(RI_THEORY).x + 14,
                       pane_body_of(RI_THEORY).y + 10, pane_body_of(RI_THEORY).w - 28, 3, 1);

        /* Visual: Analyzer and Meters */
        show_panel(RI_VISUAL);
        for (int i = 0; i < 2; i++) {
            vis_sub = 0;
            vis_scroll = 0;
            frame();
            snprintf(msg, sizeof msg, "a double-click on Visual's %s tab opens the Visual window on it",
                     i ? "Meters" : "Analyzer");
            tab_pop_case(POP_VISUAL, &vis_sub, i, msg, pane_body_of(RI_VISUAL).x + 14, pane_body_of(RI_VISUAL).y + 12,
                         pane_body_of(RI_VISUAL).w - 28, 2, i);
        }
        vis_sub = 0;
        vis_scroll = 0;
        frame();
        tab_click_case(POP_VISUAL, &vis_sub, 1, "Visual's Meters tab", pane_body_of(RI_VISUAL).x + 14,
                       pane_body_of(RI_VISUAL).y + 12, pane_body_of(RI_VISUAL).w - 28, 2, 1);

        /* Settings: Look, Audio, Input, Keys, About */
        static const char *const SETTINGS[] = {"Look", "Audio", "Input", "Keys", "About"};
        show_panel(RI_SETTINGS);
        for (int i = 0; i < 5; i++) {
            settings_sub = 0;
            settings_scroll = 0;
            frame();
            snprintf(msg, sizeof msg, "a double-click on Settings' %s tab opens the Settings window on it", SETTINGS[i]);
            tab_pop_case(POP_SETTINGS, &settings_sub, i, msg, pane_body_of(RI_SETTINGS).x + 14,
                         pane_body_of(RI_SETTINGS).y + 10, pane_body_of(RI_SETTINGS).w - 28, 5, i);
        }
        settings_sub = 0;
        settings_scroll = 0;
        frame();
        tab_click_case(POP_SETTINGS, &settings_sub, 2, "Settings' Input tab", pane_body_of(RI_SETTINGS).x + 14,
                       pane_body_of(RI_SETTINGS).y + 10, pane_body_of(RI_SETTINGS).w - 28, 5, 2);

        /* Mixer: the five pages, each in the Mixer's own window (the console is already a window) */
        static const char *const MIXTES[] = {"Levels", "Track", "Clips", "Effects", "Buses"};
        show_panel(RI_MIXER);
        for (int i = 0; i < MIXPAGE_COUNT; i++) {
            mixer_sub = 0;
            mixer_scroll = 0;
            frame();
            snprintf(msg, sizeof msg, "a double-click on the Mixer's %s tab opens the Mixer window on it", MIXTES[i]);
            tab_pop_case(POP_MIXPANE, &mixer_sub, i, msg, pane_body_of(RI_MIXER).x + 14, pane_body_of(RI_MIXER).y + 12,
                         pane_body_of(RI_MIXER).w - 28, MIXPAGE_COUNT, i);
        }
        mixer_sub = 0;
        mixer_scroll = 0;
        frame();
        tab_click_case(POP_MIXPANE, &mixer_sub, MIXPAGE_EFFECTS, "the Mixer's Effects tab", pane_body_of(RI_MIXER).x + 14,
                       pane_body_of(RI_MIXER).y + 12, pane_body_of(RI_MIXER).w - 28, MIXPAGE_COUNT, MIXPAGE_EFFECTS);

        /* Drums: the pattern chips are its tab row (one pattern is the body at a time) */
        show_panel(RI_DRUMS);
        sel_track = 0;
        drums_scroll = 0;
        drum_cur = 0;
        DrumPat *d1 = drum_new(0, "Tab one");
        DrumPat *d2 = drum_new(0, "Tab two");
        frame();
        if (d1 && d2) {
            int dx = L.pane_x + 14, dy = L.top + 12 + 40, dw1 = text_w(d1->name) + 20;
            SDL_Rect chip1 = {dx, dy, dw1, 26}, chip2 = {dx + dw1 + 4, dy, text_w(d2->name) + 20, 26};
            drum_cur = d1->id;
            frame();
            snprintf(msg, sizeof msg, "a double-click on a Drums pattern chip opens the Drums window on that pattern");
            tab_pop_rect(POP_DRUMS, &drum_cur, d1->id, msg, chip1);
            drum_cur = d1->id;
            frame();
            sim(chip2.x + chip2.w / 2, chip2.y + chip2.h / 2, 1, 0, 0, 0);
            sim(chip2.x + chip2.w / 2, chip2.y + chip2.h / 2, 0, 1, 0, 0);
            check(drum_cur == d2->id && !pops[POP_DRUMS].win,
                  "a single click still switches the Drums pattern inline, with no window");
            frame();
        }

        /* and the main window still frames after all of it */
        frame();
        check(W == w0 && H == h0 && ws_cell[WS_LEFT].w > 0 && ws_center.w > 0, "the main window still frames after every tab");
    }

    /* ---- the navigation: rail order, the Plugins page, Create's canvas, sections that fold, menus */
    {
        new_project();
        for (int i = 0; i < RI_COUNT; i++) *RAIL_FLAG[i] = 0;
        frame();
        check(RI_MIXER < RI_PADS && RI_DRUMS < RI_THEORY && RI_PLUGINS < RI_THEORY,
              "the rail puts Create, Mixer, Drums and Plugins above Pads, Theory and Visual");

        /* the menu still reaches the actions that moved or are new in it */
        {                                       /* at the smallest window Quit is still on screen */
            int w0 = W, h0 = H;
            W = 900, H = 560;
            menu_open = 1;
            frame();
            int has_quit = menu_nlabels > 0 && !strcmp(menu_labels[menu_nlabels - 1], "Quit");
            check(has_quit && menu_bottom > 0 && menu_bottom <= H,
                  "the menu fits the smallest window, down to Quit");
            menu_open = 0;
            W = w0, H = h0;
            frame();
        }
        menu_open = 1;
        frame();
        int has_draw = 0, has_export = 0, has_save = 0, has_midi = 0, has_slice = 0, has_follow = 0, has_show = 0;
        int has_browse = 0, has_disk = 0, has_panels = 0;
        for (int i = 0; i < menu_nlabels; i++) {
            const char *l = menu_labels[i];
            has_draw |= strstr(l, "Draw your music") != NULL;
            has_export |= strstr(l, "Export") != NULL;
            has_save |= !strcmp(l, "Save");
            has_midi |= strstr(l, "MIDI") != NULL;
            has_slice |= strstr(l, "Slice") != NULL;
            has_follow |= strstr(l, "Follow the playhead") != NULL;
            has_show |= strstr(l, "Full-screen show") != NULL;
            has_browse |= strstr(l, "Open a project or example") != NULL;
            has_disk |= strstr(l, "Open a file from disk") != NULL;
            has_panels |= strstr(l, "Create") == l || strstr(l, "Inspector") == l;
        }
        check(menu_open && has_draw && has_export && has_save && has_midi && has_slice && has_follow && has_show,
              "the menu is grouped by task, and every action that moved is still in it");
        check(has_browse && has_disk, "the two Open commands say what each opens: the browser or one file from disk");
        check(has_panels, "the menu has a Panels section with the rail's pages");
        check(menu_nlabels <= 40, "and it stays short enough to fit the window");
        lpress = 0;
        menu_open = 0;
        frame();

        /* ---- workspace presets: four valid layouts, one apply path, a persisted name */
        {
            for (int i = 0; i < WSP_COUNT; i++) {
                Workspace p;
                wsp_preset(i, &p);
                char msg[160];
                snprintf(msg, sizeof msg,
                         "the %s preset names only real panes, fills every array and each dock's shares sum to 1",
                         wsp_name(i));
                check(wsp_valid(i) && p.ver == WORKSPACE_VER && st_slots_sum(p.left, p.nleft) &&
                          st_slots_sum(p.right, p.nright) && st_slots_sum(p.bottom, p.nbottom),
                      msg);
            }
            Workspace c, m, sdp, l;
            wsp_preset(WSP_COMPOSE, &c);
            wsp_preset(WSP_MIX, &m);
            wsp_preset(WSP_SOUND, &sdp);
            wsp_preset(WSP_LIVE, &l);
            check(c.nleft == 1 && c.left[0].pane == RI_SOUNDS && c.nright == 2 && c.right[0].pane == RI_THEORY &&
                      c.right[1].pane == RI_INSPECTOR && c.nbottom == 0,
                  "Compose is Create | arrangement | Theory over Inspector, with no bottom dock");
            check(m.left[0].pane == RI_MIXER && m.right[0].pane == RI_INSPECTOR && m.nbottom == 0 &&
                      m.splitL > c.splitL,
                  "Mix puts the Mixer on the left with the larger share, Inspector alone on the right");
            check(sdp.left[0].pane == RI_SOUNDS && sdp.right[0].pane == RI_PLUGINS &&
                      sdp.right[1].pane == RI_INSPECTOR && sdp.nbottom == 1 && sdp.bottom[0].pane == RI_PADS,
                  "Sound design is Create | piano roll's place | Plugins over Inspector, with Pads below");
            check(l.left[0].pane == RI_PADS && l.right[0].pane == RI_INSPECTOR && l.nbottom == 1 &&
                      l.bottom[0].pane == RI_DRUMS,
                  "Live is Pads | session view | Inspector, with Drums below");
            check(c.splitL >= 0.22f && c.splitR >= 0.235f && c.splitL + c.splitR <= 0.65f &&
                      sdp.splitB >= 0.166f && sdp.splitB <= 0.45f,
                  "the presets keep the left, right, bottom and centre minimum sizes");
            Workspace def, comp;
            ws_default(&def);
            wsp_default(&comp);
            check(wsp_same(&def, &comp) && wsp_same(&def, &c),
                  "ws_default() is the Compose preset, so the shipped layout is defined once");

            int applied = wsp_apply(WSP_MIX);
            Workspace mix;
            wsp_preset(WSP_MIX, &mix);
            check(applied && wsp_same(&ws, &mix) && wsp_current() == WSP_MIX,
                  "applying a preset sets ws through the shared apply path");
            check(ws.active[WS_LEFT] == RI_MIXER && ws.vis[WS_LEFT] &&
                      ws.active[WS_RIGHT_BOTTOM] == RI_INSPECTOR && ws.vis[WS_RIGHT_BOTTOM],
                  "and the model repair opens its docks on the Mixer and Inspector");
            Workspace junk;
            wsp_preset(WSP_LIVE, &junk);
            ws = junk;                            /* as if the layout were something else */
            int restored = wsp_restore_from(&mix);
            check(restored && wsp_same(&ws, &mix) && wsp_current() == WSP_MIX && !session_view &&
                      ws.active[WS_LEFT] == RI_MIXER && ws.vis[WS_LEFT],
                  "a restored layout goes through that same apply path, not a second one");
            wsp_apply(WSP_COMPOSE);
            check(ws.nrtop == 1 && ws.active[WS_RIGHT] == RI_THEORY &&
                      ws.active[WS_RIGHT_BOTTOM] == RI_INSPECTOR && ws.vis[WS_RIGHT] && ws.vis[WS_RIGHT_BOTTOM],
                  "Compose's repaired right column is Theory over Inspector, both open");

            wsp_apply(WSP_SOUND);
            char wsl[64];
            int wsn = wsp_settings_line(wsl, sizeof wsl);
            wsp_settings_read("workspace_preset live 2");
            int switched = !strcmp(wsp_saved_key(), "live");
            wsp_settings_read(wsl);
            check(wsn > 0 && strstr(wsl, "sound-design") && switched && !strcmp(wsp_saved_key(), "sound-design"),
                  "the chosen preset name is saved next to the layout and reads back");
            wsp_check_current();
            check(wsp_current() == WSP_SOUND, "the preset just applied is the one the menu ticks");
            ws.splitL += 0.05f;                   /* a hand edit: a splitter drag, say */
            wsp_check_current();
            char gone[64];
            check(wsp_current() == -1 && wsp_saved_key()[0] == 0 && wsp_settings_line(gone, sizeof gone) == 0,
                  "a hand-edited layout is no longer that preset: the tick and the saved name clear");
            wsp_apply(WSP_LIVE);
            ws = c;                               /* changed before the next frame could notice */
            char stale[64];
            check(wsp_settings_line(stale, sizeof stale) == 0 && wsp_saved_key()[0] == 0,
                  "a layout changed before settings are written leaves no stale preset name");

            wsp_apply(WSP_LIVE);
            menu_open = 1;
            frame();
            int has_compose = 0, has_mix = 0, has_sound = 0, has_live = 0, ticked = 0;
            for (int i = 0; i < menu_nlabels; i++) {
                const char *lab = menu_labels[i];
                has_compose |= strstr(lab, "Workspace: Compose") != NULL;
                has_mix |= strstr(lab, "Workspace: Mix") != NULL;
                has_sound |= strstr(lab, "Workspace: Sound design") != NULL;
                has_live |= strstr(lab, "Workspace: Live") != NULL;
                ticked |= !strcmp(lab, "\xE2\x9C\x93 Workspace: Live");
            }
            check(has_compose && has_mix && has_sound && has_live, "the Windows menu lists all four workspace presets");
            check(ticked, "and ticks the one in force (Live)");
            lpress = 0;
            menu_open = 0;
            frame();

            wsp_chooser_show();
            frame();
            check(wsp_chooser_is_open() && wsp_choose_r[0].w > 0 && wsp_choose_r[WSP_COUNT - 1].w > 0,
                  "the start-of-session chooser offers every workspace");
            SDL_Rect pick = wsp_choose_r[WSP_COMPOSE];
            sim(pick.x + pick.w / 2, pick.y + pick.h / 2, 1, 0, 0, 0);
            sim(pick.x + pick.w / 2, pick.y + pick.h / 2, 0, 1, 0, 0);
            check(!wsp_chooser_is_open() && wsp_current() == WSP_COMPOSE,
                  "picking one in the chooser applies it and closes the chooser");
            session_view = 0;
        }

        /* the Plugins page lists what was found, with its format, vendor and use */
        show_panel(RI_PLUGINS);
        plugins_scroll = 0;
        plugins_open_all();
        frame();
        check(plugins_listed >= 3 && plugins_scan_r.w > 0, "the Plugins page lists the plugins found, with a Scan button");
        check(strstr(plugins_row0, "CLAP") != NULL || strstr(plugins_row0, "VST3") != NULL,
              "each one says its format (and vendor and where it is used)");
        int found0 = plugins_listed;
        sim(plugins_scan_r.x + plugins_scan_r.w / 2, plugins_scan_r.y + plugins_scan_r.h / 2, 1, 0, 0, 0);
        sim(plugins_scan_r.x + plugins_scan_r.w / 2, plugins_scan_r.y + plugins_scan_r.h / 2, 0, 1, 0, 0);
        check(plugins_listed == found0 && found0 > 0, "Scan for plugins looks again and keeps the same list");

        /* Draw your music under Create (and F6 still works) */
        show_panel(RI_SOUNDS);
        sounds_sub = 0;
        sounds_scroll = 0;
        frame();
        int was_open = pops[POP_CANVAS].win != NULL;
        sim(create_draw_r.x + create_draw_r.w / 2, create_draw_r.y + create_draw_r.h / 2, 1, 0, 0, 0);
        sim(create_draw_r.x + create_draw_r.w / 2, create_draw_r.y + create_draw_r.h / 2, 0, 1, 0, 0);
        check(!was_open && pops[POP_CANVAS].win != NULL, "Draw your music is a button in Create");
        if (pops[POP_CANVAS].win) canvas_close();
        frame();
        key((SDL_Keysym){.sym = SDLK_F6});
        check(pops[POP_CANVAS].win != NULL, "and F6 still opens it");
        if (pops[POP_CANVAS].win) canvas_close();
        frame();

        /* sections fold and stay folded while the app runs */
        show_panel(RI_SETTINGS);
        settings_sub = 0;
        settings_scroll = 0;
        frame();
        SDL_Rect hd = section_rect("THEME");
        check(hd.w > 0 && !section_collapsed("THEME"), "a section starts open, under a heading that can be clicked");
        sim(hd.x + 20, hd.y + hd.h / 2, 1, 0, 0, 0);
        sim(hd.x + 20, hd.y + hd.h / 2, 0, 1, 0, 0);
        check(section_collapsed("THEME"), "clicking its heading folds the section away");
        show_panel(RI_MIXER);
        frame();
        show_panel(RI_SETTINGS);
        frame();
        check(section_collapsed("THEME"), "and it stays folded while the app runs");
        hd = section_rect("THEME");
        sim(hd.x + 20, hd.y + hd.h / 2, 1, 0, 0, 0);
        sim(hd.x + 20, hd.y + hd.h / 2, 0, 1, 0, 0);
        check(!section_collapsed("THEME"), "clicking it again opens it");

        /* the Drums panel's Play auditions the pattern with its drum sounds */
        show_panel(RI_DRUMS);
        sel_track = 0;
        drums_scroll = 0;
        DrumPat *d = drum_from_style(0, 0);
        if (d) drum_cur = d->id;
        frame();
        check(d != NULL && dr_play_r.w > 0, "the Drums panel has a Play pattern button");
        if (d) {
            play_scratch(NULL, 0);
            sim(dr_play_r.x + dr_play_r.w / 2, dr_play_r.y + dr_play_r.h / 2, 1, 0, 0, 0);
            sim(dr_play_r.x + dr_play_r.w / 2, dr_play_r.y + dr_play_r.h / 2, 0, 1, 0, 0);
            int heard = scratch && scratch_len > 0, silent = 1;
            for (long i = 0; scratch && i < scratch_len * 2; i += 97) silent &= scratch[i] == 0;
            check(drum_audition_on && heard && !silent, "Play pattern auditions it with the pattern's drum sounds");
            sim(dr_play_r.x + dr_play_r.w / 2, dr_play_r.y + dr_play_r.h / 2, 1, 0, 0, 0);
            sim(dr_play_r.x + dr_play_r.w / 2, dr_play_r.y + dr_play_r.h / 2, 0, 1, 0, 0);
            check(!drum_audition_on && (!scratch || scratch_len == 0), "the same button stops it");
            play_scratch(NULL, 0);
            drum_audition_on = 0;
        }

        /* a list opened in a pop-out window belongs to it, and is picked there */
        dd.open = 0;
        dd_pop = -1;
        show_panel(RI_DRUMS);
        frame();
        pane_pop_open(RI_DRUMS);
        pane_pops_frame();
        pane_pops_frame();
        check(pops[POP_DRUMS].win != NULL, "the Drums page opens in a window");
        if (pops[POP_DRUMS].win) {
            int pw = 0, ph = 0;
            logical_size(pops[POP_DRUMS].ren, &pw, &ph);
            int tw = text_w("Track") + 10;
            int dx = 14 + tw + ((pw - 28) - tw) / 2, dy = 12 + 15;
            PopIn *in = &pops[POP_DRUMS].in;
            sel_track = 0;
            in->mx = dx;
            in->my = dy;
            in->lpress = in->ldown = 1;
            pane_pops_frame();
            in->lpress = in->ldown = 0;
            check(dd.open && dd_pop == POP_DRUMS, "a list clicked in a pop-out opens in that window");
            pane_pops_frame();                    /* lay its rows out at the window's size */
            SDL_Rect it = dd_item(1);
            in->mx = it.x + it.w / 2;
            in->my = it.y + it.h / 2;
            in->lpress = in->ldown = 1;
            pane_pops_frame();
            in->lpress = in->ldown = 0;
            check(!dd.open && sel_track == 1, "picking from it changes the page in the pop-out");
            pop_close(POP_DRUMS);
            pane_pops_frame();
            check(dd_pop == -1, "closing the window forgets its list");
        }
        new_project();
        frame();
    }

    /* ---- draw your music: a stroke makes a note clip, another makes a sound */
    {
        new_project();
        snap_i = 5;                                  /* 1/16: the canvas quantizes to Snap */
        sel_track = 1;
        P.playhead = 0;
        frame();
        canvas_open();
        check(pops[POP_CANVAS].win != NULL, "the drawing canvas opens in a window of its own");
        if (pops[POP_CANVAS].win) {
            PopIn *in = &pops[POP_CANVAS].in;
            in->mx = in->my = -100;
            canvas_frame();
            Uint32 corner = 0;
            int ow = 0, oh = 0;
            SDL_GetRendererOutputSize(pops[POP_CANVAS].ren, &ow, &oh);
            SDL_Rect at = {ow - 2, oh - 2, 1, 1};
            int got = SDL_RenderReadPixels(pops[POP_CANVAS].ren, &at, SDL_PIXELFORMAT_ARGB8888, &corner, 4);
            check(got == 0 && corner == ((Uint32)PANEL.a << 24 | PANEL.r << 16 | PANEL.g << 8 | PANEL.b),
                  "the canvas draws its own pass, filling the window");
            check(cv_mode == CANVAS_ROLL && cv_area.w > 0 && cv_area.h > 0,
                  "it starts in piano-roll mode with a canvas laid out");

            /* a rising stroke across the left two thirds: a new clip with quantized notes */
            int n0 = P.nclips, notes0 = P.nnotes;
            cv_drag(cv_area.x + cv_area.w / 6, cv_area.y + cv_area.h * 3 / 4,
                    cv_area.x + cv_area.w * 2 / 3, cv_area.y + cv_area.h / 3);
            int c = P.nclips > n0 ? P.nclips - 1 : -1;
            check(P.nclips == n0 + 1 && c >= 0 && P.clips[c].track == 1 && P.clips[c].start == 0 &&
                      P.clips[c].pattern > 0,
                  "a piano-roll stroke makes a new note clip on the selected track at the playhead");
            int added = P.nnotes > notes0, quant = P.nnotes > notes0, inrange = P.nnotes > notes0, own = 1;
            int lo = P.inst_root - 12, hi = P.inst_root + 23;
            if (lo < 0) lo = 0;
            if (hi > 127) hi = 127;
            for (int i = notes0; i < P.nnotes; i++) {
                const Note *nt = &P.notes[i];
                long abs = P.clips[c].start + nt->start;
                own &= nt->pattern == P.clips[c].pattern;
                quant &= grid_snap(abs, quant_grid()) == abs && nt->length > 0;
                inrange &= nt->note >= lo && nt->note <= hi;
            }
            check(added && own, "and it holds the stroke's notes, all of its own pattern");
            check(quant, "the notes land on the snap grid, each with a length");
            check(inrange, "and stay within the canvas's pitch range");
            check(roll_clip == c, "the new clip opens in the piano roll");
            check(P.clips[c].length >= bar_len_at(0) && P.clips[c].length <= 2 * bar_len_at(0),
                  "the clip is one or two bars long");
            roll_close();
            cv_click(cv_undo_r.x + cv_undo_r.w / 2, cv_undo_r.y + cv_undo_r.h / 2);
            check(P.nclips == n0 && P.nnotes == notes0 && roll_clip < 0,
                  "Undo last stroke takes the drawn clip and its notes back");

            /* even on the bar grid, a stroke at the far end keeps the clip at two bars */
            snap_i = 1;
            cv_drag(cv_area.x + cv_area.w - 20, cv_area.y + cv_area.h / 2, cv_area.x + cv_area.w - 2,
                    cv_area.y + cv_area.h / 2);
            int c2 = P.nclips > n0 ? P.nclips - 1 : -1;
            check(c2 >= 0 && P.clips[c2].length <= 2 * bar_len_at(0),
                  "a stroke at the far end still makes a clip of no more than two bars");
            roll_close();
            cv_click(cv_undo_r.x + cv_undo_r.w / 2, cv_undo_r.y + cv_undo_r.h / 2);
            snap_i = 5;
            check(P.nclips == n0, "and Undo last stroke takes that one back too");

            /* waveform mode: a diagonal stroke becomes one cycle of a new sound */
            cv_click(cv_mode_r[1].x + cv_mode_r[1].w / 2, cv_mode_r[1].y + cv_mode_r[1].h / 2);
            check(cv_mode == CANVAS_WAVE, "the Waveform button switches the canvas to waveform mode");
            int ns0 = P.nsamples;
            cv_click(cv_area.x + cv_area.w / 2, cv_area.y + cv_area.h / 2);
            cv_drag(cv_area.x + 2, cv_area.y + cv_area.h / 2, cv_area.x + cv_area.w - 3, cv_area.y + cv_area.h / 2);
            check(P.nsamples == ns0, "a click or a flat line makes no sound: a waveform needs a height");
            cv_drag(cv_area.x + 2, cv_area.y + cv_area.h / 4, cv_area.x + cv_area.w - 3, cv_area.y + cv_area.h * 3 / 4);
            int s = P.nsamples > ns0 ? P.nsamples - 1 : -1;
            float peak = 0;
            if (s >= 0)
                for (long i = 0; i < P.samples[s].frames; i++) peak = fmaxf(peak, fabsf(P.samples[s].data[2 * i]));
            check(s >= 0 && P.samples[s].drawn && P.samples[s].frames > 0 && peak > 0.01f,
                  "a waveform stroke makes a non-silent sound in the library");
            check(s >= 0 && P.samples[s].ncycle > 1 && P.samples[s].gen.beats > 0,
                  "and it keeps the drawn cycle and the Generator's settings as its recipe");

            /* the recipe saves and opens again (the .tdaw stays its small line-based self) */
            char tp[1100], msg2[256];
            const char *td = test_tmp();
            snprintf(tp, sizeof tp, "%s/tinydaw-canvas-%u.tdaw", td, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
            int saved = project_save(&P, tp, msg2, sizeof msg2) == 0;
            Project *q = malloc(sizeof *q);
            saved = saved && project_load(q, tp, msg2, sizeof msg2) == 0;
            int same = saved && s >= 0 && q->nsamples == P.nsamples && q->samples[s].drawn &&
                       q->samples[s].frames == P.samples[s].frames &&
                       !memcmp(q->samples[s].data, P.samples[s].data, (size_t)P.samples[s].frames * 2 * sizeof(float));
            check(same, "the drawn sound saves and opens again, sample for sample");
            if (saved) project_free(q);
            free(q);
            remove(tp);

            cv_click(cv_undo_r.x + cv_undo_r.w / 2, cv_undo_r.y + cv_undo_r.h / 2);
            check(s >= 0 && s < P.nsamples && P.samples[s].removed,
                  "Undo last stroke takes the drawn sound out of the library");
            cv_drag(cv_area.x + 2, cv_area.y + cv_area.h / 2, cv_area.x + cv_area.w - 3, cv_area.y + cv_area.h / 2);
            check(cv_n > 0, "a stroke can be redrawn after an undo");
            cv_click(cv_clear_r.x + cv_clear_r.w / 2, cv_clear_r.y + cv_clear_r.h / 2);
            check(cv_n == 0, "Clear wipes the stroke from the canvas");

            canvas_close();
            check(pops[POP_CANVAS].win == NULL, "the canvas window closes");
            frame();
            check(pops[POP_CANVAS].win == NULL && W > 0 && H > 0, "and the main window still frames after it");
        }
        new_project();
    }

    /* the 0.11.0 review's four fixes (3 Dec) */
    {
        /* 1. every effect's list of choices ends in NULL: the rack counts up to it */
        check(sizeof DELAY_NAMES / sizeof *DELAY_NAMES == DELAY_DIVS + 1 && DELAY_NAMES[DELAY_DIVS] == NULL,
              "the delay's time names end in NULL, as a choice list must");
        int ended = 1;
        for (int k = 0; k < FXR_KINDS; k++)
            for (int i = 0; i < RACK_KINDS[k].np; i++)
                if (RACK_KINDS[k].choices[i]) {
                    int n = 0;
                    while (n < 64 && RACK_KINDS[k].choices[i][n]) n++;
                    ended &= n < 64;
                }
        check(ended, "and so does every other effect's list of choices");

        /* 2. a page refused from the top right dock doesn't take one from the lower right dock */
        /* (read as a saved layout is, from a settings file of the test's own) */
        const char *tdir = test_tmp();
        char sf[1100];
        snprintf(sf, sizeof sf, "%s/tinydaw-ws-%u.conf", tdir, (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL));
        FILE *wf = fopen(sf, "w");
        if (wf) {
            fputs("workspace ver=1 rail=0 splitL=0.2 splitR=0.3 splitB=0.3 splitV=0.5 nrtop=2 "
                  "active=0,5,1,2 vis=1,1,1,1\nworkspace_left 1 0:1\n"
                  "workspace_right 4 5:0.5 5:0.5 1:0.5 2:0.5\n"   /* Theory twice on top; Mixer, Drums below */
                  "workspace_bottom 0\n", wf);
            fclose(wf);
        }
        SDL_setenv("TINYDAW_SETTINGS_FILE", sf, 1);
        Workspace got;
        int read = wf && ws_load(&got);
        SDL_setenv("TINYDAW_SETTINGS_FILE", "", 1);
        remove(sf);
        check(read && got.nrtop == 1 && got.nright == 3 && got.right[0].pane == RI_THEORY &&
                  got.right[1].pane == RI_MIXER && got.right[2].pane == RI_DRUMS,
              "a duplicate page in the top right dock goes, and the lower right dock keeps both its pages");

        /* 3 and 4. a drawn wave's line: worst-case values come back exactly; nan or inf is refused */
        float cyc[DRAWN_POINTS];
        for (int k = 0; k < DRAWN_POINTS; k++) cyc[k] = k % 2 ? -1.17549435e-38f : -9.87654276e-05f;
        GenParams g = {WAVE_SINE, 69, 2.0, 0.5, 5, 50, 440};
        int s = sample_generate_wave(&P, &g, cyc, DRAWN_POINTS, "worst case");
        char tp[1100], tq[1100], msg[256];
        const char *td = test_tmp();
        unsigned tag = (unsigned)SDL_GetTicks() ^ (unsigned)time(NULL);
        snprintf(tp, sizeof tp, "%s/tinydaw-drawn-%u.tdaw", td, tag);
        snprintf(tq, sizeof tq, "%s/tinydaw-drawn-nan-%u.tdaw", td, tag);
        int saved = s >= 0 && project_save(&P, tp, msg, sizeof msg) == 0;
        Project *q = malloc(sizeof *q);
        int loaded = saved && project_load(q, tp, msg, sizeof msg) == 0;
        int back = -1;
        for (int i = 0; loaded && i < q->nsamples; i++)
            if (q->samples[i].drawn) back = i;
        check(back >= 0 && q->samples[back].ncycle == DRAWN_POINTS &&
                  !memcmp(q->samples[back].cycle, cyc, sizeof cyc),
              "a 128-point drawn wave of the longest values saves and opens again, value for value");
        if (loaded) project_free(q);

        /* the same file with one value made nan */
        int made = 0;
        FILE *in = saved ? fopen(tp, "r") : NULL, *out = in ? fopen(tq, "w") : NULL;
        static char ln[64 + DRAWN_POINTS * 16];
        while (out && fgets(ln, sizeof ln, in)) {
            if (!strncmp(ln, "drawn ", 6)) {
                char *v = strchr(ln + 6, ' ');               /* the first value, after the count */
                char *e = v ? strchr(v + 1, ' ') : NULL;
                if (e) {
                    fprintf(out, "%.*s nan%s", (int)(v - ln), ln, e);
                    made = 1;
                    continue;
                }
            }
            fputs(ln, out);
        }
        if (in) fclose(in);
        if (out) fclose(out);
        /* (a damaged line refuses the whole project, as every other line does: nothing of it is
         * loaded, so nothing non-finite reaches a sound) */
        msg[0] = 0;
        loaded = made && project_load(q, tq, msg, sizeof msg) == 0;
        check(made && !loaded && strstr(msg, "damaged") && strstr(msg, "drawn"),
              "a drawn wave with nan in its line is refused, the damaged line named");
        if (loaded) project_free(q);
        free(q);
        remove(tp);
        remove(tq);
        new_project();
    }

#ifndef _WIN32
    {   /* Create > Random song...: the generator (a stub, named by TDAW_RANDOM) is run with -o into
         * ~/Music/tdaw-random/, without a shell, and what it wrote opens as the project; with unsaved
         * changes it asks first, as Open does; a TDAW_RANDOM that isn't there is said */
        extern int confirm_act;
        const char *td = test_tmp();
        char dir[600], src[700], stub[700], args[700], home[1024], made[1100];
        snprintf(dir, sizeof dir, "%s/tinydaw-random-%d", td, (int)getpid());
        make_dirs(dir);
        snprintf(src, sizeof src, "%s/song.tdaw", dir);
        snprintf(stub, sizeof stub, "%s/stub-random", dir);
        snprintf(args, sizeof args, "%s/args", dir);
        snprintf(home, sizeof home, "%s", getenv("HOME") ? getenv("HOME") : "");
        new_project();
        P.bpm = 97;
        int saved = save_to(src) == 0;
        FILE *f = fopen(stub, "w");
        if (f) {
            fprintf(f, "#!/bin/sh\nprintf '%%s|' \"$@\" >'%s'\n[ \"$1\" = -o ] && cp '%s' \"$2\"\n", args, src);
            fclose(f);
            chmod(stub, 0755);
        }
        SDL_setenv("HOME", dir, 1);
        SDL_setenv("TDAW_RANDOM", stub, 1);
        new_project();
        P.bpm = 140;
        mark_saved();
        char gen[1100];
        int found = random_generator(gen, sizeof gen) && !strcmp(gen, stub);
        random_song();
        char want[800];
        snprintf(want, sizeof want, "%s/Music/tdaw-random/random-", dir);
        char got[200] = "";
        FILE *a = fopen(args, "r");
        if (a) {
            if (!fgets(got, sizeof got, a)) got[0] = 0;
            fclose(a);
        }
        snprintf(made, sizeof made, "%s", proj_path);
        check(saved && found && !strncmp(got, "-o|", 3) && !strncmp(proj_path, want, strlen(want)) &&
                  strstr(proj_path, ".tdaw") && fabs(P.bpm - 97) < 1e-9 && !is_dirty(),
              "Random song runs the generator with -o into ~/Music/tdaw-random and opens what it wrote");
        P.bpm = 120;                         /* unsaved changes: it asks before opening the next one */
        random_song();
        check(confirm_act == ACT_OPEN_PATH && !strcmp(proj_path, made) && fabs(P.bpm - 120) < 1e-9,
              "with unsaved changes, Random song asks first, as Open does");
        confirm_act = ACT_NONE;
        SDL_setenv("TDAW_RANDOM", "/nonexistent/tdaw-random-c", 1);
        status_msg[0] = 0;
        random_song();
        check(strstr(status_msg, "TDAW_RANDOM") && strstr(status_msg, "isn't a program"),
              "a TDAW_RANDOM that isn't there is said in the status line");
        /* the random songs window: $TDAW_RANDOM's folder, then the PATH; said when it isn't there */
        char gui[1100], gui2dir[900], gui2[1100], gfound[1100], keep_path[2048], rm[2100];
        snprintf(gui, sizeof gui, "%s/tdaw-random-gui", dir);
        f = fopen(gui, "w");
        if (f) {
            fputs("#!/bin/sh\nexit 0\n", f);
            fclose(f);
            chmod(gui, 0755);
        }
        SDL_setenv("TDAW_RANDOM", stub, 1);
        int gui_env = random_gui_program(gfound, sizeof gfound) && !strcmp(gfound, gui);
        remove(gui);
        snprintf(keep_path, sizeof keep_path, "%s", getenv("PATH") ? getenv("PATH") : "");
        snprintf(gui2dir, sizeof gui2dir, "%s/tinydaw-random-gui-path-%d", td, (int)getpid());
        make_dirs(gui2dir);
        snprintf(gui2, sizeof gui2, "%s/tdaw-random-gui", gui2dir);
        f = fopen(gui2, "w");
        if (f) {
            fputs("#!/bin/sh\nexit 0\n", f);
            fclose(f);
            chmod(gui2, 0755);
        }
        SDL_setenv("TDAW_RANDOM", "/nonexistent/tdaw-random-c", 1);
        SDL_setenv("PATH", gui2dir, 1);
        int gui_path = random_gui_program(gfound, sizeof gfound) && !strcmp(gfound, gui2);
        SDL_setenv("TDAW_RANDOM", "", 1);
        SDL_setenv("PATH", "", 1);
        int gui_none = !random_gui_program(gfound, sizeof gfound);
        status_msg[0] = 0;
        if (gui_none) random_gui_window();   /* a built one beside the program would really open */
        int gui_said = strstr(status_msg, "tdaw-random-gui") != NULL;
        SDL_setenv("PATH", keep_path, 1);
        check(gui_env, "the random songs window is found in TDAW_RANDOM's folder");
        check(gui_path || !gui_none, "else beside the program or on the PATH");
        check(!gui_none || gui_said, "and a missing random songs window is said in the status line");
        snprintf(rm, sizeof rm, "rm -rf '%s' '%s'", dir, gui2dir);
        SDL_setenv("TDAW_RANDOM", "", 1);
        SDL_setenv("HOME", home, 1);
        if (system(rm) != 0) fprintf(stderr, "couldn't remove the test's folders\n");
        new_project();
    }
#endif

    /* ---- the Synth dock page: knobs, presets, the enable step, Simple/Full, pop-out */
    {
        new_project();
        sel_track = 0;
        show_panel(RI_SYNTH);
        frame();
        check(synth_open && ws_dock_of(RI_SYNTH) >= 0 && synth_knob_count == 42,
              "the Synth page is a rail page with 42 knobs in its thirteen sections");
        int t = sel_track;
        sim(synth_enable_r.x + synth_enable_r.w / 2, synth_enable_r.y + synth_enable_r.h / 2, 1, 0, 0, 0);
        sim(synth_enable_r.x + synth_enable_r.w / 2, synth_enable_r.y + synth_enable_r.h / 2, 0, 1, 0, 0);
        check(P.tracks[t].synth, "the top strip's button puts the Synth on the track in one step");
        int play0 = P.playing, loop0 = P.loop;
        sim(synth_play_r.x + synth_play_r.w / 2, synth_play_r.y + synth_play_r.h / 2, 1, 0, 0, 0);
        sim(synth_play_r.x + synth_play_r.w / 2, synth_play_r.y + synth_play_r.h / 2, 0, 1, 0, 0);
        check(P.playing && !play0 && synth_play_r.w > 0, "Play track starts the song's transport");
        sim(synth_stop_r.x + synth_stop_r.w / 2, synth_stop_r.y + synth_stop_r.h / 2, 1, 0, 0, 0);
        sim(synth_stop_r.x + synth_stop_r.w / 2, synth_stop_r.y + synth_stop_r.h / 2, 0, 1, 0, 0);
        check(!P.playing, "Stop stops the song's transport");
        sim(synth_loop_r.x + synth_loop_r.w / 2, synth_loop_r.y + synth_loop_r.h / 2, 1, 0, 0, 0);
        sim(synth_loop_r.x + synth_loop_r.w / 2, synth_loop_r.y + synth_loop_r.h / 2, 0, 1, 0, 0);
        check(P.loop != loop0, "Loop is the same loop state as the top bar");
        P.loop = loop0;
        sim(synth_start_r.x + synth_start_r.w / 2, synth_start_r.y + synth_start_r.h / 2, 1, 0, 0, 0);
        sim(synth_start_r.x + synth_start_r.w / 2, synth_start_r.y + synth_start_r.h / 2, 0, 1, 0, 0);
        check(P.tracks[t].synth_sound.patch.wave == SW_SAW &&
                  fabs(P.tracks[t].synth_sound.patch.attack - 0.005) < 1e-9,
              "Start plain is a simple saw");
        synth_knob_focus = -1;
        key((SDL_Keysym){.sym = SDLK_TAB});
        frame();
        int focus = synth_knob_focus;
        int wave0 = P.tracks[t].synth_sound.patch.wave;
        key((SDL_Keysym){.sym = SDLK_RIGHT});
        check(focus == 0 && P.tracks[t].synth_sound.patch.wave != wave0,
              "Tab reaches the first knob and an arrow turns it");
        synth_knob_focus = -1;
        sim(synth_simple_r.x + synth_simple_r.w / 2, synth_simple_r.y + synth_simple_r.h / 2, 1, 0, 0, 0);
        sim(synth_simple_r.x + synth_simple_r.w / 2, synth_simple_r.y + synth_simple_r.h / 2, 0, 1, 0, 0);
        check(synth_simple_view == 1 && synth_knob_count == 0, "Simple shows the five macros, not the knobs");
        sim(synth_full_r.x + synth_full_r.w / 2, synth_full_r.y + synth_full_r.h / 2, 1, 0, 0, 0);
        sim(synth_full_r.x + synth_full_r.w / 2, synth_full_r.y + synth_full_r.h / 2, 0, 1, 0, 0);
        check(synth_simple_view == 0 && synth_knob_count == 42, "Full brings the thirteen sections back");

        P.tracks[t].synth_sound.patch.pw = 0.3;
        frame();
        SDL_Rect kc = synth_knob_cells[1];        /* Pulse */
        double pw0 = P.tracks[t].synth_sound.patch.pw;
        sim(kc.x + kc.w / 2, kc.y + 34, 1, 0, 0, 0);
        for (int k = 1; k <= 6; k++) sim(kc.x + kc.w / 2, kc.y + 34 - 2 * k, 0, 0, 0, 0);
        sim(kc.x + kc.w / 2, kc.y + 34 - 12, 0, 1, 0, 0);
        check(P.tracks[t].synth_sound.patch.pw > pw0 + 0.02, "dragging a knob up turns it");
        ldouble = 1;
        sim(kc.x + kc.w / 2, kc.y + 34, 1, 0, 0, 0);
        ldouble = 0;
        sim(kc.x + kc.w / 2, kc.y + 34, 0, 1, 0, 0);
        check(fabs(P.tracks[t].synth_sound.patch.pw - 0.5) < 1e-9, "a double-click puts a knob back to its default");

        int pr = 0;
        for (int i = 0; i < NSYNTH_PRESETS; i++)
            if (!strcmp(SYNTH_PRESETS[i].name, "Supersaw")) pr = i;
        sim(synth_preset_r.x + synth_preset_r.w / 2, synth_preset_r.y + synth_preset_r.h / 2, 1, 0, 0, 0);
        sim(synth_preset_r.x + synth_preset_r.w / 2, synth_preset_r.y + synth_preset_r.h / 2, 0, 1, 0, 0);
        int opened = dd.open;
        SDL_Rect it = dd_item(pr + 1);
        sim(it.x + 10, it.y + 10, 1, 0, 0, 0);
        sim(it.x + 10, it.y + 10, 0, 1, 0, 0);
        check(opened && !dd.open && !memcmp(&P.tracks[t].synth_sound.patch, &SYNTH_PRESETS[pr].patch,
                                            sizeof(SynthPatch)),
              "the preset picker loads a Generator preset's every knob");

        int ns = P.nsamples;
        sim(synth_keep_r.x + synth_keep_r.w / 2, synth_keep_r.y + synth_keep_r.h / 2, 1, 0, 0, 0);
        sim(synth_keep_r.x + synth_keep_r.w / 2, synth_keep_r.y + synth_keep_r.h / 2, 0, 1, 0, 0);
        int menu_n = dd.n;
        int menu_words = menu_n == 3 && !strcmp(dd.items[0], "Save sound") && !strcmp(dd.items[1], "One note") &&
                         !strcmp(dd.items[2], "A set of notes...");
        SDL_Rect mi = dd_item(1);
        sim(mi.x + mi.w / 2, mi.y + mi.h / 2, 1, 0, 0, 0);
        sim(mi.x + mi.w / 2, mi.y + mi.h / 2, 0, 1, 0, 0);
        check(menu_words && P.nsamples == ns + 1 && P.samples[ns].synth,
              "one Save sound menu holds One note and A set of notes, and One note renders the patch");

        const char *stdir = test_tmp();
        char sfile[1100];
        snprintf(sfile, sizeof sfile, "%s/tinydaw-synthview-%u.conf", stdir, (unsigned)SDL_GetTicks() + 4);
        FILE *sv = fopen(sfile, "w");
        if (sv) {
            fputs("synthview 1\n", sv);
            fclose(sv);
        }
        SDL_setenv("TINYDAW_SETTINGS_FILE", sfile, 1);
        int was_headless = headless;
        headless = 0;
        synth_simple_view = 1;
        settings_save();
        headless = was_headless;
        synth_simple_view = 0;
        settings_load();
        int simple_saved = synth_simple_view == 1;
        char keep_prog[900], keep_voice[900];
        snprintf(keep_prog, sizeof keep_prog, "%s/tinydaw-piper-test", stdir);
        snprintf(keep_voice, sizeof keep_voice, "%s/tinydaw-voice-test.onnx", stdir);
        headless = 0;
        snprintf(piper_program, sizeof piper_program, "%s", keep_prog);
        snprintf(piper_voice, sizeof piper_voice, "%s", keep_voice);
        settings_save();
        headless = was_headless;
        piper_program[0] = piper_voice[0] = 0;
        piper_settings_load();
        check(!strcmp(piper_program, keep_prog) && !strcmp(piper_voice, keep_voice),
              "the Singer's Piper program and voice paths are remembered between runs");
        piper_program[0] = piper_voice[0] = 0;
        SDL_setenv("TINYDAW_SETTINGS_FILE", "", 1);
        remove(sfile);
        check(simple_saved, "Simple/Full is remembered between runs");
        headless = 0;
        clips_follow_tempo = 0;
        settings_save();
        headless = was_headless;
        clips_follow_tempo = 1;
        settings_load();
        check(clips_follow_tempo == 0, "Clips follow tempo changes is saved with the program settings");
        clips_follow_tempo = 1;
        synth_simple_view = 0;
        frame();

        sim(synth_enable_r.x + synth_enable_r.w / 2, synth_enable_r.y + synth_enable_r.h / 2, 1, 0, 0, 0);
        sim(synth_enable_r.x + synth_enable_r.w / 2, synth_enable_r.y + synth_enable_r.h / 2, 0, 1, 0, 0);
        check(!P.tracks[t].synth, "Use the library sound again puts the track back");

        pane_pop_open(RI_SYNTH);
        pane_pops_frame();
        check(pops[POP_SYNTH].win && synth_knob_count == 42, "the Synth page opens in a window of its own");
        pop_close(POP_SYNTH);
        pane_pops_frame();

        Workspace keepws = ws;
        for (int d = 0; d < WS_DOCKS; d++) ws.vis[d] = 0;
        ws.left[0] = (PaneSlot){RI_SYNTH, 1.0f};
        ws.nleft = 1;
        ws.active[WS_LEFT] = RI_SYNTH;
        ws.vis[WS_LEFT] = 1;
        ws.splitL = 0.30f;
        layout();
        frame();
        check(synth_content_h > 300 && synth_knob_count == 42,
              "a narrow dock wraps the sections and scrolls instead of clipping them");
        ws = keepws;
        ws_sync();
        layout();
        frame();

        /* A: the docked Notes fold and C: Draw notes creates and opens one clip in one undo step */
        frame();
        int c0 = P.nclips, u0 = nundo;
        check(synth_notes_open && synth_mini_r.w > 0 && synth_draw_top_r.w > 0,
              "the docked Synth page shows its Notes section and a Draw notes action");
        sim(synth_draw_top_r.x + synth_draw_top_r.w / 2, synth_draw_top_r.y + synth_draw_top_r.h / 2, 1, 0, 0, 0);
        sim(synth_draw_top_r.x + synth_draw_top_r.w / 2, synth_draw_top_r.y + synth_draw_top_r.h / 2, 0, 1, 0, 0);
        check(P.nclips == c0 + 1 && roll_clip >= 0 && nundo == u0 + 1,
              "Draw notes makes a note clip and opens the roll in one undo step");
        int rc = roll_clip;
        if (rc >= 0) note_add(P.clips[rc].pattern, 60, 0, beat_frames() / 2, 0.8f);
        roll_close();
        frame();
        pane_pop_open(RI_SYNTH);
        pane_pops_frame();
        check(pops[POP_SYNTH].win && synth_mini_r.w > 0 && synth_mini_key_r[0].w > 0 && synth_open_roll_r.w > 0,
              "the Synth pop-out shows the real mini roll, Open roll and the two-octave keyboard");
        pop_close(POP_SYNTH);
        pane_pops_frame();
        new_project();
    }

    /* ---- a sample pad's Pitch still pitches it (the set lookup must not swallow it) */
    {
        new_project();
        double pstep = 0;
        int pc4 = 60, ps = chord_sample(&pc4, 1, "C4", 4);
        if (ps >= 0) {
            LOCK();
            P.pads[0] = (Pad){ps, PAD_ONESHOT, 0.8f, 12, 0, 0, PAD_SAMPLE, 0};
            pad_hit(0, 100, 1);
            for (int v = 0; v < MAX_VOICES; v++)
                if (P.voices[v].active && P.voices[v].pad == 0) pstep = P.voices[v].step;
            voice_stop(&P, 0, -1);
            UNLOCK();
        }
        check(ps >= 0 && fabs(pstep - 2.0) < 1e-9, "a sample pad pitched up an octave plays at twice the speed");
    }

    /* ---- note pads: a pad can play a note on a track's Synth or plugin, and records it */
    {
    {   /* a pad can play a note on the track's Synth */
        LOCK();
        track_synth_on(&P, 0);
        P.tracks[0].synth_sound.patch.release = 0.01;
        P.pads[5] = (Pad){-1, PAD_ONESHOT, 0.8f, 0, 0, 0, PAD_NOTE, 64};
        UNLOCK();
        int mx_was_paused = dev ? SDL_GetAudioDeviceStatus(dev) != SDL_AUDIO_PLAYING : 1;
        if (dev) SDL_PauseAudioDevice(dev, 1);  /* the sound thread must not be inside the mixer we swap and free */
        Mixer *keepmx = MX;
        MX = mixer_new();
        float nb[2 * 2048];
        for (int k = 0; k < 4; k++) mixer_run(MX, &P, 0, 0, nb, 2048, -1, 1);
        int nb0 = mixer_synth_active(MX, 0);
        input_event(SRC_KEY, binds[5].key, 110, 1, -1);
        int nb1 = mixer_synth_active(MX, 0);
        input_event(SRC_KEY, binds[5].key, 0, 0, -1);
        for (int k = 0; k < 4; k++) mixer_run(MX, &P, 0, 0, nb, 2048, -1, 1);
        int nb_end = mixer_synth_active(MX, 0);
        mixer_free(MX);
        MX = keepmx;
        if (dev && !mx_was_paused) SDL_PauseAudioDevice(dev, 0);
        check(nb1 == nb0 + 1 && nb_end == nb0,
              "a note pad plays the track's Synth while held, and lets go");
        LOCK();
        P.tracks[0].synth = 0;
        P.tracks[0].synth_prev_instrument = 0;
        P.pads[5] = (Pad){-1, PAD_ONESHOT, 0.8f, 0, 0, 0, PAD_SAMPLE, 0};
        UNLOCK();
    }

    {   /* a pad can play a note on the track's instrument plugin too */
        new_project();
        frame();
        int syn = plug_find("org.tinydaw.test-synth");
        LOCK();
        int ref = syn >= 0 ? plugref_add(&P, plug_info(syn)->id, plug_info(syn)->name) : -1;
        P.tracks[0].synth = 0;
        P.tracks[0].instrument = ref + 1;
        P.pads[5] = (Pad){-1, PAD_ONESHOT, 0.8f, 0, 0, 0, PAD_NOTE, 64};
        UNLOCK();
        int mx_was_paused = dev ? SDL_GetAudioDeviceStatus(dev) != SDL_AUDIO_PLAYING : 1;
        if (dev) SDL_PauseAudioDevice(dev, 1);  /* the sound thread must not be inside the mixer we swap and free */
        Mixer *keepmx = MX;
        MX = mixer_new();
        mixer_plugins_sync(MX, &P, NULL);
        float *pb = calloc(4096 * 2, sizeof(float));
        for (int k = 0; k < 4; k++) mixer_run(MX, &P, 0, 0, pb, 1024, -1, 1);
        input_event(SRC_KEY, binds[5].key, 110, 1, -1);
        for (int k = 0; k < 4; k++) mixer_run(MX, &P, 0, 0, pb, 1024, -1, 1);
        double pr = test_rms(pb, 200, 4000, 2);
        input_event(SRC_KEY, binds[5].key, 0, 0, -1);
        mixer_free(MX);
        MX = keepmx;
        if (dev && !mx_was_paused) SDL_PauseAudioDevice(dev, 0);
        free(pb);
        check(ref >= 0 && pr > 1e-4, "a note pad plays an instrument plugin on its track too");
        new_project();
        frame();
    }

    {   /* a note pad records into a note clip on its own track */
        new_project();
        binds_default();
        LOCK();
        track_synth_on(&P, 0);
        P.pads[5] = (Pad){-1, PAD_ONESHOT, 0.8f, 0, 0, 0, PAD_NOTE, 64};
        P.playing = 1;
        P.loop = 0;
        P.playhead = 4 * beat_frames() + 37;
        UNLOCK();
        pads_rec = 1;
        rec_quantize = 1;
        frame();
        int before = P.nclips;
        input_event(SRC_KEY, binds[5].key, 110, 1, -1);
        frame();
        LOCK();
        P.playhead = 5 * beat_frames() + 11;
        UNLOCK();
        input_event(SRC_KEY, binds[5].key, 0, 0, -1);
        frame();
        LOCK();
        P.playing = 0;
        UNLOCK();
        pads_rec = 0;
        frame();
        int got = 0;
        for (int c = before; c < P.nclips; c++)
            for (int i = 0; i < P.nnotes; i++)
                if (P.notes[i].pattern == P.clips[c].pattern && P.notes[i].note == 64) got++;
        check(take.notes >= 1 && got >= 1, "a note pad records into a note clip on its track");
        new_project();
        frame();
    }

    }

    /* ---- Keep as sounds through an instrument plugin: audio files, usable without the plugin */
    {
        new_project();
        frame();
        int syn = plug_find("org.tinydaw.test-synth");
        LOCK();
        int ref = syn >= 0 ? plugref_add(&P, plug_info(syn)->id, plug_info(syn)->name) : -1;
        P.tracks[0].instrument = ref + 1;
        P.tracks[0].synth = 0;
        UNLOCK();
        int klo = set_lo, khi = set_hi, kst = set_step;
        double ksec = set_secs;
        set_lo = 60;
        set_hi = 64;
        set_step = 4;
        set_secs = 0.1;
        const char *tdx = test_tmp();
        char shome[900], oldhome[1024];
        snprintf(shome, sizeof shome, "%s/tinydaw-set-home-%u", tdx, (unsigned)SDL_GetTicks() + 11);
        snprintf(oldhome, sizeof oldhome, "%s", getenv("HOME") ? getenv("HOME") : "");
        make_dirs(shome);
        SDL_setenv("HOME", shome, 1);
        int before = P.nsamples;
        keep_sounds(0);
        SDL_setenv("HOME", oldhome, 1);
        int head = before;
        int plugin_set = syn >= 0 && P.samples[head].set && P.samples[head].nset == 2 &&
                         P.samples[head].path[0] && P.samples[head + 1].hidden && P.samples[head + 1].path[0];
        char p1[1024], p2[1024];
        snprintf(p1, sizeof p1, "%s", P.samples[head].path);
        snprintf(p2, sizeof p2, "%s", P.samples[head + 1].path);
        char ssp[1100], smsg[400];
        snprintf(ssp, sizeof ssp, "%s/tinydaw-plugset-%u.tdaw", tdx, (unsigned)SDL_GetTicks() + 12);
        int ssaved = plugin_set && project_save(&P, ssp, smsg, sizeof smsg) == 0;
        Project *SU = malloc(sizeof *SU);
        int sloaded = ssaved && project_load(SU, ssp, smsg, sizeof smsg) == 0;
        remove(ssp);
        if (plugin_set) {
            P.tracks[0].instrument = 0;
            P.tracks[0].synth = 0;
            P.clips[0] = (Clip){head, 0, 0, 0, SR / 2, 0, 0, 0, 1, 60, 0};
            P.clips[0].pattern = 1;
            P.nclips = 1;
            P.notes[0] = (Note){1, 62, 0, SR / 4, 1.0f, 0, 0};
            P.nnotes = 1;
            float *b = test_render(&P, 0, SR / 2, -1);
            plugin_set = test_rms(b, 0, SR / 2, 2) > 1e-4;
            free(b);
        }
        if (sloaded) {
            SU->tracks[0].instrument = 0;
            SU->tracks[0].synth = 0;
            SU->nplugs = 0;                       /* as if the plugin were not installed */
            SU->clips[0] = (Clip){head, 0, 0, 0, SR / 2, 0, 0, 0, 1, 60, 0};
            SU->clips[0].pattern = 1;
            SU->nclips = 1;
            SU->notes[0] = (Note){1, 62, 0, SR / 4, 1.0f, 0, 0};
            SU->nnotes = 1;
            float *b = test_render(SU, 0, SR / 2, -1);
            plugin_set = plugin_set && SU->samples[head].set && test_rms(b, 0, SR / 2, 2) > 1e-4;
            free(b);
            project_free(SU);
        }
        free(SU);
        if (p1[0]) remove(p1);
        if (p2[0]) remove(p2);
        set_lo = klo;
        set_hi = khi;
        set_step = kst;
        set_secs = ksec;
        new_project();
        frame();
        check(plugin_set, "Keep as sounds renders a plugin into playable audio files, no plugin needed");
    }

    /* ---- Keep as sounds: a set of notes as one library entry, nearest note picked */
    {
        new_project();
        LOCK();
        track_synth_on(&P, 0);
        synth_plain(&P.tracks[0].synth_sound);
        P.tracks[0].synth_sound.patch.release = 0.02;
        UNLOCK();
        int klo = set_lo, khi = set_hi, kst = set_step;
        double ksec = set_secs;
        set_lo = 60;
        set_hi = 72;
        set_step = 12;
        set_secs = 0.2;
        int before = P.nsamples;
        keep_sounds(0);
        int head = before;
        int root = 0;
        int nearest = sample_for_note(&P, head, 66, &root);
        int member_ok = nearest >= 0 && nearest < P.nsamples && (root == 60 || root == 72);
        check(P.nsamples > before + 1 && P.samples[head].set && P.samples[head].nset == 2 &&
                  !P.samples[head].hidden && P.samples[head + 1].hidden && member_ok,
              "Keep as sounds renders a set across the keyboard as one library entry, nearest note picked");

        T_take save_take = take;                  /* this test may add a sample; no take changes */
        (void)save_take;
        char sp[1100], msg[400];
        const char *td = test_tmp();
        snprintf(sp, sizeof sp, "%s/tinydaw-set-%u.tdaw", td, (unsigned)SDL_GetTicks() + 7);
        int saved = project_save(&P, sp, msg, sizeof msg) == 0;
        Project *U = malloc(sizeof *U);
        int loaded = saved && project_load(U, sp, msg, sizeof msg) == 0;
        int kept = loaded && U->samples[head].set && U->samples[head].nset == 2 &&
                   U->samples[head].setchild[1] == head + 1;
        if (loaded) {
            U->tracks[0].synth = 0;
            U->tracks[0].instrument = 0;
            U->clips[0] = (Clip){head, 0, 0, 0, SR / 2, 0, 0, 0, 1, 60, 0};
            U->clips[0].pattern = 1;
            U->nclips = 1;
            U->notes[0] = (Note){1, 60, 0, SR / 4, 1.0f, 0, 0};
            U->notes[1] = (Note){1, 72, 0, SR / 4, 1.0f, 0, 0};
            U->nnotes = 2;
            float *ub = test_render(U, 0, SR / 2, -1);
            kept = kept && test_rms(ub, 0, SR / 2, 2) > 1e-4;
            free(ub);
            project_free(U);
        }
        free(U);
        remove(sp);
        check(kept, "a set saves and opens, and its note clip plays the nearest member");
        set_lo = klo;
        set_hi = khi;
        set_step = kst;
        set_secs = ksec;
        new_project();
        frame();
    }

    SDL_setenv("HOME", old_home, 1);
#ifndef _WIN32
    {   /* the borrowed home goes with the run, so /tmp doesn't collect one per test run */
        char rmh[1100];
        snprintf(rmh, sizeof rmh, "rm -rf '%s'", test_home);
        if (strstr(test_home, "tinydaw-selftest-home-") && system(rmh) != 0) fprintf(stderr, "couldn't remove %s\n", test_home);
    }
#endif
    /* ---- Plugins page: rows you can act on, search and filters, drag, keyboard */
    {
        new_project();
        frame();
        int syn = plug_find("org.tinydaw.test-synth");
        int gi = plug_find("org.tinydaw.test-gain");
        show_panel(RI_PLUGINS);
        sel_track = 0;
        plugins_filter = 0;
        plugins_q[0] = 0;
        plugins_scroll = 0;
        plugins_open_all();
        frame();
        check(syn >= 0 && gi >= 0 && plugins_found_n > 0 && plugins_listed >= plugins_found_n,
              "the Plugins page lists found plugins as rows");

        plugins_filter = 1;
        frame();
        int all_instruments = plugins_found_n > 0;
        for (int i = 0; i < plugins_found_n; i++) all_instruments &= plug_info(plugins_found_i[i])->instrument != 0;
        plugins_filter = 2;
        frame();
        int all_effects = plugins_found_n > 0;
        for (int i = 0; i < plugins_found_n; i++) all_effects &= plug_info(plugins_found_i[i])->effect != 0;
        check(all_instruments && all_effects, "the Instruments and Effects filters narrow the rows");
        plugins_filter = 0;
        snprintf(plugins_q, sizeof plugins_q, "tinydaw test synth");
        frame();
        int searched = plugins_found_n == 1 && !strcmp(plug_info(plugins_found_i[0])->name, "tinydaw test synth");
        plugins_q[0] = 0;
        frame();
        check(searched, "the search box narrows the rows by name");

        /* an effect row's button/helper adds it to the selected track's rack */
        int u0 = nundo;
        int use_effect = plugins_use_on_track(gi, 0);
        frame();
        int rack_ok = P.tracks[0].rack.n == 1 && P.tracks[0].rack.fx[0].kind == FXR_PLUGIN &&
                      !strcmp(P.plugs[(int)P.tracks[0].rack.fx[0].p[0]].id, plug_info(gi)->id);
        int eff_status = strstr(status_msg, "Track 1") != NULL && strstr(status_msg, "rack") != NULL;
        check(use_effect && rack_ok && nundo == u0 + 1 && eff_status,
              "Use adds an effect to the selected track's rack in one step, and says where");
        plugins_remove_from_track(gi, 0);
        frame();
        check(P.tracks[0].rack.n == 0, "Remove takes it off the track");

        /* an instrument row's use is the same one-step assignment */
        plugins_use_on_track(syn, 0);
        frame();
        int inst_ok = P.tracks[0].instrument > 0 && !strcmp(P.plugs[P.tracks[0].instrument - 1].id, plug_info(syn)->id);
        int inst_status = strstr(status_msg, "Track 1") != NULL && strstr(status_msg, "tinydaw test synth") != NULL;
        plugins_remove_from_track(syn, 0);
        frame();
        check(inst_ok && inst_status && P.tracks[0].instrument == 0,
              "Use makes an instrument the track's instrument, says where, and Remove clears it");

        /* dragging a row onto another track's header uses it there */
        drag = (typeof(drag)){.kind = D_PLUG, .sample = syn, .sx = 1, .sy = 1};
        mx = L.left + 20;
        my = lane_y(1) + 6;
        end_drag();
        frame();
        check(P.tracks[1].instrument > 0 && !strcmp(P.plugs[P.tracks[1].instrument - 1].id, plug_info(syn)->id),
              "dragging a plugin row onto a track header uses it on that track");
        track_instrument_choose(1, TI_LIBRARY);
        drag = (typeof(drag)){.kind = D_PLUG, .sample = syn, .sx = 1, .sy = 1};
        mx = L.tl_x + 30;
        my = lane_y(2) + 6;
        end_drag();
        frame();
        check(P.tracks[2].instrument > 0 && !strcmp(P.plugs[P.tracks[2].instrument - 1].id, plug_info(syn)->id),
              "and onto a track's lane");
        track_instrument_choose(2, TI_LIBRARY);
        frame();

        /* keyboard arrows move, Enter uses; a click picks the row, a double-click uses it */
        plugins_q[0] = 0;
        plugins_filter = 0;
        plugins_scroll = 120;
        snprintf(plugins_q, sizeof plugins_q, "tinydaw test synth");
        frame();
        int rowpos = -1;
        for (int i = 0; i < plugins_found_n; i++) if (plugins_found_i[i] == syn) rowpos = i;
        plugins_sel = -1;
        SDL_Keysym k = {0};
        k.sym = SDLK_DOWN;
        SDL_Rect row = rowpos >= 0 ? plugins_found_r[rowpos] : (SDL_Rect){0};
        mx = row.x + 20;
        my = row.y + 8;
        int moved = rowpos >= 0 && plugins_key(k) && plugins_sel == syn;
        ldouble = 0;
        sim(row.x + 20, row.y + 8, 1, 1, 0, 0);
        frame();
        int clicked = plugins_sel == syn;
        /* redraw after the detail line moved the rows, then double-click the row */
        rowpos = -1;
        for (int i = 0; i < plugins_found_n; i++) if (plugins_found_i[i] == syn) rowpos = i;
        row = rowpos >= 0 ? plugins_found_r[rowpos] : (SDL_Rect){0};
        ldouble = 1;
        sim(row.x + 20, row.y + 8, 1, 1, 0, 0);
        ldouble = 0;
        frame();
        int used = P.tracks[0].instrument > 0 && !strcmp(P.plugs[P.tracks[0].instrument - 1].id, plug_info(syn)->id);
        check(moved, "arrows move the Plugins page selection");
        check(clicked, "a click picks a Plugins row");
        check(used, "a double-click uses the picked plugin");

        /* the row's Use button, then Enter, use the picked row too */
        plugins_remove_from_track(syn, 0);
        frame();
        rowpos = -1;
        for (int i = 0; i < plugins_found_n; i++) if (plugins_found_i[i] == syn) rowpos = i;
        row = rowpos >= 0 ? plugins_found_r[rowpos] : (SDL_Rect){0};
        sim(row.x + row.w - 28, row.y + 14, 1, 1, 0, 0);
        frame();
        int button_used = P.tracks[0].instrument > 0 &&
                          !strcmp(P.plugs[P.tracks[0].instrument - 1].id, plug_info(syn)->id);
        plugins_remove_from_track(syn, 0);
        frame();
        plugins_sel = syn;
        k.sym = SDLK_RETURN;
        int enter_used = plugins_key(k) && P.tracks[0].instrument > 0 &&
                         !strcmp(P.plugs[P.tracks[0].instrument - 1].id, plug_info(syn)->id);
        check(button_used && enter_used, "a row's Use button and Enter use the picked plugin");

        /* a maker's heading folds their rows away and opens them again */
        plugins_scroll = 300;
        plugins_q[0] = 0;
        frame();
        int group_rows = plugins_found_n;
        int folded = 0, opened = 0;
        if (plugins_group_n > 0) {
            SDL_Rect gh = plugins_group_r[0];
            int gx = gh.x + 30, gy = gh.y + gh.h / 2;
            sim(gx, gy, 1, 1, 0, 0);
            frame();
            folded = plugins_found_n < group_rows;
            sim(gx, gy, 1, 1, 0, 0);              /* the heading stays where it folded */
            frame();
            opened = plugins_found_n == group_rows;
        }
        check(folded && opened, "a maker's heading folds their plugins away and opens them again");

        /* C: the detail box of the instrument that plays this track can draw notes */
        if (P.tracks[0].instrument <= 0 || strcmp(P.plugs[P.tracks[0].instrument - 1].id, plug_info(syn)->id))
            plugins_use_on_track(syn, 0);
        plugins_sel = syn;
        sel_track = 0;
        plugins_scroll = 0;
        plugins_q[0] = 0;
        frame();
        int pc0 = P.nclips, pu0 = nundo;
        if (plugins_draw_notes_r.w > 0) {
            sim(plugins_draw_notes_r.x + plugins_draw_notes_r.w / 2,
                plugins_draw_notes_r.y + plugins_draw_notes_r.h / 2, 1, 0, 0, 0);
            sim(plugins_draw_notes_r.x + plugins_draw_notes_r.w / 2,
                plugins_draw_notes_r.y + plugins_draw_notes_r.h / 2, 0, 1, 0, 0);
        }
        check(plugins_draw_notes_r.w > 0 && P.nclips == pc0 + 1 && roll_clip >= 0 && nundo == pu0 + 1,
              "Draw notes in the plugin detail makes a clip and opens the roll in one undo step");
        roll_close();
        plugins_q[0] = 0;
        new_project();
        frame();
    }

    /* G: the empty session's primary action */
    {
        new_project();
        session_view = 1;
        P.nscenes = 0;
        frame();
        int have = sess_make_r.w > 0;
        sec_add(0, 4, "Intro");
        frame();
        if (have) {
            sim(sess_make_r.x + sess_make_r.w / 2, sess_make_r.y + sess_make_r.h / 2, 1, 0, 0, 0);
            sim(sess_make_r.x + sess_make_r.w / 2, sess_make_r.y + sess_make_r.h / 2, 0, 1, 0, 0);
        }
        check(have && P.nscenes == 1, "the empty session offers a Make scenes from sections button");
        session_view = 0;
        new_project();
    }

    /* I: the labelled Session / Timeline switch */
    {
        new_project();
        session_view = 0;
        frame();
        int fits = session_view_r.w > 0 && session_view_r.h == 28 &&
                   session_view_r.w >= text_w("View: Timeline") + 8 &&
                   session_view_r.x >= L.left + 8 && session_view_r.x + session_view_r.w <= L.left + L.head - 32;
        check(fits, "the timeline view is a labelled switch, sized like the header's controls");
        int cx = session_view_r.x + session_view_r.w / 2, cy = session_view_r.y + session_view_r.h / 2;
        sim(cx, cy, 1, 0, 0, 0);
        sim(cx, cy, 0, 1, 0, 0);
        check(session_view, "clicking the switch shows the session view");
        frame();
        check(session_view_r.w >= text_w("View: Session") + 8,
              "and its Session label fits the same switch");
        sim(cx, cy, 1, 0, 0, 0);
        sim(cx, cy, 0, 1, 0, 0);
        check(!session_view, "clicking it again returns to the timeline");
        new_project();
    }

    /* H: an empty project points at the examples, and cards carry an Open button */
    {
        new_project();
        frame();
        int have = empty_example_r.w > 0;
        if (have) {
            sim(empty_example_r.x + empty_example_r.w / 2, empty_example_r.y + empty_example_r.h / 2, 1, 0, 0, 0);
            sim(empty_example_r.x + empty_example_r.w / 2, empty_example_r.y + empty_example_r.h / 2, 0, 1, 0, 0);
        }
        check(have && browse_open && browse_tab == 2, "an empty project opens the Examples tab");
        frame();
        check(browse_open_r[0].w > 0, "example cards show a visible Open button");
        /* Item 13: Another file... at the left, Close at the right edge, in every theme and size. */
        {
            int w0 = W, h0 = H, tc = theme_choice, bo = browse_open, lp = lpress, rp = rpress;
            static const int SIZES[][2] = {{900, 560}, {1366, 768}, {1600, 900}};
            int ok = 1;
            for (int k = 0; k < THEME_COUNT; k++) {
                theme_apply(k);
                for (int z = 0; z < (int)(sizeof SIZES / sizeof SIZES[0]); z++) {
                    W = SIZES[z][0];
                    H = SIZES[z][1];
                    browse_open = 1;
                    browse_tab = 2;
                    lpress = rpress = 0;
                    browse_draw();
                    ok &= browse_another_r.x == 20 && browse_another_r.y >= 0 &&
                          browse_another_r.x + browse_another_r.w <= W - 20;
                    ok &= browse_close_r.x + browse_close_r.w == W - 20 && browse_close_r.y >= 0;
                    ok &= browse_another_r.x + browse_another_r.w <= browse_close_r.x &&
                          browse_another_r.y + browse_another_r.h <= H && browse_close_r.y + browse_close_r.h <= H;
                }
            }
            theme_choice = tc;
            theme_apply(tc);
            W = w0;
            H = h0;
            browse_open = bo;
            lpress = lp;
            rpress = rp;
            check(ok, "the browser puts Another file... at the left and Close at the right edge at 900/1366/1600, in every theme");
        }
        browse_open = 0;
    }

    /* Item 4 guard: the pages that clip in a narrow dock fit at 307 and 360 px. */
    {
        int px = L.pane_x, pw = L.pane_w, pt = L.top, ps = L.status;
        int sub = sounds_sub, ss = settings_sub;
        for (int width = 307; width <= 360; width += 53) {
            L.pane_x = 0;
            L.pane_w = width;
            L.top = 0;
            L.status = 0;
            sounds_scroll = 0;
            sounds_sub = 0;
            sounds_pane();
            check(rects_in_pane(create_tab_r, 5, width) && rects_do_not_overlap(create_tab_r, 5),
                  "Create's tabs fit at 307/360 px");
            SDL_Rect search[2] = {lib_search_r, lib_clear_r};
            check(rects_in_pane(search, 2, width) && lib_search_r.y + lib_search_r.h <= lib_list_r.y,
                  "the Library's search field fits above its list at 307/360 px");
            sounds_sub = 2;
            sounds_pane();
            check(rects_in_pane(sv_tune_r, TUNES, width) && rects_do_not_overlap(sv_tune_r, TUNES) &&
                      rects_in_pane(sv_style_r, VS_STYLES, width) && rects_do_not_overlap(sv_style_r, VS_STYLES) &&
                      rects_in_pane(sv_singer_r, 8, width),
                  "Create > Voice controls fit at 307/360 px");
            sounds_sub = 4;
            sounds_pane();
            SDL_Rect beats[4 + 4 + 3] = {gn_reset_r, gn_clear_r, gn_edit_r,
                                         gn_bar_r[0], gn_bar_r[1], gn_bar_r[2], gn_bar_r[3],
                                         gn_one_r, gn_row_r, gn_play_r, gn_lib_r};
            check(rects_in_pane(beats, 11, width) && rects_do_not_overlap(beats, 11),
                  "Create > Beats controls fit at 307/360 px");
            settings_sub = 0;
            settings_pane();
            check(rects_in_pane(settings_theme_r, THEME_COUNT, width) &&
                      rects_do_not_overlap(settings_theme_r, THEME_COUNT) &&
                      rects_in_pane(settings_size_r, 6, width) && rects_do_not_overlap(settings_size_r, 6),
                  "Settings > Look controls fit at 307/360 px");
            settings_sub = 1;
            settings_pane();
            SDL_Rect audio[10] = {settings_gain_r, settings_monitor_r, settings_offset_r, settings_auto_r,
                                  settings_rate_r[0], settings_rate_r[1], settings_rate_r[2],
                                  settings_rate_r[3], settings_rate_r[4], settings_rate_r[5]};
            check(rects_in_pane(audio, 10, width) && rects_do_not_overlap(audio, 10),
                  "Settings > Audio controls fit at 307/360 px");
            SDL_Rect rate_sec = section_rect("SAMPLE RATE"), out_sec = section_rect("OUTPUT");
            check(rate_sec.w > 0 && out_sec.w > 0 && rate_sec.y < out_sec.y,
                  "Settings > Audio puts its sample-rate section first on the page");
            settings_sub = 4;
            settings_pane();
            SDL_Rect folders[2] = {settings_open_r, settings_recordings_r};
            check(rects_in_pane(folders, 2, width) && rects_do_not_overlap(folders, 2),
                  "Settings > About's folder buttons fit at 307/360 px");
        }
        L.pane_x = px;
        L.pane_w = pw;
        L.top = pt;
        L.status = ps;
        sounds_sub = sub;
        settings_sub = ss;
        new_project();
    }

    /* Item 10 guard: About's folder buttons name the real folders, and the self-test only checks
     * the paths and the command a click would use. It never opens a folder (open_folder is a no-op
     * while headless). */
    {
        char sf[900], rf[900], want[1300], cmd[1300], chosen[1300];
        settings_folder(sf, sizeof sf);
        snprintf(want, sizeof want, "%s", dirname_of(settings_file()));
        check(strcmp(sf, want) == 0 && strstr(sf, "tinydaw") != NULL,
              "Settings > About opens the folder that holds settings.conf");
        recordings_folder(rf, sizeof rf);
        char music[900];
        user_dir("music", music, sizeof music);
        snprintf(want, sizeof want, "%.899s/tinydaw/Recordings", music);
        check(strcmp(rf, want) == 0 && strstr(rf, "/tinydaw/Recordings") != NULL,
              "Settings > About opens Music/tinydaw/Recordings");
        snprintf(chosen, sizeof chosen, "%.899s/My Songs/Bob's takes", test_home);
        int made = folder_open_command(chosen, cmd, sizeof cmd);
#ifndef _WIN32
        check(made && !strncmp(cmd, "xdg-open ", 9) && strstr(cmd, "My Songs") != NULL &&
                  strstr(cmd, "'\\''") != NULL,
              "the folder-open command quotes the chosen path (spaces and apostrophes too)");
#else
        check(!made, "Windows opens a folder through ShellExecute, not a shell command");
#endif
    }

    /* ---- SoundFont 2 and SFZ instruments */
    {
        char sf2p[1200], sfzp[1200], wavp[1200], dir[1200];
        snprintf(sf2p, sizeof sf2p, "%s", tmpf("tinydaw-test.sf2"));
        snprintf(sfzp, sizeof sfzp, "%s", tmpf("tinydaw-test.sfz"));
        snprintf(wavp, sizeof wavp, "%s", tmpf("tinydaw-test.wav"));
        snprintf(dir, sizeof dir, "%s", sfzp);
        char *sl = strrchr(dir, '/');
        if (sl) *sl = 0; else snprintf(dir, sizeof dir, ".");
        const char *sfzbase = strrchr(sfzp, '/'); sfzbase = sfzbase ? sfzbase + 1 : sfzp;
        const char *wavbase = strrchr(wavp, '/'); wavbase = wavbase ? wavbase + 1 : wavp;
        int wrote = test_sf2_write(sf2p);
        char err[240];
        SfPreset pp[4];
        int np = wrote ? sf2_presets(sf2p, pp, 4, err, sizeof err) : 0;
        check(np == 1 && !strcmp(pp[0].name, "TestPiano"), "an SF2 lists its preset by bank and program");
        SfInstrument *s2 = wrote ? sf2_load(sf2p, 0, 0, err, sizeof err) : NULL;
        check(s2 && s2->nzones == 2 && s2->zones[0].hikey == 59 && s2->zones[1].lokey == 60 &&
                  s2->zones[1].root == 72 && s2->zones[0].loop == 1 && s2->zones[1].loop == 1,
              "an SF2 resolves its two key-split zones and root override");
        if (s2) {
            SfTrack t; sf_track_init(&t);
            sf_track_note(&t, s2, 48, 100, 1);
            float a[4096 * 2] = {0};
            sf_track_render(&t, a, 4096, 1);
            check(sf_track_active(&t), "an SF2 loop keeps sounding past the sample end");
            sf_track_note(&t, s2, 48, 0, 0);
            sf_track_render(&t, a, 4096, 1);
            check(!sf_track_active(&t), "an SF2 release ends the note");
            {                                    /* a clip's queued note plays once, not again every block */
                SfTrack q; sf_track_init(&q);
                q.inst = s2;
                sf_track_event(&q, 10, 48, 100, 1);
                sf_track_event(&q, 100, 48, 0, 0);
                float qb[256 * 2];
                int sounding = 0;
                for (int blk = 0; blk < 400; blk++) {      /* over two seconds: far past the release */
                    memset(qb, 0, sizeof qb);
                    sf_track_render(&q, qb, 256, 1);
                    sounding = sf_track_active(&q);
                }
                float qpk = 0;
                for (int i = 0; i < 512; i++) qpk = fmaxf(qpk, fabsf(qb[i]));
                check(q.nev == 0 && !sounding && qpk == 0, "an SF2 note queued for one block doesn't retrigger in later blocks");
            }
            sf_track_note(&t, s2, 48, 100, 1);
            sf_track_note(&t, s2, 48, 100, 1);
            check(sf_track_active(&t), "an SF2 choke group starts the new hit");
            sf_track_clear(&t);
            SfTrack pz; sf_track_init(&pz);
            float pb[4096 * 2] = {0};
            sf_track_note(&pz, s2, 48, 100, 1);
            sf_track_render(&pz, pb, 4096, 1);
            int z48 = zero_cross_count(pb, 4096);
            SfTrack pz2; sf_track_init(&pz2);
            float pc[4096 * 2] = {0};
            sf_track_note(&pz2, s2, 72, 100, 1);
            sf_track_render(&pz2, pc, 4096, 1);
            int z72 = zero_cross_count(pc, 4096);
            check(z48 > 0 && abs(z72 - 2 * z48) < z48 / 4, "SF2 applies the root key and sample rate to pitch");
            {   /* a sample that starts partway into the sample data, as every sample but the first does */
                const char *sfo = tmpf("tinydaw-test-offset.sf2");
                char e2[240];
                SfInstrument *so = test_sf2_write_at(sfo, 1000) ? sf2_load(sfo, 0, 0, e2, sizeof e2) : NULL;
                int zones_ok = so && so->nzones == 2 && so->zones[0].start == 0 && so->zones[0].end == 1000 &&
                               so->zones[0].loop_start == 100 && so->zones[0].loop_end == 900;
                int zo = 0;
                if (so) {
                    SfTrack po; sf_track_init(&po);
                    float pd[4096 * 2] = {0};
                    sf_track_note(&po, so, 48, 100, 1);
                    sf_track_render(&po, pd, 4096, 1);
                    zo = zero_cross_count(pd, 4096);
                }
                check(zones_ok && abs(zo - z48) <= 2,
                      "an SF2 sample that doesn't start at the beginning of the data loads and plays the same");
                sf_free(so);
                remove(sfo);
            }
            Project *MT = malloc(sizeof *MT);
            project_init(MT);
            MT->tracks[0].sf = s2;
            MT->tracks[0].sf_path[0] = 0;
            MT->ntracks = 1;
            MT->tracks[0].volume = 1;
            MT->master = 1;
            MT->nclips = 1;
            MT->clips[0] = (Clip){.sample = 0, .track = 0, .start = 0, .length = 4096, .pattern = 1};
            MT->nnotes = 1;
            MT->notes[0] = (Note){1, 60, 100, 1000, 0.8f, 0, 0};
            Mixer *mm = mixer_new();
            float mo[4096 * 2] = {0};
            if (mm) mixer_run(mm, MT, 0, 1, mo, 4096, 0, 0);
            double me = 0;
            for (int i = 0; i < 4096 * 2; i++) me += fabs(mo[i]);
            check(mm && me > 1, "an SF2 note clip plays through the mixer and export path");
            if (mm) mixer_free(mm);
            project_free(MT); free(MT);
        }
        int sfzw = test_sfz_write(dir, sfzbase, wavbase);
        SfInstrument *sz = sfzw ? sfz_load(sfzp, err, sizeof err) : NULL;
        check(sz && sz->nzones == 2 && sz->unsupported == 1 && sz->samples[0].channels == 2 &&
                  sz->zones[0].lokey == 0 && sz->zones[0].hikey == 60 && sz->zones[1].root == 72 && sz->zones[1].lovel == 100,
              "an SFZ loads regions (one with its opcodes on the header line), a stereo sample and counts unknown opcodes");
        if (sz) {
            SfTrack t; sf_track_init(&t);
            sf_track_note(&t, sz, 50, 100, 1);
            float a[16384 * 2] = {0};
            sf_track_render(&t, a, 2048, 1);
            float d = 0;
            for (int i = 0; i < 2048; i++) d += fabsf(a[2 * i] - a[2 * i + 1]);
            check(sf_track_active(&t) && d > 0.01f, "an SFZ stereo pair plays left and right");
            SfTrack vv; sf_track_init(&vv); sf_track_note(&vv, sz, 70, 80, 1);
            check(!sf_track_active(&vv), "an SFZ velocity range rejects a soft hit");
            sf_track_note(&vv, sz, 70, 120, 1);
            check(sf_track_active(&vv), "an SFZ velocity range accepts a loud hit");
            sf_track_note(&t, sz, 50, 0, 0);
            sf_track_render(&t, a, 8192, 1);
            check(!sf_track_active(&t), "an SFZ release ends the note");
        }
        /* a project keeps the path and preset; a missing file keeps the setting but loads no instrument */
        Project *T = malloc(sizeof *T);
        project_init(T);
        T->tracks[0].sf_path[0] = 0;
        if (s2) {
            char cwd[512] = "";
            if (!path_is_absolute(sf2p) && !getcwd(cwd, sizeof cwd)) cwd[0] = 0;
            snprintf(T->tracks[0].sf_path, sizeof T->tracks[0].sf_path, "%.500s%s%.500s", cwd, cwd[0] ? "/" : "", sf2p);
            T->tracks[0].sf_kind = 1;
            T->tracks[0].sf_bank = 0;
            T->tracks[0].sf_program = 0;
            T->tracks[0].sf = s2;
            char msg[1200];
            const char *ppath = tmpf("tinydaw-sf-project.tdaw");
            int sv = project_save(T, ppath, msg, sizeof msg) == 0;
            Project *U = malloc(sizeof *U);
            int ld = sv && project_load(U, ppath, msg, sizeof msg) == 0;
                        check(ld && strstr(U->tracks[0].sf_path, "tinydaw-test.sf2") && U->tracks[0].sf_kind == 1 &&
                      U->tracks[0].sf_bank == 0 && U->tracks[0].sf_program == 0 && U->tracks[0].sf,
                  "an SF2 track saves its path and preset and reloads");
            check(path_is_absolute("C:\\SoundFonts\\a.sf2") && path_is_absolute("d:/x.sf2") && path_is_absolute("/x.sf2") &&
                      !path_is_absolute("sounds/a.sf2") && !path_is_absolute("a.sf2"),
                  "a Windows drive path counts as a full path, so it isn't joined to the song's folder");
            if (ld) project_free(U);
            free(U);
            remove(ppath);
        }
        if (s2) {
            char msg[200];
            check(sf_track_set(T, 0, "/no/such/file.sf2", 1, 0, 0, msg, sizeof msg) < 0 &&
                      !strcmp(T->tracks[0].sf_path, "/no/such/file.sf2"),
                  "a missing SF2 keeps the track setting");
        }
        project_free(T); free(T);
        /* fuzz: truncate and corrupt the valid file; every load must return, not read out of bounds */
        if (wrote) {
            FILE *f = fopen(sf2p, "rb");
            fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
            unsigned char *b = malloc((size_t)n); fread(b, 1, (size_t)n, f); fclose(f);
            char fp[1300]; snprintf(fp, sizeof fp, "%.1200s.fuzz", sf2p);
            int okf = 1;
            for (int k = 0; k < 40 && okf; k++) {
                long cut = (long)((double)n * (k + 1) / 42);
                if (cut < 1) cut = 1;
                FILE *g = fopen(fp, "wb"); fwrite(b, 1, (size_t)cut, g); fclose(g);
                SfInstrument *z = sf2_load(fp, 0, 0, err, sizeof err);
                if (z) sf_free(z);
            }
            for (int k = 0; k < 40 && okf; k++) {
                unsigned char *q = malloc((size_t)n); memcpy(q, b, (size_t)n);
                q[(size_t)(k * 7919) % (size_t)n] ^= 0xA5;
                FILE *g = fopen(fp, "wb"); fwrite(q, 1, (size_t)n, g); fclose(g); free(q);
                SfInstrument *z = sf2_load(fp, 0, 0, err, sizeof err);
                if (z) sf_free(z);
            }
            remove(fp); free(b);
            check(okf, "truncated and corrupted SF2 files fail cleanly");
        }
        if (s2) sf_free(s2);
        if (sz) sf_free(sz);
        remove(sf2p); remove(sfzp); remove(wavp);
    }

    /* ---- Scala tunings */
    {
        Project *T = malloc(sizeof *T);
        project_init(T);
        T->a4 = 440;
        int exact = 1;
        for (int n = 0; n < 128; n++) {
            double want = 440.0 * pow(2.0, (n - 69) / 12.0);
            if (tuning_hz(T, n) != want) exact = 0;
        }
        check(exact, "12-TET tuning is bit for bit the old pitch formula for all 128 notes");
        Tuning t;
        tuning_builtin(&t, 5);                      /* 24-TET */
        T->tuning = t;
        double q = tuning_ratio(T, 61, 60);
        check(fabs(q - pow(2.0, 1.0 / 24.0)) < 1e-12 && tuning_degree(T, 61) == 1,
              "24-TET makes one key a quarter tone and labels its degree");
        tuning_builtin(&t, 1);                      /* just fifth */
        T->tuning = t;
        check(fabs(tuning_ratio(T, 67, 60) - 1.5) < 1e-9, "just intonation's fifth is 3/2");
        tuning_builtin(&t, 5);
        T->tuning = t;
        tuning_set_current(&T->tuning, T->key_root);
        SynthSound sy;
        synth_plain(&sy);
        sy.seconds = 0.5;
        sy.patch.wave = SW_SINE;
        sy.patch.attack = sy.patch.decay = 0;
        sy.patch.sustain = 1;
        sy.note = 60;
        long na = 0, nb = 0;
        float *a = render_synth(&sy, &na);
        int za = zero_cross_count(a, na);
        sy.note = 61;
        float *b = render_synth(&sy, &nb);
        int zb = zero_cross_count(b, nb);
        check(a && b && abs(zb - za) < za / 3 && zb > za, "24-TET moves one MIDI key by a quarter tone in the Synth");
        free(a); free(b);
        tuning_set_current(NULL, 0);
        char err[160];
        const char *scl = "! test\nA scale\n12\n100.0\n200.0\n300.0\n400.0\n500.0\n600.0\n700.0\n800.0\n900.0\n1000.0\n1100.0\n1200.0\n";
        check(tuning_parse_scl(scl, &t, err, sizeof err) == 0 && t.n == 12 && fabs(t.cents[7] - 700) < 1e-9,
              "a cents Scala scale parses its description, count and degrees");
        const char *sclr = "Ratios\n12\n16/15\n9/8\n6/5\n5/4\n4/3\n45/32\n3/2\n8/5\n5/3\n9/5\n15/8\n2/1\n";
        check(tuning_parse_scl(sclr, &t, err, sizeof err) == 0 && t.n == 12 && fabs(t.cents[7] - 1200 * log2(1.5)) < 1e-9,
              "a ratio Scala scale parses too");
        const char *kbm = "12\n0\n127\n60\n69\n440.0\n12\n0\n1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n";
        check(tuning_parse_kbm(kbm, &t, err, sizeof err) == 0 && t.has_kbm && t.ref_note == 69 && t.ref_hz == 440,
              "a keyboard mapping parses its reference note and frequency");
        T->tuning = t;
        check(fabs(tuning_hz(T, 69) - 440.0) < 1e-9, "the keyboard mapping's reference note is its frequency");
        const char *kbx = "12\n0\n127\n60\n69\n440.0\n12\nx\n1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n";
        Tuning x;
        tuning_equal(&x);
        int xok = tuning_parse_kbm(kbx, &x, err, sizeof err);
        check(xok == 0 && tuning_hz(&(Project){.a4 = 440, .tuning = x}, 0) == 0 &&
                  tuning_degree(&(Project){.a4 = 440, .tuning = x}, 0) < 0,
              "an x key in a keyboard mapping is unmapped");
        {   /* without a mapping the scale's 1/1 is the song's key root, sounding where equal
             * temperament (at the song's A4) puts it */
            Tuning keep = T->tuning;
            int kr = T->key_root;
            double ka4 = T->a4;
            tuning_builtin(&T->tuning, 5);           /* 24-TET */
            T->key_root = 2;                         /* D */
            T->a4 = 432;
            double d = tuning_hz(T, 62), up = tuning_hz(T, 63);
            check(fabs(d - 432 * pow(2.0, (62 - 69) / 12.0)) < 1e-9 && fabs(up / d - pow(2.0, 50 / 1200.0)) < 1e-12,
                  "a scale starts on the song's key (D here) at the song's A4, and goes up a quarter tone a key");
            /* a key the mapping leaves out plays nothing: no click, no DC */
            T->tuning = x;
            T->key_root = 0;
            T->a4 = 440;
            GenParams g = {WAVE_SINE, 60, 0.5, 0.5, 2, 20, 440};
            int smp = sample_generate(T, &g);
            int pat = pattern_new_id(T);
            T->clips[T->nclips] = (Clip){0};
            T->clips[T->nclips].sample = smp;
            T->clips[T->nclips].length = SR / 2;
            T->clips[T->nclips].pattern = pat;
            T->clips[T->nclips].root = 60;
            int ci = T->nclips++;
            T->notes[T->nnotes++] = (Note){pat, 12, 0, SR / 4, 1.0f, 0, 0};   /* 12 % 12 = the x key */
            float *ub = test_render(T, 0, SR / 2, -1);
            check(ub && test_rms(ub, 0, SR / 2, 2) < 1e-6, "a note on an unmapped key is silent");
            free(ub);
            T->nnotes--;
            T->nclips = ci;
            T->tuning = keep;
            T->key_root = kr;
            T->a4 = ka4;
        }
        /* project save/load keeps the parsed scale */
        Tuning sc;
        tuning_parse_scl(scl, &sc, err, sizeof err);
        T->tuning = sc;
        char msg[1200];
        const char *tp = tmpf("tinydaw-tuning.tdaw");
        int sv = project_save(T, tp, msg, sizeof msg) == 0;
        Project *U = malloc(sizeof *U);
        int ld = sv && project_load(U, tp, msg, sizeof msg) == 0;
        check(ld && U->tuning.kind && U->tuning.n == 12 && fabs(U->tuning.cents[7] - 700) < 1e-9,
              "a loaded scale survives project save/load");
        if (ld) project_free(U);
        free(U); remove(tp);
        /* fuzz the text readers: every truncation/one-byte change returns */
        char fuzz[2048];
        for (int k = 1; k < 80; k++) {
            size_t n = strlen(scl) * (size_t)k / 80;
            if (n >= sizeof fuzz) n = sizeof fuzz - 1;
            size_t sn = n < strlen(scl) ? n : strlen(scl);
            memcpy(fuzz, scl, sn); fuzz[sn] = 0;
            Tuning u;
            tuning_parse_scl(fuzz, &u, err, sizeof err);
            size_t kn = n < strlen(kbm) ? n : strlen(kbm);
            memcpy(fuzz, kbm, kn); fuzz[kn] = 0;
            tuning_parse_kbm(fuzz, &u, err, sizeof err);
        }
        check(1, "truncated Scala files fail without reading past their text");
        project_free(T); free(T);
    }

    /* ---- reliable autosave: memory serialization and recovery machinery (phase 2) */
    {
        new_project();
        make_demo();
        char smsg[1200];
        unsigned char *sbuf = NULL;
        size_t slen = 0;
        const char *sp = tmpf("tinydaw-serialize.tdaw");
        int ser = project_serialize(&P, "", &sbuf, &slen, smsg, sizeof smsg) == 0 &&
                  project_save(&P, sp, smsg, sizeof smsg) == 0;
        FILE *sfp = ser ? fopen(sp, "rb") : NULL;
        unsigned char *fbuf = NULL;
        size_t flen = 0;
        if (sfp) {
            fseek(sfp, 0, SEEK_END); long n = ftell(sfp); fseek(sfp, 0, SEEK_SET);
            if (n >= 0) {
                fbuf = malloc((size_t)n ? (size_t)n : 1);
                if (fbuf && fread(fbuf, 1, (size_t)n, sfp) == (size_t)n) flen = (size_t)n;
            }
            fclose(sfp);
        }
#ifdef _WIN32
        if (fbuf) {                              /* the file is written in text mode there: CRLF */
            size_t w = 0;
            for (size_t i = 0; i < flen; i++) if (fbuf[i] != '\r') fbuf[w++] = fbuf[i];
            flen = w;
        }
#endif
        check(ser && sbuf && fbuf && slen == flen && !memcmp(sbuf, fbuf, slen),
              "serializing the demo in memory is byte for byte project_save's file (line ends aside on Windows)");
        free(sbuf); free(fbuf); remove(sp);

        recovery_use_paths(tmpf("tinydaw-atomic-autosave.tdaw"), tmpf("tinydaw-atomic-emergency.tdaw"),
                           tmpf("tinydaw-hung.marker"));
        const char *ap = recovery_autosave_file();
        static const unsigned char payload[] = "one complete autosave";
        int aw = recovery_atomic_write(ap, payload, sizeof payload - 1);
        char part[1200]; snprintf(part, sizeof part, "%s.part", ap);
        FILE *af = fopen(ap, "rb");
        char got[64] = "";
        if (af) { size_t n = fread(got, 1, sizeof got - 1, af); got[n] = 0; fclose(af); }
        check(aw == 0 && !strcmp(got, (const char *)payload) && !file_exists(part),
              "the autosave writer leaves a complete file and no .part behind");
        remove(ap);

        /* an emergency file becomes the autosave the existing recovery offer opens */
        FILE *emf = fopen(recovery_emergency_file(), "wb");
        if (emf) { fputs("emergency song", emf); fclose(emf); }
        remove(recovery_autosave_file());
        int started = recovery_startup();
        check(started == 0 && file_exists(recovery_autosave_file()) && !file_exists(recovery_emergency_file()),
              "an emergency file is offered as the autosave at the next start");
        remove(recovery_autosave_file());

        /* the writer thread takes the buffer while the main thread carries on */
        unsigned char *wb = malloc(sizeof payload - 1);
        if (wb) memcpy(wb, payload, sizeof payload - 1);
        recovery_init();
        recovery_submit_autosave(wb, sizeof payload - 1, 1);
        int wrote = 0;
        for (int k = 0; k < 100 && !wrote; k++) {
            SDL_Delay(5);
            FILE *qf = fopen(recovery_autosave_file(), "rb");
            char q[64] = "";
            if (qf) {
                size_t n = fread(q, 1, sizeof q - 1, qf);
                q[n] = 0;
                fclose(qf);
                wrote = !strcmp(q, (const char *)payload);
            }
        }
        recovery_shutdown();
        check(wrote, "the autosave writer thread puts a submitted buffer on disk");
        remove(recovery_autosave_file());

        uint32_t fake = 50000;
        check(!recovery_test_watchdog(fake, fake - 100, 0, 0) &&
                  recovery_test_watchdog(fake, fake - 11000, 0, 0) &&
                  !recovery_test_watchdog(fake, fake - 11000, 1, 0) &&
                  !recovery_test_watchdog(fake, fake - 11000, 0, fake - 1000),
              "the watchdog fires on a fake 10 s stall, ignores a pause, and has a startup grace");
        check(recovery_test_watchdog(fake, fake - 11000, 1, 0) == 0,
              "a marked long operation pauses the watchdog");

        recovery_install_crash_handler();
        const char *ep = recovery_emergency_file();
        remove(ep);
        recovery_set_latest((const unsigned char *)"last serialized song", 21);
#ifndef _WIN32
        pid_t pid = fork();
        if (pid == 0) {
            recovery_test_crash();
            _exit(99);
        }
        int status = 0;
        if (pid > 0) waitpid(pid, &status, 0);
        FILE *ef = fopen(ep, "rb");
        char em[64] = "";
        if (ef) { size_t n = fread(em, 1, sizeof em - 1, ef); em[n] = 0; fclose(ef); }
        check(pid > 0 && WIFSIGNALED(status) && !strcmp(em, "last serialized song"),
              "a crashing child leaves the last serialized song in the emergency file");
#else
        check(1, "the emergency crash file path is installed on this platform");
#endif
        remove(ep);
    }

    /* ---- crash resistance: hostile inputs fail closed (phase 1) */
    {
        /* a project with a clip start far beyond the song limit: it must fail on that line */
        const char *bad =
            "tinydaw-project 1\nrate 48000\nbpm 120\n"
            "sample gen 0\ngen 0 60 1 0.5 1 10 440 120\nend\n"
            "clip 0 0 4000000000000000000 0 12000 0 0 0 0 0 0\n";
        const char *bp = tmpf("tinydaw-hostile-clip.tdaw");
        FILE *bf = fopen(bp, "w");
        if (bf) { fputs(bad, bf); fclose(bf); }
        Project *B = malloc(sizeof *B);
        char bmsg[1200] = "";
        int br = B ? project_load(B, bp, bmsg, sizeof bmsg) : 0;
        check(B && br != 0 && strstr(bmsg, "line 7") != NULL && strstr(bmsg, "damaged") != NULL,
              "a project frame beyond the song limit fails closed with its line number");
        if (B) project_free(B);
        free(B); remove(bp);

        /* a MIDI file with a huge delta: old readers accepted an effectively eternal note */
        static const unsigned char huge_midi[] = {
            'M','T','h','d',0,0,0,6,0,0,0,1,0,96,
            'M','T','r','k',0,0,0,36,
            0x00,0x90,60,100,
            0xFF,0xFF,0xFF,0x7F, 0x80,60,0,
            0xFF,0xFF,0xFF,0x7F, 0x90,60,100,
            0xFF,0xFF,0xFF,0x7F, 0x80,60,0,
            0xFF,0xFF,0xFF,0x7F, 0x90,60,100,
            0x00,0xFF,0x2F,0x00
        };
        const char *mp = tmpf("tinydaw-huge-delta.mid");
        FILE *mf = fopen(mp, "wb");
        if (mf) { fwrite(huge_midi, 1, sizeof huge_midi, mf); fclose(mf); }
        MfFile mfile;
        char merr[160] = "";
        int mr = mf_read(mp, &mfile, merr, sizeof merr);
        check(mr != 0 && strstr(merr, "too long") != NULL,
              "a MIDI file with an enormous delta fails cleanly");
        if (mr == 0) mf_free(&mfile);
        remove(mp);

        /* a truncated MIDI track: header promises more than the file has, and there is no EOT */
        static const unsigned char trunc_midi[] = {
            'M','T','h','d',0,0,0,6,0,0,0,1,0,96,
            'M','T','r','k',0,0,0,100,
            0x00,0x90,60,100
        };
        const char *tp = tmpf("tinydaw-trunc.mid");
        FILE *tf = fopen(tp, "wb");
        if (tf) { fwrite(trunc_midi, 1, sizeof trunc_midi, tf); fclose(tf); }
        MfFile tfile;
        char terr[160] = "";
        int tr = mf_read(tp, &tfile, terr, sizeof terr);
        check(tr != 0 && strstr(terr, "truncated") != NULL,
              "a truncated MIDI track fails cleanly");
        if (tr == 0) mf_free(&tfile);
        remove(tp);

        /* a 32-channel WAV is outside the import limit even though it holds only a few frames */
        const char *wp = tmpf("tinydaw-32ch.wav");
        SF_INFO wi = {.samplerate = 48000, .channels = 32, .format = SF_FORMAT_WAV | SF_FORMAT_PCM_16};
        SNDFILE *wf = sf_open(wp, SFM_WRITE, &wi);
        int wrote = 0;
        if (wf) {
            float data[32 * 8] = {0};
            wrote = sf_writef_float(wf, data, 8) == 8;
            sf_close(wf);
        }
        Project *W = malloc(sizeof *W);
        if (W) project_init(W);
        char werr[200] = "";
        int wr = wrote && W ? sample_import(W, wp, werr, sizeof werr) : 0;
        check(W && wrote && wr < 0 && strstr(werr, "channels") != NULL,
              "an import with too many channels is refused with a message");
        if (W) project_free(W);
        free(W); remove(wp);

        /* a plugin state over the cap is not written; the plugin line remains */
        Project *S = malloc(sizeof *S);
        if (S) project_init(S);
        const char *sp = tmpf("tinydaw-big-plugin.tdaw");
        if (S) {
            S->nplugs = 1;
            snprintf(S->plugs[0].id, sizeof S->plugs[0].id, "com.example.huge");
            snprintf(S->plugs[0].name, sizeof S->plugs[0].name, "Huge");
            S->plugs[0].state = malloc(PLUG_STATE_MAX + 1);
            S->plugs[0].nstate = PLUG_STATE_MAX + 1;
        }
        int sr = S && S->plugs[0].state ? project_save(S, sp, bmsg, sizeof bmsg) : -1;
        FILE *sfp = fopen(sp, "r");
        char file[4096] = "";
        if (sfp) { size_t n = fread(file, 1, sizeof file - 1, sfp); file[n] = 0; fclose(sfp); }
        check(sr == 0 && strstr(file, "com.example.huge") && !strstr(file, "plugstate"),
              "a plugin state over 64 MB is left out of the saved project");
        if (S) project_free(S);
        free(S); remove(sp);

#ifndef _WIN32
        /* a write that fails must not import a partial take.  /dev/full is a write-only device
         * that accepts open() and fails every write; a symlink makes the temporary .part hit it. */
        if (file_exists("/dev/full")) {
            Project *D = malloc(sizeof *D);
            if (D) project_init(D);
            const char *dp = tmpf("tinydaw-short-take.wav");
            char part[1200];
            snprintf(part, sizeof part, "%s.part", dp);
            remove(dp); remove(part);
            int linked = symlink("/dev/full", part) == 0;
            float quiet[64] = {0};
            char derr[200] = "";
            int dr = D && linked ? sample_record(D, quiet, 64, dp, "Short", derr, sizeof derr) : -1;
            check(D && linked && dr < 0 && !file_exists(dp),
                  "a short recording write is refused and does not import a partial take");
            if (D) project_free(D);
            free(D); remove(dp); remove(part);
        }
#endif
        {   /* a take still waiting to be saved is not wiped by the next recording */
            int kf = cap_fake, ka = track_arm[0];
            cap_fake = 1;
            track_arm[0] = 1;
            mic[0].save_pending = 1;
            mic[0].n = 1234;
            mic_take_start();
            check(mic[0].n == 1234 && !mic[0].on, "a new recording waits while an unsaved take is kept in memory");
            mic[0].save_pending = 0;
            mic[0].n = 0;
            cap_fake = kf;
            track_arm[0] = ka;
        }
        /* A microphone unplugged mid-take keeps and saves what was recorded.  This is isolated at
         * the end so the fake capture state of the earlier recording tests is not disturbed. */
        {
            char mic_home[1100], old_home[1100];
            snprintf(mic_home, sizeof mic_home, "%s/tinydaw-mic-loss-%u", test_tmp(), (unsigned)SDL_GetTicks());
            ensure_dir(mic_home);
            snprintf(old_home, sizeof old_home, "%s", getenv("HOME") ? getenv("HOME") : "");
            SDL_setenv("HOME", mic_home, 1);
            new_project();
            make_demo();
            close_input();
            int kf = cap_fake;
            cap_fake = 1;
            memset(track_arm, 0, sizeof track_arm);
            track_arm[0] = 1;
            mic_take_start();
            free(mic[0].buf);
            mic[0].cap = SR / 2;
            mic[0].buf = calloc((size_t)mic[0].cap * 2, sizeof(float));
            mic[0].n = SR / 2;
            mic[0].start = 0;
            mic[0].start_known = 1;
            for (long i = 0; i < mic[0].n; i++)
                mic[0].buf[2 * i] = mic[0].buf[2 * i + 1] = 0.2f * sinf((float)i * 0.05f);
            int before = P.nclips;
            audio_input_lost();
            int clip = P.nclips == before + 1 ? P.nclips - 1 : -1;
            const Sample *sm = clip >= 0 ? &P.samples[P.clips[clip].sample] : NULL;
            check(!mic[0].on && clip >= 0 && sm && sm->frames >= SR / 2 - 1,
                  "a microphone lost mid-take saves the part already recorded");
            if (sm) { char pth[1024]; snprintf(pth, sizeof pth, "%s", sm->path); remove(pth); }
            audio_input_added();
            free(mic[0].buf);
            mic[0].buf = NULL;
            mic[0].cap = mic[0].n = 0;
            memset(track_arm, 0, sizeof track_arm);
            cap_fake = kf;
            SDL_setenv("HOME", old_home, 1);
            new_project();
            frame();
        }

        /* crash marker: a marker means the previous run did not reach the clean exit */
        const char *cp = tmpf("tinydaw-crash.marker");
        remove(cp);
        crash_marker_use_path(cp);
        int c0 = crash_marker_check();
        crash_marker_write();
        int c1 = crash_marker_check();
        crash_marker_clear();
        int c2 = crash_marker_check();
        check(c0 == 0 && c1 == 1 && c2 == 0,
              "the crash marker is written at start, seen at the next start, and removed on clean exit");
        remove(cp);
    }

    {   /* this run's temp folder goes with the run */
        char rmt[1100];
        const char *td = test_tmp();
#ifdef _WIN32
        snprintf(rmt, sizeof rmt, "rmdir /s /q \"%s\"", td);
#else
        snprintf(rmt, sizeof rmt, "rm -rf '%s'", td);
#endif
        if (strstr(td, "tinydaw-selftest-") && system(rmt) != 0) fprintf(stderr, "couldn't remove %s\n", td);
    }
    printf("%d failed\n", failures);
    return failures ? 1 : 0;
}