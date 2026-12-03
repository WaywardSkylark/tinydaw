/* SPDX-License-Identifier: MIT */
/* tinydaw: the dock workspace's data model and its API.
 *
 * The interface a dock is drawn in is fixed by docs/dock-contract.md, so the branches that add
 * the Inspector and the workspace presets code against this header alone. The fields above the
 * "extensions" line are the contract's, in its order; the few below carry what a tabbed workspace
 * needs (which tab a dock shows, whether it is open, and the right column's second dock) and are
 * additions to the contract, not changes to it. */
#ifndef TINYDAW_WORKSPACE_H
#define TINYDAW_WORKSPACE_H

#define WORKSPACE_VER 1

typedef struct { int pane; float frac; } PaneSlot;   /* pane id + share of its dock */

/* dock ids for ws_move(): the three regions, plus the right column's lower dock */
enum { WS_LEFT = 0, WS_RIGHT = 1, WS_BOTTOM = 2, WS_RIGHT_BOTTOM = 3, WS_DOCKS = 4 };

typedef struct {
    int ver;                       /* WORKSPACE_VER; a mismatch restores the default */
    PaneSlot left[4];  int nleft;
    PaneSlot right[4]; int nright; /* index 0 is the top slot */
    PaneSlot bottom[2];int nbottom;
    int railw;                     /* 0 = rail strip hidden */
    float splitL, splitR, splitB;  /* share of the window, 0..1 */
    /* ---- extensions (see the note above) */
    int nrtop;                     /* right[0..nrtop) is the top right dock; the rest is the lower one */
    float splitV;                  /* the top right dock's share of the column (0: three fifths) */
    int active[WS_DOCKS];          /* the tab each dock shows (-1: none) */
    int vis[WS_DOCKS];             /* each dock is open; its contents stay when it is not */
} Workspace;

extern Workspace ws;

void ws_default(Workspace *w);              /* the shipped layout (also the Compose preset) */
int  ws_save(const Workspace *w);           /* into settings; 0 on failure */
int  ws_load(Workspace *w);                 /* bad/old ver -> default, returns 0 */
int  ws_move(int pane, int dock, int index);/* dock: WS_LEFT/WS_RIGHT/WS_BOTTOM; -1: a new tab at the end */
void ws_toggle_dock(int dock);              /* rail behaviour; keeps contents */
void ws_hide_dock(int dock);                /* fold one dock away, keeping its pages */
void ws_remove(int pane);                   /* take a page out of the model */
void ws_locked(int on); int ws_is_locked(void);

/* the parts the rest of the interface calls (layout, drawing, persistence helpers) */
void ws_setup(void);                        /* defaults once, then ws_sync */
void ws_sync(void);                         /* the rail flags from the model */
void ws_solve(void);                        /* layout(): the model into cells and L */
int  ws_dock_of(int pane);                  /* a WS_* id, or -1 when floating/absent */
int  ws_home(int pane);                     /* the dock a pane belongs in */
const char *ws_pane_name(int pane);
void ws_show(int pane);                     /* open its dock and pick it */
void ws_toggle(int pane);                   /* the rail: hide, show or pick */
void ws_float(int pane);                    /* undock and open its window */
int  ws_floating(int pane);
void ws_float_ended(int pane);              /* its window closed: back into its home dock */
void ws_reset(void);
int  ws_format(const Workspace *w, char *buf, size_t n);  /* the settings block, for tests too */
int  ws_parse_line(const char *line);       /* one settings line into ws; 0 once a ver is bad */
int  ws_min_width(void);
extern int inspector_scroll, inspector_content_h;   /* the Inspector's own scroll state */
void ws_docks(void);                        /* splitters, tab rows, bodies, tab drags */
void ws_center_tabs(void);                  /* the centre's Arrangement / Piano roll / Session */

#define WS_TAB_H 26
#define WS_GAP 4
#define WS_CENTER_MIN 420
#define WS_LEFT_MIN 280
#define WS_RIGHT_MIN 300
#define WS_BOTTOM_MIN 120
#define WS_RBOT_MIN 140
#define WS_RTOP_MIN 180
#define WS_RAIL_MIN 38
#define WS_RAIL_MAX 88

#endif
