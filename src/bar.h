/* The two bars on the frozen screen: the four modes and, in window mode, every window above them.
 * Drawn by distance functions, so that no toolkit is needed. */
#pragma once
#include "target.h"

typedef enum { AREA, WINDOW, SCREEN, ALL, MODES } Mode;

/* A rounded box as a layer with transparency; radius in interface units. */
Layer rounded_layer(int w, int h, double radius, uint32_t rgb);

Rect bar_place(Rect monitor);                 /* at its foot; w = 0: no room */
int bar_button(Rect bar, int x, int y);       /* the mode at that point, -1: outside the bar */
void bar_draw(Picture to, Rect bar, Mode mode, int hover); /* hover: a mode, or -1 */

Rect strip_place(Rect monitor, Rect bar, int windows); /* w = 0: no room */
int strip_cell(Rect strip, int windows, int x, int y); /* the window at that point, or -1 */
void strip_load(Rect strip, Targets windows, int i);   /* gets one window's thumbnail ready */
void strip_draw(Picture to, Rect strip, Targets windows, const Target *hot);
void bars_forget(void); /* frees what both keep between drawings */
