/* Everything is drawn with cairo into memory and only then put on the window: cairo's X11 fallbacks read back from the
 * server, which is very slow on some drivers (see screen.h). */
#include "canvas.h"

#include <math.h>

#include "mouse.h"
#include "typing.h"

enum { PAD = 24, FOOT = 72 }; /* room around the image; FOOT: under it, for the options */

static GtkWidget *canvas, *scroller;
static double zoom = 1;  /* screen pixels per image pixel */
static double ox, oy;    /* where the image starts on the canvas */
static gboolean fit = TRUE;
static cairo_surface_t *small; /* the image at zoom < 1, so that drawing does not shrink it each time */
static double small_zoom;

GtkLayout *canvas_layout(void) { return GTK_LAYOUT(canvas); }
void canvas_focus(void) { gtk_widget_grab_focus(canvas); }

/* ---- coordinates ---- */

static int device_scale(void) { return gtk_widget_get_scale_factor(canvas); }
double canvas_unit(void) { return zoom / device_scale(); }

P canvas_from_image(P q) {
    Box c = ed.doc->now->crop;
    return (P){(q.x - c.x) * canvas_unit() + ox, (q.y - c.y) * canvas_unit() + oy};
}

P canvas_to_image(double x, double y) {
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

static void move_to(double x, double y) { /* what comes to lie in the window's upper left corner */
    gtk_adjustment_set_value(gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(scroller)), x);
    gtk_adjustment_set_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroller)), y);
}

static P corner(void) {
    return (P){gtk_adjustment_get_value(gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(scroller))),
               gtk_adjustment_get_value(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroller)))};
}

void canvas_pan(double dx, double dy) { move_to(corner().x + dx, corner().y + dy); }

static void zoom_to(double z, P under) { /* keeps the image point under that point of the canvas in place */
    if (!ed.doc) return;
    P q = canvas_to_image(under.x, under.y), was = corner();
    fit = z <= 0;
    if (!fit) zoom = CLAMP(z, 0.05, 16);
    window_refresh();
    P now = canvas_from_image(q);
    move_to(now.x - under.x + was.x, now.y - under.y + was.y);
    window_toast("%.0f%%", zoom * 100);
}

void canvas_zoom(double z) { zoom_to(z, (P){0, 0}); }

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
            small = image_shrunk(image, 1 / zoom, ceil(w * zoom), ceil(h * zoom));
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
    mouse_draw(cr);
    cairo_restore(cr);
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

    mouse_outlines(cr);
}

static gboolean on_draw(GtkWidget *w, cairo_t *to, gpointer unused) {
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

void canvas_refresh(void) {
    lay_out();
    mouse_refresh();
    gtk_widget_queue_draw(canvas);
}

void canvas_forget(void) {
    mouse_forget();
    g_clear_pointer(&small, cairo_surface_destroy);
}

/* ---- the widget ---- */

static gboolean on_scroll(GtkWidget *w, GdkEventScroll *e, gpointer unused) {
    if (!(e->state & GDK_CONTROL_MASK)) return FALSE;
    double dx, dy = 0;
    GdkScrollDirection d;
    if (gdk_event_get_scroll_direction((GdkEvent *)e, &d)) dy = d == GDK_SCROLL_UP ? -1 : d == GDK_SCROLL_DOWN ? 1 : 0;
    else gdk_event_get_scroll_deltas((GdkEvent *)e, &dx, &dy);
    if (dy) zoom_to(zoom * pow(1.2, -dy), (P){e->x, e->y});
    return TRUE;
}

GtkWidget *canvas_new(void) {
    canvas = gtk_layout_new(NULL, NULL);
    gtk_widget_set_can_focus(canvas, TRUE);
    gtk_widget_add_events(canvas, GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
    g_signal_connect(canvas, "draw", G_CALLBACK(on_draw), NULL);
    g_signal_connect(canvas, "scroll-event", G_CALLBACK(on_scroll), NULL);
    mouse_watch(canvas);
    scroller = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(scroller), canvas);
    g_signal_connect(scroller, "size-allocate", G_CALLBACK(lay_out), NULL);
    return scroller;
}
