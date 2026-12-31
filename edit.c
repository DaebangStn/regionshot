/* regionshot-edit: look through the captures in ~/Pictures and mark them up.
 *
 * Marks stay objects until export: each document keeps its untouched image, a list of items and a crop, and undo
 * is a stack of copies of that small state. Everything is drawn with cairo into image surfaces and only then put
 * on the window: cairo's X11 fallbacks read back from the server, which is very slow here (see regionshot.c).
 *
 * The program stays in the tray: closing the window only hides it, with the marks kept.
 */
#define _GNU_SOURCE
#include <gdk/gdkx.h>
#include <gtk/gtk.h>
#include <math.h>

#include "shared.h"

typedef enum { SELECT, PEN, MARKER, LINE, ARROW, RECT, ELLIPSE, TEXT, PIXELATE, CROP, N_TOOLS } Tool;
typedef struct { double x, y; } P;
typedef struct { double x, y, w, h; } Box;

typedef struct {
    Tool type;
    GdkRGBA color;
    double size; /* line width, letter height or mosaic cell size, in image pixels */
    gboolean fill; /* RECT, ELLIPSE */
    GArray *p; /* PEN, MARKER: the path; TEXT: one point; the others: two corners / ends */
    char *text;
} Item;

typedef struct { GPtrArray *items; Box crop; } State;
typedef struct { char *path; cairo_surface_t *img; /* only while it is on the canvas */ State *cur; GQueue undo, redo; gboolean unsaved; } Doc;

static const struct { const char *name; guint key; double size, min, max; const char *color; } TOOLS[N_TOOLS] = {
    [SELECT] = {"선택  V", GDK_KEY_v, 0, 0, 0, "#ff453a"},
    [PEN] = {"펜  P", GDK_KEY_p, 6, 2, 40, "#ff453a"},
    [MARKER] = {"형광펜  M", GDK_KEY_m, 32, 10, 100, "#ffd60a"},
    [LINE] = {"선  L", GDK_KEY_l, 6, 2, 40, "#ff453a"},
    [ARROW] = {"화살표  A", GDK_KEY_a, 6, 2, 40, "#ff453a"},
    [RECT] = {"사각형  R", GDK_KEY_r, 6, 2, 40, "#ff453a"},
    [ELLIPSE] = {"타원  E", GDK_KEY_e, 6, 2, 40, "#ff453a"},
    [TEXT] = {"글자  T", GDK_KEY_t, 40, 16, 160, "#ff453a"},
    [PIXELATE] = {"모자이크  B", GDK_KEY_b, 20, 6, 60, "#ff453a"},
    [CROP] = {"자르기  C", GDK_KEY_c, 0, 0, 0, "#ff453a"},
};
static const char *SWATCHES[] = {"#ff453a", "#ff9f0a", "#ffd60a", "#30d158", "#0a84ff", "#1c1c1e", "#ffffff"};
enum { N_SWATCHES = G_N_ELEMENTS(SWATCHES), PAD = 24, FOOT = 72 }; /* room around the image; FOOT: under it, for the options */

static GtkApplication *app;
static GtkWidget *win, *canvas, *scroller, *list, *undo_btn, *redo_btn;
static GtkWidget *options, *swatches, *swatch[N_SWATCHES], *size_scale, *fill_btn, *toast_box, *toast_label, *tool_btn[N_TOOLS];
static GHashTable *docs; /* path -> Doc with marks on it: marks survive looking at another capture and closing the window */
static GHashTable *hidden; /* names taken off the list with Ctrl+W; their files stay */
static GThreadPool *thumbs;
static char *shots_dir;

static Doc *doc;
static Tool tool = RECT;
static struct { GdkRGBA color; double size; } style[N_TOOLS];
static gboolean fill, props_busy;
static int sel = -1;

static double zoom = 1, ox, oy; /* zoom: screen pixels per image pixel; ox, oy: where the image starts on the canvas */
static gboolean fit = TRUE;
static cairo_surface_t *small; /* the image at zoom < 1, so that redrawing does not rescale it each time */
static double small_zoom;

static enum { IDLE, DRAWING, MOVING, RESIZING, CROPPING, PANNING } drag;
static Item *draft;
static P press, last;
static int handle;
static int hot = -1; /* the item a click would select, outlined while the mouse is over it */
static Item *grabbed; /* the item being resized, as it was at the press */
static gboolean drag_changed;

static GtkWidget *text_view; /* the text being typed */
static GtkCssProvider *text_css;
static P text_at;
static int text_index; /* the item being retyped, or -1 */
static char *preedit;

/* ---- items, state, undo ---- */

static P *pt(const Item *i, int k) { return &g_array_index(i->p, P, k); }
static Item *item_new(Tool t, P a) {
    Item *i = g_new0(Item, 1);
    *i = (Item){.type = t, .color = style[t].color, .size = style[t].size, .fill = fill, .p = g_array_new(0, 0, sizeof(P))};
    g_array_append_val(i->p, a);
    return i;
}
static void item_free(gpointer v) { Item *i = v; g_array_unref(i->p); g_free(i->text); g_free(i); }
static gpointer item_copy(gconstpointer v, gpointer u) {
    (void)u;
    const Item *i = v; Item *c = g_memdup2(i, sizeof *i);
    c->p = g_array_copy(i->p); c->text = g_strdup(i->text);
    return c;
}
static State *state_copy(const State *s) {
    State *c = g_new(State, 1);
    *c = (State){g_ptr_array_copy(s->items, item_copy, NULL), s->crop};
    g_ptr_array_set_free_func(c->items, item_free);
    return c;
}
static void state_free(gpointer v) { State *s = v; g_ptr_array_unref(s->items); g_free(s); }
static Item *item_at(int k) { return doc->cur->items->pdata[k]; }

static void refresh(void);
static const void *undo_tag;
/* tag: consecutive changes with the same one (turning the size wheel) make one undo step */
static void remember(const void *tag) {
    if (!(tag && tag == undo_tag)) g_queue_push_tail(&doc->undo, state_copy(doc->cur));
    undo_tag = tag;
    g_queue_clear_full(&doc->redo, state_free);
    doc->unsaved = TRUE;
}
static void step(GQueue *from, GQueue *to) {
    if (!doc || g_queue_is_empty(from)) return;
    g_queue_push_tail(to, doc->cur);
    doc->cur = g_queue_pop_tail(from);
    doc->unsaved = TRUE; undo_tag = NULL; sel = -1;
    refresh();
}

/* ---- drawing (image coordinates) ---- */

static Box span(P a, P b) { return (Box){MIN(a.x, b.x), MIN(a.y, b.y), fabs(a.x - b.x), fabs(a.y - b.y)}; }

static PangoLayout *text_layout(cairo_t *cr, const char *text, double px) {
    PangoLayout *l = pango_cairo_create_layout(cr);
    PangoFontDescription *f = pango_font_description_from_string("Sans Bold");
    pango_font_description_set_absolute_size(f, px * PANGO_SCALE);
    pango_layout_set_font_description(l, f);
    pango_layout_set_text(l, text, -1);
    pango_font_description_free(f);
    return l;
}

/* From an item's point down to its layout's top. The first baseline sits at a fixed distance under the point, whatever
 * fonts the line needs: a Hangul letter would otherwise push the Latin ones before it down. */
static double text_top(PangoLayout *l, double px) { return 1.069 * px - pango_layout_get_baseline(l) / (double)PANGO_SCALE; }

static void draw_mosaic(cairo_t *cr, cairo_surface_t *img, Box b, int cell) {
    int W = cairo_image_surface_get_width(img), H = cairo_image_surface_get_height(img);
    int st = cairo_image_surface_get_stride(img) / 4;
    const uint32_t *px = (const uint32_t *)cairo_image_surface_get_data(img);
    int x0 = MAX(0, floor(b.x)), y0 = MAX(0, floor(b.y)), x1 = MIN(W, ceil(b.x + b.w)), y1 = MIN(H, ceil(b.y + b.h));
    cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
    for (int y = y0; y < y1; y += cell)
        for (int x = x0; x < x1; x += cell) {
            int xe = MIN(x + cell, x1), ye = MIN(y + cell, y1);
            uint64_t r = 0, g = 0, bl = 0; double n = (double)(xe - x) * (ye - y) * 255;
            for (int j = y; j < ye; j++)
                for (int i = x; i < xe; i++) { uint32_t c = px[j * st + i]; r += c >> 16 & 255; g += c >> 8 & 255; bl += c & 255; }
            cairo_set_source_rgb(cr, r / n, g / n, bl / n);
            cairo_rectangle(cr, x, y, xe - x, ye - y);
            cairo_fill(cr);
        }
}

static void draw_item(cairo_t *cr, const Item *i, cairo_surface_t *img) {
    P a = *pt(i, 0), b = *pt(i, i->p->len - 1);
    Box r = span(a, b);
    cairo_save(cr);
    gdk_cairo_set_source_rgba(cr, &i->color);
    cairo_set_line_width(cr, i->size);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    switch (i->type) {
    case MARKER:
        cairo_set_source_rgba(cr, i->color.red, i->color.green, i->color.blue, 0.4); /* fall through */
    case PEN: /* a curve through the midpoints rounds off the mouse's corners */
        cairo_move_to(cr, a.x, a.y);
        for (guint k = 1; k + 1 < i->p->len; k++) {
            P q = *pt(i, k), n = *pt(i, k + 1), c; double mx = (q.x + n.x) / 2, my = (q.y + n.y) / 2;
            cairo_get_current_point(cr, &c.x, &c.y);
            cairo_curve_to(cr, c.x + (q.x - c.x) * 2 / 3, c.y + (q.y - c.y) * 2 / 3,
                           mx + (q.x - mx) * 2 / 3, my + (q.y - my) * 2 / 3, mx, my);
        }
        cairo_line_to(cr, b.x, b.y);
        cairo_stroke(cr);
        break;
    case LINE:
        cairo_move_to(cr, a.x, a.y); cairo_line_to(cr, b.x, b.y); cairo_stroke(cr);
        break;
    case ARROW: {
        double len = hypot(b.x - a.x, b.y - a.y);
        if (len < 1) break;
        double head = MIN(MAX(i->size * 4, 14), len), ux = (b.x - a.x) / len, uy = (b.y - a.y) / len, half = head * 0.42;
        double bx = b.x - ux * head, by = b.y - uy * head;
        if (len > head) { cairo_move_to(cr, a.x, a.y); cairo_line_to(cr, bx + ux, by + uy); cairo_stroke(cr); }
        cairo_move_to(cr, b.x, b.y);
        cairo_line_to(cr, bx - uy * half, by + ux * half);
        cairo_line_to(cr, bx + uy * half, by - ux * half);
        cairo_close_path(cr); cairo_fill(cr);
        break;
    }
    case RECT:
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER);
        cairo_rectangle(cr, r.x, r.y, r.w, r.h);
        if (i->fill) cairo_fill_preserve(cr); /* the outline too: filling does not change the outer size */
        cairo_stroke(cr);
        break;
    case ELLIPSE:
        if (r.w < 1 || r.h < 1) break;
        cairo_save(cr);
        cairo_translate(cr, r.x + r.w / 2, r.y + r.h / 2); cairo_scale(cr, r.w / 2, r.h / 2);
        cairo_arc(cr, 0, 0, 1, 0, 2 * G_PI);
        cairo_restore(cr);
        if (i->fill) cairo_fill_preserve(cr);
        cairo_stroke(cr);
        break;
    case TEXT: {
        PangoLayout *l = text_layout(cr, i->text, i->size);
        cairo_move_to(cr, a.x, a.y + text_top(l, i->size)); pango_cairo_show_layout(cr, l);
        g_object_unref(l);
        break;
    }
    case PIXELATE: draw_mosaic(cr, img, r, MAX(2, (int)i->size)); break;
    default: break;
    }
    cairo_restore(cr);
}

