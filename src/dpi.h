/* The screen's scale, as the desktop sets it. */
#pragma once
#include <X11/Xlib.h>

int screen_dpi(Display *d); /* Xft.dpi as it is now: it changes with the monitors; 96 if nothing is set */
