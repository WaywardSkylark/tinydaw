/* SPDX-License-Identifier: MIT */
/* tinydaw: the dockable workspace: the model, the solver, the docks and the centre's tabs.
 *
 * The rail opens docks; a dock is a tab row and one body at a time. Panes are not rewritten:
 * each body pass sets L.pane_x/L.pane_w/L.top/L.status around the pane's own draw function, to
 * the cell's body rect, and puts them back afterwards, exactly as pane_pop_draw does for a page
 * in a window of its own (there the body is the whole window). Panes therefore keep computing
 * absolute window coordinates, which is what lets a drag from the library reach a pad in another
 * dock; nothing in a pane body changes. */
#include "ui.h"

Workspace ws;
SDL_Rect ws_cell[WS_DOCKS], ws_body[WS_DOCKS], ws_center;
SDL_Rect ws_split[WS_SP_COUNT];
int insp_kind, insp_track;

int pane_extra[RI_COUNT];             /* no longer part of the layout: kept for old callers */
static int locked;
static int floating[RI_COUNT];        /* pages in a window of their own */
static int hidden_vis[WS_DOCKS];      /* what Ctrl+B put away */
/* weak so feat-inspector's src/inspector.c (which defines them strongly) replaces them at merge */
__attribute__((weak)) int inspector_scroll, inspector_content_h;
static int parse_ok;                  /* the workspace block's header has vouched for its lines */
static void ws_add_home(int pane);

/* ---------------------------------------------------------------- the model */

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

void ws_default(Workspace *w)
{
    memset(w, 0, sizeof *w);
    w->ver = WORKSPACE_VER;
    /* The Compose preset (src/workspace_presets.c, feat-wspresets), field for field: Create on
     * the left, Theory over the Inspector on the right, the arrangement in the middle. The other
     * pages are one rail click away and go into the dock they belong to. */
    w->left[0] = (PaneSlot){RI_SOUNDS, 1.0f};
    w->nleft = 1;
    w->right[0] = (PaneSlot){RI_THEORY, 0.5f};
    w->right[1] = (PaneSlot){RI_INSPECTOR, 0.5f};
    w->nright = 2;
    w->nrtop = 1;                     /* extension: index 0 is the right column's top dock */
    w->nbottom = 0;
    w->railw = RAIL_W;
    w->splitL = 0.24f;                /* shares of the window, so a saved layout scales with it */
    w->splitR = 0.26f;
    w->splitB = 0.0f;
    w->splitV = 0.6f;
    w->active[WS_LEFT] = RI_SOUNDS;
    w->active[WS_RIGHT] = RI_THEORY;
    w->active[WS_RIGHT_BOTTOM] = RI_INSPECTOR;
    w->active[WS_BOTTOM] = -1;
    for (int d = 0; d < WS_DOCKS; d++) w->vis[d] = 1;
}

const char *ws_pane_name(int pane)
{
    if (pane >= 0 && pane < RI_COUNT) return RAIL_NAME[pane];
    return "?";
}

int ws_home(int pane)
{
    switch (pane) {
    case RI_SOUNDS: case RI_THEORY: case RI_PLUGINS: case RI_DRUMS: return WS_LEFT;
    case RI_MIXER: case RI_VISUAL: case RI_SETTINGS: return WS_RIGHT;
    case RI_INSPECTOR: return WS_RIGHT_BOTTOM;
    case RI_PADS: return WS_BOTTOM;
    }
    return WS_LEFT;
}

static PaneSlot *dock_slots(int d, int *n)
{
    switch (d) {
    case WS_LEFT: *n = ws.nleft; return ws.left;
    case WS_RIGHT: *n = ws.nrtop; return ws.right;
    case WS_RIGHT_BOTTOM: *n = ws.nright - ws.nrtop; return ws.right + ws.nrtop;
    case WS_BOTTOM: *n = ws.nbottom; return ws.bottom;
    }
    *n = 0;
    return NULL;
}

static int dock_cap(int d) { return d == WS_LEFT ? 4 : d == WS_BOTTOM ? 2 : 4; }

int ws_dock_of(int pane)
{
    for (int d = 0; d < WS_DOCKS; d++) {
        int n;
        PaneSlot *s = dock_slots(d, &n);
        for (int i = 0; i < n; i++)
            if (s[i].pane == pane) return d;
    }
    return -1;
}

int ws_floating(int pane) { return pane >= 0 && pane < RI_COUNT && floating[pane]; }


/* equal shares for a dock's tabs, and a valid active tab */
static void ws_normalize(int d)
{
    int n;
    PaneSlot *s = dock_slots(d, &n);
    if (!s) return;
    if (n > dock_cap(d)) n = dock_cap(d);
    for (int i = 0; i < n; i++) s[i].frac = 1.0f / (n ? n : 1);
    int a = ws.active[d], ok = 0;
    for (int i = 0; i < n; i++) ok |= s[i].pane == a;
    if (!ok) ws.active[d] = n ? s[0].pane : -1;
}

void ws_remove(int pane)
{
    int d = ws_dock_of(pane);
    if (d < 0) return;
    if (d == WS_RIGHT || d == WS_RIGHT_BOTTOM) {     /* one array for both right docks */
        int idx = -1;
        for (int i = 0; i < ws.nright; i++)
            if (ws.right[i].pane == pane) {
                idx = i;
                break;
            }
        if (idx < 0) return;
        memmove(&ws.right[idx], &ws.right[idx + 1], (size_t)(ws.nright - idx - 1) * sizeof ws.right[0]);
        ws.nright--;
        if (idx < ws.nrtop) ws.nrtop--;
        ws_normalize(WS_RIGHT);
        ws_normalize(WS_RIGHT_BOTTOM);
        return;
    }
    int n;
    PaneSlot *s = dock_slots(d, &n);
    for (int i = 0; i < n; i++)
        if (s[i].pane == pane) {
            memmove(&s[i], &s[i + 1], (size_t)(n - i - 1) * sizeof *s);
            if (d == WS_LEFT) ws.nleft--;
            else ws.nbottom--;
            ws_normalize(d);
            return;
        }
}

