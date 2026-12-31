/* The tools' icons: one thin line weight on a 20 x 20 field. */
#include "editor.h"

static void line(cairo_t *cr, double x0, double y0, double x1, double y1) {
    cairo_move_to(cr, x0, y0);
    cairo_line_to(cr, x1, y1);
}

static void rounded_box(cairo_t *cr, double x0, double y0, double x1, double y1, double r) {
    cairo_new_sub_path(cr);
    cairo_arc(cr, x1 - r, y0 + r, r, -G_PI / 2, 0);
    cairo_arc(cr, x1 - r, y1 - r, r, 0, G_PI / 2);
    cairo_arc(cr, x0 + r, y1 - r, r, G_PI / 2, G_PI);
    cairo_arc(cr, x0 + r, y0 + r, r, G_PI, 1.5 * G_PI);
    cairo_close_path(cr);
}

static void use_text_color(GtkWidget *w, cairo_t *cr, GdkRGBA *c) {
    gtk_style_context_get_color(gtk_widget_get_style_context(w), gtk_widget_get_state_flags(w), c);
    gdk_cairo_set_source_rgba(cr, c);
    cairo_set_line_width(cr, 1.5);
}

static gboolean draw_tool(GtkWidget *w, cairo_t *cr, gpointer tool) {
    GdkRGBA c;
    use_text_color(w, cr, &c);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    switch ((Tool)GPOINTER_TO_INT(tool)) {
    case SELECT:
        line(cr, 4, 3, 16.5, 9);
        cairo_line_to(cr, 11, 11);
        cairo_line_to(cr, 9, 16.5);
        cairo_close_path(cr);
        break;
    case PEN:
        cairo_move_to(cr, 3, 14);
        cairo_curve_to(cr, 6, 2, 10, 4, 9.5, 10);
        cairo_curve_to(cr, 9, 17, 14, 17, 17, 6);
        break;
    case MARKER:
        cairo_save(cr);
        cairo_set_source_rgba(cr, c.red, c.green, c.blue, c.alpha * 0.35);
        cairo_set_line_width(cr, 7);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
        line(cr, 2.5, 10, 17.5, 10);
        cairo_stroke(cr);
        cairo_restore(cr);
        line(cr, 5.5, 10, 14.5, 10);
        break;
    case LINE: line(cr, 4, 16, 16, 4); break;
    case ARROW:
        line(cr, 4, 16, 16, 4);
        line(cr, 8.5, 4, 16, 4);
        cairo_line_to(cr, 16, 11.5);
        break;
    case RECT: rounded_box(cr, 3.5, 5, 16.5, 15, 1.5); break;
    case ELLIPSE: cairo_arc(cr, 10, 10, 6.5, 0, 2 * G_PI); break;
    case TEXT:
        line(cr, 4.5, 6, 4.5, 4);
        cairo_line_to(cr, 15.5, 4);
        cairo_line_to(cr, 15.5, 6);
        line(cr, 10, 4, 10, 16);
        line(cr, 8, 16, 12, 16);
        break;
    case PIXELATE:
        for (int k = 0; k < 9; k++) {
            cairo_set_source_rgba(cr, c.red, c.green, c.blue, c.alpha * (k % 2 ? 0.3 : 0.95));
            cairo_rectangle(cr, 3.5 + k % 3 * 4.5, 3.5 + k / 3 * 4.5, 3.5, 3.5);
            cairo_fill(cr);
        }
        break;
    case CROP:
        line(cr, 6, 2.5, 6, 14);
        cairo_line_to(cr, 17.5, 14);
        line(cr, 2.5, 6, 14, 6);
        cairo_line_to(cr, 14, 17.5);
        break;
    default: break;
    }
    cairo_stroke(cr);
    return TRUE;
}

static gboolean draw_fill(GtkWidget *w, cairo_t *cr, gpointer button) {
    GdkRGBA c;
    use_text_color(w, cr, &c);
    cairo_rectangle(cr, 3.5, 3.5, 13, 13);
    cairo_stroke(cr);
    if (gtk_toggle_button_get_active(button)) cairo_rectangle(cr, 6, 6, 8, 8);
    cairo_fill(cr);
    return TRUE;
}

static GtkWidget *icon(GCallback draw, gpointer data) {
    GtkWidget *w = gtk_drawing_area_new();
    gtk_widget_set_size_request(w, 20, 20);
    g_signal_connect(w, "draw", draw, data);
    return w;
}
GtkWidget *icon_of_tool(Tool t) { return icon(G_CALLBACK(draw_tool), GINT_TO_POINTER(t)); }
GtkWidget *icon_of_fill(GtkToggleButton *button) { return icon(G_CALLBACK(draw_fill), button); }
