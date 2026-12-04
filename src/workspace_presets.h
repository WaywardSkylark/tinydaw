/* SPDX-License-Identifier: MIT */
/* tinydaw: named workspace presets (Compose, Mix, Sound design, Live) and the chooser shown
 * when there is no saved layout yet. The dock model is src/workspace.h's. */
#ifndef TINYDAW_WORKSPACE_PRESETS_H
#define TINYDAW_WORKSPACE_PRESETS_H

#include "ui.h"
#include "workspace.h"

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

void wsp_apply_state(const Workspace *w, int center);  /* the one apply path */
int  wsp_apply(int i);                       /* the one apply path, shared with a restore */
int  wsp_restore_from(const Workspace *w);   /* a loaded layout, through that same apply path */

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