static Box item_box(const Item *i) {
    P a = *pt(i, 0), b = a;
    for (guint k = 1; k < i->p->len; k++) {
        P q = *pt(i, k);
        a = (P){MIN(a.x, q.x), MIN(a.y, q.y)}; b = (P){MAX(b.x, q.x), MAX(b.y, q.y)};
    }
    if (i->type != TEXT) return span(a, b);
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_A8, 1, 1);
    cairo_t *cr = cairo_create(s); PangoLayout *l = text_layout(cr, i->text, i->size); int w, h;
    pango_layout_get_pixel_size(l, &w, &h);
    a.y += text_top(l, i->size);
    g_object_unref(l); cairo_destroy(cr); cairo_surface_destroy(s);
    return (Box){a.x, a.y, w, h};
}

/* The topmost item with ink within reach of q: draw each into a tiny surface there and look. */
static int item_under(P q) {
    int n = 13; double reach = 6 * gtk_widget_get_scale_factor(canvas) / zoom; /* 6 screen units each way */
    for (int k = doc->cur->items->len - 1; k >= 0; k--) {
        Item *i = item_at(k); gboolean hit = FALSE;
        if (i->type == TEXT || i->type == PIXELATE) {
            Box b = item_box(i);
            hit = q.x >= b.x && q.y >= b.y && q.x <= b.x + b.w && q.y <= b.y + b.h;
        } else {
            cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, n, n);
            cairo_t *cr = cairo_create(s);
            cairo_scale(cr, n / (2 * reach), n / (2 * reach));
            cairo_translate(cr, reach - q.x, reach - q.y);
            draw_item(cr, i, doc->img);
            cairo_destroy(cr); cairo_surface_flush(s);
            const uint8_t *d = cairo_image_surface_get_data(s); int bytes = cairo_image_surface_get_stride(s) * n;
            for (int j = 3; j < bytes && !hit; j += 4) hit = d[j] != 0;
            cairo_surface_destroy(s);
        }
        if (hit) return k;
    }
    return -1;
}

static cairo_surface_t *flatten(void) {
    Box c = doc->cur->crop;
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, c.w, c.h);
    cairo_t *cr = cairo_create(s);
    cairo_translate(cr, -c.x, -c.y);
    cairo_set_source_surface(cr, doc->img, 0, 0); cairo_paint(cr);
    for (guint k = 0; k < doc->cur->items->len; k++) draw_item(cr, item_at(k), doc->img);
    cairo_destroy(cr); cairo_surface_flush(s);
    return s;
}

/* ---- canvas ---- */

static double unit(void) { return zoom / gtk_widget_get_scale_factor(canvas); } /* canvas units per image pixel */
static P to_image(double x, double y) { return (P){(x - ox) / unit() + doc->cur->crop.x, (y - oy) / unit() + doc->cur->crop.y}; }
static P to_canvas(P q) { return (P){(q.x - doc->cur->crop.x) * unit() + ox, (q.y - doc->cur->crop.y) * unit() + oy}; }

static gboolean toast_end(gpointer u) { *(guint *)u = 0; if (win) gtk_revealer_set_reveal_child(GTK_REVEALER(toast_box), FALSE); return G_SOURCE_REMOVE; }
static void toast(const char *note) {
    static guint timer;
    if (timer) g_source_remove(timer);
    gtk_label_set_text(GTK_LABEL(toast_label), note);
    gtk_revealer_set_reveal_child(GTK_REVEALER(toast_box), TRUE);
    timer = g_timeout_add(1600, toast_end, &timer);
}

static void place_text(void);
static void layout(void) { /* zoom, size and position of the image for the present window */
    if (!doc) return;
    int sf = gtk_widget_get_scale_factor(canvas), vw = gtk_widget_get_allocated_width(scroller), vh = gtk_widget_get_allocated_height(scroller);
    Box c = doc->cur->crop;
    if (fit) zoom = CLAMP(MIN((vw - 2.0 * PAD) * sf / c.w, (vh - PAD - (double)FOOT) * sf / c.h), 0.05, 1);
    int w = ceil(c.w * unit()), h = ceil(c.h * unit());
    ox = MAX(PAD, (vw - w) / 2); oy = MAX(PAD, (vh - FOOT + PAD - h) / 2);
    w = fit ? 1 : w + 2 * PAD; h = fit ? 1 : h + PAD + FOOT;
    guint ow, oh;
    gtk_layout_get_size(GTK_LAYOUT(canvas), &ow, &oh);
    if (ow != (guint)w || oh != (guint)h) gtk_layout_set_size(GTK_LAYOUT(canvas), w, h);
    place_text();
}

static void show_props(void);
static void refresh(void) {
    hot = -1;
    layout();
    show_props();
    gtk_widget_set_sensitive(undo_btn, doc && !g_queue_is_empty(&doc->undo));
    gtk_widget_set_sensitive(redo_btn, doc && !g_queue_is_empty(&doc->redo));
    char *title = doc ? g_path_get_basename(doc->path) : g_strdup("regionshot");
    gtk_window_set_title(GTK_WINDOW(win), title); /* seen in the window switcher only */
    g_free(title);
    gtk_widget_queue_draw(canvas);
}

static void set_zoom(double z, double cx, double cy) { /* keep the image point under (cx, cy) of the canvas in place */
    if (!doc) return;
    GtkAdjustment *h = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(scroller)), *v = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroller));
    P q = to_image(cx, cy); double sx = cx - gtk_adjustment_get_value(h), sy = cy - gtk_adjustment_get_value(v);
    fit = z <= 0;
    if (!fit) zoom = CLAMP(z, 0.05, 16);
    refresh();
    P n = to_canvas(q);
    gtk_adjustment_set_value(h, n.x - sx); gtk_adjustment_set_value(v, n.y - sy);
    char *note = g_strdup_printf("%.0f%%", zoom * 100);
    toast(note); g_free(note);
}

static cairo_surface_t *scaled_image(void) {
    if (small && small_zoom == zoom) return small;
    if (small) cairo_surface_destroy(small);
    small = cairo_image_surface_create(CAIRO_FORMAT_RGB24, ceil(cairo_image_surface_get_width(doc->img) * zoom), ceil(cairo_image_surface_get_height(doc->img) * zoom));
    cairo_t *cr = cairo_create(small);
    cairo_scale(cr, zoom, zoom);
    cairo_set_source_surface(cr, doc->img, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_GOOD);
    cairo_paint(cr); cairo_destroy(cr);
    small_zoom = zoom;
    return small;
}

static double margin(const Item *i) { return i->type == PEN || i->type == MARKER ? i->size / 2 * unit() : 0; } /* a stroke's box is its path's */

/* On the canvas. Lines have their two ends, text its lower right corner (scaled from the top left), all else the corners
 * 0-3 (bit 0: right, bit 1: lower) and, on sides long enough for them, the middles 4-7: top, right, bottom, left. */
enum { MAX_HANDLES = 8 };
static int handles(const Item *i, P out[MAX_HANDLES], int id[MAX_HANDLES]) {
    int n = 0;
    if (i->type == LINE || i->type == ARROW) { for (; n < 2; n++) { out[n] = to_canvas(*pt(i, n)); id[n] = n; } return n; }
    Box b = item_box(i); double m = margin(i);
    P a = to_canvas((P){b.x, b.y}), z = to_canvas((P){b.x + b.w, b.y + b.h}); a.x -= m; a.y -= m; z.x += m; z.y += m;
    if (i->type == TEXT) { out[0] = z; id[0] = 3; return 1; }
    for (; n < 4; n++) { out[n] = (P){n & 1 ? z.x : a.x, n & 2 ? z.y : a.y}; id[n] = n; }
    for (int k = 4; k < 8; k++) {
        if ((k & 1 ? z.y - a.y : z.x - a.x) < 48) continue;
        out[n] = k & 1 ? (P){k == 5 ? z.x : a.x, (a.y + z.y) / 2} : (P){(a.x + z.x) / 2, k == 6 ? z.y : a.y}; id[n++] = k;
    }
    return n;
}

static P constrain(P a, P b, Tool t);
static void resize(Item *i, P by, gboolean shift) { /* by: how far the handle has been dragged; Shift: a square, or a stroke's own proportions */
    Box b = item_box(grabbed); gboolean stroke = i->type == PEN || i->type == MARKER;
    int right = handle < 4 ? handle & 1 : handle == 5, lower = handle < 4 ? handle >> 1 : handle == 6;
    gboolean wide = handle < 4 || handle & 1, high = handle < 4 || !(handle & 1);
    P from = {right ? b.x : b.x + b.w, lower ? b.y : b.y + b.h}, at = {right ? b.x + b.w : b.x, lower ? b.y + b.h : b.y}; /* the fixed corner, the dragged one */
    P to = {wide ? at.x + by.x : at.x, high ? at.y + by.y : at.y};
    if (shift && handle < 4 && !stroke) to = constrain(from, to, i->type);
    double sx = at.x == from.x ? 1 : (to.x - from.x) / (at.x - from.x), sy = at.y == from.y ? 1 : (to.y - from.y) / (at.y - from.y);
    if (shift && handle < 4 && stroke) sx = sy = MAX(fabs(sx), fabs(sy));
    for (guint k = 0; k < i->p->len; k++) *pt(i, k) = (P){from.x + (pt(grabbed, k)->x - from.x) * sx, from.y + (pt(grabbed, k)->y - from.y) * sy};
}

