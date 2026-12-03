/* SPDX-License-Identifier: MIT */
/* tinydaw: named workspace presets (Compose, Mix, Sound design, Live), the chooser shown when
 * there is no saved layout yet, and the preset name kept beside the layout in settings.conf.
 *
 * The dock model (`Workspace`, PaneSlot, ws_default/ws_save/ws_load, layout()) belongs to
 * feat-docks (docs/dock-contract.md). This file only fills the contract's arrays and calls the
 * contract's apply path; it does not add fields or panes. Until src/workspace.h lands, the
 * header carries the contract's struct and a small in-memory stand-in for save/load so this
 * branch builds and tests on its own. `src/workspace_presets.h` switches to the real header
 * automatically (__has_include), and the fallback then compiles away.
 *
 * MERGE HOOKS for feat-docks (do not fork these definitions):
 *  - ws_default() must be `wsp_default(w)`: Compose is the shipped layout, defined here once.
 *  - ws_load()/ws_save() keep the contract's signature; this file calls them only under the
 *    contract model. feat-docks' current branch instead splits in pixels and keeps `active[]`/
 *    `vis[]` in ui.h, so its load/apply path should call wsp_apply_state() (or ws_sync() after
 *    translating the shares) rather than growing a second apply path.
 *  - The centre is not in Workspace; Compose/Mix ask for the arrangement, Sound design asks
 *    for the piano roll (a pop-out, not a pane), Live sets the session view beside the layout.
 */
#include "workspace_presets.h"

/* The contract has no numeric minima: feat-docks' solver uses these at a 1280x720 window.
 * A preset is accepted only when its shares leave that much room. The solver may still clamp
 * on a smaller screen; the shares below are chosen to clear them at the reference size. */
#ifndef WS_LEFT_MIN
#define WS_LEFT_MIN 280
#endif
#ifndef WS_RIGHT_MIN
#define WS_RIGHT_MIN 300
#endif
#ifndef WS_BOTTOM_MIN
#define WS_BOTTOM_MIN 120
#endif
#ifndef WS_CENTER_MIN
#define WS_CENTER_MIN 360
#endif
#ifndef WS_RAIL_MIN
#define WS_RAIL_MIN 38
#endif
#ifndef WS_RAIL_MAX
#define WS_RAIL_MAX 88
#endif
#define WSP_REF_W 1280.0f
#define WSP_REF_H 720.0f
#define WSP_MIN_LEFT   ((float)WS_LEFT_MIN / WSP_REF_W)
#define WSP_MIN_RIGHT  ((float)WS_RIGHT_MIN / WSP_REF_W)
#define WSP_MIN_BOTTOM ((float)WS_BOTTOM_MIN / WSP_REF_H)
#define WSP_MIN_CENTER ((float)WS_CENTER_MIN / WSP_REF_W)
#define WSP_MAX_BOTTOM 0.35f             /* the arrangement keeps the larger part of the height */
#define WSP_EPS 0.01f

/* One preset: the contract's Workspace plus the centre it asks for. The centre is not part of
 * `Workspace` (the contract models docks only), so it rides beside it as metadata. */
typedef struct {
    const char *name, *key;
    int center;
    Workspace w;
} WspPreset;

static const WspPreset PRESETS[WSP_COUNT] = {
    /* Compose: the writing layout. Create on the left, Theory over Inspector on the right.
     * The centre is the arrangement, which is the app's main view (not a dock pane). */
    [WSP_COMPOSE] = {
        .name = "Compose", .key = "compose", .center = WSP_CENTER_ARRANGE,
        .w = {
            .ver = WORKSPACE_VER,
            .left = {{RI_SOUNDS, 1.00f}}, .nleft = 1,
            .right = {{RI_THEORY, 0.50f}, {RI_INSPECTOR, 0.50f}}, .nright = 2,
            .nbottom = 0,
            .railw = RAIL_W,
            .splitL = 0.24f, .splitR = 0.26f, .splitB = 0.00f,
        },
    },
    /* Mix: the mixer gets the larger left dock; Inspector alone on the right. */
    [WSP_MIX] = {
        .name = "Mix", .key = "mix", .center = WSP_CENTER_ARRANGE,
        .w = {
            .ver = WORKSPACE_VER,
            .left = {{RI_MIXER, 1.00f}}, .nleft = 1,
            .right = {{RI_INSPECTOR, 1.00f}}, .nright = 1,
            .nbottom = 0,
            .railw = RAIL_W,
            .splitL = 0.36f, .splitR = 0.24f, .splitB = 0.00f,
        },
    },
    /* Sound design: Create (its Synth/Voice tabs live inside that one pane), Plugins over
     * Inspector, Pads along the bottom. The piano roll is a pop-out window, not a dock pane,
     * so the centre stays the arrangement; see the report/merge notes. */
    [WSP_SOUND] = {
        .name = "Sound design", .key = "sound-design", .center = WSP_CENTER_ROLL,
        .w = {
            .ver = WORKSPACE_VER,
            .left = {{RI_SOUNDS, 1.00f}}, .nleft = 1,
            .right = {{RI_PLUGINS, 0.50f}, {RI_INSPECTOR, 0.50f}}, .nright = 2,
            .bottom = {{RI_PADS, 1.00f}}, .nbottom = 1,
            .railw = RAIL_W,
            .splitL = 0.24f, .splitR = 0.28f, .splitB = 0.22f,
        },
    },
    /* Live: Pads on the left, Drums along the bottom, Inspector on the right, the session
     * view in the centre (a mode, not a pane; applied beside the layout). */
    [WSP_LIVE] = {
        .name = "Live", .key = "live", .center = WSP_CENTER_SESSION,
        .w = {
            .ver = WORKSPACE_VER,
            .left = {{RI_PADS, 1.00f}}, .nleft = 1,
            .right = {{RI_INSPECTOR, 1.00f}}, .nright = 1,
            .bottom = {{RI_DRUMS, 1.00f}}, .nbottom = 1,
            .railw = RAIL_W,
            .splitL = 0.24f, .splitR = 0.24f, .splitB = 0.24f,
        },
    },
};

