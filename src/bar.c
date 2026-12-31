#include "bar.h"

#include <math.h>
#include <stdlib.h>

/* In interface units, 1 pixel at 96 dpi. */
enum { BUTTON = 44, BAR_PAD = 6, BAR_W = MODES * BUTTON + 2 * BAR_PAD, BAR_H = BUTTON + 2 * BAR_PAD, BAR_FOOT = 48 };
enum { CELL_W = 168, CELL_H = 105, CELL_LEAST = 40, CELL_GAP = 10, STRIP_PAD = 12, STRIP_FOOT = 12, ICON = 28 };
enum { PANEL_RADIUS = 16, THUMB_RADIUS = 4, GLOW = 3 };
enum { ACCENT = 0x0a84ff, PANEL = 0x2c2c2f, PANEL_EDGE = 0x55555a, HOVER = 0x48484c, GLYPH = 0xd0d0d4, GLYPH_ON = 0xffffff };

/* ---- shapes: signed distances in interface units, negative inside ---- */

static double rounded(double x, double y, double half_w, double half_h, double r) { /* a box around (0, 0) */
    double qx = fabs(x) - half_w + r, qy = fabs(y) - half_h + r;
    return hypot(fmax(qx, 0), fmax(qy, 0)) + fmin(fmax(qx, qy), 0) - r;
}

static double outline(double d) { return fabs(d) - 0.75; } /* 1.5 wide */

static double glyph(Mode mode, double x, double y) {
    switch (mode) {
    case AREA: { /* the corners of a box */
        double d = outline(rounded(x, y, 9, 7, 2)), gap = fmin(3.2 - fabs(x), 1.8 - fabs(y));
        return fabs(x) < 3.2 || fabs(y) < 1.8 ? fmax(d, gap > 0 ? 1 : 0.6) : d;
    }
    case WINDOW:
        return fmin(outline(rounded(x, y, 9, 7, 2)), rounded(x, y + 4, 9, 0.75, 0));
    case SCREEN:
        return fmin(outline(rounded(x, y + 1.5, 9, 6, 1.5)), rounded(x, y - 7.5, 4, 0.75, 0.75));
    default: {
        double left = outline(rounded(x + 5.6, y + 1.5, 4.6, 5, 1.2));
        double right = outline(rounded(x - 5.6, y + 1.5, 4.6, 5, 1.2));
        return fmin(fmin(left, right), rounded(x, y - 7.5, 6, 0.75, 0.75));
    }
    }
}

/* Paints rgb over a premultiplied pixel where the shape is, smooth at its edge. */
static uint32_t paint(uint32_t under, uint32_t rgb, double distance) {
    double a = fmin(fmax(0.5 - distance * ui, 0), 1);
    if (a <= 0) return under;
    uint32_t over = 0xff000000 | rgb, out = 0;
    if (a >= 1) return over;
    for (int s = 0; s < 32; s += 8) out |= (uint32_t)((under >> s & 255) * (1 - a) + (over >> s & 255) * a + 0.5) << s;
    return out;
}

static uint32_t paint_panel(double d) { return paint(paint(0, PANEL_EDGE, d), PANEL, d + 1); }

/* A rounded box of w x h pixels, in one colour or as pixel(distance to its edge) says: only the corners are worked out pixel by pixel. */
static uint32_t *raster(int w, int h, double radius, uint32_t rgb, uint32_t (*pixel)(double)) {
    uint32_t *px = xmalloc((size_t)w * h * 4);
    int corner = ceil(radius * ui) + 2;
    for (int j = 0; j < h; j++) {
        uint32_t *row = px + (size_t)j * w, middle = 0;
        for (int i = 0; i < w; i++) {
            if (i > corner && i < w - corner) {
                row[i] = middle;
                continue;
            }
            double d = rounded((i + 0.5 - w / 2.0) / ui, (j + 0.5 - h / 2.0) / ui, w / 2.0 / ui, h / 2.0 / ui, radius);
            row[i] = middle = pixel ? pixel(d) : paint(0, rgb, d);
        }
    }
    return px;
}

static Layer rounded_layer(int w, int h, double radius, uint32_t rgb) {
    uint32_t *px = raster(w, h, radius, rgb, NULL);
    Layer l = layer_upload(px, w, h);
    free(px);
    return l;
}

/* ---- the bar ---- */

Rect bar_place(Rect m) {
    Rect bar = {0, 0, BAR_W * ui, BAR_H * ui};
    bar.x = m.x + (m.w - bar.w) / 2;
    bar.y = m.y + m.h - bar.h - BAR_FOOT * ui;
    return bar.w <= m.w && bar.y >= m.y ? bar : (Rect){0};
}

int bar_button(Rect bar, int x, int y) {
    if (!rect_has(bar, x, y)) return -1;
    return fmin(fmax(((x - bar.x) / ui - BAR_PAD) / BUTTON, 0), MODES - 1);
}