static void draw_typing(cairo_t *cr);
static gboolean on_draw(GtkWidget *w, cairo_t *win_cr, gpointer u) {
    (void)u;
    GdkWindow *bin = gtk_layout_get_bin_window(GTK_LAYOUT(w)); GdkRectangle clip;
    if (!doc || !gtk_cairo_should_draw_window(win_cr, bin)) return FALSE;
    cairo_save(win_cr);
    gtk_cairo_transform_to_window(win_cr, w, bin);
    if (!gdk_cairo_get_clip_rectangle(win_cr, &clip)) { cairo_restore(win_cr); return FALSE; }
    int sf = gtk_widget_get_scale_factor(w); Box c = doc->cur->crop; double k = unit();
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, clip.width * sf, clip.height * sf);
    cairo_surface_set_device_scale(s, sf, sf);
    cairo_t *cr = cairo_create(s);
    cairo_translate(cr, -clip.x, -clip.y);
    cairo_set_source_rgb(cr, 0x17 / 255.0, 0x17 / 255.0, 0x19 / 255.0); cairo_paint(cr);

    cairo_save(cr);
    cairo_rectangle(cr, ox, oy, c.w * k, c.h * k); cairo_clip(cr);
    cairo_translate(cr, ox, oy);
    if (zoom < 1) {
        cairo_save(cr);
        cairo_scale(cr, 1.0 / sf, 1.0 / sf);
        cairo_set_source_surface(cr, scaled_image(), -round(c.x * zoom), -round(c.y * zoom));
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_NEAREST);
        cairo_paint(cr); cairo_restore(cr);
    }
    cairo_scale(cr, k, k);
    cairo_translate(cr, -c.x, -c.y);
    if (zoom >= 1) {
        cairo_set_source_surface(cr, doc->img, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_NEAREST);
        cairo_paint(cr);
    }
    for (guint i = 0; i < doc->cur->items->len; i++)
        if (!(text_view && text_index == (int)i)) draw_item(cr, item_at(i), doc->img);
    if (text_view) draw_typing(cr);
    if (draft && drag == DRAWING) draw_item(cr, draft, doc->img);
    if (drag == CROPPING) {
        Box r = span(press, last);
        cairo_set_source_rgba(cr, 0, 0, 0, 0.55); cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
        cairo_rectangle(cr, c.x, c.y, c.w, c.h); cairo_rectangle(cr, r.x, r.y, r.w, r.h); cairo_fill(cr);
    }
    cairo_restore(cr);

    /* where the image ends, which a dark one does not show by itself; just outside it, and only on the screen */
    cairo_set_source_rgb(cr, 0x7c / 255.0, 0x7c / 255.0, 0x82 / 255.0); cairo_set_line_width(cr, 1);
    cairo_rectangle(cr, ox - 0.5, oy - 0.5, c.w * k + 1, c.h * k + 1); cairo_stroke(cr);

    for (int which = 0; which < 2; which++) { /* outlines: solid for what a click would select, dashed with handles for what is selected */
        int k_item = which ? sel : hot;
        if (k_item < 0 || text_view || (!which && (hot == sel || drag != IDLE))) continue;
        Item *i = item_at(k_item); Box b = item_box(i); P a = to_canvas((P){b.x, b.y}), hs[MAX_HANDLES]; int id[MAX_HANDLES], n = which ? handles(i, hs, id) : 0;
        double pad = which && n && !margin(i) ? 0 : MAX(margin(i), which ? 0 : 3);
        cairo_set_line_width(cr, which ? 1 : 1.5);
        for (int pass = 0; pass < 2; pass++) { /* white under blue: visible on any image */
            double dash = 4;
            cairo_set_source_rgb(cr, pass ? 0.21 : 1, pass ? 0.52 : 1, pass ? 0.89 : 1);
            cairo_set_dash(cr, &dash, which ? pass : 0, 0);
            cairo_rectangle(cr, a.x - pad, a.y - pad, b.w * k + 2 * pad, b.h * k + 2 * pad); cairo_stroke(cr);
        }
        cairo_set_dash(cr, NULL, 0, 0);
        for (int j = 0; j < n; j++) {
            cairo_arc(cr, hs[j].x, hs[j].y, 5, 0, 2 * G_PI);
            cairo_set_source_rgb(cr, 1, 1, 1); cairo_fill_preserve(cr);
            cairo_set_source_rgb(cr, 0.21, 0.52, 0.89); cairo_stroke(cr);
        }
    }
    cairo_destroy(cr);
    cairo_set_source_surface(win_cr, s, clip.x, clip.y);
    cairo_paint(win_cr);
    cairo_surface_destroy(s);
    cairo_restore(win_cr);
    return FALSE; /* the text view being typed in draws itself on top */
}

/* ---- typing text on the image ---- */

/* The text view only takes the keys (it knows input methods, selection, clipboard) and is itself invisible: what is
 * typed is drawn by the same code as finished text, so nothing moves when typing ends. */

static double typing_size(void) { return text_index >= 0 ? item_at(text_index)->size : style[TEXT].size; }

static char *typed(int *caret, int *from, int *to) { /* with the syllable being composed; byte offsets */
    GtkTextIter b, e, c, s; GtkTextBuffer *buf = gtk_text_view_get_buffer(GTK_TEXT_VIEW(text_view));
    gtk_text_buffer_get_bounds(buf, &b, &e);
    gtk_text_buffer_get_iter_at_mark(buf, &c, gtk_text_buffer_get_insert(buf));
    gtk_text_buffer_get_iter_at_mark(buf, &s, gtk_text_buffer_get_selection_bound(buf));
    char *before = gtk_text_buffer_get_text(buf, &b, &c, FALSE), *after = gtk_text_buffer_get_text(buf, &c, &e, FALSE);
    char *to_sel = gtk_text_buffer_get_text(buf, &b, &s, FALSE), *all = g_strconcat(before, preedit ? preedit : "", after, NULL);
    int pre = preedit ? strlen(preedit) : 0, at = strlen(before), other = strlen(to_sel);
    *caret = at + pre;
    *from = pre ? at : MIN(at, other); *to = pre ? at + pre : MAX(at, other); /* composing, else selected */
    g_free(before); g_free(after); g_free(to_sel);
    return all;
}

static void draw_typing(cairo_t *cr) {
    int caret, from, to; char *all = typed(&caret, &from, &to); double px = typing_size();
    PangoLayout *l = text_layout(cr, all, px); PangoRectangle r;
    double y = text_at.y + text_top(l, px);
    if (to > from) {
        PangoAttrList *as = pango_attr_list_new();
        PangoAttribute *bg = pango_attr_background_new(0x0a0a, 0x8484, 0xffff), *al = pango_attr_background_alpha_new(0x5000);
        bg->start_index = al->start_index = from; bg->end_index = al->end_index = to;
        pango_attr_list_insert(as, bg); pango_attr_list_insert(as, al);
        pango_layout_set_attributes(l, as); pango_attr_list_unref(as);
    }
    gdk_cairo_set_source_rgba(cr, text_index >= 0 ? &item_at(text_index)->color : &style[TEXT].color);
    cairo_move_to(cr, text_at.x, y); pango_cairo_show_layout(cr, l);
    pango_layout_index_to_pos(l, caret, &r);
    cairo_set_source_rgb(cr, 0x0a / 255.0, 0x84 / 255.0, 1);
    cairo_rectangle(cr, text_at.x + r.x / (double)PANGO_SCALE, y + r.y / (double)PANGO_SCALE, 1.5 / unit(), r.height / (double)PANGO_SCALE);
    cairo_fill(cr);
    g_object_unref(l); g_free(all);
}

static void place_text(void) {
    if (!text_view) return;
    P q = to_canvas(text_at); char size[G_ASCII_DTOSTR_BUF_SIZE]; double px = typing_size();
    char *css = g_strdup_printf("textview, textview text, textview text selection { background: transparent; color: transparent; caret-color: transparent; "
                                "font-family: Sans; font-weight: bold; font-size: %spx; }", g_ascii_formatd(size, sizeof size, "%.2f", px * unit()));
    gtk_css_provider_load_from_data(text_css, css, -1, NULL);
    gtk_layout_move(GTK_LAYOUT(canvas), text_view, round(q.x), round(q.y));
    /* A text view does not grow with its text by itself; the 4 letters of room keep it from scrolling before it has. */
    int c, f, t; char *all = typed(&c, &f, &t); GArray *p = g_array_new(0, 0, sizeof(P));
    g_array_append_val(p, text_at);
    Box b = item_box(&(Item){.type = TEXT, .size = px, .p = p, .text = all});
    gtk_widget_set_size_request(text_view, (b.w + 4 * px) * unit(), b.h * unit());
    g_array_unref(p); g_free(all); g_free(css);
    gtk_widget_queue_draw(canvas);
}
static void unscroll(GtkWidget *v) {
    gtk_adjustment_set_value(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(v)), 0);
    gtk_adjustment_set_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(v)), 0);
}
static void on_preedit(GtkTextView *v, const char *s, gpointer u) { (void)v; (void)u; g_free(preedit); preedit = g_strdup(s); place_text(); }

static void begin_text(P at, int index) {
    text_index = sel = index; text_at = at;
    text_css = gtk_css_provider_new();
    GtkWidget *v = gtk_text_view_new();
    gtk_style_context_add_provider(gtk_widget_get_style_context(v), GTK_STYLE_PROVIDER(text_css), GTK_STYLE_PROVIDER_PRIORITY_USER);
    g_signal_connect_after(v, "size-allocate", G_CALLBACK(unscroll), NULL);
    g_signal_connect(v, "preedit-changed", G_CALLBACK(on_preedit), NULL);
    gtk_layout_put(GTK_LAYOUT(canvas), v, 0, 0);
    if (index >= 0) gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(v)), item_at(index)->text, -1);
    g_signal_connect(gtk_text_view_get_buffer(GTK_TEXT_VIEW(v)), "changed", G_CALLBACK(place_text), NULL);
    g_signal_connect(gtk_text_view_get_buffer(GTK_TEXT_VIEW(v)), "mark-set", G_CALLBACK(place_text), NULL); /* the caret */
    text_view = v;
    place_text();
    gtk_widget_show(v); gtk_widget_grab_focus(v);
    refresh();
}

static void end_text(void) {
    if (!text_view) return;
    GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(text_view)); GtkTextIter s, e;
    if (preedit && *preedit) gtk_text_buffer_insert_at_cursor(b, preedit, -1); /* the Hangul syllable still being composed */
    gtk_text_buffer_get_bounds(b, &s, &e);
    char *text = g_strchomp(gtk_text_buffer_get_text(b, &s, &e, FALSE));
    GtkWidget *v = text_view;
    text_view = NULL;
    gtk_widget_destroy(v); g_clear_object(&text_css); g_clear_pointer(&preedit, g_free);
    if (text_index >= 0 && strcmp(text, item_at(text_index)->text)) {
        remember(NULL);
        if (*text) { g_free(item_at(text_index)->text); item_at(text_index)->text = g_strdup(text); }
        else { g_ptr_array_remove_index(doc->cur->items, text_index); sel = -1; }
    } else if (text_index < 0 && *text) {
        remember(NULL);
        Item *i = item_new(TEXT, text_at); i->text = g_strdup(text);
        g_ptr_array_add(doc->cur->items, i);
        sel = doc->cur->items->len - 1;
    }
    g_free(text);
    gtk_widget_grab_focus(canvas);
    refresh();
}