int wsp_apply_calls;                 /* both a preset and a restore go through wsp_apply_state */
static int wsp_current_ix = -1;      /* the preset the live layout still equals */
static char wsp_key_saved[24];       /* the name persisted next to the layout, "" if none */
static int wsp_choose_open;
SDL_Rect wsp_choose_r[WSP_COUNT];

const char *wsp_name(int i) { return PRESETS[i < 0 ? 0 : i >= WSP_COUNT ? WSP_COUNT - 1 : i].name; }
const char *wsp_key(int i) { return PRESETS[i < 0 ? 0 : i >= WSP_COUNT ? WSP_COUNT - 1 : i].key; }

int wsp_key_index(const char *key)
{
    if (!key || !*key) return -1;
    for (int i = 0; i < WSP_COUNT; i++)
        if (!strcmp(key, PRESETS[i].key)) return i;
    return -1;
}

void wsp_preset(int i, Workspace *w)
{
    if (!w) return;
    if (i < 0 || i >= WSP_COUNT) i = WSP_COMPOSE;
    *w = PRESETS[i].w;
}

/* The shipped default is the Compose preset: ws_default() is a one-line call to this (see the
 * fallback below, and feat-docks' workspace.c after the merge). No layout is written twice. */
void wsp_default(Workspace *w) { wsp_preset(WSP_COMPOSE, w); }

static int wsp_pane_ok(int pane) { return pane >= 0 && pane < WSP_PANE_COUNT; }

static int wsp_slots_ok(const PaneSlot *s, int n, int cap, int seen[WSP_PANE_COUNT])
{
    if (n < 0 || n > cap) return 0;
    float sum = 0;
    for (int i = 0; i < n; i++) {
        if (!wsp_pane_ok(s[i].pane) || seen[s[i].pane]) return 0;   /* one pane, one dock */
        seen[s[i].pane] = 1;
        if (!(s[i].frac > WSP_EPS) || s[i].frac > 1.0f + WSP_EPS) return 0;
        sum += s[i].frac;
    }
    return n == 0 || fabsf(sum - 1.0f) <= WSP_EPS;                  /* each dock's shares fill it */
}

/* Every preset must name only real panes, fill its arrays, keep the minimums and leave the
 * centre usable. The self-test calls this for all four; wsp_apply refuses an invalid one. */
int wsp_valid(int i)
{
    if (i < 0 || i >= WSP_COUNT) return 0;
    const Workspace *w = &PRESETS[i].w;
    int seen[WSP_PANE_COUNT] = {0};
    if (w->ver != WORKSPACE_VER) return 0;
    if (PRESETS[i].center < WSP_CENTER_ARRANGE || PRESETS[i].center > WSP_CENTER_SESSION) return 0;
    if (!wsp_slots_ok(w->left, w->nleft, 4, seen)) return 0;
    if (!wsp_slots_ok(w->right, w->nright, 4, seen)) return 0;
    if (!wsp_slots_ok(w->bottom, w->nbottom, 2, seen)) return 0;
    if (w->splitL < WSP_MIN_LEFT || w->splitR < WSP_MIN_RIGHT) return 0;
    if (w->splitL + w->splitR + WSP_MIN_CENTER > 1.0f + WSP_EPS) return 0;
    if (w->nbottom) {
        if (w->splitB < WSP_MIN_BOTTOM || w->splitB > WSP_MAX_BOTTOM) return 0;
    } else if (w->splitB != 0.0f) {
        return 0;
    }
    if (w->railw && (w->railw < WS_RAIL_MIN || w->railw > WS_RAIL_MAX)) return 0;
    return 1;
}

