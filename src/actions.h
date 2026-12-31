/* What the window's buttons and keys do. */
#pragma once
#include "editor.h"

void action_undo(void);
void action_redo(void);
void action_save(void); /* X.png -> X-edit.png: the capture itself is never changed */
void action_copy(void);
gboolean action_key(GtkWidget *window, GdkEventKey *e, gpointer unused); /* its key-press-event */