/* ---- mouse ---- */

static P constrain(P a, P b, Tool t) { /* Shift: lines at 45° steps, boxes square */
    double dx = b.x - a.x, dy = b.y - a.y;
    if (t == LINE || t == ARROW) {
        double r = hypot(dx, dy), th = round(atan2(dy, dx) / (G_PI / 4)) * (G_PI / 4);
        return (P){a.x + r * cos(th), a.y + r * sin(th)};
    }
    double m = MAX(fabs(dx), fabs(dy));
    return (P){a.x + copysign(m, dx), a.y + copysign(m, dy)};
}

/* What a press at (x, y) of the canvas takes hold of. The select tool takes any item, also by the inside of an outline;
 * a drawing tool takes the selected one (the one just drawn) by its ink, so that it can still draw over the others. */
static enum { NOTHING, HANDLE, BODY } probe(double x, double y, int *item) {
    P hs[MAX_HANDLES], q = to_image(x, y); int id[MAX_HANDLES];
    *item = -1;
    if (tool == CROP) return NOTHING;
    int n = sel >= 0 ? handles(item_at(sel), hs, id) : 0;
    for (int k = 0; k < n; k++)
        if (hypot(hs[k].x - x, hs[k].y - y) <= 9) { handle = id[k]; *item = sel; return HANDLE; }
    *item = item_under(q);
    if (tool == SELECT)
        for (int k = doc->cur->items->len - 1; *item < 0 && k >= 0; k--) {
            Box b = item_box(item_at(k));
            if (q.x >= b.x && q.y >= b.y && q.x <= b.x + b.w && q.y <= b.y + b.h) *item = k;
        }
    if (*item < 0) return NOTHING;
    return tool == SELECT || *item == sel || (tool == TEXT && item_at(*item)->type == TEXT) ? BODY : NOTHING;
}

static void set_cursor(const char *name) {
    static const char *now; GdkWindow *bin = gtk_layout_get_bin_window(GTK_LAYOUT(canvas));
    if (!bin || now == name) return;
    now = name;
    GdkCursor *c = gdk_cursor_new_from_name(gdk_display_get_default(), name);
    gdk_window_set_cursor(bin, c);
    g_clear_object(&c);
}
static const char *tool_cursor(void) { return tool == SELECT ? "default" : tool == TEXT ? "text" : "crosshair"; }

static int clicked; /* the item under a drawing tool's press: selected if the press turns out to be a click */
static double grab_size;

static gboolean on_press(GtkWidget *w, GdkEventButton *e, gpointer u) {
    (void)u;
    if (!doc || e->window != gtk_layout_get_bin_window(GTK_LAYOUT(w))) return FALSE;
    if (e->button == 2) { drag = PANNING; press = (P){e->x_root, e->y_root}; return TRUE; }
    if (e->button != 1) return FALSE;
    undo_tag = NULL;
    gboolean typing = text_view != NULL;
    end_text();
    gtk_widget_grab_focus(w);
    P q = press = last = to_image(e->x, e->y);
    if (e->type == GDK_2BUTTON_PRESS && tool == SELECT && sel >= 0 && item_at(sel)->type == TEXT) {
        drag = IDLE; begin_text(*pt(item_at(sel), 0), sel);
        return TRUE;
    }
    if (e->type != GDK_BUTTON_PRESS) return TRUE;
    int got = probe(e->x, e->y, &clicked);
    drag_changed = FALSE;
    if (got != NOTHING) {
        sel = clicked; grab_size = item_at(sel)->size;
        g_clear_pointer(&grabbed, item_free); grabbed = item_copy(item_at(sel), NULL);
        drag = got == HANDLE ? RESIZING : MOVING;
        refresh();
        return TRUE;
    }
    sel = -1;
    if (tool == TEXT) { if (!typing) { begin_text(q, -1); return TRUE; } }
    else if (tool == CROP) drag = CROPPING;
    else if (tool != SELECT) {
        draft = item_new(tool, q);
        g_array_append_val(draft->p, q);
        drag = DRAWING;
    }
    refresh();
    return TRUE;
}

static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, gpointer u) {
    (void)u;
    if (!doc) return FALSE;
    if (drag == IDLE) { /* show beforehand what a press would do */
        int k = -1, got = e->window == gtk_layout_get_bin_window(GTK_LAYOUT(w)) && !text_view ? probe(e->x, e->y, &k) : NOTHING;
        set_cursor(got == NOTHING ? tool_cursor() : got == BODY ? "move" : item_at(k)->type == LINE || item_at(k)->type == ARROW ? "crosshair"
                   : handle >= 4 ? (handle & 1 ? "ew-resize" : "ns-resize") : handle == 0 || handle == 3 ? "nwse-resize" : "nesw-resize");
        if (tool == TEXT && got == NOTHING) k = -1; /* a click there starts a new text */
        if (k != hot) { hot = k; gtk_widget_queue_draw(w); }
        return FALSE;
    }
    if (drag == PANNING) {
        GtkAdjustment *h = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(scroller)), *v = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(scroller));
        gtk_adjustment_set_value(h, gtk_adjustment_get_value(h) + press.x - e->x_root);
        gtk_adjustment_set_value(v, gtk_adjustment_get_value(v) + press.y - e->y_root);
        press = (P){e->x_root, e->y_root};
        return TRUE;
    }
    P q = to_image(e->x, e->y); gboolean shift = e->state & GDK_SHIFT_MASK;
    if (drag == DRAWING) {
        if (draft->type == PEN || draft->type == MARKER) {
            if (shift) { g_array_set_size(draft->p, 2); *pt(draft, 1) = constrain(press, q, LINE); } /* a straight stroke */
            else g_array_append_val(draft->p, q);
        } else *pt(draft, 1) = shift ? constrain(press, q, draft->type) : q;
    } else if (drag == MOVING || drag == RESIZING) {
        if (!drag_changed) { remember(NULL); drag_changed = TRUE; }
        Item *i = item_at(sel);
        if (drag == MOVING) for (guint k = 0; k < i->p->len; k++) { pt(i, k)->x += q.x - last.x; pt(i, k)->y += q.y - last.y; }
        else if (i->type == TEXT) { /* the top left stays */
            P a = *pt(i, 0);
            i->size = CLAMP(round(grab_size * hypot(MAX(0, q.x - a.x), MAX(0, q.y - a.y)) / hypot(press.x - a.x, press.y - a.y)), TOOLS[TEXT].min, TOOLS[TEXT].max);
            style[TEXT].size = i->size;
        } else if (i->type == LINE || i->type == ARROW) *pt(i, handle) = shift ? constrain(*pt(i, !handle), q, i->type) : q;
        else resize(i, (P){q.x - press.x, q.y - press.y}, shift);
    }
    last = q;
    gtk_widget_queue_draw(w);
    return TRUE;
}

static gboolean on_release(GtkWidget *w, GdkEventButton *e, gpointer u) {
    (void)w; (void)u;
    if (!doc || drag == IDLE || (e->button != 1 && e->button != 2)) return FALSE;
    int was = drag; drag = IDLE;
    if (was == DRAWING) {
        Box b = item_box(draft);
        if (b.w * unit() + b.h * unit() > 3) {
            remember(NULL);
            g_ptr_array_add(doc->cur->items, draft);
            if (tool != PEN && tool != MARKER) sel = doc->cur->items->len - 1; /* ready to be moved; strokes follow one another */
        } else { item_free(draft); sel = clicked; } /* a click, not a stroke */
        draft = NULL;
    } else if (was == MOVING && !drag_changed && tool == TEXT) { /* a click on a text with the text tool */
        begin_text(*pt(item_at(sel), 0), sel);
        return TRUE;
    } else if (was == CROPPING) {
        Box c = doc->cur->crop, r = span(press, to_image(e->x, e->y));
        double x0 = MAX(c.x, round(r.x)), y0 = MAX(c.y, round(r.y)), x1 = MIN(c.x + c.w, round(r.x + r.w)), y1 = MIN(c.y + c.h, round(r.y + r.h));
        if (x1 - x0 >= 4 && y1 - y0 >= 4) { remember(NULL); doc->cur->crop = (Box){x0, y0, x1 - x0, y1 - y0}; fit = TRUE; }
    }
    refresh();
    return TRUE;
}

static gboolean on_leave(GtkWidget *w, GdkEventCrossing *e, gpointer u) { (void)e; (void)u; if (hot >= 0) { hot = -1; gtk_widget_queue_draw(w); } return FALSE; }

static gboolean on_scroll(GtkWidget *w, GdkEventScroll *e, gpointer u) {
    (void)w; (void)u;
    if (!(e->state & GDK_CONTROL_MASK)) return FALSE;
    double dx, dy = 0; GdkScrollDirection d;
    if (gdk_event_get_scroll_direction((GdkEvent *)e, &d)) dy = d == GDK_SCROLL_UP ? -1 : d == GDK_SCROLL_DOWN ? 1 : 0;
    else gdk_event_get_scroll_deltas((GdkEvent *)e, &dx, &dy);
    if (dy) set_zoom(zoom * pow(1.2, -dy), e->x, e->y);
    return TRUE;
}

/* ---- tool and style ---- */

static Tool styled(void) { return sel >= 0 ? item_at(sel)->type : text_view ? TEXT : tool; }

static void show_props(void) {
    Tool t = styled(); const Item *i = sel >= 0 ? item_at(sel) : NULL; GdkRGBA c;
    props_busy = TRUE;
    if (t != SELECT && t != CROP) {
        gtk_range_set_range(GTK_RANGE(size_scale), TOOLS[t].min, TOOLS[t].max);
        gtk_range_set_value(GTK_RANGE(size_scale), i ? i->size : style[t].size);
        for (int k = 0; k < N_SWATCHES; k++) {
            GtkStyleContext *s = gtk_widget_get_style_context(swatch[k]);
            gdk_rgba_parse(&c, SWATCHES[k]);
            if (gdk_rgba_equal(&c, i ? &i->color : &style[t].color)) gtk_style_context_add_class(s, "on");
            else gtk_style_context_remove_class(s, "on");
        }
        gtk_widget_set_visible(swatches, t != PIXELATE);
        gtk_widget_set_visible(fill_btn, t == RECT || t == ELLIPSE);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(fill_btn), i ? i->fill : fill);
    }
    gtk_widget_set_visible(options, t != SELECT && t != CROP);
    props_busy = FALSE;
}

