/* The editor's window: the bar with the tools, the canvas, the options that float under it, the strip; and the keys. */
#include <gdk/gdkx.h>
#include <stdlib.h>
#include <string.h>

#include "canvas.h"
#include "dpi.h"
#include "ipc.h"
#include "list.h"
#include "typing.h"

static const char *SWATCHES[] = {"#ff453a", "#ff9f0a", "#ffd60a", "#30d158", "#0a84ff", "#1c1c1e", "#ffffff"};
enum { N_SWATCHES = G_N_ELEMENTS(SWATCHES), STRIP_W = 134, BAR_H = 48 };

static GtkWidget *win, *undo_button, *redo_button, *tool_button[N_TOOLS];
static GtkWidget *options, *swatches, *swatch[N_SWATCHES], *size_scale, *fill_button;
static GtkWidget *toast_box, *toast_label;
static char *last_open; /* what was on the canvas when the window was closed */
static gboolean showing_options; /* the widgets are being set, not used */

static const char CSS[] =
    "window, .bar, .strip, .strip list { background: #1e1e20; color: #ececee; }"
    ".bar { border: none; box-shadow: none; min-height: 48px; padding: 0 8px; }"
    ".bar button { background: none; border: none; box-shadow: none; border-radius: 8px; min-width: 20px; min-height: 20px; padding: 7px; color: #a8a8ad; }"
    ".bar button:hover { background: #2c2c2f; color: #ffffff; }"
    ".bar button:checked { background: #3a3a3e; color: #ffffff; }"
    ".bar button:disabled { color: #4a4a4e; }"
    ".bar button.main { background: #0a84ff; color: #ffffff; padding: 6px 16px; font-weight: 600; }"
    ".bar button.main:hover { background: #3a9bff; }"
    ".strip { border: none; padding: 4px; }"
    ".strip row { padding: 5px; margin: 2px; border-radius: 10px; background: none; border: 2px solid transparent; }"
    ".strip row label { font-size: 10px; color: #a8a8ad; } .strip row:selected label { color: #ffffff; }"
    ".strip row:hover { background: #2c2c2f; }"
    ".strip row:selected { border-color: #0a84ff; background: none; }"
    ".pill { background: rgba(44, 44, 47, 0.96); border: 1px solid rgba(255, 255, 255, 0.08); border-radius: 22px; padding: 8px 16px; color: #ececee; }"
    ".swatch { min-width: 18px; min-height: 18px; padding: 0; margin: 3px; border-radius: 12px; border: 1px solid rgba(255, 255, 255, 0.25); box-shadow: none; background-image: none; }"
    ".swatch.on { box-shadow: 0 0 0 2px #2c2c2f, 0 0 0 4px #ffffff; }"
    ".pill button.flat { background: none; border: none; box-shadow: none; border-radius: 8px; min-width: 20px; min-height: 20px; padding: 4px; color: #a8a8ad; }"
    ".pill button.flat:hover { background: #3a3a3e; } .pill button.flat:checked { background: #48484c; color: #ffffff; }"
    ".pill scale { padding: 0 4px; } .pill scale trough { min-height: 4px; border: none; border-radius: 2px; background: #55555a; }"
    ".pill scale highlight { background: #ececee; border: none; border-radius: 2px; }"
    ".pill scale slider { min-width: 14px; min-height: 14px; margin: -6px; border: none; border-radius: 8px; background: #ffffff; box-shadow: none; }";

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

/* ---- the options of the tool in hand, or of the selected item ---- */

static Tool styled_tool(void) { return ed.selected >= 0 ? selected_item()->type : typing() ? TEXT : ed.tool; }

static void show_options(void) {
    Tool t = styled_tool();
    const Item *i = selected_item();
    const GdkRGBA *color = i ? &i->color : &ed.style[t].color;
    gboolean any = t != SELECT && t != CROP;
    showing_options = TRUE;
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
    showing_options = FALSE;
}

static void on_swatch(GtkButton *b, gpointer color) {
    static const int tag;
    (void)b;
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
    (void)unused;
    if (showing_options) return;
    double size = gtk_range_get_value(s);
    ed.style[styled_tool()].size = size;
    if (ed.selected >= 0) {
        doc_remember(ed.doc, &tag);
        selected_item()->size = size;
    }
    window_refresh();
}

static void on_fill(GtkToggleButton *b, gpointer unused) {
    (void)unused;
    if (showing_options) return;
    ed.fill = gtk_toggle_button_get_active(b);
    if (ed.selected >= 0) {
        doc_remember(ed.doc, NULL);
        selected_item()->fill = ed.fill;
    }
    window_refresh();
}

/* ---- what the buttons and keys do ---- */

void window_refresh(void) {
    canvas_refresh();
    show_options();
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
    canvas_reset_cursor();
    GtkToggleButton *b = GTK_TOGGLE_BUTTON(tool_button[t]);
    if (!gtk_toggle_button_get_active(b)) gtk_toggle_button_set_active(b, TRUE);
    window_refresh();
}

