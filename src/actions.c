#include "actions.h"

#include <gdk/gdkx.h>
#include <stdlib.h>
#include <string.h>

#include "canvas.h"
#include "dpi.h"
#include "ipc.h"
#include "list.h"
#include "mouse.h"
#include "options.h"
#include "typing.h"

/* ---- the document ---- */

static void step(gboolean (*which)(Doc *)) {
    typing_end();
    if (!ed.doc || mouse_dragging() || !which(ed.doc)) return;
    ed.selected = -1;
    window_refresh();
}
void action_undo(void) { step(doc_undo); }
void action_redo(void) { step(doc_redo); }

static Buf encode(void) { return doc_encode(ed.doc, screen_dpi(GDK_DISPLAY_XDISPLAY(gdk_display_get_default()))); }

void action_save(void) {
    typing_end();
    if (!ed.doc) return;
    GError *error = NULL;
    char *stem = g_strdup(ed.doc->path);
    if (g_str_has_suffix(stem, ".png")) stem[strlen(stem) - strlen(".png")] = 0;
    char *path = g_strconcat(stem, g_str_has_suffix(stem, "-edit") ? "" : "-edit", ".png", NULL);
    char *name = g_path_get_basename(path);
    Buf png = encode();
    if (g_file_set_contents(path, (char *)png.p, png.n, &error)) {
        doc_saved(ed.doc, path);
        window_toast("저장됨: %s", name);
    } else {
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

/* Without a capture process the editor holds it, for as long as it runs. */
static void on_wanted(GtkClipboard *c, GtkSelectionData *to, guint what, gpointer png) {
    const Buf *b = png;
    gtk_selection_data_set(to, gtk_selection_data_get_target(to), 8, b->p, b->n);
}

static void on_replaced(GtkClipboard *c, gpointer png) {
    free(((Buf *)png)->p);
    g_free(png);
}

static void hold_clipboard(Buf png) { /* takes png over */
    static const GtkTargetEntry target = {"image/png", 0, 0};
    Buf *own = g_memdup2(&png, sizeof png);
    if (!gtk_clipboard_set_with_data(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), &target, 1, on_wanted, on_replaced, own))
        on_replaced(NULL, own);
}

void action_copy(void) {
    typing_end();
    if (!ed.doc) return;
    Buf png = encode();
    if (give_to_clipboard(png)) free(png.p);
    else hold_clipboard(png);
    window_toast("클립보드에 복사됨");
}

static void delete_selected(void) {
    doc_remember(ed.doc, NULL);
    g_ptr_array_remove_index(ed.doc->now->items, ed.selected);
    ed.selected = -1;
    window_refresh();
}

static void select_next(gboolean back) { /* one item after the other, also those under others */
    typing_end(); /* may add an item, or take one away */
    int n = ed.doc->now->items->len, was = ed.selected;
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
    else if (!mouse_cancel_drag() && !mouse_dragging() && ed.selected >= 0) {
        ed.selected = -1;
        window_refresh();
    }
}

/* Off the list, and its neighbour opens. The file stays, and so do marks until the program ends; opening the file again
 * puts it back. */
static void dismiss(void) {
    typing_end();
    if (!ed.doc) return;
    if (doc_unsaved(ed.doc)) {
        window_toast("아직 파일이 없는 캡처입니다 · Ctrl+S로 저장하세요");
        return;
    }
    const char *next = list_dismiss(ed.doc->path);
    if (next) window_open(next, NULL);
    else {
        window_close_doc();
        window_refresh();
    }
    list_mark();
    window_toast("목록에서 뺐습니다 · 파일은 그대로");
}

/* ---- the keys ---- */

static gboolean on_ctrl_key(guint k, gboolean shift) {
    switch (k) {
    case GDK_KEY_z: step(shift ? doc_redo : doc_undo); return TRUE;
    case GDK_KEY_y: action_redo(); return TRUE;
    case GDK_KEY_c: action_copy(); return TRUE;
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

gboolean action_key(GtkWidget *window, GdkEventKey *e, gpointer unused) {
    guint k = gdk_keyval_to_lower(e->keyval);
    gboolean ctrl = (e->state & GDK_CONTROL_MASK) != 0, shift = (e->state & GDK_SHIFT_MASK) != 0;
    if (k == GDK_KEY_Escape) {
        escape();
        return TRUE;
    }
    if (ctrl && k == GDK_KEY_s) {
        action_save();
        return TRUE;
    }
    if (ctrl && k == GDK_KEY_w) {
        dismiss();
        return TRUE;
    }
    if (ctrl && k == GDK_KEY_q) return window_hide();
    if (typing_has_focus()) return FALSE; /* the rest is text */
    typing_end();                         /* the text has lost the keys, by Ctrl+Tab for one */
    if (mouse_dragging()) return TRUE;    /* what is held must stay what it is */
    if (ctrl) return on_ctrl_key(k, shift);
    if (e->state & GDK_MOD1_MASK) return FALSE;
    if (ed.doc && on_item_key(k, shift)) return TRUE;
    if (k == GDK_KEY_f && options_toggle_fill()) return TRUE;
    for (int t = 0; t < N_TOOLS; t++)
        if (TOOLS[t].key == k) {
            window_set_tool(t);
            return TRUE;
        }
    return FALSE;
}