static void on_swatch(GtkButton *b, gpointer u) {
    static const int tag; GdkRGBA c; Tool t = styled();
    (void)b;
    gdk_rgba_parse(&c, u);
    style[t].color = c;
    if (sel >= 0) { remember(&tag); item_at(sel)->color = c; }
    refresh();
}
static void on_size(GtkRange *s, gpointer u) {
    static const int tag; (void)u;
    if (props_busy) return;
    double v = gtk_range_get_value(s);
    style[styled()].size = v;
    if (sel >= 0) { remember(&tag); item_at(sel)->size = v; }
    refresh();
}

static void on_fill(GtkToggleButton *b, gpointer u) {
    (void)u;
    if (props_busy) return;
    fill = gtk_toggle_button_get_active(b);
    if (sel >= 0) { remember(NULL); item_at(sel)->fill = fill; }
    refresh();
}

static void set_tool(Tool t) {
    end_text();
    tool = t; sel = -1;
    set_cursor(tool_cursor());
    if (!gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(tool_btn[t]))) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(tool_btn[t]), TRUE);
    refresh();
}
static void on_tool(GtkToggleButton *b, gpointer u) { if (gtk_toggle_button_get_active(b) && tool != (Tool)GPOINTER_TO_INT(u)) set_tool(GPOINTER_TO_INT(u)); }

static gboolean draw_tool_icon(GtkWidget *w, cairo_t *cr, gpointer u) { /* one thin line weight on a 20 × 20 field */
    GdkRGBA c;
    gtk_style_context_get_color(gtk_widget_get_style_context(w), gtk_widget_get_state_flags(w), &c);
    gdk_cairo_set_source_rgba(cr, &c);
    cairo_set_line_width(cr, 1.5); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND); cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    switch ((Tool)GPOINTER_TO_INT(u)) {
    case SELECT: cairo_move_to(cr, 4, 3); cairo_line_to(cr, 16.5, 9); cairo_line_to(cr, 11, 11); cairo_line_to(cr, 9, 16.5); cairo_close_path(cr); break;
    case PEN: cairo_move_to(cr, 3, 14); cairo_curve_to(cr, 6, 2, 10, 4, 9.5, 10); cairo_curve_to(cr, 9, 17, 14, 17, 17, 6); break;
    case MARKER:
        cairo_save(cr); cairo_set_source_rgba(cr, c.red, c.green, c.blue, c.alpha * 0.35); cairo_set_line_width(cr, 7); cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
        cairo_move_to(cr, 2.5, 10); cairo_line_to(cr, 17.5, 10); cairo_stroke(cr); cairo_restore(cr);
        cairo_move_to(cr, 5.5, 10); cairo_line_to(cr, 14.5, 10); break;
    case LINE: cairo_move_to(cr, 4, 16); cairo_line_to(cr, 16, 4); break;
    case ARROW: cairo_move_to(cr, 4, 16); cairo_line_to(cr, 16, 4); cairo_move_to(cr, 8.5, 4); cairo_line_to(cr, 16, 4); cairo_line_to(cr, 16, 11.5); break;
    case RECT:
        cairo_arc(cr, 15, 6.5, 1.5, -G_PI / 2, 0); cairo_arc(cr, 15, 13.5, 1.5, 0, G_PI / 2);
        cairo_arc(cr, 5, 13.5, 1.5, G_PI / 2, G_PI); cairo_arc(cr, 5, 6.5, 1.5, G_PI, 1.5 * G_PI); cairo_close_path(cr); break;
    case ELLIPSE: cairo_arc(cr, 10, 10, 6.5, 0, 2 * G_PI); break;
    case TEXT: cairo_move_to(cr, 4.5, 6); cairo_line_to(cr, 4.5, 4); cairo_line_to(cr, 15.5, 4); cairo_line_to(cr, 15.5, 6);
        cairo_move_to(cr, 10, 4); cairo_line_to(cr, 10, 16); cairo_move_to(cr, 8, 16); cairo_line_to(cr, 12, 16); break;
    case PIXELATE:
        for (int k = 0; k < 9; k++) {
            cairo_set_source_rgba(cr, c.red, c.green, c.blue, c.alpha * (k % 2 ? 0.3 : 0.95));
            cairo_rectangle(cr, 3.5 + k % 3 * 4.5, 3.5 + k / 3 * 4.5, 3.5, 3.5); cairo_fill(cr);
        }
        break;
    case CROP: cairo_move_to(cr, 6, 2.5); cairo_line_to(cr, 6, 14); cairo_line_to(cr, 17.5, 14); cairo_move_to(cr, 2.5, 6); cairo_line_to(cr, 14, 6); cairo_line_to(cr, 14, 17.5); break;
    default: break;
    }
    cairo_stroke(cr);
    return TRUE;
}

static gboolean draw_fill_icon(GtkWidget *w, cairo_t *cr, gpointer u) {
    GdkRGBA c; (void)u;
    gtk_style_context_get_color(gtk_widget_get_style_context(w), gtk_widget_get_state_flags(w), &c);
    gdk_cairo_set_source_rgba(cr, &c);
    cairo_set_line_width(cr, 1.5); cairo_rectangle(cr, 3.5, 3.5, 13, 13); cairo_stroke(cr);
    if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(fill_btn))) cairo_rectangle(cr, 6, 6, 8, 8);
    cairo_fill(cr);
    return TRUE;
}

/* ---- documents ---- */

static cairo_surface_t *load_png(const char *path) {
    cairo_surface_t *f = cairo_image_surface_create_from_png(path);
    if (cairo_surface_status(f)) { cairo_surface_destroy(f); return NULL; }
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, cairo_image_surface_get_width(f), cairo_image_surface_get_height(f));
    cairo_t *cr = cairo_create(s);
    cairo_set_source_rgb(cr, 1, 1, 1); cairo_paint(cr);
    cairo_set_source_surface(cr, f, 0, 0); cairo_paint(cr);
    cairo_destroy(cr); cairo_surface_destroy(f); cairo_surface_flush(s);
    return s;
}

static void doc_free(gpointer v) {
    Doc *d = v;
    g_queue_clear_full(&d->undo, state_free); g_queue_clear_full(&d->redo, state_free); state_free(d->cur);
    g_clear_pointer(&d->img, cairo_surface_destroy); g_free(d->path); g_free(d);
}

static void leave_doc(void) {
    if (doc) {
        g_clear_pointer(&doc->img, cairo_surface_destroy); /* its marks are small, its pixels are in the file */
        if (g_queue_is_empty(&doc->undo) && g_queue_is_empty(&doc->redo)) g_hash_table_remove(docs, doc->path);
    }
    doc = NULL; sel = -1; drag = IDLE; undo_tag = NULL;
    g_clear_pointer(&draft, item_free);
    g_clear_pointer(&small, cairo_surface_destroy);
}

static void open_doc(const char *path) {
    end_text();
    if (doc && !strcmp(doc->path, path)) return;
    Doc *d = g_hash_table_lookup(docs, path);
    cairo_surface_t *img = load_png(path);
    if (!img) { char *m = g_strdup_printf("열 수 없음: %s", path); toast(m); g_free(m); return; }
    if (!d) {
        d = g_new0(Doc, 1);
        d->path = g_strdup(path);
        d->cur = g_new(State, 1);
        *d->cur = (State){g_ptr_array_new_with_free_func(item_free), {0, 0, cairo_image_surface_get_width(img), cairo_image_surface_get_height(img)}};
        g_hash_table_insert(docs, d->path, d);
    }
    d->img = img;
    leave_doc();
    doc = d; fit = TRUE;
    refresh();
}

static Buf encode_doc(void) {
    end_text();
    cairo_surface_t *s = flatten();
    Buf b = encode_png((const uint32_t *)cairo_image_surface_get_data(s), cairo_image_surface_get_stride(s) / 4,
                       cairo_image_surface_get_width(s), cairo_image_surface_get_height(s), screen_dpi(GDK_DISPLAY_XDISPLAY(gdk_display_get_default())));
    cairo_surface_destroy(s);
    return b;
}

static void save(void) { /* X.png -> X-edit.png: the capture itself is never changed */
    if (!doc) return;
    Buf b = encode_doc(); GError *err = NULL;
    char *stem = g_str_has_suffix(doc->path, ".png") ? g_strndup(doc->path, strlen(doc->path) - 4) : g_strdup(doc->path);
    char *out = g_strdup_printf("%s%s.png", stem, g_str_has_suffix(stem, "-edit") ? "" : "-edit"), *base = g_path_get_basename(out), *m;
    if (g_file_set_contents(out, (char *)b.p, b.n, &err)) { doc->unsaved = FALSE; m = g_strdup_printf("저장됨: %s", base); }
    else { m = g_strdup_printf("저장 실패: %s", err->message); g_error_free(err); }
    refresh(); toast(m);
    g_free(m); g_free(base); g_free(out); g_free(stem); free(b.p);
}

static void copy(void) { /* the resident capture process holds the clipboard, so it survives closing this window */
    if (!doc) return;
    Buf b = encode_doc(); struct sockaddr_un a; int len = sock_addr(&a), s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0); char ok = 0;
    gboolean sent = !connect(s, (struct sockaddr *)&a, len) && send(s, "p", 1, MSG_NOSIGNAL) == 1;
    for (size_t off = 0; sent && off < b.n;) {
        ssize_t k = send(s, b.p + off, b.n - off, MSG_NOSIGNAL);
        if (k <= 0) sent = FALSE; else off += k;
    }
    shutdown(s, SHUT_WR);
    sent = sent && read(s, &ok, 1) == 1 && ok == 'k';
    close(s); free(b.p);
    toast(sent ? "클립보드에 복사됨" : "복사 실패: regionshot이 떠 있지 않습니다");
}

/* ---- the list of captures ---- */

typedef struct { char *path; GtkWidget *image; GdkPixbuf *pix; } Thumb;

static gboolean thumb_ready(gpointer v) {
    Thumb *t = v;
    if (t->pix) {
        int sf = gtk_widget_get_scale_factor(t->image); double w = gdk_pixbuf_get_width(t->pix), h = gdk_pixbuf_get_height(t->pix), r = MIN(6 * sf, MIN(w, h) / 2);
        cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h); cairo_t *cr = cairo_create(s);
        cairo_arc(cr, w - r, r, r, -G_PI / 2, 0); cairo_arc(cr, w - r, h - r, r, 0, G_PI / 2);
        cairo_arc(cr, r, h - r, r, G_PI / 2, G_PI); cairo_arc(cr, r, r, r, G_PI, 1.5 * G_PI);
        gdk_cairo_set_source_pixbuf(cr, t->pix, 0, 0); cairo_fill(cr); cairo_destroy(cr);
        cairo_surface_set_device_scale(s, sf, sf);
        gtk_image_set_from_surface(GTK_IMAGE(t->image), s);
        cairo_surface_destroy(s); g_object_unref(t->pix);
    }
    g_object_unref(t->image); g_free(t->path); g_free(t);
    return G_SOURCE_REMOVE;
}
static void thumb_load(gpointer v, gpointer u) {
    (void)u; Thumb *t = v; int w, h;
    if (gdk_pixbuf_get_file_info(t->path, &w, &h)) /* never enlarged */
        t->pix = gdk_pixbuf_new_from_file_at_scale(t->path, MIN(208, w), MIN(140, h), TRUE, NULL);
    g_idle_add(thumb_ready, t);
}

