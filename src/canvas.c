/* Everything is drawn with cairo into memory and only then put on the window: cairo's X11 fallbacks read back from the
 * server, which is very slow on some drivers (see screen.h). Only what has changed is drawn again. */
#include "canvas.h"

#include <math.h>

#include "shrink.h"
#include "typing.h"

enum { PAD = 24, FOOT = 72 }; /* room around the image; FOOT: under it, for the options */
enum { GRIP = 9, REACH = 6 };  /* how near the mouse has to be to a handle, to ink */

static GtkWidget *canvas, *scroller;
static double zoom = 1;  /* screen pixels per image pixel */
static double ox, oy;    /* where the image starts on the canvas */
static gboolean fit = TRUE;
static cairo_surface_t *small; /* the image at zoom < 1, so that drawing does not shrink it each time */
static double small_zoom;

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

GtkLayout *canvas_layout(void) { return GTK_LAYOUT(canvas); }
void canvas_focus(void) { gtk_widget_grab_focus(canvas); }
gboolean canvas_dragging(void) { return drag.what != IDLE; }

/* ---- coordinates ---- */

static int device_scale(void) { return gtk_widget_get_scale_factor(canvas); }
double canvas_unit(void) { return zoom / device_scale(); }

P canvas_from_image(P q) {
    Box c = ed.doc->now->crop;
    return (P){(q.x - c.x) * canvas_unit() + ox, (q.y - c.y) * canvas_unit() + oy};
}

static P to_image(double x, double y) {
    Box c = ed.doc->now->crop;
    return (P){(x - ox) / canvas_unit() + c.x, (y - oy) / canvas_unit() + c.y};
}

static void lay_out(void) { /* zoom, size and position of the image for the present window */
    if (!ed.doc) return;
    int sf = device_scale(), vw = gtk_widget_get_allocated_width(scroller), vh = gtk_widget_get_allocated_height(scroller);
    Box c = ed.doc->now->crop;
    if (fit) zoom = CLAMP(MIN((vw - 2.0 * PAD) * sf / c.w, (vh - PAD - (double)FOOT) * sf / c.h), 0.05, 1);
    int w = ceil(c.w * canvas_unit()), h = ceil(c.h * canvas_unit());
    ox = MAX(PAD, (vw - w) / 2);
    oy = MAX(PAD, (vh - FOOT + PAD - h) / 2);
    guint want_w = fit ? 1 : w + 2 * PAD, want_h = fit ? 1 : h + PAD + FOOT, have_w, have_h;
    gtk_layout_get_size(GTK_LAYOUT(canvas), &have_w, &have_h);
    if (have_w != want_w || have_h != want_h) gtk_layout_set_size(GTK_LAYOUT(canvas), want_w, want_h);
    typing_place();
}

void canvas_natural_size(int *w, int *h) {
    int sf = device_scale();
    *w = ed.doc ? ed.doc->now->crop.w / sf + 2 * PAD : 0;
    *h = ed.doc ? ed.doc->now->crop.h / sf + PAD + FOOT : 0;
}

void canvas_fit(void) { fit = TRUE; }

static void zoom_to(double z, P under) { /* keeps the image point under that point of the canvas in place */
    if (!ed.doc) return;
    GtkAdjustment *h = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(scroller));
    GtkAdjustment *v = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroller));
    P q = to_image(under.x, under.y);
    double sx = under.x - gtk_adjustment_get_value(h), sy = under.y - gtk_adjustment_get_value(v);
    fit = z <= 0;
    if (!fit) zoom = CLAMP(z, 0.05, 16);
    window_refresh();
    P now = canvas_from_image(q);
    gtk_adjustment_set_value(h, now.x - sx);
    gtk_adjustment_set_value(v, now.y - sy);
    window_toast("%.0f%%", zoom * 100);
}
void canvas_zoom(double z) { zoom_to(z, (P){0, 0}); }

/* ---- handles ---- */

/* A line has its two ends, text its lower right corner (it is scaled from the top left), all else the corners 0-3 (bit 0:
 * right, bit 1: lower) and, on sides long enough for them, the middles 4-7: top, right, bottom, left. */
