#include "item.h"

#include <math.h>

const ToolInfo TOOLS[N_TOOLS] = {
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

/* ---- geometry ---- */

Box box_of(P a, P b) { return (Box){MIN(a.x, b.x), MIN(a.y, b.y), fabs(a.x - b.x), fabs(a.y - b.y)}; }

gboolean box_has(Box b, P q) { return q.x >= b.x && q.y >= b.y && q.x <= b.x + b.w && q.y <= b.y + b.h; }

P constrain(P a, P b, Tool t) {
    double dx = b.x - a.x, dy = b.y - a.y;
    if (is_line(t)) {
        double length = hypot(dx, dy), step = G_PI / 4, angle = round(atan2(dy, dx) / step) * step;
        return (P){a.x + length * cos(angle), a.y + length * sin(angle)};
    }
    double side = MAX(fabs(dx), fabs(dy));
    return (P){a.x + copysign(side, dx), a.y + copysign(side, dy)};
}

/* ---- items ---- */

P *item_point(const Item *i, int k) { return &g_array_index(i->p, P, k); }

Item *item_new(Tool type, P at, const GdkRGBA *color, double size, gboolean fill) {
    Item *i = g_new0(Item, 1);
    *i = (Item){.type = type, .color = *color, .size = size, .fill = fill, .p = g_array_new(FALSE, FALSE, sizeof(P))};
    g_array_append_val(i->p, at);
    return i;
}

void item_free(gpointer item) {
    Item *i = item;
    g_array_unref(i->p);
    g_free(i->text);
    g_free(i);
}

gpointer item_copy(gconstpointer item, gpointer unused) {
    (void)unused;
    const Item *i = item;
    Item *copy = g_memdup2(i, sizeof *i);
    copy->p = g_array_copy(i->p);
    copy->text = g_strdup(i->text);
    return copy;
}

void item_move(Item *i, double dx, double dy) {
    for (guint k = 0; k < i->p->len; k++) {
        item_point(i, k)->x += dx;
        item_point(i, k)->y += dy;
    }
}

/* ---- text ---- */

PangoLayout *text_layout(cairo_t *cr, const char *text, double size) {
    PangoLayout *l = pango_cairo_create_layout(cr);
    PangoFontDescription *f = pango_font_description_from_string("Sans Bold");
    pango_font_description_set_absolute_size(f, size * PANGO_SCALE);
    pango_layout_set_font_description(l, f);
    pango_layout_set_text(l, text, -1);
    pango_font_description_free(f);
    return l;
}

/* The first baseline sits at a fixed distance under the point, whatever fonts the line needs: a Hangul letter would
 * otherwise push the Latin ones before it down. */
double text_top(PangoLayout *l, double size) { return 1.069 * size - pango_layout_get_baseline(l) / (double)PANGO_SCALE; }

static Box text_box(const Item *i) {
    static cairo_t *scratch;
    if (!scratch) {
        cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_A8, 1, 1);
        scratch = cairo_create(s);
        cairo_surface_destroy(s);
    }
    PangoLayout *l = text_layout(scratch, i->text, i->size);
    int w, h;
    pango_layout_get_pixel_size(l, &w, &h);
    Box b = {item_point(i, 0)->x, item_point(i, 0)->y + text_top(l, i->size), w, h};
    g_object_unref(l);
    return b;
}

/* ---- extent ---- */

Box item_box(const Item *i) {
    if (i->type == TEXT) return text_box(i);
    P a = *item_point(i, 0), b = a;
    for (guint k = 1; k < i->p->len; k++) {
        P q = *item_point(i, k);
        a = (P){MIN(a.x, q.x), MIN(a.y, q.y)};
        b = (P){MAX(b.x, q.x), MAX(b.y, q.y)};
    }
    return box_of(a, b);
}

static double arrow_head(double size) { return MAX(size * 4, 14); }
enum { HEAD_HALF_PERCENT = 42 }; /* half an arrow head's width, of its length */

double item_reach(const Item *i) {
    switch (i->type) {
    case ARROW: return MAX(arrow_head(i->size) * HEAD_HALF_PERCENT / 100, i->size / 2) + 1;
    case TEXT: return i->size / 2; /* letters may lean out of their layout */
    case PIXELATE: return 1;
    default: return i->size / 2 + 1;
    }
}

/* ---- drawing ---- */

static void draw_stroke(cairo_t *cr, const Item *i) { /* a curve through the midpoints rounds off the mouse's corners */
    P a = *item_point(i, 0), b = *item_point(i, i->p->len - 1);
    cairo_move_to(cr, a.x, a.y);
    for (guint k = 1; k + 1 < i->p->len; k++) {
        P q = *item_point(i, k), next = *item_point(i, k + 1), c;
        double mx = (q.x + next.x) / 2, my = (q.y + next.y) / 2;
        cairo_get_current_point(cr, &c.x, &c.y);
        cairo_curve_to(cr, c.x + (q.x - c.x) * 2 / 3, c.y + (q.y - c.y) * 2 / 3,
                       mx + (q.x - mx) * 2 / 3, my + (q.y - my) * 2 / 3, mx, my);
    }
    cairo_line_to(cr, b.x, b.y);
    cairo_stroke(cr);
}