int wsp_same(const Workspace *a, const Workspace *b)
{
    if (!a || !b || a->ver != b->ver) return 0;
    if (a->nleft != b->nleft || a->nright != b->nright || a->nbottom != b->nbottom) return 0;
    if (a->railw != b->railw) return 0;
    if (fabsf(a->splitL - b->splitL) > 1e-4f || fabsf(a->splitR - b->splitR) > 1e-4f ||
        fabsf(a->splitB - b->splitB) > 1e-4f) return 0;
    for (int i = 0; i < a->nleft; i++)
        if (a->left[i].pane != b->left[i].pane || fabsf(a->left[i].frac - b->left[i].frac) > 1e-4f) return 0;
    for (int i = 0; i < a->nright; i++)
        if (a->right[i].pane != b->right[i].pane || fabsf(a->right[i].frac - b->right[i].frac) > 1e-4f) return 0;
    for (int i = 0; i < a->nbottom; i++)
        if (a->bottom[i].pane != b->bottom[i].pane || fabsf(a->bottom[i].frac - b->bottom[i].frac) > 1e-4f) return 0;
    return 1;
}

static int wsp_match(const Workspace *w)
{
    for (int i = 0; i < WSP_COUNT; i++)
        if (wsp_same(w, &PRESETS[i].w)) return i;
    return -1;
}

/* The single apply path. A preset and a restored layout both arrive here, so there is never a
 * second way to install a workspace. (The centre is preset metadata; a restored layout has no
 * centre in the contract, so it keeps the arrangement unless the restored layout equals a
 * preset, which supplies its centre.) */
void wsp_apply_state(const Workspace *w, int center)
{
    ws = *w;
#ifdef WSP_HAVE_WORKSPACE
    /* A contract-only preset leaves the header's additions zeroed. ws_sync() repairs them:
     * each non-empty dock opens, its first page becomes the active tab and the right column's
     * top dock is chosen, so the apply is visible in the model and what gets saved is valid. */
    ws_sync();
#endif
    session_view = center == WSP_CENTER_SESSION;
    wsp_apply_calls++;
    /* Merge note for feat-docks: its branch's model is a superset (WS_VER, active[], vis[],
     * split* in pixels). Hook the model's sync there: call ws_sync() and translate splitL/R/B
     * from shares to pixels after this assignment. The preset table stays the single source. */
}

int wsp_apply(int i)
{
    if (!wsp_valid(i)) return 0;
    wsp_apply_state(&PRESETS[i].w, PRESETS[i].center);
    wsp_current_ix = i;
    snprintf(wsp_key_saved, sizeof wsp_key_saved, "%s", PRESETS[i].key);
#ifndef WSP_DOCKS_MODEL
    ws_save(&ws);                    /* the layout, beside the name below */
#endif
    settings_save();                 /* persists the name through wsp_settings_line() */
    status("Workspace: %s (menu, or Ctrl+Alt+%d)", PRESETS[i].name, i + 1);
    return 1;
}

/* The apply half of a restore: a Workspace that came from ws_load() goes through the same
 * wsp_apply_state() a preset does. The self-test uses it directly, since headless settings are
 * not written; wsp_restore() below is load + this, with nothing in between. */
int wsp_restore_from(const Workspace *w)
{
    if (!w) return 0;
    int m = wsp_match(w);
    wsp_apply_state(w, m >= 0 ? PRESETS[m].center : WSP_CENTER_ARRANGE);
    wsp_current_ix = m;
    if (m >= 0) snprintf(wsp_key_saved, sizeof wsp_key_saved, "%s", PRESETS[m].key);
    else wsp_key_saved[0] = 0;
    return 1;
}

int wsp_restore(void)
{
#ifdef WSP_DOCKS_MODEL
    return 0;                        /* feat-docks' settings_load already installed the model */
#else
    Workspace w;
    if (!ws_load(&w)) return 0;
    return wsp_restore_from(&w);
#endif
}

int wsp_current(void) { return wsp_current_ix; }

/* A hand edit changes `ws` (a dock move, a splitter, a rail drag), so the layout is no longer
 * the preset: the tick goes and the saved name with it. Called each frame; cheap and once-only. */
int wsp_check_current(void)
{
    int m = wsp_match(&ws);
    if (m != wsp_current_ix) {
        wsp_current_ix = m;
        if (m >= 0) {
            snprintf(wsp_key_saved, sizeof wsp_key_saved, "%s", PRESETS[m].key);
        } else {
            int had = wsp_key_saved[0] != 0;
            wsp_key_saved[0] = 0;
            if (had) settings_save();   /* the cleared name is what a restart must read */
        }
    }
    return wsp_current_ix;
}

