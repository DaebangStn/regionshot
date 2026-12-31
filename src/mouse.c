#include "mouse.h"

#include <math.h>

#include "canvas.h"
#include "handles.h"
#include "typing.h"

enum { GRIP = 9, REACH = 6 }; /* how near the mouse has to be to a handle, to ink */

static struct {
    enum { IDLE, DRAWING, MOVING, RESIZING, CROPPING, PANNING } what;
    P press, last; /* PANNING: on the screen; else on the image */
    Item *draft;   /* DRAWING */
    Item *was;     /* RESIZING: the item as it was at the press */
    int handle;    /* RESIZING */
    int clicked;   /* DRAWING: the item under the press, selected if it turns out to be a click; or -1 */
    gboolean changed;
} drag;
static int hot = -1; /* the item a click would select, outlined while the mouse is over it */

gboolean mouse_dragging(void) { return drag.what != IDLE; }

/* ---- drawing it ---- */

void mouse_draw(cairo_t *cr) {
    if (drag.what == DRAWING) item_draw(cr, drag.draft, ed.doc->image);
    if (drag.what != CROPPING) return;
    Box c = ed.doc->now->crop, r = box_of(drag.press, drag.last);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.55); /* what would be cut off */
    cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
    cairo_rectangle(cr, c.x, c.y, c.w, c.h);
    cairo_rectangle(cr, r.x, r.y, r.w, r.h);
    cairo_fill(cr);
}

void mouse_outlines(cairo_t *cr) {
    if (typing()) return;
    if (hot >= 0 && hot != ed.selected && drag.what == IDLE) outline_draw(cr, doc_item(ed.doc, hot), FALSE);
    if (ed.selected >= 0) outline_draw(cr, selected_item(), TRUE);
}

/* ---- drawing only what has changed ---- */

static void add_extent(GdkRectangle *all, Box b, double reach) {
    enum { TRIM = 10 }; /* outlines and handles */
    double k = canvas_unit(), m = reach * k + TRIM;
    P a = canvas_from_image((P){b.x, b.y});
    GdkRectangle r = {floor(a.x - m), floor(a.y - m), ceil(b.w * k + 2 * m) + 1, ceil(b.h * k + 2 * m) + 1};
    if (all->width) gdk_rectangle_union(all, &r, all);
    else *all = r;
}

static GdkRectangle active_extent(void) { /* of everything that the mouse is changing */
    GdkRectangle all = {0};
    int count = ed.doc->now->items->len;
    if (drag.draft) add_extent(&all, item_box(drag.draft), item_reach(drag.draft));
    if (ed.selected >= 0) add_extent(&all, item_box(selected_item()), item_reach(selected_item()));
    if (hot >= 0 && hot < count) add_extent(&all, item_box(doc_item(ed.doc, hot)), item_reach(doc_item(ed.doc, hot)));
    if (drag.what == CROPPING) add_extent(&all, box_of(drag.press, drag.last), 0);
    return all;
}

static GdkRectangle active_was;

static void redraw_active(void) {
    GdkWindow *bin = gtk_layout_get_bin_window(canvas_layout());
    GdkRectangle now = active_extent();
    if (bin && active_was.width) gdk_window_invalidate_rect(bin, &active_was, FALSE);
    if (bin && now.width) gdk_window_invalidate_rect(bin, &now, FALSE);
    active_was = now;
}

void mouse_refresh(void) {
    hot = -1;
    active_was = ed.doc ? active_extent() : (GdkRectangle){0};
}

/* ---- the cursor ---- */

static void set_cursor(const char *name) {
    static const char *now;
    GdkWindow *bin = gtk_layout_get_bin_window(canvas_layout());
    if (!bin || now == name) return;
    now = name;
    GdkCursor *c = gdk_cursor_new_from_name(gdk_display_get_default(), name);
    gdk_window_set_cursor(bin, c);
    g_clear_object(&c);
}

static const char *cursor_of_tool(void) { return ed.tool == SELECT ? "default" : ed.tool == TEXT ? "text" : "crosshair"; }
void mouse_reset_cursor(void) { set_cursor(cursor_of_tool()); }

/* ---- its events ---- */

typedef struct {
    enum { NOTHING, HANDLE, BODY } what;
    int item, handle; /* item: also with NOTHING, if there is one the tool does not take hold of; else -1 */
} Hit;

/* What a press there takes hold of. The select tool takes any item, also by the inside of an outline; a drawing tool takes
 * the selected one (the one just drawn) by its ink, so that it can still draw over the others. */