enum { MAX_HANDLES = 8, SIDE_LEAST = 48 };
typedef struct {
    P at; /* on the canvas */
    int id;
} Handle;

static double stroke_margin(const Item *i) { return is_stroke(i->type) ? i->size / 2 * canvas_unit() : 0; }

static int handles_of(const Item *i, Handle out[MAX_HANDLES]) {
    int n = 0;
    if (is_line(i->type)) {
        for (; n < 2; n++) out[n] = (Handle){canvas_from_image(*item_point(i, n)), n};
        return n;
    }
    Box b = item_box(i);
    double m = stroke_margin(i);
    P a = canvas_from_image((P){b.x, b.y}), z = canvas_from_image((P){b.x + b.w, b.y + b.h});
    a = (P){a.x - m, a.y - m};
    z = (P){z.x + m, z.y + m};
    if (i->type == TEXT) {
        out[0] = (Handle){z, 3};
        return 1;
    }
    for (; n < 4; n++) out[n] = (Handle){{n & 1 ? z.x : a.x, n & 2 ? z.y : a.y}, n};
    if (z.x - a.x >= SIDE_LEAST) {
        out[n++] = (Handle){{(a.x + z.x) / 2, a.y}, 4};
        out[n++] = (Handle){{(a.x + z.x) / 2, z.y}, 6};
    }
    if (z.y - a.y >= SIDE_LEAST) {
        out[n++] = (Handle){{z.x, (a.y + z.y) / 2}, 5};
        out[n++] = (Handle){{a.x, (a.y + z.y) / 2}, 7};
    }
    return n;
}

/* by: how far the handle has been dragged. Shift: a square, or a stroke's own proportions. */
static void resize(Item *i, const Item *was, int handle, P by, gboolean shift) {
    Box b = item_box(was);
    gboolean corner = handle < 4, wide = corner || handle & 1, high = corner || !(handle & 1);
    gboolean right = corner ? handle & 1 : handle == 5, lower = corner ? handle >> 1 : handle == 6;
    P fixed = {right ? b.x : b.x + b.w, lower ? b.y : b.y + b.h}, held = {right ? b.x + b.w : b.x, lower ? b.y + b.h : b.y};
    P to = {wide ? held.x + by.x : held.x, high ? held.y + by.y : held.y};
    if (shift && corner && !is_stroke(i->type)) to = constrain(fixed, to, i->type);
    double sx = held.x == fixed.x ? 1 : (to.x - fixed.x) / (held.x - fixed.x);
    double sy = held.y == fixed.y ? 1 : (to.y - fixed.y) / (held.y - fixed.y);
    if (shift && corner && is_stroke(i->type)) sx = sy = MAX(fabs(sx), fabs(sy));
    for (guint k = 0; k < i->p->len; k++) {
        P q = *item_point(was, k);
        *item_point(i, k) = (P){fixed.x + (q.x - fixed.x) * sx, fixed.y + (q.y - fixed.y) * sy};
    }
}

/* ---- drawing ---- */

static void draw_image(cairo_t *cr) { /* cr: at the canvas's origin, clipped to the image */
    Box c = ed.doc->now->crop;
    cairo_surface_t *image = ed.doc->image;
    double sf = device_scale();
    cairo_save(cr);
    cairo_translate(cr, ox, oy);
    if (zoom < 1) {
        if (!small || small_zoom != zoom) {
            int w = cairo_image_surface_get_width(image), h = cairo_image_surface_get_height(image);
            g_clear_pointer(&small, cairo_surface_destroy);
            small = cairo_image_surface_create(CAIRO_FORMAT_RGB24, ceil(w * zoom), ceil(h * zoom));
            image_shrink((const uint32_t *)cairo_image_surface_get_data(image), cairo_image_surface_get_stride(image) / 4, w, h,
                         1 / zoom, (uint32_t *)cairo_image_surface_get_data(small), cairo_image_surface_get_stride(small) / 4,
                         cairo_image_surface_get_width(small), cairo_image_surface_get_height(small));
            cairo_surface_mark_dirty(small);
            small_zoom = zoom;
        }
        cairo_scale(cr, 1 / sf, 1 / sf);
        cairo_set_source_surface(cr, small, -round(c.x * zoom), -round(c.y * zoom));
    } else {
        cairo_scale(cr, canvas_unit(), canvas_unit());
        cairo_set_source_surface(cr, image, -c.x, -c.y);
    }
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_NEAREST);
    cairo_paint(cr);
    cairo_restore(cr);
}