static Layer bar_drawn[MODES][MODES + 1]; /* by mode and by the button under the mouse, 0: none */

static Layer *bar_layer(Mode mode, int hover) {
    Layer *l = &bar_drawn[mode][hover + 1];
    if (l->pixmap) return l;
    int w = BAR_W * ui, h = BAR_H * ui;
    uint32_t *px = raster(w, h, PANEL_RADIUS, 0, paint_panel);
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            double x = (i + 0.5) / ui - BAR_PAD, y = (j + 0.5) / ui - BAR_H / 2.0;
            int b = floor(x / BUTTON);
            if (b < 0 || b >= MODES) continue;
            uint32_t *p = &px[(size_t)j * w + i];
            bool on = b == (int)mode;
            x -= (b + 0.5) * BUTTON;
            if (on || b == hover) *p = paint(*p, on ? ACCENT : HOVER, rounded(x, y, BUTTON / 2.0 - 2, BUTTON / 2.0 - 2, 10));
            *p = paint(*p, on ? GLYPH_ON : GLYPH, glyph(b, x, y));
        }
    *l = layer_upload(px, w, h);
    free(px);
    return l;
}

void bar_draw(Picture to, Rect bar, Mode mode, int hover) {
    picture_over(to, bar_layer(mode, hover)->picture, None, 0, 0, bar);
}

/* ---- the strip ---- */

static int cell_width(int windows, int room) {
    int w = (room - 2 * STRIP_PAD * ui + CELL_GAP * ui) / windows - CELL_GAP * ui;
    return fmin(CELL_W * ui, w);
}

Rect strip_place(Rect m, Rect bar, int windows) {
    if (!windows || !bar.w) return (Rect){0};
    int cell = cell_width(windows, m.w - 48 * ui);
    Rect s = {.w = windows * (cell + CELL_GAP * ui) - CELL_GAP * ui + 2 * STRIP_PAD * ui,
              .h = (CELL_H + 2 * STRIP_PAD) * ui};
    s.x = m.x + (m.w - s.w) / 2;
    s.y = bar.y - s.h - STRIP_FOOT * ui;
    return cell >= CELL_LEAST * ui && s.y >= m.y ? s : (Rect){0};
}

int strip_cell(Rect strip, int windows, int x, int y) { /* a gap belongs to its left neighbour */
    if (!windows || !rect_has(strip, x, y)) return -1;
    double at = (x - strip.x - STRIP_PAD * ui) * windows / (strip.w - 2 * STRIP_PAD * ui + CELL_GAP * ui);
    return fmin(fmax(at, 0), windows - 1);
}

void strip_load(Rect strip, Targets ts, int i) {
    Target *t = &ts.t[i];
    if (!strip.w || t->loaded) return;
    target_load(t, cell_width(ts.n, strip.w), CELL_H * ui, ICON * ui);
    if (t->thumb.pixmap) t->mask = rounded_layer(t->thumb.w, t->thumb.h, THUMB_RADIUS, 0xffffff);
}

static Layer strip_panel;

void bars_forget(void) {
    layer_free(&strip_panel);
    for (int mode = 0; mode < MODES; mode++)
        for (int k = 0; k <= MODES; k++) layer_free(&bar_drawn[mode][k]);
}

void strip_draw(Picture to, Rect strip, Targets ts, const Target *hot) {
    if (strip_panel.w != strip.w || strip_panel.h != strip.h) {
        uint32_t *px = raster(strip.w, strip.h, PANEL_RADIUS, 0, paint_panel);
        layer_free(&strip_panel);
        strip_panel = layer_upload(px, strip.w, strip.h);
        free(px);
    }
    picture_over(to, strip_panel.picture, None, 0, 0, strip);
    int cell = cell_width(ts.n, strip.w);
    for (int n = 0; n < ts.n; n++) {
        const Target *t = &ts.t[n];
        if (!t->thumb.pixmap) continue;
        Rect r = {.w = t->thumb.w, .h = t->thumb.h};
        r.x = strip.x + (int)(STRIP_PAD * ui + n * (cell + CELL_GAP * ui) + cell / 2.0 - r.w / 2.0);
        r.y = strip.y + (int)(STRIP_PAD * ui + CELL_H * ui / 2 - r.h / 2.0);
        if (t == hot) {
            int g = GLOW * ui;
            Layer glow = rounded_layer(r.w + 2 * g, r.h + 2 * g, THUMB_RADIUS + GLOW, ACCENT);
            picture_over(to, glow.picture, None, 0, 0, (Rect){r.x - g, r.y - g, glow.w, glow.h});
            layer_free(&glow);
        }
        picture_over(to, t->thumb.picture, t->mask.picture, 0, 0, r);
    }
}
