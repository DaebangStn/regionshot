/* The editor's window: the bar with the tools, the canvas with the options over it, the strip. */
#include <gdk/gdkx.h>
#include <string.h>

#include "actions.h"
#include "canvas.h"
#include "list.h"
#include "mouse.h"
#include "options.h"
#include "typing.h"
#include "widgets.h"

enum { STRIP_W = 134, BAR_H = 48 };

static GtkWidget *win, *undo_button, *redo_button, *tool_button[N_TOOLS];
static GtkWidget *toast_box, *toast_label;
static char *last_open; /* what was on the canvas when the window was closed */

/* ---- messages ---- */

static gboolean toast_end(gpointer timer) {
    *(guint *)timer = 0;
    gtk_revealer_set_reveal_child(GTK_REVEALER(toast_box), FALSE);
    return G_SOURCE_REMOVE;
}

void window_toast(const char *format, ...) {
    static guint timer;
    va_list args;
    va_start(args, format);
    char *text = g_strdup_vprintf(format, args);
    va_end(args);
    if (timer) g_source_remove(timer);
    gtk_label_set_text(GTK_LABEL(toast_label), text);
    gtk_revealer_set_reveal_child(GTK_REVEALER(toast_box), TRUE);
    timer = g_timeout_add(1600, toast_end, &timer);
    g_free(text);
}

/* ---- the present state ---- */

void window_refresh(void) {
    canvas_refresh();
    options_refresh();
    gtk_widget_set_sensitive(undo_button, ed.doc && !g_queue_is_empty(&ed.doc->undo));
    gtk_widget_set_sensitive(redo_button, ed.doc && !g_queue_is_empty(&ed.doc->redo));
    char *title = ed.doc ? g_path_get_basename(ed.doc->path) : g_strdup(APP_NAME);
    gtk_window_set_title(GTK_WINDOW(win), title); /* seen in the window switcher only */
    g_free(title);
}

void window_set_tool(Tool t) {
    typing_end();
    ed.tool = t;
    ed.selected = -1;
    mouse_reset_cursor();
    GtkToggleButton *b = GTK_TOGGLE_BUTTON(tool_button[t]);
    if (!gtk_toggle_button_get_active(b)) gtk_toggle_button_set_active(b, TRUE);
    window_refresh();
}

static void on_tool(GtkToggleButton *b, gpointer tool) {
    if (gtk_toggle_button_get_active(b) && ed.tool != (Tool)GPOINTER_TO_INT(tool)) window_set_tool(GPOINTER_TO_INT(tool));
}

/* ---- building it ---- */

static GtkWidget *button(const char *icon, const char *label, const char *tip, void (*action)(void)) {
    GtkWidget *b = icon ? gtk_button_new_from_icon_name(icon, GTK_ICON_SIZE_MENU) : gtk_button_new_with_label(label);
    tune(b, tip);
    g_signal_connect(b, "clicked", G_CALLBACK(action), NULL);
    return b;
}

static GtkWidget *build_bar(void) {
    GtkWidget *widget = gtk_header_bar_new(), *tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    GtkHeaderBar *bar = GTK_HEADER_BAR(widget);
    add_class(widget, "bar");
    gtk_header_bar_set_show_close_button(bar, TRUE);
    gtk_header_bar_set_decoration_layout(bar, ":close");
    undo_button = button("edit-undo-symbolic", NULL, "되돌리기  Ctrl+Z", action_undo);
    redo_button = button("edit-redo-symbolic", NULL, "다시 하기  Ctrl+Shift+Z", action_redo);
    gtk_header_bar_pack_start(bar, undo_button);
    gtk_header_bar_pack_start(bar, redo_button);
    GtkWidget *copy_button = button(NULL, "복사", "클립보드로 복사  Ctrl+C", action_copy);
    add_class(copy_button, "main");
    gtk_header_bar_pack_end(bar, copy_button);
    gtk_header_bar_pack_end(bar, button("document-save-symbolic", NULL, "편집본으로 저장  Ctrl+S", action_save));
    for (int t = 0; t < N_TOOLS; t++) {
        GtkWidget *b = gtk_radio_button_new_from_widget(t ? GTK_RADIO_BUTTON(tool_button[0]) : NULL);
        gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(b), FALSE);
        gtk_container_add(GTK_CONTAINER(b), icon_of_tool(t));
        tune(b, TOOLS[t].name);
        g_signal_connect(b, "toggled", G_CALLBACK(on_tool), GINT_TO_POINTER(t));
        gtk_container_add(GTK_CONTAINER(tools), b);
        tool_button[t] = b;
    }
    gtk_header_bar_set_custom_title(bar, tools);
    return widget;
}

