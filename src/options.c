#include "options.h"

#include "typing.h"
#include "widgets.h"

static const char *SWATCHES[] = {"#ff453a", "#ff9f0a", "#ffd60a", "#30d158", "#0a84ff", "#1c1c1e", "#ffffff"};
enum { N_SWATCHES = G_N_ELEMENTS(SWATCHES) };

static GtkWidget *options, *swatches, *swatch[N_SWATCHES], *size_scale, *fill_button;
static gboolean refreshing; /* the widgets are being set, not used */

static Tool styled_tool(void) { return ed.selected >= 0 ? selected_item()->type : typing() ? TEXT : ed.tool; }

void options_refresh(void) {
    Tool t = styled_tool();
    const Item *i = selected_item();
    const GdkRGBA *color = i ? &i->color : &ed.style[t].color;
    gboolean any = t != SELECT && t != CROP;
    refreshing = TRUE;
    if (any) {
        gtk_range_set_range(GTK_RANGE(size_scale), TOOLS[t].min, TOOLS[t].max);
        gtk_range_set_value(GTK_RANGE(size_scale), i ? i->size : ed.style[t].size);
        for (int k = 0; k < N_SWATCHES; k++) {
            GtkStyleContext *s = gtk_widget_get_style_context(swatch[k]);
            GdkRGBA c;
            gdk_rgba_parse(&c, SWATCHES[k]);
            if (gdk_rgba_equal(&c, color)) gtk_style_context_add_class(s, "on");
            else gtk_style_context_remove_class(s, "on");
        }
        gtk_widget_set_visible(swatches, t != PIXELATE);
        gtk_widget_set_visible(fill_button, t == RECT || t == ELLIPSE);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(fill_button), i ? i->fill : ed.fill);
    }
    gtk_widget_set_visible(options, any);
    refreshing = FALSE;
}

static void on_swatch(GtkButton *b, gpointer color) {
    static const int tag;
    GdkRGBA c;
    gdk_rgba_parse(&c, color);
    ed.style[styled_tool()].color = c;
    if (ed.selected >= 0) {
        doc_remember(ed.doc, &tag);
        selected_item()->color = c;
    }
    window_refresh();
}

static void on_size(GtkRange *s, gpointer unused) {
    static const int tag;
    if (refreshing) return;
    double size = gtk_range_get_value(s);
    ed.style[styled_tool()].size = size;
    if (ed.selected >= 0) {
        doc_remember(ed.doc, &tag);
        selected_item()->size = size;
    }
    window_refresh();
}

static void on_fill(GtkToggleButton *b, gpointer unused) {
    if (refreshing) return;
    ed.fill = gtk_toggle_button_get_active(b);
    if (ed.selected >= 0) {
        doc_remember(ed.doc, NULL);
        selected_item()->fill = ed.fill;
    }
    window_refresh();
}

gboolean options_toggle_fill(void) {
    GtkToggleButton *b = GTK_TOGGLE_BUTTON(fill_button);
    if (!gtk_widget_get_visible(options) || !gtk_widget_get_visible(fill_button)) return FALSE;
    gtk_toggle_button_set_active(b, !gtk_toggle_button_get_active(b));
    return TRUE;
}

void options_css(GString *css) {
    for (int k = 0; k < N_SWATCHES; k++) g_string_append_printf(css, "#swatch%d { background-color: %s; }", k, SWATCHES[k]);
}

GtkWidget *options_new(void) {
    options = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    add_class(options, "pill");
    gtk_widget_set_halign(options, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(options, GTK_ALIGN_END);
    gtk_widget_set_margin_bottom(options, 14);

    swatches = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    for (int k = 0; k < N_SWATCHES; k++) {
        char name[16];
        g_snprintf(name, sizeof name, "swatch%d", k);
        swatch[k] = gtk_button_new();
        gtk_widget_set_name(swatch[k], name);
        tune(swatch[k], NULL);
        add_class(swatch[k], "swatch");
        g_signal_connect(swatch[k], "clicked", G_CALLBACK(on_swatch), (gpointer)SWATCHES[k]);
        gtk_container_add(GTK_CONTAINER(swatches), swatch[k]);
    }
    fill_button = gtk_toggle_button_new();
    gtk_container_add(GTK_CONTAINER(fill_button), icon_of_fill(GTK_TOGGLE_BUTTON(fill_button)));
    tune(fill_button, "채우기  F");
    add_class(fill_button, "flat");
    g_signal_connect(fill_button, "toggled", G_CALLBACK(on_fill), NULL);

    size_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 1, 100, 1);
    gtk_scale_set_draw_value(GTK_SCALE(size_scale), FALSE);
    gtk_widget_set_size_request(size_scale, 120, -1);
    gtk_widget_set_can_focus(size_scale, FALSE);
    gtk_widget_set_tooltip_text(size_scale, "크기");
    g_signal_connect(size_scale, "value-changed", G_CALLBACK(on_size), NULL);

    gtk_container_add(GTK_CONTAINER(options), swatches);
    gtk_container_add(GTK_CONTAINER(options), fill_button);
    gtk_container_add(GTK_CONTAINER(options), size_scale);
    return options;
}
