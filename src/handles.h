/* The round handles of the selected item, and the outlines around items. */
#pragma once
#include "item.h"

/* A line has its two ends, text its lower right corner (it is scaled from the top left), all else the corners 0-3 (bit 0:
 * right, bit 1: lower) and, on sides long enough for them, the middles 4-7: top, right, bottom, left. */
enum { MAX_HANDLES = 8 };
typedef struct {
    P at; /* on the canvas */
    int id;
} Handle;

int handles_of(const Item *i, Handle out[MAX_HANDLES]); /* how many */
/* by: how far the handle has been dragged since the item was as `was`. Shift: a square, or a stroke's own proportions. */
void handle_resize(Item *i, const Item *was, int handle, P by, gboolean shift);
const char *handle_cursor(const Item *i, int handle);
/* Solid around what a click would select, dashed and with handles around what is selected. */
void outline_draw(cairo_t *cr, const Item *i, gboolean selected);
