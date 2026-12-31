/* The strip of captures on the right: the files in the folder, newest first, with small pictures. */
#pragma once
#include "editor.h"

GtkWidget *list_new(void);
void list_sync(void);  /* makes the rows match the folder */
void list_mark(void);  /* selects the row of the open capture */
void list_shown(void); /* the window is on the screen: from now on small pictures are made */
const char *list_newest(void);          /* its path, or NULL */
const char *list_dismiss(const char *path); /* takes it off; the file stays. Its neighbour's path, or NULL */
void list_restore(const char *path);    /* puts it back if it was taken off */