/* put a pane in a dock at `index` (-1: the end of that dock), removing it from wherever it was */
int ws_move(int pane, int dock, int index)
{
    if (pane < 0 || pane >= RI_COUNT) return 0;
    if (dock != WS_LEFT && dock != WS_RIGHT && dock != WS_RIGHT_BOTTOM && dock != WS_BOTTOM) return 0;
    int from = ws_dock_of(pane);
    if (from == dock) {                    /* already there: just pick its tab */
        ws.active[dock] = pane;
        ws.vis[dock] = 1;
        ws_sync();
        return 1;
    }
    if (dock == WS_RIGHT || dock == WS_RIGHT_BOTTOM) {
        if (ws.nright >= 4) return 0;
    } else if (dock == WS_LEFT) {
        if (ws.nleft >= 4) return 0;
    } else if (ws.nbottom >= 2) return 0;
    ws_remove(pane);
    int ok = 0;
    if (dock == WS_RIGHT || dock == WS_RIGHT_BOTTOM) {
        int at;
        if (dock == WS_RIGHT) {
            at = index < 0 ? ws.nrtop : clampi(index, 0, ws.nrtop);
            memmove(&ws.right[at + 1], &ws.right[at], (size_t)(ws.nright - at) * sizeof ws.right[0]);
            ws.right[at] = (PaneSlot){pane, 1.0f};
            ws.nright++;
            ws.nrtop++;
        } else {
            at = index < 0 ? ws.nright : clampi(index, ws.nrtop, ws.nright);
            memmove(&ws.right[at + 1], &ws.right[at], (size_t)(ws.nright - at) * sizeof ws.right[0]);
            ws.right[at] = (PaneSlot){pane, 1.0f};
            ws.nright++;
        }
        ok = 1;
    } else if (dock == WS_LEFT) {
        int at = index < 0 ? ws.nleft : clampi(index, 0, ws.nleft);
        memmove(&ws.left[at + 1], &ws.left[at], (size_t)(ws.nleft - at) * sizeof ws.left[0]);
        ws.left[at] = (PaneSlot){pane, 1.0f};
        ws.nleft++;
        ok = 1;
    } else {
        int at = index < 0 ? ws.nbottom : clampi(index, 0, ws.nbottom);
        memmove(&ws.bottom[at + 1], &ws.bottom[at], (size_t)(ws.nbottom - at) * sizeof ws.bottom[0]);
        ws.bottom[at] = (PaneSlot){pane, 1.0f};
        ws.nbottom++;
        ok = 1;
    }
    if (ok) {
        ws.active[dock] = pane;
        ws.vis[dock] = 1;
        ws_normalize(dock);
        ws_sync();
    }
    return ok;
}

/* a pane that is nowhere goes into its home dock, or the first dock with room (a page is always
 * one rail click away, so it must never be impossible to show) */
static void ws_place(int pane)
{
    if (ws_dock_of(pane) >= 0) return;
    int home = ws_home(pane);
    int order[5] = {home, WS_LEFT, WS_RIGHT, WS_BOTTOM, WS_RIGHT_BOTTOM};
    for (int k = 0; k < WS_DOCKS; k++) {
        int d = order[k], room;
        if (d == WS_LEFT) room = ws.nleft < 4;
        else if (d == WS_BOTTOM) room = ws.nbottom < 2;
        else room = ws.nright < 4;
        if (room && ws_move(pane, d, -1)) return;
    }
}
static void ws_add_home(int pane) { ws_place(pane); }

void ws_show(int pane)
{
    if (pane < 0 || pane >= RI_COUNT) return;
    if (floating[pane]) {
        pane_pop_close(pane);
        floating[pane] = 0;
    }
    int d = ws_dock_of(pane);
    if (d < 0) {
        ws_place(pane);
        d = ws_dock_of(pane);
    }
    if (d >= 0) {
        ws.active[d] = pane;
        ws.vis[d] = 1;
    }
    if (pane < RI_COUNT) last_panel = pane;
    ws_sync();
}

void ws_toggle(int pane)
{
    if (pane < 0 || pane >= RI_COUNT) return;
    if (floating[pane]) {                 /* its window: bring it back into its dock */
        ws_show(pane);
        return;
    }
    int d = ws_dock_of(pane);
    if (d < 0) {
        ws_place(pane);                /* its dock closed or it was not in the layout: open it */
        d = ws_dock_of(pane);
        if (d >= 0) {
            ws.active[d] = pane;
            ws.vis[d] = 1;
            if (pane < RI_COUNT) last_panel = pane;
            ws_sync();
        }
        return;
    }
    if (ws.vis[d] && ws.active[d] == pane) {
        ws.vis[d] = 0;                    /* the page already in front: the dock folds away */
    } else {
        ws.active[d] = pane;
        ws.vis[d] = 1;
        last_panel = pane;
    }
    ws_sync();
}

void ws_toggle_dock(int dock)
{
    if (dock < 0 || dock >= WS_DOCKS) return;
    if (dock == WS_RIGHT && ws.vis[WS_RIGHT] && !ws.vis[WS_RIGHT_BOTTOM]) { /* a closed column opens */
        ws.vis[WS_RIGHT] = 1;
    } else if (dock == WS_RIGHT_BOTTOM && ws.vis[WS_RIGHT_BOTTOM] && !ws.vis[WS_RIGHT]) {
        ws.vis[WS_RIGHT_BOTTOM] = 1;
    } else {
        ws.vis[dock] = !ws.vis[dock];
    }
    ws_sync();
}

void ws_hide_dock(int dock)
{
    if (dock >= 0 && dock < WS_DOCKS) {
        ws.vis[dock] = 0;
        ws_sync();
    }
}

void ws_float(int pane)
{
    if (pane < 0 || pane >= RI_COUNT) return;
    ws_remove(pane);
    floating[pane] = 1;
    ws_sync();
    pane_pop_open(pane);
}

void ws_float_ended(int pane)
{
    if (pane < 0 || pane >= RI_COUNT) return;
    floating[pane] = 0;
    ws_add_home(pane);
    ws_sync();
}

