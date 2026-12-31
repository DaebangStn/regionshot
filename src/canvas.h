/* The image with its marks: shown, zoomed, and worked on with the mouse. */
#pragma once
#include "editor.h"

GtkWidget *canvas_new(void);    /* a scrolled window */
void canvas_focus(void);
void canvas_refresh(void);      /* lays out and draws everything again */
void canvas_fit(void);          /* from now on the image fits the window */
void canvas_zoom(double zoom);  /* 1: a pixel of the image is one of the screen; 0: fit */
void canvas_forget(void);       /* another image is coming, or none */
void canvas_natural_size(int *w, int *h); /* for the image at its real size */
gboolean canvas_cancel_drag(void); /* FALSE: there is none that can be */
gboolean canvas_dragging(void);
void canvas_reset_cursor(void);

/* For what lies on the canvas (typing.c). */
GtkLayout *canvas_layout(void);
double canvas_unit(void); /* canvas units per image pixel */
P canvas_from_image(P q);
