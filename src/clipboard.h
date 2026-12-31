/* The clipboard, held by the resident process: a PNG, sent in pieces (INCR) where it is large. */
#pragma once
#include <X11/Xlib.h>

#include "base.h"

void clipboard_open(Window owner);
void clipboard_set(Buf png, Time when); /* takes png over */
Buf clipboard_get(void);                /* what it holds, still its own; p = NULL: nothing */
void clipboard_event(XEvent *e);        /* every event of the connection that nobody else wants */
