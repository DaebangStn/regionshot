#include "handles.h"

#include <math.h>

#include "canvas.h"

enum { SIDE_LEAST = 48 }; /* a side shorter than this has no handle in its middle */

static double stroke_margin(const Item *i) { return is_stroke(i->type) ? i->size / 2 * canvas_unit() : 0; }

int handles_of(const Item *i, Handle out[MAX_HANDLES]) {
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

void handle_resize(Item *i, const Item *was, int handle, P by, gboolean shift) {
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

const char *handle_cursor(const Item *i, int handle) {
    if (is_line(i->type)) return "crosshair";
    if (handle >= 4) return handle & 1 ? "ew-resize" : "ns-resize";
    return handle == 0 || handle == 3 ? "nwse-resize" : "nesw-resize";
}

void outline_draw(cairo_t *cr, const Item *i, gboolean selected) {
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