static const char *row_path(GtkListBoxRow *r) { return g_object_get_data(G_OBJECT(r), "path"); }

static gboolean is_capture(const char *n) {
    static GRegex *re;
    if (!re) re = g_regex_new("^\\d{8}-\\d{6}(-\\d+)?(-edit)?\\.png$", 0, 0, NULL);
    return g_regex_match(re, n, 0, NULL);
}

static gboolean on_list_press(GtkWidget *l, GdkEventButton *e, gpointer u) { /* right click: copy the file's path */
    (void)u;
    if (e->type != GDK_BUTTON_PRESS || e->button != GDK_BUTTON_SECONDARY) return FALSE;
    double x = e->x, y = e->y;
    for (GdkWindow *w = e->window; w && w != gtk_widget_get_window(l); w = gdk_window_get_effective_parent(w)) gdk_window_coords_to_parent(w, x, y, &x, &y);
    GtkListBoxRow *r = gtk_list_box_get_row_at_y(GTK_LIST_BOX(l), y);
    if (!r) return FALSE;
    gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), row_path(r), -1);
    toast("파일 경로를 복사했습니다");
    return TRUE;
}

static void add_row(const char *name, int pos) {
    GtkWidget *row = gtk_list_box_row_new(), *img = gtk_image_new(), *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    char *stem = g_strndup(name, strlen(name) - 4); /* without .png; too long: its end stays, where the names differ */
    GtkWidget *text = gtk_label_new(stem);
    gtk_label_set_ellipsize(GTK_LABEL(text), PANGO_ELLIPSIZE_START); gtk_label_set_max_width_chars(GTK_LABEL(text), 1);
    g_free(stem);
    char *path = g_build_filename(shots_dir, name, NULL);
    char *label = g_strdup_printf("%s\n우클릭: 파일 경로 복사", name);
    gtk_widget_set_size_request(img, 104, 40);
    gtk_box_pack_start(GTK_BOX(box), img, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), text, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(row), box);
    gtk_widget_set_tooltip_text(row, label);
    g_object_set_data_full(G_OBJECT(row), "path", path, g_free);
    gtk_widget_show_all(row);
    gtk_list_box_insert(GTK_LIST_BOX(list), row, pos);
    Thumb *t = g_new0(Thumb, 1);
    *t = (Thumb){g_strdup(path), g_object_ref(img), NULL};
    g_thread_pool_push(thumbs, t, NULL);
    g_free(label);
}

static int newest_first(gconstpointer a, gconstpointer b) { return strcmp(*(char *const *)b, *(char *const *)a); }

static void sync_list(void) { /* make the rows match the folder */
    GPtrArray *names = g_ptr_array_new_with_free_func(g_free); GDir *d = g_dir_open(shots_dir, 0, NULL);
    for (const char *n; d && (n = g_dir_read_name(d));) if (is_capture(n) && !g_hash_table_contains(hidden, n)) g_ptr_array_add(names, g_strdup(n));
    if (d) g_dir_close(d);
    g_ptr_array_sort(names, newest_first);
    if (names->len > 300) g_ptr_array_set_size(names, 300);
    guint k = 0; GtkListBoxRow *r;
    for (;;) {
        r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), k);
        if (!r && k >= names->len) break;
        char *have = r ? g_path_get_basename(row_path(r)) : NULL;
        int c = !r ? 1 : k >= names->len ? -1 : strcmp(names->pdata[k], have);
        if (c > 0) { add_row(names->pdata[k], k); k++; }
        else if (c < 0) gtk_widget_destroy(GTK_WIDGET(r));
        else k++;
        g_free(have);
    }
    g_ptr_array_unref(names);
}

static void mark_row(void) {
    GtkListBoxRow *r;
    for (int k = 0; (r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), k)); k++)
        if (doc && !strcmp(row_path(r), doc->path)) { gtk_list_box_select_row(GTK_LIST_BOX(list), r); return; }
    gtk_list_box_unselect_all(GTK_LIST_BOX(list));
}
static void on_row(GtkListBox *b, GtkListBoxRow *r, gpointer u) { (void)b; (void)u; open_doc(row_path(r)); }

static void on_folder(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent e, gpointer u) {
    (void)m; (void)o; (void)u;
    if (!win) return; /* still only in the tray: the list is filled when the window is first opened */
    char *path = g_file_get_path(f), *name = g_path_get_basename(path); GtkListBoxRow *r;
    if (is_capture(name)) {
        if (e == G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT) /* finished writing: a new row, or a new picture for its row */
            for (int k = 0; (r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), k)); k++)
                if (!strcmp(row_path(r), path)) { gtk_widget_destroy(GTK_WIDGET(r)); break; }
        if (e != G_FILE_MONITOR_EVENT_CHANGED && e != G_FILE_MONITOR_EVENT_CREATED) { sync_list(); mark_row(); }
    }
    g_free(name); g_free(path);
}

static char *hidden_path(void) { return g_build_filename(g_get_user_config_dir(), "regionshot", "hidden", NULL); }
static void load_hidden(void) {
    char *path = hidden_path(), *text = NULL;
    hidden = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    if (g_file_get_contents(path, &text, NULL, NULL)) {
        char **names = g_strsplit(text, "\n", -1);
        for (char **n = names; *n; n++) {
            char *f = g_build_filename(shots_dir, *n, NULL);
            if (**n && g_file_test(f, G_FILE_TEST_EXISTS)) g_hash_table_add(hidden, g_strdup(*n)); /* forget deleted files */
            g_free(f);
        }
        g_strfreev(names); g_free(text);
    }
    g_free(path);
}
static void save_hidden(void) {
    char *path = hidden_path(), *dir = g_path_get_dirname(path); GString *s = g_string_new(NULL); GHashTableIter it; gpointer n; GError *err = NULL;
    g_hash_table_iter_init(&it, hidden);
    while (g_hash_table_iter_next(&it, &n, NULL)) g_string_append_printf(s, "%s\n", (char *)n);
    g_mkdir_with_parents(dir, 0755);
    if (!g_file_set_contents(path, s->str, s->len, &err)) { g_printerr("%s\n", err->message); g_error_free(err); }
    g_string_free(s, TRUE); g_free(dir); g_free(path);
}

/* Ctrl+W: the capture leaves the list and its neighbour opens. The file stays, and so do marks until the program quits;
 * opening the file again puts it back. */
static void dismiss(void) {
    GtkListBoxRow *r; int k = 0;
    end_text();
    if (!doc) return;
    while ((r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), k)) && strcmp(row_path(r), doc->path)) k++;
    if (r) { g_hash_table_add(hidden, g_path_get_basename(doc->path)); save_hidden(); sync_list(); }
    else k = 0; /* a file from elsewhere: just close it */
    if (!(r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), k)) && k) r = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), k - 1);
    if (r) open_doc(row_path(r));
    else { leave_doc(); refresh(); }
    mark_row();
    toast("목록에서 뺐습니다 · 파일은 그대로");
}

/* ---- keys, window ---- */

static void do_undo(void) { end_text(); if (doc) step(&doc->undo, &doc->redo); }
static void do_redo(void) { end_text(); if (doc) step(&doc->redo, &doc->undo); }

static void save_style(void);
static gboolean hide(void) { /* the window's close button too */
    end_text();
    save_style();
    gtk_widget_hide(win);
    return TRUE;
}

static gboolean on_key(GtkWidget *w, GdkEventKey *e, gpointer u) {
    (void)w; (void)u;
    guint k = gdk_keyval_to_lower(e->keyval); gboolean ctrl = e->state & GDK_CONTROL_MASK, shift = e->state & GDK_SHIFT_MASK;
    if (k == GDK_KEY_Escape) {
        if (text_view) end_text();
        else if (drag == DRAWING || drag == CROPPING) { drag = IDLE; g_clear_pointer(&draft, item_free); refresh(); }
        else if (sel >= 0) { sel = -1; refresh(); }
        return TRUE;
    }
    if (ctrl && k == GDK_KEY_s) { save(); return TRUE; }
    if (ctrl && k == GDK_KEY_w) { dismiss(); return TRUE; }
    if (ctrl && k == GDK_KEY_q) return hide();
    if (text_view && gtk_widget_has_focus(text_view)) return FALSE; /* typing: the rest is text */
    if (ctrl) {
        if (k == GDK_KEY_z) { if (shift) do_redo(); else do_undo(); }
        else if (k == GDK_KEY_y) do_redo();
        else if (k == GDK_KEY_c) copy();
        else if (k == GDK_KEY_0) set_zoom(0, 0, 0);
        else if (k == GDK_KEY_1) set_zoom(1, 0, 0);
        else return FALSE;
        return TRUE;
    }
    if (e->state & GDK_MOD1_MASK) return FALSE;
    if ((k == GDK_KEY_Delete || k == GDK_KEY_BackSpace) && sel >= 0) {
        remember(NULL);
        g_ptr_array_remove_index(doc->cur->items, sel); sel = -1;
        refresh();
        return TRUE;
    }
    if ((k == GDK_KEY_Tab || k == GDK_KEY_ISO_Left_Tab) && drag == IDLE && doc) { /* one item after the other, also those under others */
        int n = doc->cur->items->len, was = sel;
        end_text(); undo_tag = NULL;
        if (tool != SELECT) set_tool(SELECT);
        if (n) sel = k == GDK_KEY_ISO_Left_Tab || shift ? (was <= 0 ? n : was) - 1 : (was + 1) % n;
        refresh();
        return TRUE;
    }
    if (sel >= 0 && drag == IDLE && k >= GDK_KEY_Left && k <= GDK_KEY_Down) {
        static const int tag; double by = shift ? 10 : 1; Item *i;
        remember(&tag); i = item_at(sel);
        for (guint j = 0; j < i->p->len; j++) {
            pt(i, j)->x += k == GDK_KEY_Left ? -by : k == GDK_KEY_Right ? by : 0;
            pt(i, j)->y += k == GDK_KEY_Up ? -by : k == GDK_KEY_Down ? by : 0;
        }
        refresh();
        return TRUE;
    }
    if (k == GDK_KEY_f && gtk_widget_get_visible(fill_btn)) { gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(fill_btn), !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(fill_btn))); return TRUE; }
    for (int t = 0; t < N_TOOLS; t++) if (TOOLS[t].key == k) { set_tool(t); return TRUE; }
    return FALSE;
}