static void draw_marks(cairo_t *cr) { /* cr: as for draw_image */
    Box c = ed.doc->now->crop;
    cairo_save(cr);
    cairo_translate(cr, ox, oy);
    cairo_scale(cr, canvas_unit(), canvas_unit());
    cairo_translate(cr, -c.x, -c.y);
    for (guint k = 0; k < ed.doc->now->items->len; k++)
        if (typing_item() != (int)k) item_draw(cr, doc_item(ed.doc, k), ed.doc->image);
    typing_draw(cr);
    if (drag.what == DRAWING) item_draw(cr, drag.draft, ed.doc->image);
    if (drag.what == CROPPING) { /* what would be cut off */
        Box r = box_of(drag.press, drag.last);
        cairo_set_source_rgba(cr, 0, 0, 0, 0.55);
        cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
        cairo_rectangle(cr, c.x, c.y, c.w, c.h);
        cairo_rectangle(cr, r.x, r.y, r.w, r.h);
        cairo_fill(cr);
    }
    cairo_restore(cr);
}

/* Solid around what a click would select, dashed and with handles around what is selected. */
static void draw_outline(cairo_t *cr, const Item *i, gboolean selected) {
    Handle handle[MAX_HANDLES];
    int n = selected ? handles_of(i, handle) : 0;
    Box b = item_box(i);
    P a = canvas_from_image((P){b.x, b.y});
    double m = stroke_margin(i), k = canvas_unit(), dash = 4, pad = selected ? m : MAX(m, 3);
    cairo_set_line_width(cr, selected ? 1 : 1.5);
    for (int blue = 0; blue < 2; blue++) { /* over white: visible on any image */
        cairo_set_source_rgb(cr, blue ? 0.21 : 1, blue ? 0.52 : 1, blue ? 0.89 : 1);
        cairo_set_dash(cr, &dash, selected ? blue : 0, 0);
        cairo_rectangle(cr, a.x - pad, a.y - pad, b.w * k + 2 * pad, b.h * k + 2 * pad);
        cairo_stroke(cr);
    }
    cairo_set_dash(cr, NULL, 0, 0);
    for (int j = 0; j < n; j++) {
        cairo_new_sub_path(cr);
        cairo_arc(cr, handle[j].at.x, handle[j].at.y, 5, 0, 2 * G_PI);
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 0.21, 0.52, 0.89);
        cairo_stroke(cr);
    }
}

static void draw_all(cairo_t *cr) {
    Box c = ed.doc->now->crop;
    double w = c.w * canvas_unit(), h = c.h * canvas_unit();
    cairo_set_source_rgb(cr, 0x17 / 255.0, 0x17 / 255.0, 0x19 / 255.0);
    cairo_paint(cr);
    cairo_save(cr);
    cairo_rectangle(cr, ox, oy, w, h);
    cairo_clip(cr);
    draw_image(cr);
    draw_marks(cr);
    cairo_restore(cr);

    /* Where the image ends, which a dark one does not show by itself: just outside it, and only on the screen. */
    cairo_set_source_rgb(cr, 0x7c / 255.0, 0x7c / 255.0, 0x82 / 255.0);
    cairo_set_line_width(cr, 1);
    cairo_rectangle(cr, ox - 0.5, oy - 0.5, w + 1, h + 1);
    cairo_stroke(cr);

    if (typing()) return;
    if (hot >= 0 && hot != ed.selected && drag.what == IDLE) draw_outline(cr, doc_item(ed.doc, hot), FALSE);
    if (ed.selected >= 0) draw_outline(cr, selected_item(), TRUE);
}