static GtkWidget *build_toast(void) {
    toast_box = gtk_revealer_new();
    toast_label = gtk_label_new("");
    add_class(toast_label, "pill");
    gtk_revealer_set_transition_type(GTK_REVEALER(toast_box), GTK_REVEALER_TRANSITION_TYPE_CROSSFADE);
    gtk_widget_set_halign(toast_box, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(toast_box, GTK_ALIGN_START);
    gtk_widget_set_margin_top(toast_box, 14);
    gtk_container_add(GTK_CONTAINER(toast_box), toast_label);
    return toast_box;
}

static void build_window(void) {
    theme_load();
    win = gtk_application_window_new(ed.app);
    gtk_window_set_icon_name(GTK_WINDOW(win), "applets-screenshooter");
    g_signal_connect(win, "delete-event", G_CALLBACK(window_hide), NULL);
    g_signal_connect(win, "key-press-event", G_CALLBACK(action_key), NULL);
    GtkWidget *bar = build_bar(), *over = gtk_overlay_new(), *all = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_window_set_titlebar(GTK_WINDOW(win), bar);
    gtk_container_add(GTK_CONTAINER(over), canvas_new());
    gtk_overlay_add_overlay(GTK_OVERLAY(over), options_new());
    gtk_overlay_add_overlay(GTK_OVERLAY(over), build_toast());
    gtk_overlay_set_overlay_pass_through(GTK_OVERLAY(over), toast_box, TRUE);
    gtk_box_pack_start(GTK_BOX(all), over, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(all), list_new(), FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(win), all);
    gtk_widget_show_all(all);
    gtk_widget_show_all(bar);
    list_sync();
    gtk_widget_realize(win);
    gtk_widget_realize(GTK_WIDGET(canvas_layout()));
}

/* ---- opening a capture ---- */

void window_close_doc(void) {
    canvas_forget();
    if (ed.doc) doc_close(ed.doc);
    ed.doc = NULL;
    ed.selected = -1;
}

void window_open(const char *path, cairo_surface_t *image) {
    typing_end();
    if (!image && ed.doc && !strcmp(ed.doc->path, path)) return;
    char *wanted = g_strdup(path); /* path may belong to a document or row that goes away now */
    Doc *d = doc_open(wanted, image);
    if (!d) window_toast("열 수 없음: %s", wanted);
    else {
        if (d != ed.doc) window_close_doc();
        ed.doc = d;
        canvas_fit();
        window_refresh();
    }
    g_free(wanted);
}

/* No image stays in memory: the capture is opened again with the window, with its marks. Unless it could not be saved: then
 * these are its only pixels. */
gboolean window_hide(void) {
    typing_end();
    style_save();
    gtk_widget_hide(win);
    if (ed.doc && g_file_test(ed.doc->path, G_FILE_TEST_EXISTS)) {
        g_free(last_open);
        last_open = g_strdup(ed.doc->path);
        window_close_doc();
    }
    return TRUE;
}

static void size_window(void) { /* the image at its real size if the screen has room for it */
    GdkRectangle area;
    int w, h;
    GdkMonitor *m = gdk_display_get_primary_monitor(gdk_display_get_default());
    gdk_monitor_get_workarea(m ? m : gdk_display_get_monitor(gdk_display_get_default(), 0), &area);
    canvas_natural_size(&w, &h);
    if (ed.doc) {
        w += STRIP_W;
        h += BAR_H;
    }
    gtk_window_resize(GTK_WINDOW(win), CLAMP(w, 900, area.width * 0.9), CLAMP(h, 640, area.height * 0.9));
}

void window_show(const char *path, cairo_surface_t *image, guint32 when) {
    if (!win) build_window();
    gboolean opening = !gtk_widget_get_visible(win);
    if (path) {
        list_restore(path);
        window_open(path, image);
    }
    if (opening || path) list_sync();
    if (!ed.doc && last_open) window_open(last_open, NULL);
    if (!ed.doc && list_newest()) window_open(list_newest(), NULL);
    list_mark();
    if (opening) {
        size_window();
        window_set_tool(ed.tool);
        canvas_focus();
    }
    /* It is always the user who asks for the window. Say so with the present time: a window shown again still carries the
     * time it was last used, and the window manager would put it behind the one in use since. */
    GdkWindow *w = gtk_widget_get_window(win);
    if (!when) when = gdk_x11_get_server_time(w);
    gdk_x11_window_set_user_time(w, when);
    gtk_window_present_with_time(GTK_WINDOW(win), when);
    trace("presented");
    list_shown();
}