static Hit probe(double x, double y) {
    Hit hit = {NOTHING, -1, 0};
    if (ed.tool == CROP) return hit;
    Handle handle[MAX_HANDLES];
    int n = ed.selected >= 0 ? handles_of(selected_item(), handle) : 0;
    for (int k = 0; k < n; k++)
        if (hypot(handle[k].at.x - x, handle[k].at.y - y) <= GRIP) return (Hit){HANDLE, ed.selected, handle[k].id};

    P q = canvas_to_image(x, y);
    int top = ed.doc->now->items->len - 1;
    for (int k = top; hit.item < 0 && k >= 0; k--)
        if (item_inked(doc_item(ed.doc, k), q, REACH / canvas_unit())) hit.item = k;
    if (ed.tool == SELECT)
        for (int k = top; hit.item < 0 && k >= 0; k--)
            if (box_has(item_box(doc_item(ed.doc, k)), q)) hit.item = k;
    if (hit.item < 0) return hit;
    gboolean text = ed.tool == TEXT && doc_item(ed.doc, hit.item)->type == TEXT;
    if (ed.tool == SELECT || hit.item == ed.selected || text) hit.what = BODY;
    return hit;
}

static void begin_drag(P q, Hit hit, gboolean was_typing) {
    drag.press = drag.last = q;
    drag.changed = FALSE;
    drag.clicked = hit.item;
    if (hit.what != NOTHING) {
        ed.selected = hit.item;
        g_clear_pointer(&drag.was, item_free);
        drag.was = item_copy(selected_item(), NULL);
        drag.handle = hit.handle;
        drag.what = hit.what == HANDLE ? RESIZING : MOVING;
        return;
    }
    ed.selected = -1;
    if (ed.tool == CROP) drag.what = CROPPING;
    else if (ed.tool == TEXT) {
        if (!was_typing) typing_begin(q, -1); /* else the click has ended a text, and that is all it does */
    } else if (ed.tool != SELECT) {
        drag.draft = item_new(ed.tool, q, &ed.style[ed.tool].color, ed.style[ed.tool].size, ed.fill);
        g_array_append_val(drag.draft->p, q);
        drag.what = DRAWING;
    }
}

static gboolean on_press(GtkWidget *w, GdkEventButton *e, gpointer unused) {
    if (!ed.doc || e->window != gtk_layout_get_bin_window(GTK_LAYOUT(w))) return FALSE;
    if (e->button == GDK_BUTTON_MIDDLE) {
        if (drag.what != IDLE) return TRUE;
        drag.what = PANNING;
        drag.press = (P){e->x_root, e->y_root};
        return TRUE;
    }
    if (e->button != GDK_BUTTON_PRIMARY) return FALSE;
    gboolean was_typing = typing();
    ed.doc->change = NULL;
    typing_end();
    canvas_focus();
    if (e->type == GDK_2BUTTON_PRESS && ed.tool == SELECT && ed.selected >= 0 && selected_item()->type == TEXT) {
        drag.what = IDLE;
        typing_begin(*item_point(selected_item(), 0), ed.selected);
        return TRUE;
    }
    if (e->type != GDK_BUTTON_PRESS) return TRUE;
    begin_drag(canvas_to_image(e->x, e->y), probe(e->x, e->y), was_typing);
    if (!typing()) window_refresh();
    return TRUE;
}

static void hover(GdkEventMotion *e) { /* shows beforehand what a press would do */
    gboolean here = e->window == gtk_layout_get_bin_window(canvas_layout()) && !typing();
    Hit hit = here ? probe(e->x, e->y) : (Hit){NOTHING, -1, 0};
    if (hit.what == NOTHING) mouse_reset_cursor();
    else set_cursor(hit.what == BODY ? "move" : handle_cursor(doc_item(ed.doc, hit.item), hit.handle));
    if (ed.tool == TEXT && hit.what == NOTHING) hit.item = -1; /* a click there starts a new text */
    if (hit.item == hot) return;
    hot = hit.item;
    redraw_active();
}

static void extend_draft(P q, gboolean shift) {
    Item *i = drag.draft;
    if (!is_stroke(i->type)) *item_point(i, 1) = shift ? constrain(drag.press, q, i->type) : q;
    else if (shift) { /* a straight stroke */
        g_array_set_size(i->p, 2);
        *item_point(i, 1) = constrain(drag.press, q, LINE);
    } else g_array_append_val(i->p, q);
}

