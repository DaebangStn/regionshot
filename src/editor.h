/* What the editor's parts share: the open capture, the tool in hand, and how they reach each other. */
#pragma once
#include "doc.h"

typedef struct {
    GdkRGBA color;
    double size;
} Style;

typedef struct {
    GtkApplication *app;
    char *folder; /* of the captures */
    Doc *doc;     /* on the canvas, or NULL */
    int selected; /* one of its items, or -1 */
    Tool tool;
    Style style[N_TOOLS]; /* what each tool draws with next */
    gboolean fill;
} Editor;
extern Editor ed;

static inline Item *selected_item(void) { return ed.selected >= 0 ? doc_item(ed.doc, ed.selected) : NULL; }

/* window.c */
/* path NULL: what was open, or the newest; image: see doc_open; when: the time of the user's action, 0: now */
void window_show(const char *path, cairo_surface_t *image, guint32 when);
void window_open(const char *path, cairo_surface_t *image); /* on the canvas; the window has to be there */
void window_refresh(void); /* after any change to the document, the selection or the tool */
void window_toast(const char *format, ...) G_GNUC_PRINTF(1, 2);
void window_set_tool(Tool t);
void window_close_doc(void);
gboolean window_hide(void); /* also its close button; TRUE: that is all there is to do */

/* theme.c */
void theme_load(void);

/* style.c */
void style_load(void);
void style_save(void);

/* icons.c: 20 x 20, in the widget's text colour */
GtkWidget *icon_of_tool(Tool t);
GtkWidget *icon_of_fill(GtkToggleButton *button);

/* tray.c */
void tray_start(GDBusConnection *bus);