static void on_tool(GtkToggleButton *b, gpointer tool) {
    if (gtk_toggle_button_get_active(b) && ed.tool != (Tool)GPOINTER_TO_INT(tool)) window_set_tool(GPOINTER_TO_INT(tool));
}

static void step(gboolean (*which)(Doc *)) {
    typing_end();
    if (!ed.doc || canvas_dragging() || !which(ed.doc)) return;
    ed.selected = -1;
    window_refresh();
}
static void undo(void) { step(doc_undo); }
static void redo(void) { step(doc_redo); }

static Buf encode(void) { return doc_encode(ed.doc, screen_dpi(GDK_DISPLAY_XDISPLAY(gdk_display_get_default()))); }

static void save(void) { /* X.png -> X-edit.png: the capture itself is never changed */
    typing_end();
    if (!ed.doc) return;
    GError *error = NULL;
    char *stem = g_strdup(ed.doc->path);
    if (g_str_has_suffix(stem, ".png")) stem[strlen(stem) - strlen(".png")] = 0;
    char *path = g_strconcat(stem, g_str_has_suffix(stem, "-edit") ? "" : "-edit", ".png", NULL), *name = g_path_get_basename(path);
    Buf png = encode();
    if (g_file_set_contents(path, (char *)png.p, png.n, &error)) window_toast("저장됨: %s", name);
    else {
        window_toast("저장 실패: %s", error->message);
        g_error_free(error);
    }
    free(png.p);
    g_free(name);
    g_free(path);
    g_free(stem);
}

/* The capture process holds the clipboard, so that it survives this window. */
static gboolean give_to_clipboard(Buf png) {
    int s = ipc_connect(CAPTURE_SOCKET), fd = -1;
    if (s < 0) return FALSE;
    Shared shared = shared_new(png.n);
    Message m = {.what = MSG_CLIPBOARD};
    memcpy(shared.p, png.p, png.n);
    gboolean done = ipc_send(s, &m, shared.fd) && ipc_receive(s, &m, &fd) && m.what == MSG_DONE;
    if (fd >= 0) close(fd);
    shared_free(&shared);
    close(s);
    return done;
}

static void copy(void) {
    typing_end();
    if (!ed.doc) return;
    Buf png = encode();
    gboolean done = give_to_clipboard(png);
    free(png.p);
    window_toast(done ? "클립보드에 복사됨" : "복사 실패: regionshot이 떠 있지 않습니다");
}

static void delete_selected(void) {
    doc_remember(ed.doc, NULL);
    g_ptr_array_remove_index(ed.doc->now->items, ed.selected);
    ed.selected = -1;
    window_refresh();
}

static void select_next(gboolean back) { /* one item after the other, also those under others */
    int n = ed.doc->now->items->len, was = ed.selected;
    typing_end();
    ed.doc->change = NULL;
    if (ed.tool != SELECT) window_set_tool(SELECT);
    if (n) ed.selected = back ? (was <= 0 ? n : was) - 1 : (was + 1) % n;
    window_refresh();
}

static void nudge(guint key, double by) {
    static const int tag;
    doc_remember(ed.doc, &tag);
    item_move(selected_item(), key == GDK_KEY_Left ? -by : key == GDK_KEY_Right ? by : 0,
              key == GDK_KEY_Up ? -by : key == GDK_KEY_Down ? by : 0);
    window_refresh();
}

static void escape(void) {
    if (typing()) typing_end();
    else if (!canvas_cancel_drag() && !canvas_dragging() && ed.selected >= 0) {
        ed.selected = -1;
        window_refresh();
    }
}

/* The window's close button too. No image stays in memory: the capture is opened again with the window, with its marks. */
static gboolean hide(void) {
    typing_end();
    style_save();
    gtk_widget_hide(win);
    if (ed.doc) {
        g_free(last_open);
        last_open = g_strdup(ed.doc->path);
        window_close_doc();
    }
    return TRUE;
}

/* Off the list, and its neighbour opens. The file stays, and so do marks until the program ends; opening the file again
 * puts it back. */
static void dismiss(void) {
    typing_end();
    if (!ed.doc) return;
    const char *next = list_dismiss(ed.doc->path);
    if (next) window_open(next, NULL);
    else {
        window_close_doc();
        window_refresh();
    }
    list_mark();
    window_toast("목록에서 뺐습니다 · 파일은 그대로");
}

static gboolean on_ctrl_key(guint k, gboolean shift) {
    switch (k) {
    case GDK_KEY_z: step(shift ? doc_redo : doc_undo); return TRUE;
    case GDK_KEY_y: redo(); return TRUE;
    case GDK_KEY_c: copy(); return TRUE;
    case GDK_KEY_0: canvas_zoom(0); return TRUE;
    case GDK_KEY_1: canvas_zoom(1); return TRUE;
    default: return FALSE;
    }
}

