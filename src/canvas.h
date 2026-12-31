/* The image with its marks: shown, zoomed and scrolled. */
#pragma once
#include "editor.h"

GtkWidget *canvas_new(void); /* a scrolled window */
void canvas_focus(void);
void canvas_refresh(void);     /* lays out and draws everything again */
void canvas_fit(void);         /* from now on the image fits the window */
void canvas_zoom(double zoom); /* 1: a pixel of the image is one of the screen; 0: fit */
void canvas_pan(double dx, double dy);
void canvas_forget(void);      /* another image is coming, or none */
void canvas_natural_size(int *w, int *h); /* for the image at its real size */

/* For what lies on the canvas (typing.c, mouse.c, handles.c). */
GtkLayout *canvas_layout(void);
double canvas_unit(void); /* canvas units per image pixel */
P canvas_from_image(P q);
P canvas_to_image(double x, double y);