static char *conf_path(void) { return g_build_filename(g_get_user_config_dir(), "regionshot", "edit.ini", NULL); }
static void load_style(void) {
    GKeyFile *f = g_key_file_new(); char *path = conf_path(), key[32];
    g_key_file_load_from_file(f, path, 0, NULL);
    for (int t = 0; t < N_TOOLS; t++) {
        g_snprintf(key, sizeof key, "%c", TOOLS[t].key);
        char *c = g_key_file_get_string(f, key, "color", NULL); double s = g_key_file_get_double(f, key, "size", NULL);
        if (!c || !gdk_rgba_parse(&style[t].color, c)) gdk_rgba_parse(&style[t].color, TOOLS[t].color);
        style[t].size = s > 0 ? CLAMP(s, TOOLS[t].min, TOOLS[t].max) : TOOLS[t].size;
        g_free(c);
    }
    fill = g_key_file_get_boolean(f, "all", "fill", NULL);
    g_key_file_unref(f); g_free(path);
}
static void save_style(void) {
    GKeyFile *f = g_key_file_new(); char *path = conf_path(), *dir = g_path_get_dirname(path), key[32];
    for (int t = 0; t < N_TOOLS; t++) {
        g_snprintf(key, sizeof key, "%c", TOOLS[t].key);
        char *c = gdk_rgba_to_string(&style[t].color);
        g_key_file_set_string(f, key, "color", c); g_key_file_set_double(f, key, "size", style[t].size);
        g_free(c);
    }
    g_key_file_set_boolean(f, "all", "fill", fill);
    g_mkdir_with_parents(dir, 0755);
    g_key_file_save_to_file(f, path, NULL);
    g_key_file_unref(f); g_free(dir); g_free(path);
}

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

static void add_class(GtkWidget *w, const char *c) { gtk_style_context_add_class(gtk_widget_get_style_context(w), c); }

static GtkWidget *button(const char *icon, const char *label, const char *tip, void (*f)(void)) {
    GtkWidget *b = icon ? gtk_button_new_from_icon_name(icon, GTK_ICON_SIZE_MENU) : gtk_button_new_with_label(label);
    gtk_widget_set_tooltip_text(b, tip); gtk_widget_set_can_focus(b, FALSE); gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
    g_signal_connect(b, "clicked", G_CALLBACK(f), NULL);
    return b;
}

static void build_window(void) {
    GtkCssProvider *css = gtk_css_provider_new();
    GString *s = g_string_new(CSS);
    for (int k = 0; k < N_SWATCHES; k++) g_string_append_printf(s, "#swatch%d { background-color: %s; }", k, SWATCHES[k]);
    gtk_css_provider_load_from_data(css, s->str, -1, NULL);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_USER);
    g_string_free(s, TRUE); g_object_unref(css);
    g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", TRUE, NULL);

    win = gtk_application_window_new(app);
    gtk_window_set_icon_name(GTK_WINDOW(win), "applets-screenshooter");
    g_signal_connect(win, "delete-event", G_CALLBACK(hide), NULL);
    g_signal_connect(win, "key-press-event", G_CALLBACK(on_key), NULL);

    /* one bar: undo, tools, save and copy */
    GtkWidget *bar = gtk_header_bar_new(), *tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    add_class(bar, "bar");
    gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(bar), TRUE);
    gtk_header_bar_set_decoration_layout(GTK_HEADER_BAR(bar), ":close");
    undo_btn = button("edit-undo-symbolic", NULL, "되돌리기  Ctrl+Z", do_undo);
    redo_btn = button("edit-redo-symbolic", NULL, "다시 하기  Ctrl+Shift+Z", do_redo);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(bar), undo_btn);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(bar), redo_btn);
    GtkWidget *cp = button(NULL, "복사", "클립보드로 복사  Ctrl+C", copy);
    add_class(cp, "main");
    gtk_header_bar_pack_end(GTK_HEADER_BAR(bar), cp);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(bar), button("document-save-symbolic", NULL, "편집본으로 저장  Ctrl+S", save));
    for (int t = 0; t < N_TOOLS; t++) {
        GtkWidget *b = gtk_radio_button_new_from_widget(t ? GTK_RADIO_BUTTON(tool_btn[0]) : NULL), *icon = gtk_drawing_area_new();
        gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(b), FALSE);
        gtk_widget_set_size_request(icon, 20, 20);
        g_signal_connect(icon, "draw", G_CALLBACK(draw_tool_icon), GINT_TO_POINTER(t));
        gtk_container_add(GTK_CONTAINER(b), icon);
        gtk_widget_set_tooltip_text(b, TOOLS[t].name); gtk_widget_set_can_focus(b, FALSE); gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
        g_signal_connect(b, "toggled", G_CALLBACK(on_tool), GINT_TO_POINTER(t));
        gtk_container_add(GTK_CONTAINER(tools), b);
        tool_btn[t] = b;
    }
    gtk_header_bar_set_custom_title(GTK_HEADER_BAR(bar), tools);
    gtk_window_set_titlebar(GTK_WINDOW(win), bar);

    canvas = gtk_layout_new(NULL, NULL);
    gtk_widget_set_can_focus(canvas, TRUE);
    gtk_widget_add_events(canvas, GDK_LEAVE_NOTIFY_MASK | GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK | GDK_POINTER_MOTION_MASK | GDK_SCROLL_MASK | GDK_SMOOTH_SCROLL_MASK);
    g_signal_connect(canvas, "draw", G_CALLBACK(on_draw), NULL);
    g_signal_connect(canvas, "button-press-event", G_CALLBACK(on_press), NULL);
    g_signal_connect(canvas, "motion-notify-event", G_CALLBACK(on_motion), NULL);
    g_signal_connect(canvas, "leave-notify-event", G_CALLBACK(on_leave), NULL);
    g_signal_connect(canvas, "button-release-event", G_CALLBACK(on_release), NULL);
    g_signal_connect(canvas, "scroll-event", G_CALLBACK(on_scroll), NULL);
    scroller = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(scroller), canvas);
    g_signal_connect(scroller, "size-allocate", G_CALLBACK(layout), NULL);

    /* colour and size float under the image, only for tools that have them */
    options = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    swatches = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    add_class(options, "pill");
    gtk_widget_set_halign(options, GTK_ALIGN_CENTER); gtk_widget_set_valign(options, GTK_ALIGN_END); gtk_widget_set_margin_bottom(options, 14);
    for (int k = 0; k < N_SWATCHES; k++) {
        char name[16];
        g_snprintf(name, sizeof name, "swatch%d", k);
        swatch[k] = gtk_button_new();
        gtk_widget_set_name(swatch[k], name); gtk_widget_set_valign(swatch[k], GTK_ALIGN_CENTER); gtk_widget_set_can_focus(swatch[k], FALSE);
        add_class(swatch[k], "swatch");
        g_signal_connect(swatch[k], "clicked", G_CALLBACK(on_swatch), (gpointer)SWATCHES[k]);
        gtk_container_add(GTK_CONTAINER(swatches), swatch[k]);
    }
    size_scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 1, 100, 1);
    gtk_scale_set_draw_value(GTK_SCALE(size_scale), FALSE);
    gtk_widget_set_size_request(size_scale, 120, -1); gtk_widget_set_can_focus(size_scale, FALSE);
    gtk_widget_set_tooltip_text(size_scale, "크기");
    g_signal_connect(size_scale, "value-changed", G_CALLBACK(on_size), NULL);
    fill_btn = gtk_toggle_button_new();
    GtkWidget *fill_icon = gtk_drawing_area_new();
    gtk_widget_set_size_request(fill_icon, 20, 20);
    g_signal_connect(fill_icon, "draw", G_CALLBACK(draw_fill_icon), NULL);
    gtk_container_add(GTK_CONTAINER(fill_btn), fill_icon);
    gtk_widget_set_tooltip_text(fill_btn, "채우기  F"); gtk_widget_set_can_focus(fill_btn, FALSE); gtk_widget_set_valign(fill_btn, GTK_ALIGN_CENTER);
    add_class(fill_btn, "flat");
    g_signal_connect(fill_btn, "toggled", G_CALLBACK(on_fill), NULL);
    gtk_container_add(GTK_CONTAINER(options), swatches);
    gtk_container_add(GTK_CONTAINER(options), fill_btn);
    gtk_container_add(GTK_CONTAINER(options), size_scale);

    toast_box = gtk_revealer_new(); toast_label = gtk_label_new("");
    add_class(toast_label, "pill");
    gtk_revealer_set_transition_type(GTK_REVEALER(toast_box), GTK_REVEALER_TRANSITION_TYPE_CROSSFADE);
    gtk_widget_set_halign(toast_box, GTK_ALIGN_CENTER); gtk_widget_set_valign(toast_box, GTK_ALIGN_START); gtk_widget_set_margin_top(toast_box, 14);
    gtk_container_add(GTK_CONTAINER(toast_box), toast_label);

    GtkWidget *over = gtk_overlay_new();
    gtk_container_add(GTK_CONTAINER(over), scroller);
    gtk_overlay_add_overlay(GTK_OVERLAY(over), options);
    gtk_overlay_add_overlay(GTK_OVERLAY(over), toast_box);
    gtk_overlay_set_overlay_pass_through(GTK_OVERLAY(over), toast_box, TRUE);

    list = gtk_list_box_new();
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(list), TRUE);
    g_signal_connect(list, "row-activated", G_CALLBACK(on_row), NULL);
    gtk_widget_add_events(list, GDK_BUTTON_PRESS_MASK);
    g_signal_connect(list, "button-press-event", G_CALLBACK(on_list_press), NULL);
    GtkWidget *strip = gtk_scrolled_window_new(NULL, NULL), *all = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    add_class(strip, "strip");
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(strip), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(strip), list);
    gtk_box_pack_start(GTK_BOX(all), over, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(all), strip, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(win), all);
    gtk_widget_show_all(all); gtk_widget_show_all(bar);
    sync_list();
}

static void show(const char *path) {
    char *name = path ? g_path_get_basename(path) : NULL;
    if (name && g_hash_table_remove(hidden, name)) save_hidden();
    g_free(name);
    if (!win) build_window();
    else sync_list();
    gboolean opening = !gtk_widget_get_visible(win);
    GtkListBoxRow *top = gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), 0);
    if (path) open_doc(path);
    else if (!doc && top) open_doc(row_path(top));
    mark_row();
    if (opening) { /* the image at its real size if the screen has room for it */
        GdkRectangle area; int sf = gtk_widget_get_scale_factor(win);
        gdk_monitor_get_workarea(gdk_display_get_monitor(gdk_display_get_default(), 0), &area);
        int w = doc ? doc->cur->crop.w / sf + 2 * PAD + 134 : 0, h = doc ? doc->cur->crop.h / sf + PAD + FOOT + 48 : 0;
        gtk_window_resize(GTK_WINDOW(win), CLAMP(w, 900, area.width * 0.9), CLAMP(h, 640, area.height * 0.9));
        gtk_widget_realize(canvas);
        set_tool(tool);
        gtk_widget_grab_focus(canvas);
    }
    /* It is always the user who asks for the window. Say so with the present time: a window shown again still carries the
     * time it was last used, and the window manager would put it behind the one in use since. */
    gtk_widget_realize(win);
    GdkWindow *w = gtk_widget_get_window(win); guint32 now = gdk_x11_get_server_time(w);
    gdk_x11_window_set_user_time(w, now);
    gtk_window_present_with_time(GTK_WINDOW(win), now);
}