void ws_reset(void)
{
    int lock = locked;
    ws_default(&ws);
    locked = lock;
    memset(floating, 0, sizeof floating);
    memset(hidden_vis, 0, sizeof hidden_vis);
    for (int i = 0; i < RI_COUNT; i++) *RAIL_FLAG[i] = 0;
    ws_sync();
}

/* A preset (feat-wspresets) assigns a contract-only Workspace: no nrtop, active or vis, so the
 * right column looks like one dock and every dock says "Create". Repair that here, where both the
 * preset path and a hand-assigned model pass: infer the right split when there is none, give each
 * dock a page it actually holds, and show the docks the preset filled. A Ctrl+B'd layout (all vis
 * 0 but every active page valid) is left hidden, which is the case this must not reopen. */
static int pane_in_dock(int d, int pane)
{
    int n;
    PaneSlot *s = dock_slots(d, &n);
    for (int i = 0; i < n; i++)
        if (s[i].pane == pane) return 1;
    return 0;
}

static void ws_repair(void)
{
    if (ws.ver != WORKSPACE_VER) ws_default(&ws);
    if (ws.nrtop <= 0 && ws.nright >= 2) ws.nrtop = ws.nright - 1;
    if (ws.nrtop > ws.nright) ws.nrtop = ws.nright;
    int unset = 1;
    for (int d = 0; d < WS_DOCKS; d++) unset &= !ws.vis[d];
    if (unset) {                            /* a contract-only preset leaves every active 0 too */
        int zeroed = 1;
        for (int d = 0; d < WS_DOCKS; d++) {
            int n;
            dock_slots(d, &n);
            if (n > 0 && ws.active[d] != 0) zeroed = 0;
        }
        unset = zeroed;
    }
    for (int d = 0; d < WS_DOCKS; d++) {
        int n;
        PaneSlot *s = dock_slots(d, &n);
        if (n <= 0) {
            ws.active[d] = -1;
            continue;
        }
        if (unset) ws.vis[d] = 1;          /* a preset's docks are all open */
        if (ws.active[d] < 0 || !pane_in_dock(d, ws.active[d])) ws.active[d] = s[0].pane;
    }
}

void ws_sync(void)
{
    ws_repair();
    if (ws.ver != WORKSPACE_VER) ws_default(&ws);
    for (int i = 0; i < RI_COUNT; i++) *RAIL_FLAG[i] = 0;
    for (int d = 0; d < WS_DOCKS; d++) {
        int n;
        PaneSlot *s = dock_slots(d, &n);
        if (!ws.vis[d] || n <= 0) continue;
        int a = ws.active[d], ok = 0;
        for (int i = 0; i < n; i++) ok |= s[i].pane == a;
        if (!ok) a = ws.active[d] = s[0].pane;
        if (a >= 0 && a < RI_COUNT) *RAIL_FLAG[a] = 1;
    }
}

/* A loaded model can't duplicate a page or name one this build doesn't have. A page that is not
 * in a dock is not an error: the rail puts it back in the dock it belongs to, which is how the
 * Compose preset leaves the Mixer, Pads and the rest one click away. */
static void ws_validate(Workspace *w)
{
    Workspace save = ws;
    int seen[RI_COUNT];
    ws = *w;
    memset(seen, 0, sizeof seen);
    for (int d = 0; d < WS_DOCKS; d++) {
        int n;
        PaneSlot *s = dock_slots(d, &n);
        for (int k = 0; k < n; k++) {
            int p = s[k].pane;
            int keep = p >= 0 && p < RI_COUNT && !seen[p];
            if (keep) {
                seen[p] = 1;
                continue;
            }
            /* (the top right dock shares right[] with the lower one after it: its whole tail moves up) */
            int after = d == WS_RIGHT ? ws.nright - k - 1 : n - k - 1;
            memmove(&s[k], &s[k + 1], (size_t)after * sizeof *s);
            n--;
            if (d == WS_LEFT) ws.nleft = n;
            else if (d == WS_RIGHT) { ws.nrtop = n; ws.nright--; }
            else if (d == WS_RIGHT_BOTTOM) ws.nright--;
            else ws.nbottom = n;
            k--;
        }
    }
    if (ws.nrtop < 0) ws.nrtop = 0;
    if (ws.nrtop > ws.nright) ws.nrtop = ws.nright;
    for (int d = 0; d < WS_DOCKS; d++) ws_normalize(d);
    for (int d = 0; d < WS_DOCKS; d++) {
        if (ws.active[d] < 0 && ws.vis[d]) ws.vis[d] = 0;
    }
    *w = ws;
    ws = save;
    ws_sync();
}

void ws_setup(void)
{
    if (ws.ver != WORKSPACE_VER) ws_default(&ws);
    ws_validate(&ws);
    ws_sync();
}

/* ---------------------------------------------------------------- persistence */

int ws_format(const Workspace *w, char *buf, size_t n)
{
    size_t used;
    int l = snprintf(buf, n, "workspace ver=%d rail=%d splitL=%.4f splitR=%.4f splitB=%.4f splitV=%.4f nrtop=%d "
                     "active=%d,%d,%d,%d vis=%d,%d,%d,%d\n",
                     WORKSPACE_VER, w->railw, w->splitL, w->splitR, w->splitB, w->splitV, w->nrtop,
                     w->active[WS_LEFT], w->active[WS_RIGHT], w->active[WS_RIGHT_BOTTOM], w->active[WS_BOTTOM],
                     w->vis[WS_LEFT], w->vis[WS_RIGHT], w->vis[WS_RIGHT_BOTTOM], w->vis[WS_BOTTOM]);
    if (l < 0) return 0;
    used = (size_t)l < n ? (size_t)l : n ? n - 1 : 0;
    for (int part = 0; part < 3; part++) {
        const char *tag = part == 0 ? "left" : part == 1 ? "right" : "bottom";
        int cnt = part == 0 ? w->nleft : part == 1 ? w->nright : w->nbottom;
        const PaneSlot *s = part == 0 ? w->left : part == 1 ? w->right : w->bottom;
        if (cnt > 4) cnt = 4;
        l = snprintf(buf + used, n - used, "workspace_%s %d", tag, cnt);
        for (int i = 0; i < cnt; i++)
            l += snprintf(buf + used + l, n - used - (size_t)l, " %d:%.4f", s[i].pane, s[i].frac);
        l += snprintf(buf + used + l, n - used - (size_t)l, "\n");
        if (l > 0 && used + (size_t)l < n) used += (size_t)l;
    }
    return (int)used;
}

