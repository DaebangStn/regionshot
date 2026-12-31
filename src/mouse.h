/* What the mouse does on the canvas: draw, select, move, resize, crop, pan. */
#pragma once
#include "editor.h"

void mouse_watch(GtkWidget *canvas);
void mouse_draw(cairo_t *cr);     /* what is being drawn or cropped; in image coordinates */
void mouse_outlines(cairo_t *cr); /* around the item under it and the selected one; in canvas coordinates */
void mouse_refresh(void);         /* the document or its place has changed, and the canvas is drawn anew */
void mouse_forget(void);          /* another image is coming, or none */
void mouse_reset_cursor(void);
gboolean mouse_dragging(void);
gboolean mouse_cancel_drag(void); /* FALSE: there is none that can be */