static gboolean on_draw(GtkWidget *w, cairo_t *to, gpointer unused) {
    (void)unused;
    GdkWindow *bin = gtk_layout_get_bin_window(GTK_LAYOUT(w));
    GdkRectangle clip;
    if (!ed.doc || !gtk_cairo_should_draw_window(to, bin)) return FALSE;
    cairo_save(to);
    gtk_cairo_transform_to_window(to, w, bin);
    if (gdk_cairo_get_clip_rectangle(to, &clip)) {
        trace("draw begin %dx%d", clip.width, clip.height);
        int sf = device_scale();
        cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, clip.width * sf, clip.height * sf);
        cairo_surface_set_device_scale(s, sf, sf);
        cairo_t *cr = cairo_create(s);
        cairo_translate(cr, -clip.x, -clip.y);
        draw_all(cr);
        cairo_destroy(cr);
        cairo_set_source_surface(to, s, clip.x, clip.y);
        cairo_paint(to);
        cairo_surface_destroy(s);
        trace("drawn %s", ed.doc->path);
    }
    cairo_restore(to);
    return FALSE; /* the text view being typed in draws itself on top */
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
    GdkWindow *bin = gtk_layout_get_bin_window(GTK_LAYOUT(canvas));
    GdkRectangle now = active_extent();
    if (bin && active_was.width) gdk_window_invalidate_rect(bin, &active_was, FALSE);
    if (bin && now.width) gdk_window_invalidate_rect(bin, &now, FALSE);
    active_was = now;
}

void canvas_refresh(void) {
    hot = -1;
    lay_out();
    active_was = ed.doc ? active_extent() : (GdkRectangle){0};
    gtk_widget_queue_draw(canvas);
}

/* ---- the cursor ---- */

static void set_cursor(const char *name) {
    static const char *now;
    GdkWindow *bin = gtk_layout_get_bin_window(GTK_LAYOUT(canvas));
    if (!bin || now == name) return;
    now = name;
    GdkCursor *c = gdk_cursor_new_from_name(gdk_display_get_default(), name);
    gdk_window_set_cursor(bin, c);
    g_clear_object(&c);
}

static const char *cursor_of_tool(void) { return ed.tool == SELECT ? "default" : ed.tool == TEXT ? "text" : "crosshair"; }
void canvas_reset_cursor(void) { set_cursor(cursor_of_tool()); }

static const char *cursor_of_handle(const Item *i, int handle) {
    if (is_line(i->type)) return "crosshair";
    if (handle >= 4) return handle & 1 ? "ew-resize" : "ns-resize";
    return handle == 0 || handle == 3 ? "nwse-resize" : "nesw-resize";
}

/* ---- the mouse ---- */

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

    P q = to_image(x, y);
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
    (void)unused;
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
    begin_drag(to_image(e->x, e->y), probe(e->x, e->y), was_typing);
    if (!typing()) window_refresh();
    return TRUE;
}

static void hover(GdkEventMotion *e) { /* shows beforehand what a press would do */
    gboolean here = e->window == gtk_layout_get_bin_window(GTK_LAYOUT(canvas)) && !typing();
    Hit hit = here ? probe(e->x, e->y) : (Hit){NOTHING, -1, 0};
    if (hit.what == NOTHING) canvas_reset_cursor();
    else set_cursor(hit.what == BODY ? "move" : cursor_of_handle(doc_item(ed.doc, hit.item), hit.handle));
    if (ed.tool == TEXT && hit.what == NOTHING) hit.item = -1; /* a click there starts a new text */
    if (hit.item == hot) return;
    hot = hit.item;
    redraw_active();
}