static int parse_slots(const char *line, const char *tag, PaneSlot *out, int max, int *count)
{
    char key[32];
    snprintf(key, sizeof key, "%s ", tag);
    size_t k = strlen(key);
    if (strncmp(line, key, k)) return 0;
    int n = 0;
    const char *p = line + k;
    {
        char *end = NULL;
        long declared = strtol(p, &end, 10);
        (void)declared;
        if (end == p) return 0;
        p = end;
        while (*p == ' ') p++;
    }
    while (*p && n < max) {
        char *end = NULL;
        long pane = strtol(p, &end, 10);
        if (end == p || *end != ':') break;
        p = end + 1;
        float f = strtof(p, &end);
        if (end == p) break;
        p = end;
        if (pane < 0 || pane >= RI_COUNT) break;
        out[n++] = (PaneSlot){(int)pane, f};
        while (*p == ' ') p++;
    }
    *count = n;
    return 1;
}

/* one line into `t`; *ok is the block's header state (a bad ver makes the rest ignored) */
static int parse_line_into(Workspace *t, const char *line, int *ok)
{
    if (!strncmp(line, "workspace ver=", 14)) {
        int ver = 0, railw = 0, nrt = 0;
        float sl = 0, sr = 0, sb = 0, sv = 0;
        int a0 = -1, a1 = -1, a2 = -1, a3 = -1, v0 = 0, v1 = 0, v2 = 0, v3 = 0;
        int n = sscanf(line, "workspace ver=%d rail=%d splitL=%f splitR=%f splitB=%f splitV=%f nrtop=%d "
                       "active=%d,%d,%d,%d vis=%d,%d,%d,%d",
                       &ver, &railw, &sl, &sr, &sb, &sv, &nrt, &a0, &a1, &a2, &a3, &v0, &v1, &v2, &v3);
        if (n != 15 || ver != WORKSPACE_VER) {   /* an unknown layout: the default, never a guess */
            ws_default(t);
            *ok = 0;
            return 0;
        }
        t->railw = railw == 0 ? 0 : clampi(railw, WS_RAIL_MIN, WS_RAIL_MAX);
        t->splitL = sl < 0.05f ? 0.05f : sl > 0.8f ? 0.8f : sl;
        t->splitR = sr < 0.05f ? 0.05f : sr > 0.8f ? 0.8f : sr;
        t->splitB = sb < 0.05f ? 0.05f : sb > 0.8f ? 0.8f : sb;
        t->splitV = sv < 0 ? 0 : sv > 1 ? 1 : sv;
        t->nrtop = clampi(nrt, 0, 4);
        t->active[WS_LEFT] = a0;
        t->active[WS_RIGHT] = a1;
        t->active[WS_RIGHT_BOTTOM] = a2;
        t->active[WS_BOTTOM] = a3;
        t->vis[WS_LEFT] = v0 != 0;
        t->vis[WS_RIGHT] = v1 != 0;
        t->vis[WS_RIGHT_BOTTOM] = v2 != 0;
        t->vis[WS_BOTTOM] = v3 != 0;
        *ok = 1;
        return 1;
    }
    if (!strncmp(line, "workspace_lock", 14)) return 1;
    if (!*ok) return 0;
    if (parse_slots(line, "workspace_left", t->left, 4, &t->nleft)) {
        t->nleft = clampi(t->nleft, 0, 4);
        return 1;
    }
    if (parse_slots(line, "workspace_right", t->right, 4, &t->nright)) {
        t->nright = clampi(t->nright, 0, 4);
        t->nrtop = clampi(t->nrtop, 0, t->nright);
        return 1;
    }
    if (parse_slots(line, "workspace_bottom", t->bottom, 2, &t->nbottom)) {
        t->nbottom = clampi(t->nbottom, 0, 2);
        return 1;
    }
    return 0;
}

int ws_parse_line(const char *line)
{
    int r = parse_line_into(&ws, line, &parse_ok);
    return parse_ok ? r : 0;
}

int ws_save(const Workspace *w)
{
    if (headless) return 1;
    Workspace keep = ws;
    if (w != &ws && w) ws = *w;
    settings_save();
    ws = keep;
    return 1;
}

int ws_load(Workspace *w)
{
    if (!w) return 0;
    ws_default(w);
    FILE *f = fopen(settings_file(), "r");
    if (!f) return 0;
    Workspace t;
    ws_default(&t);
    int ok = 0, saw = 0;
    char line_[512];
    while (fgets(line_, sizeof line_, f)) {
        line_[strcspn(line_, "\r\n")] = 0;
        if (!strncmp(line_, "workspace ver=", 14)) saw = 1;
        if (!strncmp(line_, "workspace", 9)) parse_line_into(&t, line_, &ok);
    }
    fclose(f);
    if (!saw || !ok) {                    /* no block, or a version this build can't read */
        ws_default(w);
        return 0;
    }
    ws_validate(&t);
    *w = t;
    return 1;
}

/* ---------------------------------------------------------------- locked */

void ws_locked(int on) { locked = on ? 1 : 0; }
int ws_is_locked(void) { return locked; }

/* ---------------------------------------------------------------- the old entry points */

int panel_shown(int which) { return which >= 0 && which < RI_COUNT && *RAIL_FLAG[which]; }

int panel_focused(void)
{
    for (int i = 0; i < RI_COUNT; i++)
        if (*RAIL_FLAG[i]) return i;
    return -1;
}

void open_panel(int which) { ws_toggle(which); settings_save(); }
void show_panel(int which) { ws_show(which); settings_save(); }
void open_beside(int which) { ws_show(which); settings_save(); }   /* the two-panel system is gone */