static void draw_arrow(cairo_t *cr, const Item *i) {
    P a = *item_point(i, 0), b = *item_point(i, 1);
    double length = hypot(b.x - a.x, b.y - a.y);
    if (length < 1) return;
    double head = MIN(arrow_head(i->size), length), half = head * HEAD_HALF_PERCENT / 100;
    double ux = (b.x - a.x) / length, uy = (b.y - a.y) / length;
    P base = {b.x - ux * head, b.y - uy * head};
    if (length > head) {
        cairo_move_to(cr, a.x, a.y);
        cairo_line_to(cr, base.x + ux, base.y + uy);
        cairo_stroke(cr);
    }
    cairo_move_to(cr, b.x, b.y);
    cairo_line_to(cr, base.x - uy * half, base.y + ux * half);
    cairo_line_to(cr, base.x + uy * half, base.y - ux * half);
    cairo_close_path(cr);
    cairo_fill(cr);
}

static void draw_shape(cairo_t *cr, const Item *i, Box r) {
    if (i->type == RECT) {
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER);
        cairo_rectangle(cr, r.x, r.y, r.w, r.h);
    } else {
        if (r.w < 1 || r.h < 1) return;
        cairo_save(cr);
        cairo_translate(cr, r.x + r.w / 2, r.y + r.h / 2);
        cairo_scale(cr, r.w / 2, r.h / 2);
        cairo_new_sub_path(cr);
        cairo_arc(cr, 0, 0, 1, 0, 2 * G_PI);
        cairo_restore(cr);
    }
    if (i->fill) cairo_fill_preserve(cr); /* the outline too: filling does not change the outer size */
    cairo_stroke(cr);
}

static void draw_text(cairo_t *cr, const Item *i) {
    PangoLayout *l = text_layout(cr, i->text, i->size);
    cairo_move_to(cr, item_point(i, 0)->x, item_point(i, 0)->y + text_top(l, i->size));
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
}

static void draw_mosaic(cairo_t *cr, cairo_surface_t *image, Box b, int cell) {
    int w = cairo_image_surface_get_width(image), h = cairo_image_surface_get_height(image);
    int stride = cairo_image_surface_get_stride(image) / 4;
    const uint32_t *px = (const uint32_t *)cairo_image_surface_get_data(image);
    int x0 = MAX(0, floor(b.x)), y0 = MAX(0, floor(b.y)), x1 = MIN(w, ceil(b.x + b.w)), y1 = MIN(h, ceil(b.y + b.h));
    double cx0, cy0, cx1, cy1; /* cells outside are not even looked at */
    cairo_clip_extents(cr, &cx0, &cy0, &cx1, &cy1);
    cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
    for (int y = y0; y < y1; y += cell)
        for (int x = x0; x < x1; x += cell) {
            int xe = MIN(x + cell, x1), ye = MIN(y + cell, y1);
            if (xe < cx0 || ye < cy0 || x > cx1 || y > cy1) continue;
            uint64_t red = 0, green = 0, blue = 0;
            double n = (double)(xe - x) * (ye - y) * 255;
            for (int j = y; j < ye; j++)
                for (int i = x; i < xe; i++) {
                    uint32_t c = px[(size_t)j * stride + i];
                    red += c >> 16 & 255;
                    green += c >> 8 & 255;
                    blue += c & 255;
                }
            cairo_set_source_rgb(cr, red / n, green / n, blue / n);
            cairo_rectangle(cr, x, y, xe - x, ye - y);
            cairo_fill(cr);
        }
}

void item_draw(cairo_t *cr, const Item *i, cairo_surface_t *image) {
    P a = *item_point(i, 0), b = *item_point(i, i->p->len - 1);
    GdkRGBA c = i->color;
    if (i->type == MARKER) c.alpha = 0.4;
    cairo_save(cr);
    gdk_cairo_set_source_rgba(cr, &c);
    cairo_set_line_width(cr, i->size);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    switch (i->type) {
    case PEN:
    case MARKER: draw_stroke(cr, i); break;
    case LINE:
        cairo_move_to(cr, a.x, a.y);
        cairo_line_to(cr, b.x, b.y);
        cairo_stroke(cr);
        break;
    case ARROW: draw_arrow(cr, i); break;
    case RECT:
    case ELLIPSE: draw_shape(cr, i, box_of(a, b)); break;
    case TEXT: draw_text(cr, i); break;
    case PIXELATE: draw_mosaic(cr, image, box_of(a, b), MAX(2, (int)i->size)); break;
    default: break;
    }
    cairo_restore(cr);
}

gboolean item_inked(const Item *i, P q, double reach) {
    Box b = item_box(i);
    if (i->type == TEXT || i->type == PIXELATE) return box_has(b, q);
    double m = item_reach(i) + reach;
    if (!box_has((Box){b.x - m, b.y - m, b.w + 2 * m, b.h + 2 * m}, q)) return FALSE;
    enum { N = 13 }; /* drawn into a tiny surface around q: is anything there? */
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, N, N);
    cairo_t *cr = cairo_create(s);
    cairo_scale(cr, N / (2 * reach), N / (2 * reach));
    cairo_translate(cr, reach - q.x, reach - q.y);
    item_draw(cr, i, NULL);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    const uint8_t *px = cairo_image_surface_get_data(s);
    int bytes = cairo_image_surface_get_stride(s) * N;
    gboolean hit = FALSE;
    for (int k = 3; k < bytes && !hit; k += 4) hit = px[k] != 0;
    cairo_surface_destroy(s);
    return hit;
}
