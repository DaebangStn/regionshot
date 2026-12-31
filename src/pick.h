/* The overlay: the frozen screen, dimmed, on which the user drags a region or clicks a window or monitor. */
#pragma once
#include "bar.h"

typedef struct {
    Rect rect;  /* on the frozen screen, within its bounds unless `own` is set */
    Layer own;  /* the picked window's whole content where the screen does not show all of it; the caller frees it */
    Time time;  /* of the event that ended it */
} Picked;

/* false: cancelled. The overlay stays until pick_close(), which does nothing if there is none.
 * idle: called once, when the overlay is up and nothing else is to be done.
 * other: gets the events of the connection that are not for the overlay. */
bool pick(Mode mode, Picked *picked, void (*idle)(void), void (*other)(XEvent *e));
void pick_close(void);