void panes_hide_toggle(void)
{
    int any = 0;
    for (int d = 0; d < WS_DOCKS; d++) any |= ws.vis[d];
    for (int d = 0; d < WS_DOCKS; d++) {
        if (any) {
            hidden_vis[d] = ws.vis[d];
            ws.vis[d] = 0;
        } else {
            ws.vis[d] = hidden_vis[d] || ws.vis[d];
        }
    }
    if (!any) {
        int d = ws_dock_of(last_panel >= 0 ? last_panel : RI_SOUNDS);
        if (d >= 0) ws.vis[d] = 1;
    }
    ws_sync();
}

/* ---------------------------------------------------------------- solving the model into rects */

void ws_solve(void)
{
    ws_repair();
    int top = UI_TOP, status = 26;
    int rail = ws.railw <= 0 ? 0 : clampi(ws.railw, WS_RAIL_MIN, WS_RAIL_MAX);
    int colh = H - top - status;
    if (colh < 1) colh = 1;
    int lvis = ws.vis[WS_LEFT] && ws.nleft > 0;
    int nrtop = ws.vis[WS_RIGHT] ? ws.nrtop : 0;
    int nrbot = ws.vis[WS_RIGHT_BOTTOM] ? ws.nright - ws.nrtop : 0;
    int rvis = nrtop + nrbot > 0;
    int bvis = ws.vis[WS_BOTTOM] && ws.nbottom > 0;
    int lw = lvis ? clampi((int)(ws.splitL * W), WS_LEFT_MIN, W / 2) : 0;
    int rw = rvis ? clampi((int)(ws.splitR * W), WS_RIGHT_MIN, W / 2) : 0;
    int fixed = W - rail - (rail ? WS_GAP : 0) - (lvis ? WS_GAP : 0) - (rvis ? WS_GAP : 0);
    int cw = fixed - lw - rw;
    if (cw < WS_CENTER_MIN) {             /* the arrangement gets its room back from the docks */
        int need = WS_CENTER_MIN - cw;
        int give = rw - WS_RIGHT_MIN;
        if (give > 0) {
            int d = give < need ? give : need;
            rw -= d;
            need -= d;
        }
        give = lw - WS_LEFT_MIN;
        if (give > 0) {
            int d = give < need ? give : need;
            lw -= d;
            need -= d;
        }
        cw = fixed - lw - rw;
        if (cw < 1) cw = 1;
    }
    int x = rail + (rail ? WS_GAP : 0);
    memset(ws_cell, 0, sizeof ws_cell);
    memset(ws_split, 0, sizeof ws_split);
    if (rail > 0) ws_split[WS_SP_RAIL] = (SDL_Rect){rail, top, WS_GAP, colh};
    if (lvis) {
        ws_cell[WS_LEFT] = (SDL_Rect){x, top, lw, colh};
        ws_split[WS_SP_LEFT] = (SDL_Rect){x + lw, top, WS_GAP, colh};
        x += lw + WS_GAP;
    }
    int cx = x, right_x = W - rw;
    if (rvis) ws_split[WS_SP_RIGHT] = (SDL_Rect){right_x - WS_GAP, top, WS_GAP, colh};
    int cright = rvis ? right_x - WS_GAP : W;
    int cw2 = cright - cx;
    if (cw2 < 1) cw2 = 1;
    int bh = bvis ? clampi((int)(ws.splitB * H), WS_BOTTOM_MIN, colh / 2) : 0;
    int cbottom = top + colh;
    if (bvis) {
        ws_cell[WS_BOTTOM] = (SDL_Rect){cx, top + colh - bh, cw2, bh};
        ws_split[WS_SP_BOTTOM] = (SDL_Rect){cx, top + colh - bh - WS_GAP, cw2, WS_GAP};
        cbottom -= bh + WS_GAP;
    }
    ws_center = (SDL_Rect){cx, top + WS_TAB_H, cw2, cbottom - (top + WS_TAB_H)};
    if (ws_center.h < 1) ws_center.h = 1;
    if (rvis) {
        if (nrtop && nrbot) {
            int def = ws.splitV > 0 ? (int)(ws.splitV * colh) : colh * 3 / 5;
            int rh = clampi(def, WS_RTOP_MIN, colh - WS_GAP - WS_RBOT_MIN);
            ws_cell[WS_RIGHT] = (SDL_Rect){right_x, top, rw, rh};
            ws_split[WS_SP_V] = (SDL_Rect){right_x, top + rh, rw, WS_GAP};
            ws_cell[WS_RIGHT_BOTTOM] = (SDL_Rect){right_x, top + rh + WS_GAP, rw, colh - rh - WS_GAP};
            if (ws_cell[WS_RIGHT_BOTTOM].h < 1) ws_cell[WS_RIGHT_BOTTOM].h = 1;
        } else if (nrtop) {
            ws_cell[WS_RIGHT] = (SDL_Rect){right_x, top, rw, colh};
        } else {
            ws_cell[WS_RIGHT_BOTTOM] = (SDL_Rect){right_x, top, rw, colh};
        }
    }
    for (int d = 0; d < WS_DOCKS; d++) {
        SDL_Rect c = ws_cell[d];
        int n;
        dock_slots(d, &n);
        ws_body[d] = (SDL_Rect){c.x, c.y + WS_TAB_H, c.w, c.h - WS_TAB_H};
        if (ws_body[d].h < 1) ws_body[d].h = 1;
        if (!ws.vis[d] || n <= 0) memset(&ws_body[d], 0, sizeof ws_body[d]);
    }
    /* the geometry the panes and the older code were written against */
    L.pane_x = lvis ? ws_body[WS_LEFT].x : 0;
    L.pane_w = lvis ? ws_body[WS_LEFT].w : 0;
    L.pane2_x = rvis ? ws_body[WS_RIGHT].x : 0;
    L.pane2_w = rvis ? ws_body[WS_RIGHT].w : 0;
    L.left = ws_center.x;
    L.tl_x = L.left + L.head;
    L.tl_w = ws_center.w - L.head;
    if (L.tl_w < 1) L.tl_w = 1;
    L.right = ws_center.x + ws_center.w;
    L.bottom = ws_center.y + ws_center.h;
}