/* ---- tray: org.kde.StatusNotifierItem and its com.canonical.dbusmenu, spoken directly over D-Bus ---- */

enum { M_ROOT, M_AREA, M_WINDOW, M_SCREEN, M_ALL, M_LINE, M_OPEN, M_QUIT, N_MENU };
static const char *CAPTURE[] = {[M_AREA] = "area", [M_WINDOW] = "window", [M_SCREEN] = "screen", [M_ALL] = "all"};
static const char *MENU[N_MENU] = {[M_AREA] = "영역 캡처", [M_WINDOW] = "창 캡처", [M_SCREEN] = "화면 하나 캡처", [M_ALL] = "전체 화면 캡처", [M_OPEN] = "편집 창 열기", [M_QUIT] = "종료"};

static const char TRAY_XML[] =
    "<node><interface name='org.kde.StatusNotifierItem'>"
    "<property name='Category' type='s' access='read'/><property name='Id' type='s' access='read'/>"
    "<property name='Title' type='s' access='read'/><property name='Status' type='s' access='read'/>"
    "<property name='IconName' type='s' access='read'/><property name='Menu' type='o' access='read'/>"
    "<property name='ItemIsMenu' type='b' access='read'/>"
    "<method name='Activate'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
    "<method name='SecondaryActivate'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
    "</interface><interface name='com.canonical.dbusmenu'>"
    "<property name='Version' type='u' access='read'/><property name='TextDirection' type='s' access='read'/>"
    "<property name='Status' type='s' access='read'/><property name='IconThemePath' type='as' access='read'/>"
    "<method name='GetLayout'><arg type='i' direction='in'/><arg type='i' direction='in'/><arg type='as' direction='in'/>"
    "<arg type='u' direction='out'/><arg type='(ia{sv}av)' direction='out'/></method>"
    "<method name='GetGroupProperties'><arg type='ai' direction='in'/><arg type='as' direction='in'/><arg type='a(ia{sv})' direction='out'/></method>"
    "<method name='Event'><arg type='i' direction='in'/><arg type='s' direction='in'/><arg type='v' direction='in'/><arg type='u' direction='in'/></method>"
    "<method name='AboutToShow'><arg type='i' direction='in'/><arg type='b' direction='out'/></method>"
    "</interface></node>";

static gboolean start_capture(gpointer what) { /* the capture command beside this program; it starts its resident if needed */
    char *exe = g_file_read_link("/proc/self/exe", NULL), *dir = g_path_get_dirname(exe); GError *err = NULL;
    char *argv[] = {g_build_filename(dir, "regionshot", NULL), what, NULL};
    if (!g_spawn_async(NULL, argv, NULL, 0, NULL, NULL, NULL, &err)) { g_printerr("%s\n", err->message); g_error_free(err); }
    g_free(argv[0]); g_free(dir); g_free(exe);
    return G_SOURCE_REMOVE;
}

static void quit_all(void) { /* the capture process as well */
    struct sockaddr_un a; int len = sock_addr(&a), s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (!connect(s, (struct sockaddr *)&a, len) && send(s, "q", 1, MSG_NOSIGNAL) < 0) perror("regionshot");
    close(s);
    save_style();
    g_application_quit(G_APPLICATION(app));
}

static GVariant *menu_props(int id) {
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    if (id == M_ROOT) g_variant_builder_add(&b, "{sv}", "children-display", g_variant_new_string("submenu"));
    else if (id == M_LINE) g_variant_builder_add(&b, "{sv}", "type", g_variant_new_string("separator"));
    else g_variant_builder_add(&b, "{sv}", "label", g_variant_new_string(MENU[id]));
    return g_variant_builder_end(&b);
}

static void on_tray_call(GDBusConnection *c, const char *from, const char *path, const char *iface, const char *m, GVariant *args,
                         GDBusMethodInvocation *inv, gpointer u) {
    (void)c; (void)from; (void)path; (void)iface; (void)u;
    GVariant *out = NULL;
    if (!strcmp(m, "Activate")) show(NULL);
    else if (!strcmp(m, "SecondaryActivate")) start_capture("area");
    else if (!strcmp(m, "GetLayout")) {
        GVariantBuilder kids; int parent;
        g_variant_get_child(args, 0, "i", &parent);
        g_variant_builder_init(&kids, G_VARIANT_TYPE("av"));
        for (int k = M_AREA; parent == M_ROOT && k < N_MENU; k++)
            g_variant_builder_add(&kids, "v", g_variant_new("(i@a{sv}av)", k, menu_props(k), NULL));
        out = g_variant_new("(u(i@a{sv}av))", 1, parent, menu_props(CLAMP(parent, 0, N_MENU - 1)), &kids);
    } else if (!strcmp(m, "GetGroupProperties")) {
        GVariantBuilder all; GVariantIter *ids; int id;
        g_variant_get(args, "(aias)", &ids, NULL);
        g_variant_builder_init(&all, G_VARIANT_TYPE("a(ia{sv})"));
        while (g_variant_iter_next(ids, "i", &id)) if (id >= 0 && id < N_MENU) g_variant_builder_add(&all, "(i@a{sv})", id, menu_props(id));
        g_variant_iter_free(ids);
        out = g_variant_new("(a(ia{sv}))", &all);
    } else if (!strcmp(m, "AboutToShow")) out = g_variant_new("(b)", FALSE);
    else if (!strcmp(m, "Event")) {
        int id; const char *kind;
        g_variant_get_child(args, 0, "i", &id); g_variant_get_child(args, 1, "&s", &kind);
        if (!strcmp(kind, "clicked")) {
            if (id >= M_AREA && id <= M_ALL) g_timeout_add(300, start_capture, (gpointer)CAPTURE[id]); /* let the menu fade out first */
            else if (id == M_OPEN) show(NULL);
            else if (id == M_QUIT) { g_dbus_method_invocation_return_value(inv, NULL); quit_all(); return; }
        }
    }
    g_dbus_method_invocation_return_value(inv, out);
}

static GVariant *on_tray_get(GDBusConnection *c, const char *from, const char *path, const char *iface, const char *p, GError **err, gpointer u) {
    (void)c; (void)from; (void)path; (void)err; (void)u;
    if (!strcmp(p, "Menu")) return g_variant_new_object_path("/StatusNotifierItem/Menu");
    if (!strcmp(p, "ItemIsMenu")) return g_variant_new_boolean(FALSE);
    if (!strcmp(p, "Version")) return g_variant_new_uint32(3);
    if (!strcmp(p, "IconThemePath")) return g_variant_new_strv(NULL, 0);
    return g_variant_new_string(!strcmp(p, "Category") ? "ApplicationStatus" : !strcmp(p, "IconName") ? "applets-screenshooter-symbolic"
                                : !strcmp(p, "TextDirection") ? "ltr" : !strcmp(p, "Status") ? (strstr(iface, "dbusmenu") ? "normal" : "Active") : "regionshot");
}

/* Each time a tray appears: at login it may start after us, and gnome-shell can restart. */
static void on_tray_host(GDBusConnection *c, const char *name, const char *owner, gpointer u) {
    (void)owner; (void)u;
    g_dbus_connection_call(c, name, "/StatusNotifierWatcher", name, "RegisterStatusNotifierItem",
                           g_variant_new("(s)", "/StatusNotifierItem"), NULL, 0, -1, NULL, NULL, NULL);
}

static void start_tray(void) {
    static const GDBusInterfaceVTable table = {.method_call = on_tray_call, .get_property = on_tray_get};
    GDBusConnection *c = g_application_get_dbus_connection(G_APPLICATION(app));
    if (!c) { g_printerr("regionshot-edit: no D-Bus session, so no tray icon\n"); return; }
    GDBusNodeInfo *n = g_dbus_node_info_new_for_xml(TRAY_XML, NULL);
    g_dbus_connection_register_object(c, "/StatusNotifierItem", n->interfaces[0], &table, NULL, NULL, NULL);
    g_dbus_connection_register_object(c, "/StatusNotifierItem/Menu", n->interfaces[1], &table, NULL, NULL, NULL);
    g_bus_watch_name_on_connection(c, "org.kde.StatusNotifierWatcher", 0, on_tray_host, NULL, NULL, NULL);
}

static void on_open(GApplication *a, GFile **f, int n, const char *hint, gpointer u) {
    (void)a; (void)hint; (void)u;
    char *path = g_file_get_path(f[n - 1]);
    show(path);
    g_free(path);
}
static gboolean tray_only; /* started by the capture process at login: no window yet */
static void on_activate(GApplication *a, gpointer u) { (void)a; (void)u; if (!tray_only) show(NULL); tray_only = FALSE; }
static void on_startup(GApplication *a, gpointer u) {
    (void)u;
    g_application_hold(a); /* lives on without a window */
    const char *d = g_getenv("REGIONSHOT_DIR");
    shots_dir = d ? g_strdup(d) : g_build_filename(g_get_home_dir(), "Pictures", NULL);
    docs = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, doc_free);
    thumbs = g_thread_pool_new(thumb_load, NULL, 4, FALSE, NULL);
    load_style();
    load_hidden();
    GFile *f = g_file_new_for_path(shots_dir);
    GFileMonitor *m = g_file_monitor_directory(f, G_FILE_MONITOR_NONE, NULL, NULL);
    if (m) g_signal_connect(m, "changed", G_CALLBACK(on_folder), NULL);
    g_object_unref(f);
    start_tray();
}

int main(int argc, char **argv) {
    gdk_set_allowed_backends("x11");
    app = gtk_application_new("io.github.regionshot.Edit", G_APPLICATION_HANDLES_OPEN);
    g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
    g_signal_connect(app, "open", G_CALLBACK(on_open), NULL);
    if (argc > 1 && !strcmp(argv[1], "--tray")) {
        tray_only = TRUE; argc = 1;
        if (!g_application_register(G_APPLICATION(app), NULL, NULL)) return 1;
        if (g_application_get_is_remote(G_APPLICATION(app))) return 0; /* already there */
    }
    return g_application_run(G_APPLICATION(app), argc, argv);
}
