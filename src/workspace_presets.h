/* SPDX-License-Identifier: MIT */
/* tinydaw: named workspace presets (Compose, Mix, Sound design, Live) and the chooser shown
 * when there is no saved layout yet. The dock model itself belongs to feat-docks
 * (docs/dock-contract.md); this header only carries the preset API and, until that branch's
 * src/workspace.h lands, a stand-in with exactly the contract's `Workspace` shape. */
#ifndef TINYDAW_WORKSPACE_PRESETS_H
#define TINYDAW_WORKSPACE_PRESETS_H

#include "ui.h"

/* The contract header is owned by feat-docks. Use it when it is there. The fallback below is
 * deliberately the contract's struct, field for field; merging replaces it by including the
 * real header (see the note in workspace_presets.c). */
#ifndef WSP_HAVE_WORKSPACE
#  if defined(__has_include)
#    if __has_include("workspace.h")
#      include "workspace.h"
#      define WSP_HAVE_WORKSPACE 1
#    endif
#  endif
#endif
/* feat-docks also keeps the model directly in ui.h (its branch has WS_VER). Treat that as the
 * real model too, so the fallback disappears at merge either way. */
#if !defined(WSP_HAVE_WORKSPACE) && defined(WS_VER)
#  define WSP_HAVE_WORKSPACE 1
#endif

#ifndef WSP_HAVE_WORKSPACE
#define WORKSPACE_VER 1
typedef struct { int pane; float frac; } PaneSlot;   /* pane id + share of its dock */
typedef struct {
    int ver;                       /* WORKSPACE_VER; a mismatch restores the default */
    PaneSlot left[4];  int nleft;
    PaneSlot right[4]; int nright; /* index 0 is the top slot */
    PaneSlot bottom[2];int nbottom;
    int railw;                     /* 0 = rail strip hidden */
    float splitL, splitR, splitB;  /* share of the window, 0..1 */
} Workspace;
extern Workspace ws;
void ws_default(Workspace *w);
int ws_save(const Workspace *w);
int ws_load(Workspace *w);
#endif

#ifndef WORKSPACE_VER
#  ifdef WS_VER
#    define WORKSPACE_VER WS_VER
#  endif
#endif
/* feat-docks' current model lives in ui.h under WS_VER and has a different persistence API
 * (ws_save writes a line). Remember that so the merge adaptation is explicit. */
#if defined(WS_VER)
#  define WSP_DOCKS_MODEL 1
#endif

/* The contract says "the existing RI_* values plus RI_INSPECTOR". The merged ui.h names it in
 * the RI_* enum, so do NOT define a macro over that enum. Only the temporary fallback, which
 * predates the Inspector, needs the alias. */
#ifndef WSP_HAVE_WORKSPACE
#  define RI_INSPECTOR RI_COUNT
#endif
#define WSP_PANE_COUNT (RI_INSPECTOR + 1)

enum { WSP_COMPOSE, WSP_MIX, WSP_SOUND, WSP_LIVE, WSP_COUNT };
/* What sits in the middle. `Workspace` has no centre field (the contract models the docks
 * only), so the centre is kept here as preset metadata and applied beside the layout. */
enum { WSP_CENTER_ARRANGE, WSP_CENTER_ROLL, WSP_CENTER_SESSION };

const char *wsp_name(int i);                 /* "Compose" ... (i clamped) */
const char *wsp_key(int i);                  /* "compose" ... (for settings.conf) */
int wsp_key_index(const char *key);          /* -1 when unknown */
void wsp_preset(int i, Workspace *w);        /* one preset as a Workspace value */
void wsp_default(Workspace *w);              /* ws_default() must return exactly this (Compose) */
int wsp_valid(int i);                        /* panes exist, fractions sane, minimums kept */

void wsp_apply_state(const Workspace *w, int center);  /* the one apply path (merge hook) */
int  wsp_apply(int i);                       /* the one apply path, shared with a restore */
int  wsp_restore(void);                      /* ws_load() then the very same apply path */
int  wsp_restore_from(const Workspace *w);   /* its apply half, for tests of the shared path */
extern int wsp_apply_calls;                  /* proof, for the self-test, that both use it */

int  wsp_current(void);                      /* preset the live layout still equals, or -1 */
int  wsp_check_current(void);                /* recompute; a hand edit clears the name */
const char *wsp_saved_key(void);             /* the name persisted next to the layout */
int  wsp_settings_line(char *buf, size_t n); /* "workspace_preset <key> <centre>\n" */
void wsp_settings_read(const char *line);    /* the matching settings_load branch */

void wsp_start(void);                        /* restore, or ask, at the start of a session */
int  wsp_chooser_is_open(void);
void wsp_chooser_show(void);
void wsp_chooser_hide(void);
void wsp_chooser_draw(void);                 /* the modal four-button chooser */
extern SDL_Rect wsp_choose_r[WSP_COUNT];     /* its buttons, for the self-test */

int  wsp_same(const Workspace *a, const Workspace *b);  /* compares the contract's fields */

#endif