int ws_min_width(void)
{
    int w = (ws.railw > 0 ? clampi(ws.railw, WS_RAIL_MIN, WS_RAIL_MAX) : 0) + WS_GAP + WS_CENTER_MIN;
    if (ws.nleft > 0) w += WS_LEFT_MIN + WS_GAP;
    if (ws.nright > 0) w += WS_RIGHT_MIN + WS_GAP;
    return w;
}

/* ---------------------------------------------------------------- splitters */

static int sdrag = -1;
static int sd0[WS_SP_COUNT], sd_x, sd_y;

static int split_at(int x, int y)
{
    for (int i = 0; i < WS_SP_COUNT; i++) {
        SDL_Rect r = ws_split[i];
        if (r.w <= 0 || r.h <= 0) continue;
        if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) return i;
    }
    return -1;
}

static void split_input(void)
{
    int over = (locked || sdrag >= 0) ? -1 : split_at(mx, my);
    if (sdrag < 0 && over >= 0 && lpress && drag.kind == D_NONE) {
        sdrag = over;
        sd_x = mx;
        sd_y = my;
        sd0[WS_SP_RAIL] = ws.railw;
        sd0[WS_SP_LEFT] = ws_cell[WS_LEFT].w;
        sd0[WS_SP_RIGHT] = ws_cell[WS_RIGHT].w > 0 ? ws_cell[WS_RIGHT].w : ws_cell[WS_RIGHT_BOTTOM].w;
        sd0[WS_SP_BOTTOM] = ws_cell[WS_BOTTOM].h;
        sd0[WS_SP_V] = ws_cell[WS_RIGHT].h;
        drag.kind = D_SPLIT;
        lpress = 0;
    }
    if (sdrag >= 0) {
        if (!ldown) {
            sdrag = -1;
            drag.kind = D_NONE;
            settings_save();
        } else {
            int dx = mx - sd_x, dy = my - sd_y, colh = H - UI_TOP - L.status;
            switch (sdrag) {
            case WS_SP_RAIL:
                ws.railw = clampi(sd0[WS_SP_RAIL] + dx, WS_RAIL_MIN, WS_RAIL_MAX);
                break;
            case WS_SP_LEFT: {
                int maxl = (ws_cell[WS_RIGHT].w ? ws_cell[WS_RIGHT].x : W) - ws_cell[WS_LEFT].x - 2 * WS_GAP - WS_CENTER_MIN;
                if (maxl < WS_LEFT_MIN) maxl = WS_LEFT_MIN;
                ws.splitL = clampi(sd0[WS_SP_LEFT] + dx, WS_LEFT_MIN, maxl) / (float)W;
                break;
            }
            case WS_SP_RIGHT: {
                int maxr = W - ws_center.x - WS_GAP - WS_CENTER_MIN;
                if (maxr < WS_RIGHT_MIN) maxr = WS_RIGHT_MIN;
                ws.splitR = clampi(sd0[WS_SP_RIGHT] - dx, WS_RIGHT_MIN, maxr) / (float)W;
                break;
            }
            case WS_SP_BOTTOM: {
                int maxb = colh / 2;
                if (maxb < WS_BOTTOM_MIN) maxb = WS_BOTTOM_MIN;
                ws.splitB = clampi(sd0[WS_SP_BOTTOM] - dy, WS_BOTTOM_MIN, maxb) / (float)H;
                break;
            }
            case WS_SP_V: {
                int maxv = colh - WS_GAP - WS_RBOT_MIN;
                if (maxv < WS_RTOP_MIN) maxv = WS_RTOP_MIN;
                ws.splitV = clampi(sd0[WS_SP_V] + dy, WS_RTOP_MIN, maxv) / (float)colh;
                break;
            }
            }
            layout();
        }
    }
    int want = sdrag >= 0 || split_at(mx, my) >= 0;
    if (want && !locked) SDL_SetCursor(cur_resize);
    else if (want || (sdrag < 0 && drag.kind == D_NONE)) SDL_SetCursor(cur_arrow);
}

static void split_marks(void)
{
    int over = locked ? -1 : split_at(mx, my);
    for (int i = 0; i < WS_SP_COUNT; i++) {
        SDL_Rect r = ws_split[i];
        if (r.w <= 0 || r.h <= 0) continue;
        int on = i == sdrag || i == over;
        if (r.w < r.h) line(r.x + r.w / 2, r.y, r.x + r.w / 2, r.y + r.h, on ? ACCENT : LINE);
        else line(r.x, r.y + r.h / 2, r.x + r.w, r.y + r.h / 2, on ? ACCENT : LINE);
        if (on) {
            int midx = r.x + r.w / 2, midy = r.y + r.h / 2;
            for (int k = -3; k <= 3; k++) {
                if (r.w < r.h) fill((SDL_Rect){midx - 1, midy + k * 4 - 1, 3, 2}, ACCENT);
                else fill((SDL_Rect){midx + k * 4 - 1, midy - 1, 2, 3}, ACCENT);
            }
        }
    }
}

/* ---------------------------------------------------------------- docks: tabs and bodies */

static int *pane_scroll(int pane)
{
    switch (pane) {
    case RI_SOUNDS: return sounds_sub ? &sounds_scroll : NULL;
    case RI_THEORY: return &th_scroll;
    case RI_DRUMS: return &drums_scroll;
    case RI_PLUGINS: return &plugins_scroll;
    case RI_MIXER: return &mixer_scroll;
    case RI_VISUAL: return &vis_scroll;
    case RI_SETTINGS: return &settings_scroll;
    case RI_PADS: return &pads_scroll;
    case RI_INSPECTOR: return &inspector_scroll;
    }
    return NULL;
}

static void pane_draw_one(int pane)
{
    switch (pane) {
    case RI_SOUNDS: sounds_pane(); break;
    case RI_THEORY: theory_pane(); break;
    case RI_DRUMS: drums_pane(); break;
    case RI_PLUGINS: plugins_pane(); break;
    case RI_MIXER: mixer_pane(); break;
    case RI_VISUAL: vis_pane(); break;
    case RI_SETTINGS: settings_pane(); break;
    case RI_PADS: pads_pane(); break;
    case RI_INSPECTOR: inspector_pane(); break;
    }
}

