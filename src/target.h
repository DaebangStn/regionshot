/* What can be picked: windows and monitors. */
#pragma once
#include "x11.h"

typedef struct {
    Rect r;      /* on the screen; without shadows a window draws itself, with the frame drawn around it */
    Window win;  /* None: a monitor */
    Window top;  /* the window's child of the root, frame included */
    bool hidden; /* partly under others or off the screen, so the frozen screen does not have all of it */
    Layer own;   /* then: its whole content, r.w x r.h, once target_freeze() has been called */
    Layer thumb; /* a small picture with the program's icon, once target_load() has been called */
    Layer mask;  /* its rounded shape (bar.c) */
    bool loaded;
} Target;

typedef struct {
    Target *t;
    int n;
} Targets;

Targets list_windows(void); /* those of this workspace, topmost first */
Targets list_monitors(void);
void targets_free(Targets *ts);
Target *target_at(Targets ts, int x, int y);

void target_freeze(Target *t);
void target_load(Target *t, int most_w, int most_h, int icon); /* the thumbnail's largest size, the icon's size */