static gboolean on_item_key(guint k, gboolean shift) { /* keys that need an image, and the mouse at rest */
    gboolean tab = k == GDK_KEY_Tab, back_tab = k == GDK_KEY_ISO_Left_Tab;
    if (tab || back_tab) select_next(back_tab || shift);
    else if (ed.selected < 0) return FALSE;
    else if (k == GDK_KEY_Delete || k == GDK_KEY_BackSpace) delete_selected();
    else if (k >= GDK_KEY_Left && k <= GDK_KEY_Down) nudge(k, shift ? 10 : 1);
    else return FALSE;
    return TRUE;
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer unused) {
    (void)w;
    (void)unused;
    guint k = gdk_keyval_to_lower(e->keyval);
    gboolean ctrl = (e->state & GDK_CONTROL_MASK) != 0, shift = (e->state & GDK_SHIFT_MASK) != 0;
    if (k == GDK_KEY_Escape) {
        escape();
        return TRUE;
    }
    if (ctrl && k == GDK_KEY_s) {
        save();
        return TRUE;
    }
    if (ctrl && k == GDK_KEY_w) {
        dismiss();
        return TRUE;
    }
    if (ctrl && k == GDK_KEY_q) return hide();
    if (typing_has_focus()) return FALSE; /* the rest is text */
    if (ctrl) return on_ctrl_key(k, shift);
    if (e->state & GDK_MOD1_MASK) return FALSE;
    if (ed.doc && !canvas_dragging() && on_item_key(k, shift)) return TRUE;
    if (k == GDK_KEY_f && gtk_widget_get_visible(fill_button)) {
        GtkToggleButton *b = GTK_TOGGLE_BUTTON(fill_button);
        gtk_toggle_button_set_active(b, !gtk_toggle_button_get_active(b));
        return TRUE;
    }
    for (int t = 0; t < N_TOOLS; t++)
        if (TOOLS[t].key == k) {
            window_set_tool(t);
            return TRUE;
        }
    return FALSE;
}

/* ---- building it ---- */

static void add_class(GtkWidget *w, const char *name) { gtk_style_context_add_class(gtk_widget_get_style_context(w), name); }

static void tune(GtkWidget *w, const char *tip) { /* as all buttons: the keys stay with the canvas */
    gtk_widget_set_tooltip_text(w, tip);
    gtk_widget_set_can_focus(w, FALSE);
    gtk_widget_set_valign(w, GTK_ALIGN_CENTER);
}

static GtkWidget *button(const char *icon, const char *label, const char *tip, void (*action)(void)) {
    GtkWidget *b = icon ? gtk_button_new_from_icon_name(icon, GTK_ICON_SIZE_MENU) : gtk_button_new_with_label(label);
    tune(b, tip);
    g_signal_connect(b, "clicked", G_CALLBACK(action), NULL);
    return b;
}

static void load_css(void) {
    GtkCssProvider *p = gtk_css_provider_new();
    GString *s = g_string_new(CSS);
    for (int k = 0; k < N_SWATCHES; k++) g_string_append_printf(s, "#swatch%d { background-color: %s; }", k, SWATCHES[k]);
    gtk_css_provider_load_from_data(p, s->str, -1, NULL);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p), GTK_STYLE_PROVIDER_PRIORITY_USER);
    g_string_free(s, TRUE);
    g_object_unref(p);
    g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", TRUE, NULL);
}

static GtkWidget *build_bar(void) {
    GtkWidget *widget = gtk_header_bar_new(), *tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    GtkHeaderBar *bar = GTK_HEADER_BAR(widget);
    add_class(widget, "bar");
    gtk_header_bar_set_show_close_button(bar, TRUE);
    gtk_header_bar_set_decoration_layout(bar, ":close");
    undo_button = button("edit-undo-symbolic", NULL, "되돌리기  Ctrl+Z", undo);
    redo_button = button("edit-redo-symbolic", NULL, "다시 하기  Ctrl+Shift+Z", redo);
    gtk_header_bar_pack_start(bar, undo_button);
    gtk_header_bar_pack_start(bar, redo_button);
    GtkWidget *copy_button = button(NULL, "복사", "클립보드로 복사  Ctrl+C", copy);
    add_class(copy_button, "main");
    gtk_header_bar_pack_end(bar, copy_button);
    gtk_header_bar_pack_end(bar, button("document-save-symbolic", NULL, "편집본으로 저장  Ctrl+S", save));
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

static GtkWidget *build_options(void) { /* colour, fill and size: only for tools that have them */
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
    load_css();
    win = gtk_application_window_new(ed.app);
    gtk_window_set_icon_name(GTK_WINDOW(win), "applets-screenshooter");
    g_signal_connect(win, "delete-event", G_CALLBACK(hide), NULL);
    g_signal_connect(win, "key-press-event", G_CALLBACK(on_key), NULL);
    GtkWidget *bar = build_bar(), *over = gtk_overlay_new(), *all = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_window_set_titlebar(GTK_WINDOW(win), bar);
    gtk_container_add(GTK_CONTAINER(over), canvas_new());
    gtk_overlay_add_overlay(GTK_OVERLAY(over), build_options());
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
