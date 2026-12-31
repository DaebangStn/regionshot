/* Small things that every part of the window does with GTK. */
#pragma once
#include <gtk/gtk.h>

static inline void add_class(GtkWidget *w, const char *name) {
    gtk_style_context_add_class(gtk_widget_get_style_context(w), name);
}

/* For every button: the keys stay with the canvas. tip may be NULL. */
static inline void tune(GtkWidget *w, const char *tip) {
    gtk_widget_set_tooltip_text(w, tip);
    gtk_widget_set_can_focus(w, FALSE);
    gtk_widget_set_valign(w, GTK_ALIGN_CENTER);
}
