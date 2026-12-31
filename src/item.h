/* The marks on a capture. They stay objects until export; all coordinates are the image's pixels. */
#pragma once
#include <gtk/gtk.h>

typedef enum { SELECT, PEN, MARKER, LINE, ARROW, RECT, ELLIPSE, TEXT, PIXELATE, CROP, N_TOOLS } Tool;

typedef struct {
    double x, y;
} P;
typedef struct {
    double x, y, w, h;
} Box;

typedef struct {
    Tool type;
    GdkRGBA color;
    double size;   /* line width, letter height or mosaic cell size */
    gboolean fill; /* RECT, ELLIPSE */
    GArray *p;     /* of P. PEN, MARKER: the path; TEXT: one point; the others: two corners or ends */
    char *text;
} Item;

typedef struct {
    const char *name;
    guint key;
    double size, min, max;
    const char *color;
} ToolInfo;
extern const ToolInfo TOOLS[N_TOOLS];

static inline gboolean is_stroke(Tool t) { return t == PEN || t == MARKER; }
static inline gboolean is_line(Tool t) { return t == LINE || t == ARROW; }

Box box_of(P a, P b);
gboolean box_has(Box b, P q);
P constrain(P a, P b, Tool t); /* where b goes with Shift held: lines at 45° steps, boxes square */

Item *item_new(Tool type, P at, const GdkRGBA *color, double size, gboolean fill);
void item_free(gpointer item);
gpointer item_copy(gconstpointer item, gpointer unused);
P *item_point(const Item *i, int k);
void item_move(Item *i, double dx, double dy);

Box item_box(const Item *i);      /* a stroke's is its path's; text: its layout's */
double item_reach(const Item *i); /* how far its ink may lie outside its box */
void item_draw(cairo_t *cr, const Item *i, cairo_surface_t *image); /* image: what a mosaic is made of */
gboolean item_inked(const Item *i, P q, double reach); /* is there ink within reach of q; text and mosaics count whole */

PangoLayout *text_layout(cairo_t *cr, const char *text, double size);
double text_top(PangoLayout *l, double size); /* from the text's point down to its layout's top */