const char *wsp_saved_key(void) { return wsp_key_saved; }

int wsp_settings_line(char *buf, size_t n)
{
    if (!buf || n == 0 || !wsp_key_saved[0]) return 0;
    int k = wsp_key_index(wsp_key_saved);
    if (k < 0 || !wsp_same(&ws, &PRESETS[k].w)) {
        /* A layout edit can reach settings_save before the next frame's wsp_check_current();
         * never leave a stale name beside a layout that is no longer that preset. */
        wsp_key_saved[0] = 0;
        wsp_current_ix = -1;
        return 0;
    }
    int center = PRESETS[k].center;
    int l = snprintf(buf, n, "workspace_preset %s %d\n", wsp_key_saved, center);
    return l > 0 && (size_t)l < n ? l : 0;
}

void wsp_settings_read(const char *line)
{
    char key[24] = "";
    int center = WSP_CENTER_ARRANGE;
    if (!line || sscanf(line, "workspace_preset %23s %d", key, &center) < 1) return;
    if (wsp_key_index(key) < 0) return;
    snprintf(wsp_key_saved, sizeof wsp_key_saved, "%s", key);
}

void wsp_start(void)
{
    static Workspace w;
    int k = wsp_key_index(wsp_key_saved);
    if (k >= 0) {                    /* the layout on disk was this preset: put it back */
        wsp_apply_state(&PRESETS[k].w, PRESETS[k].center);
        wsp_current_ix = k;
        status("Workspace: %s. Switch it in the menu or with Ctrl+Alt+1..4.", PRESETS[k].name);
        return;
    }
#ifndef WSP_DOCKS_MODEL
    if (wsp_restore()) {
        int m = wsp_current_ix;
        if (m >= 0) status("Workspace: %s", PRESETS[m].name);
        else status("Workspace: a saved layout");
        return;
    }
#endif
    wsp_default(&w);                 /* nothing saved: the Compose default, and ask */
    wsp_apply_state(&w, PRESETS[WSP_COMPOSE].center);
    wsp_current_ix = WSP_COMPOSE;
    wsp_choose_open = 1;
    status("Choose a workspace to start from: it is remembered next time");
}

/* ---- the start-of-session chooser */

int wsp_chooser_is_open(void) { return wsp_choose_open; }
void wsp_chooser_show(void) { wsp_choose_open = 1; }
void wsp_chooser_hide(void) { wsp_choose_open = 0; }

void wsp_chooser_draw(void)
{
    if (!wsp_choose_open) return;
    int cw = 560, ch = 118 + WSP_COUNT * 42;
    if (cw > W - 40) cw = W - 40;
    if (ch > H - 40) ch = H - 40;
    if (cw < 240) cw = 240;
    SDL_Rect m = {(W - cw) / 2, (H - ch) / 2, cw, ch};
    fill(m, PANEL);
    outline(m, ACCENT);
    text_center((SDL_Rect){m.x + 14, m.y + 12, m.w - 28, font_h + 8}, "Choose a workspace", HEAD);
    text_center((SDL_Rect){m.x + 14, m.y + 14 + font_h + 8, m.w - 28, font_h + 4},
                "You can switch any time from the Windows menu, or with Ctrl+Alt+1..4.", DIM);
    int y = m.y + 18 + 2 * (font_h + 8);
    for (int i = 0; i < WSP_COUNT; i++) {
        wsp_choose_r[i] = (SDL_Rect){m.x + 20, y, m.w - 40, 34};
        if (button(wsp_choose_r[i], wsp_name(i), 0)) {
            wsp_apply(i);
            wsp_choose_open = 0;
        }
        y += 42;
    }
    if (lpress || rpress || wheel_x || wheel_y)  /* a modal: no click reaches the window behind */
        lpress = rpress = wheel_x = wheel_y = 0;
}

/* ---- until feat-docks' src/workspace.c lands: the contract's default and a stand-in store.
 * This is not a second persistence format; it only keeps the branch buildable and lets the
 * self-test drive the shared restore path. It disappears the moment workspace.h is present. */
#ifndef WSP_HAVE_WORKSPACE
Workspace ws;
void ws_default(Workspace *w) { wsp_default(w); }
static int ws_stand_in_saved;
static Workspace ws_stand_in;
int ws_save(const Workspace *w)
{
    if (!w) return 0;
    ws_stand_in = *w;
    ws_stand_in_saved = 1;
    return 1;
}
int ws_load(Workspace *w)
{
    if (!ws_stand_in_saved) {
        if (w) wsp_default(w);
        return 0;
    }
    if (w) *w = ws_stand_in;
    return 1;
}
#endif