static void change_selected(P q, gboolean shift) {
    if (!drag.changed) doc_remember(ed.doc, NULL);
    drag.changed = TRUE;
    Item *i = selected_item();
    if (drag.what == MOVING) item_move(i, q.x - drag.last.x, q.y - drag.last.y);
    else if (i->type == TEXT) { /* the top left stays */
        P a = *item_point(i, 0);
        double was = hypot(drag.press.x - a.x, drag.press.y - a.y), now = hypot(MAX(0, q.x - a.x), MAX(0, q.y - a.y));
        i->size = CLAMP(round(drag.was->size * now / MAX(was, 1)), TOOLS[TEXT].min, TOOLS[TEXT].max);
        ed.style[TEXT].size = i->size;
    } else if (is_line(i->type)) {
        P other = *item_point(i, !drag.handle);
        *item_point(i, drag.handle) = shift ? constrain(other, q, i->type) : q;
    } else handle_resize(i, drag.was, drag.handle, (P){q.x - drag.press.x, q.y - drag.press.y}, shift);
}

static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, gpointer unused) {
    if (!ed.doc) return FALSE;
    if (drag.what == IDLE) {
        hover(e);
        return FALSE;
    }
    if (drag.what == PANNING) {
        canvas_pan(drag.press.x - e->x_root, drag.press.y - e->y_root);
        drag.press = (P){e->x_root, e->y_root};
        return TRUE;
    }
    P q = canvas_to_image(e->x, e->y);
    gboolean shift = (e->state & GDK_SHIFT_MASK) != 0;
    if (drag.what == DRAWING) extend_draft(q, shift);
    else if (drag.what != CROPPING) change_selected(q, shift);
    drag.last = q;
    redraw_active();
    return TRUE;
}

static void end_drawing(void) {
    enum { LEAST = 3 }; /* less is a click */
    Box b = item_box(drag.draft);
    if ((b.w + b.h) * canvas_unit() > LEAST) {
        doc_remember(ed.doc, NULL);
        g_ptr_array_add(ed.doc->now->items, drag.draft);
        /* Ready to be moved; but strokes follow one another. */
        if (!is_stroke(drag.draft->type)) ed.selected = ed.doc->now->items->len - 1;
    } else {
        item_free(drag.draft);
        ed.selected = drag.clicked;
    }
    drag.draft = NULL;
}

static void end_cropping(P q) {
    enum { LEAST = 4 };
    Box c = ed.doc->now->crop, r = box_of(drag.press, q);
    double x0 = MAX(c.x, round(r.x)), x1 = MIN(c.x + c.w, round(r.x + r.w));
    double y0 = MAX(c.y, round(r.y)), y1 = MIN(c.y + c.h, round(r.y + r.h));
    if (x1 - x0 < LEAST || y1 - y0 < LEAST) return;
    doc_remember(ed.doc, NULL);
    ed.doc->now->crop = (Box){x0, y0, x1 - x0, y1 - y0};
    canvas_fit();
}

static gboolean on_release(GtkWidget *w, GdkEventButton *e, gpointer unused) {
    guint button = drag.what == PANNING ? GDK_BUTTON_MIDDLE : GDK_BUTTON_PRIMARY;
    if (!ed.doc || drag.what == IDLE || e->button != button) return FALSE;
    int what = drag.what;
    drag.what = IDLE;
    if (what == DRAWING) end_drawing();
    else if (what == CROPPING) end_cropping(canvas_to_image(e->x, e->y));
    else if (what == MOVING && !drag.changed && ed.tool == TEXT) { /* a click on a text with the text tool */
        typing_begin(*item_point(selected_item(), 0), ed.selected);
        return TRUE;
    }
    window_refresh();
    return TRUE;
}

static gboolean on_leave(GtkWidget *w, GdkEventCrossing *e, gpointer unused) {
    if (hot >= 0 && ed.doc) {
        hot = -1;
        redraw_active();
    }
    return FALSE;
}

gboolean mouse_cancel_drag(void) {
    if (drag.what != DRAWING && drag.what != CROPPING) return FALSE;
    mouse_forget();
    window_refresh();
    return TRUE;
}

void mouse_forget(void) {
    drag.what = IDLE;
    g_clear_pointer(&drag.draft, item_free);
    hot = -1;
}

void mouse_watch(GtkWidget *canvas) {
    gtk_widget_add_events(canvas, GDK_LEAVE_NOTIFY_MASK | GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                                      GDK_POINTER_MOTION_MASK);
    g_signal_connect(canvas, "button-press-event", G_CALLBACK(on_press), NULL);
    g_signal_connect(canvas, "motion-notify-event", G_CALLBACK(on_motion), NULL);
    g_signal_connect(canvas, "leave-notify-event", G_CALLBACK(on_leave), NULL);
    g_signal_connect(canvas, "button-release-event", G_CALLBACK(on_release), NULL);
}