/* A page's own draw pass, filling one dock body: the four L fields a pane reads say "this body
 * is your window", then go back. The pane's coordinates stay the window's (not the body's), so
 * the rects a pane stores for drags are the ones the rest of the frame tests. */
static void pane_body(int pane, SDL_Rect body)
{
    int px = L.pane_x, pw = L.pane_w, top = L.top, st = L.status;
    L.pane_x = body.x;
    L.pane_w = body.w;
    L.top = body.y;
    L.status = H - (body.y + body.h);
    fill(body, PANEL);
    pane_draw_one(pane);
    if (wheel_y && drag.kind == D_NONE && hit(body)) {   /* a wheel no list took scrolls the page */
        int *sc = pane_scroll(pane);
        if (sc) {
            *sc -= wheel_y * 48;
            wheel_y = 0;
        }
    }
    L.pane_x = px;
    L.pane_w = pw;
    L.top = top;
    L.status = st;
}

static void tab_row(int d)
{
    int n;
    PaneSlot *s = dock_slots(d, &n);
    SDL_Rect cell = ws_cell[d];
    if (!ws.vis[d] || n <= 0 || cell.w <= 0) return;
    SDL_Rect bar = {cell.x, cell.y, cell.w, WS_TAB_H};
    fill(bar, PANEL2);
    line(bar.x, bar.y + bar.h - 1, bar.x + bar.w, bar.y + bar.h - 1, LINE);
    int tw = bar.w / n;
    if (tw < 46) tw = 46;
    int x = bar.x;
    for (int i = 0; i < n; i++) {
        int pane = s[i].pane;
        int w = i == n - 1 ? bar.x + bar.w - x : tw;
        if (w < 1) w = 1;
        SDL_Rect t = {x, bar.y, w, WS_TAB_H - 1};
        int on = ws.active[d] == pane, hov = hit(t) && drag.kind != D_SPLIT;
        if (on) {
            fill(t, PANEL);
            fill((SDL_Rect){t.x, t.y, t.w, 2}, ACCENT);
        } else if (hov) {
            fill(t, PANEL3);
        }
        line(t.x + t.w - 1, t.y + 5, t.x + t.w - 1, t.y + t.h - 5, LINE);
        text_clip((SDL_Rect){t.x + 6, t.y + 1, t.w - 10, t.h}, t.x + 7, t.y + (t.h - font_h) / 2, ws_pane_name(pane),
                  on ? TEXT : DIM);
        tip(t, "%s. Drag its tab to another dock, or out for a window of its own; double-click: a window",
            ws_pane_name(pane));
        if (hov && lpress && drag.kind == D_NONE) {
            ws.active[d] = pane;
            ws_sync();
            lpress = 0;
            if (ldouble) {
                ws_float(pane);
            } else if (!locked) {
                drag = (T_drag){.kind = D_DOCKTAB, .clip = pane, .sx = mx, .sy = my};
            }
            return;
        }
        x += w;
    }
}

static int dock_under(int x, int y)
{
    for (int d = 0; d < WS_DOCKS; d++) {
        int n;
        dock_slots(d, &n);
        SDL_Rect c = ws_cell[d];
        if (ws.vis[d] && n > 0 && c.w > 0 && x >= c.x && x < c.x + c.w && y >= c.y && y < c.y + c.h) return d;
    }
    return -1;
}

static void tab_drag_end(void)
{
    if (drag.kind != D_DOCKTAB || !lrel) return;
    int pane = drag.clip;
    int moved = abs(mx - drag.sx) + abs(my - drag.sy) >= 4;
    drag.kind = D_NONE;
    if (!moved || pane < 0 || pane >= RI_COUNT) return;
    int d = dock_under(mx, my);
    SDL_Rect rail = {0, UI_TOP, ws.railw <= 0 ? 0 : clampi(ws.railw, WS_RAIL_MIN, WS_RAIL_MAX), H - UI_TOP - L.status};
    if (d >= 0) {
        int target = d;
        if (d == WS_RIGHT) target = WS_RIGHT;                 /* append at the top dock's end */
        ws_move(pane, target, -1);
        status("%s moved to the %s dock", ws_pane_name(pane),
               d == WS_LEFT ? "left" : d == WS_RIGHT ? "top right" : d == WS_RIGHT_BOTTOM ? "bottom right" : "bottom");
        settings_save();
    } else if (hit(rail)) {
        ws_move(pane, ws_home(pane), -1);
        status("%s is back in its dock", ws_pane_name(pane));
        settings_save();
    } else {
        ws_float(pane);
        status("%s is in a window of its own: close it (or click its rail icon) to dock it again",
               ws_pane_name(pane));
        settings_save();
    }
}

void ws_docks(void)
{
    if (ws.ver != WORKSPACE_VER) ws_default(&ws);
    split_input();
    tab_drag_end();
    for (int d = 0; d < WS_DOCKS; d++) tab_row(d);
    for (int d = 0; d < WS_DOCKS; d++) {
        int n;
        dock_slots(d, &n);
        if (!ws.vis[d] || n <= 0 || ws_body[d].w <= 0) continue;
        if (ws.active[d] < 0 || ws.active[d] >= RI_COUNT) ws.active[d] = n ? dock_slots(d, &n)[0].pane : -1;
        if (ws.active[d] >= 0) pane_body(ws.active[d], ws_body[d]);
    }
    split_marks();
    if (drag.kind == D_DOCKTAB && drag.clip >= 0 && drag.clip < RI_COUNT && ldown) {
        int d = dock_under(mx, my);
        if (d >= 0) {
            outline(ws_cell[d], ACCENT);
            fill(ws_cell[d], alpha(ACCENT, 30));
        }
        char lab[96];
        snprintf(lab, sizeof lab, "%s  ->  %s", ws_pane_name(drag.clip),
                 d >= 0 ? (d == WS_LEFT ? "left dock" : d == WS_RIGHT ? "top right dock"
                          : d == WS_RIGHT_BOTTOM ? "bottom right dock" : "bottom dock")
                        : "a window of its own");
        SDL_Rect g = {mx + 12, my + 12, text_w(lab) + 14, font_h + 8};
        fill(g, alpha(PANEL3, 235));
        outline(g, ACCENT);
        text(g.x + 6, g.y + 4, lab, TEXT);
    }
}

