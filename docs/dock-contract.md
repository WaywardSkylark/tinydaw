# Dock workspace contract

Every branch working on the dockable workspace codes against this. The `docks`
branch owns `src/workspace.c`, `layout()` and this header; other branches must
not change the struct or the signatures — request a change instead.

## Model (`src/workspace.h`)

```c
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

void ws_default(Workspace *w);              /* the shipped layout */
int  ws_save(const Workspace *w);           /* into settings; 0 on failure */
int  ws_load(Workspace *w);                 /* bad/old ver -> default, returns 0 */
int  ws_move(int pane, int dock, int index);/* dock: WS_LEFT/WS_RIGHT/WS_BOTTOM */
void ws_toggle_dock(int dock);              /* rail behaviour; keeps contents */
void ws_locked(int on); int ws_is_locked(void);
```

Pane ids are the existing `RI_*` values plus `RI_INSPECTOR`.

## Rules for a dock cell

A dock cell draws its pane exactly like a pop-out does: set
`L.pane_x = 0; L.pane_w = W; L.top = 0; L.status = 0;` around the pane draw,
then restore. Panes keep reading `L`; **no pane body should need rewriting**.

## Who owns what

| Branch | Owns | Must not touch |
|---|---|---|
| `feat-docks` | `src/workspace.c`, `src/workspace.h`, `layout()`, splitters, persistence, lock/reset, dock tab bars | pane bodies |
| `feat-inspector` | `src/inspector.c`, `RI_INSPECTOR` drawing | `layout()`, the struct |
| `feat-wspresets` | `src/workspace_presets.c`, preset definitions | `layout()`, the struct |

If a branch needs a field or a function it does not have, it says so and waits;
it does not add it.
