/* The capture process's connection to the X server, and pictures that live and are put together in the server: that is,
 * on the graphics card. Nothing drawn while the user picks passes through this process's memory. */
#pragma once
#include <X11/Xlib.h>
#include <X11/extensions/Xrender.h>

#include "base.h"

typedef struct {
    int x, y, w, h;
} Rect;
bool rect_has(Rect r, int x, int y);
Rect rect_meet(Rect a, Rect b); /* w or h <= 0: they do not */

extern Display *dpy;
extern Window root;
extern Window own_window; /* 1x1, never shown: it owns the clipboard */
extern int root_depth;
extern int dpi;   /* the screen's, at the last screen_freeze() */
extern double ui; /* screen pixels per unit of the interface: 1 at 96 dpi */

void x_open(void);
/* Other programs' windows may close at any time. Errors between these two are expected; the second says if there were none. */
void x_tolerate(void);
bool x_went_well(void);

long *x_property(Window w, const char *name, unsigned long *n); /* a list of 32-bit values, or NULL; XFree it */
bool x_has_atom(Window w, const char *name, const char *atom);  /* is this atom in the list */

typedef struct {
    Pixmap pixmap; /* None: no layer */
    Picture picture;
    int w, h;
} Layer;
Layer layer_new(int w, int h, int depth);                 /* depth 32 has transparency; the content is undefined */
Layer layer_upload(const uint32_t *px, int w, int h);     /* of 0xAARRGGBB, premultiplied */
Layer layer_shrink(Picture from, Rect part, int w, int h, int depth); /* that part of it at w x h, smooth */
void layer_free(Layer *l);
void picture_fill(Picture to, uint32_t argb, Rect r); /* over what is there; not premultiplied */
void picture_over(Picture to, Picture from, Picture mask, int fx, int fy, Rect r); /* from's (fx, fy) comes to r's corner */
void picture_copy(Picture to, Picture from, int fx, int fy, Rect r);