/* ---------------------------------------------------------------- the centre: its tabs */

static int center_page(void)
{
    if (roll_clip >= 0) return 1;
    return session_view ? 2 : 0;
}

void ws_center_tabs(void)
{
    if (ws_center.w <= 0) return;
    static const char *const NAMES[3] = {"Arrangement", "Piano roll", "Session"};
    SDL_Rect bar = {ws_center.x, 48, ws_center.w, WS_TAB_H};
    fill(bar, PANEL2);
    line(bar.x, bar.y + bar.h - 1, bar.x + bar.w, bar.y + bar.h - 1, LINE);
    int cur = center_page(), tw = bar.w / 3;
    for (int i = 0; i < 3; i++) {
        SDL_Rect t = {bar.x + i * tw, bar.y, i == 2 ? bar.w - 2 * tw : tw, WS_TAB_H - 1};
        int on = cur == i, hov = hit(t);
        if (on) {
            fill(t, PANEL);
            fill((SDL_Rect){t.x, t.y, t.w, 2}, ACCENT);
        } else if (hov) {
            fill(t, PANEL3);
        }
        line(t.x + t.w - 1, t.y + 5, t.x + t.w - 1, t.y + t.h - 5, LINE);
        text_center((SDL_Rect){t.x, t.y + 1, t.w, t.h}, NAMES[i], on ? TEXT : DIM);
        tip(t, i == 0 ? "The arrangement: the song's tracks, clips and sections"
                      : i == 1 ? "The piano roll on the selected note clip (or a new one)"
                               : "The session view: scenes of slots to launch live");
        if (hov && lpress) {
            lpress = 0;
            if (i == 0) {
                if (roll_clip >= 0) roll_close();
                session_view = 0;
                status("The arrangement: the song's tracks, clips and sections");
            } else if (i == 1) {
                if (roll_clip < 0) roll_toggle();
                session_view = 0;
            } else {
                if (roll_clip >= 0) roll_close();
                session_view = 1;
                status("The session view: click a slot to launch it, a scene's name for the whole row");
            }
        }
    }
}

/* ---------------------------------------------------------------- the Inspector (fallback)
 *
 * feat-inspector owns src/inspector.c and its strong inspector_pane(): this weak one keeps the
 * branch building and the dock working until that file is linked, and is dropped then. */

static int insp_row(int x, int y, int w, const char *label, const char *value, Col c)
{
    text(x, y + 4, label, DIM);
    text_clip((SDL_Rect){x, y + 4 + font_h + 2, w, font_h + 4}, x, y + 4 + font_h + 2, value, c);
    line(x, y + 2 * font_h + 10, x + w, y + 2 * font_h + 10, LINE);
    return y + 2 * font_h + 18;
}

static int inspector_content(int x, int y, int w)
{
    MixTarget t;
    char val[200];
    mix_target(&t);
    int notes = roll_clip >= 0 ? nsel_count() : 0;
    int clips = sel_count();
    insp_kind = 0;
    insp_track = t.track;
    if (notes > 0) insp_kind = 1;
    else if (clips > 0) insp_kind = 2;
    else if (sel_bus >= 0 && sel_bus < P.nbuses && panel_shown(RI_MIXER) && mixer_sub == MIXPAGE_BUSES) insp_kind = 4;
    else if (t.track >= 0) insp_kind = 3;

    if (section_begin(x, &y, w, "INSPECTOR")) {
        if (insp_kind == 1) snprintf(val, sizeof val, "%d note%s", notes, notes == 1 ? "" : "s");
        else if (insp_kind == 2) snprintf(val, sizeof val, "%d clip%s", clips, clips == 1 ? "" : "s");
        else if (insp_kind == 3) snprintf(val, sizeof val, "track %d", t.track + 1);
        else if (insp_kind == 4)
            snprintf(val, sizeof val, "bus %s", sel_bus == BUS_DELAY ? "Delay" : sel_bus == BUS_REVERB ? "Reverb"
                     : P.buses[sel_bus].name);
        else snprintf(val, sizeof val, "nothing selected");
        y = insp_row(x, y, w, "Selection", val, insp_kind ? TEXT : DIM);

        snprintf(val, sizeof val, "%s", t.track >= 0 && t.track < P.ntracks ? P.tracks[t.track].name : "no track");
        y = insp_row(x, y, w, "Track", val, t.track >= 0 ? HEAD : DIM);

        snprintf(val, sizeof val, "%s", P.inst_sample >= 0 && P.inst_sample < P.nsamples && !P.samples[P.inst_sample].removed
                 ? P.samples[P.inst_sample].name : "none");
        y = insp_row(x, y, w, "Instrument sound", val, P.inst_sample >= 0 ? TEXT : DIM);

        snprintf(val, sizeof val, "%s", inst_midi ? "plays the instrument sound" : "plays the pads");
        y = insp_row(x, y, w, "MIDI input", val, TEXT);
        section_end(&y);
    }
    if (insp_kind == 0) {
        text(x, y, "Select notes, clips or a track", DIM);
        y += font_h + 4;
        text(x, y, "and this page follows them.", DIM);
        y += font_h + 10;
    }
    return y;
}

__attribute__((weak)) void inspector_pane(void)
{
    SDL_Rect pane = panel_rect();
    int saved, inside = panel_begin(pane, &inspector_scroll, inspector_content_h, &saved);
    int y0 = pane.y + 10 - inspector_scroll, y = inspector_content(pane.x + 14, y0, pane.w - 28);
    inspector_content_h = y - y0 + 12;
    panel_end(pane, &inspector_scroll, inspector_content_h, inside, saved);
}