static void pan(GdkEventMotion *e) {
    GtkAdjustment *h = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(scroller));
    GtkAdjustment *v = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroller));
    gtk_adjustment_set_value(h, gtk_adjustment_get_value(h) + drag.press.x - e->x_root);
    gtk_adjustment_set_value(v, gtk_adjustment_get_value(v) + drag.press.y - e->y_root);
    drag.press = (P){e->x_root, e->y_root};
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
    } else if (is_line(i->type)) *item_point(i, drag.handle) = shift ? constrain(*item_point(i, !drag.handle), q, i->type) : q;
    else resize(i, drag.was, drag.handle, (P){q.x - drag.press.x, q.y - drag.press.y}, shift);
}

static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, gpointer unused) {
    (void)w;
    (void)unused;
    if (!ed.doc) return FALSE;
    if (drag.what == IDLE) {
        hover(e);
        return FALSE;
    }
    if (drag.what == PANNING) {
        pan(e);
        return TRUE;
    }
    P q = to_image(e->x, e->y);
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
    fit = TRUE;
}

static gboolean on_release(GtkWidget *w, GdkEventButton *e, gpointer unused) {
    (void)w;
    (void)unused;
    if (!ed.doc || drag.what == IDLE || e->button != (drag.what == PANNING ? GDK_BUTTON_MIDDLE : GDK_BUTTON_PRIMARY)) return FALSE;
    int what = drag.what;
    drag.what = IDLE;
    if (what == DRAWING) end_drawing();
    else if (what == CROPPING) end_cropping(to_image(e->x, e->y));
    else if (what == MOVING && !drag.changed && ed.tool == TEXT) { /* a click on a text with the text tool */
        typing_begin(*item_point(selected_item(), 0), ed.selected);
        return TRUE;
    }
    window_refresh();
    return TRUE;
}

static gboolean on_leave(GtkWidget *w, GdkEventCrossing *e, gpointer unused) {
    (void)w;
    (void)e;
    (void)unused;
    if (hot >= 0 && ed.doc) {
        hot = -1;
        redraw_active();
    }
    return FALSE;
}

static gboolean on_scroll(GtkWidget *w, GdkEventScroll *e, gpointer unused) {
    (void)w;
    (void)unused;
    if (!(e->state & GDK_CONTROL_MASK)) return FALSE;
    double dx, dy = 0;
    GdkScrollDirection d;
    if (gdk_event_get_scroll_direction((GdkEvent *)e, &d)) dy = d == GDK_SCROLL_UP ? -1 : d == GDK_SCROLL_DOWN ? 1 : 0;
    else gdk_event_get_scroll_deltas((GdkEvent *)e, &dx, &dy);
    if (dy) zoom_to(zoom * pow(1.2, -dy), (P){e->x, e->y});
    return TRUE;
}

gboolean canvas_cancel_drag(void) {
    if (drag.what != DRAWING && drag.what != CROPPING) return FALSE;
    drag.what = IDLE;
    g_clear_pointer(&drag.draft, item_free);
    window_refresh();
    return TRUE;
}

void canvas_forget(void) {
    drag.what = IDLE;
    g_clear_pointer(&drag.draft, item_free);
    g_clear_pointer(&small, cairo_surface_destroy);
    hot = -1;
}

/* ---- the widget ---- */

GtkWidget *canvas_new(void) {
    canvas = gtk_layout_new(NULL, NULL);
    gtk_widget_set_can_focus(canvas, TRUE);
    gtk_widget_add_events(canvas, GDK_LEAVE_NOTIFY_MASK | GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                                      GDK_POINTER_MOTION_MASK | GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
    g_signal_connect(canvas, "draw", G_CALLBACK(on_draw), NULL);
    g_signal_connect(canvas, "button-press-event", G_CALLBACK(on_press), NULL);
    g_signal_connect(canvas, "motion-notify-event", G_CALLBACK(on_motion), NULL);
    g_signal_connect(canvas, "leave-notify-event", G_CALLBACK(on_leave), NULL);
    g_signal_connect(canvas, "button-release-event", G_CALLBACK(on_release), NULL);
    g_signal_connect(canvas, "scroll-event", G_CALLBACK(on_scroll), NULL);
    scroller = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(scroller), canvas);
    g_signal_connect(scroller, "size-allocate", G_CALLBACK(lay_out), NULL);
    return scroller;
}
