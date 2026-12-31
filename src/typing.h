/* Typing text on the image. */
#pragma once
#include "editor.h"

gboolean typing(void);
gboolean typing_has_focus(void);
int typing_item(void);              /* the item being retyped, or -1 */
void typing_begin(P at, int item);  /* item: an existing text, or -1 for a new one */
void typing_end(void);              /* keeps what was typed; nothing happens if nobody types */
void typing_place(void);            /* after the image has moved or been zoomed */
void typing_draw(cairo_t *cr);      /* in image coordinates */
