#include "x11.h"

#include <X11/Xutil.h>
#include <stdio.h>
#include <stdlib.h>

Display *dpy;
Window root, own_window;
int root_depth, dpi = 96;
double ui = 1;

static bool tolerant, failed;

bool rect_has(Rect r, int x, int y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

Rect rect_meet(Rect a, Rect b) {
    int x0 = a.x > b.x ? a.x : b.x, y0 = a.y > b.y ? a.y : b.y;
    int x1 = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w, y1 = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;
    return (Rect){x0, y0, x1 - x0, y1 - y0};
}

static int on_error(Display *d, XErrorEvent *e) {
    if (tolerant) {
        failed = true;
        return 0;
    }
    char text[128];
    XGetErrorText(d, e->error_code, text, sizeof text);
    warn("X error: %s (request %d.%d)", text, e->request_code, e->minor_code);
    if (e->error_code == BadWindow) return 0; /* a program that was pasting has closed its window */
    exit(1);
}

void x_open(void) {
    if (!(dpy = XOpenDisplay(NULL))) die("no X display");
    XSetErrorHandler(on_error);
    root = DefaultRootWindow(dpy);
    root_depth = DefaultDepth(dpy, DefaultScreen(dpy));
    int event, error;
    if (!XRenderQueryExtension(dpy, &event, &error)) die("the X server has no RENDER extension");
    own_window = XCreateSimpleWindow(dpy, root, -1, -1, 1, 1, 0, 0, 0);
}

void x_tolerate(void) {
    XSync(dpy, False);
    tolerant = true;
    failed = false;
}

bool x_went_well(void) {
    XSync(dpy, False);
    tolerant = false;
    return !failed;
}

long *x_property(Window w, const char *name, unsigned long *n) {
    Atom type;
    int format;
    unsigned long left;
    unsigned char *v = NULL;
    *n = 0;
    Atom atom = XInternAtom(dpy, name, False);
    if (XGetWindowProperty(dpy, w, atom, 0, 1 << 20, False, AnyPropertyType, &type, &format, n, &left, &v)) {
        *n = 0;
        return NULL;
    }
    if (v && (format != 32 || !*n)) {
        XFree(v);
        v = NULL;
        *n = 0;
    }
    return (long *)v;
}

bool x_has_atom(Window w, const char *name, const char *atom) {
    unsigned long n;
    long *v = x_property(w, name, &n), wanted = XInternAtom(dpy, atom, False);
    bool found = false;
    for (unsigned long i = 0; i < n; i++) found |= v[i] == wanted;
    if (v) XFree(v);
    return found;
}

/* ---- layers ---- */

static XRenderPictFormat *format_of(int depth) {
    if (depth == 32) return XRenderFindStandardFormat(dpy, PictStandardARGB32);
    return XRenderFindVisualFormat(dpy, DefaultVisual(dpy, DefaultScreen(dpy)));
}

Layer layer_new(int w, int h, int depth) {
    Layer l = {.pixmap = XCreatePixmap(dpy, root, w, h, depth), .w = w, .h = h};
    l.picture = XRenderCreatePicture(dpy, l.pixmap, format_of(depth), 0, NULL);
    return l;
}

void layer_free(Layer *l) {
    if (l->pixmap) {
        XRenderFreePicture(dpy, l->picture);
        XFreePixmap(dpy, l->pixmap);
    }
    *l = (Layer){0};
}

Layer layer_upload(const uint32_t *px, int w, int h) {
    Layer l = layer_new(w, h, 32);
    GC gc = XCreateGC(dpy, l.pixmap, 0, NULL);
    XImage *image = XCreateImage(dpy, NULL, 32, ZPixmap, 0, (char *)px, w, h, 32, 0);
    if (!image) die("XCreateImage");
    XPutImage(dpy, l.pixmap, gc, image, 0, 0, 0, 0, w, h);
    image->data = NULL; /* the caller's */
    XDestroyImage(image);
    XFreeGC(dpy, gc);
    return l;
}

/* Down to a power of two times the wanted size, then halved until there: each pixel is the mean of those it covers. */
Layer layer_shrink(Picture from, Rect part, int w, int h, int depth) {
    static const XTransform SAME = {{{1 << 16, 0, 0}, {0, 1 << 16, 0}, {0, 0, 1 << 16}}};
    int k = 0;
    while ((w << (k + 1)) <= part.w && (h << (k + 1)) <= part.h) k++;
    double sx = (double)part.w / (w << k), sy = (double)part.h / (h << k), x = part.x, y = part.y;
    Picture in = from;
    Layer out = {0};
    for (; k >= 0; k--) {
        Layer next = layer_new(w << k, h << k, depth);
        XTransform t = {{{XDoubleToFixed(sx), 0, XDoubleToFixed(x)}, {0, XDoubleToFixed(sy), XDoubleToFixed(y)}, {0, 0, 1 << 16}}};
        XRenderPictureAttributes pad = {.repeat = RepeatPad}, none = {.repeat = RepeatNone};
        XRenderSetPictureTransform(dpy, in, &t);
        XRenderSetPictureFilter(dpy, in, FilterBilinear, NULL, 0);
        XRenderChangePicture(dpy, in, CPRepeat, &pad);
        XRenderComposite(dpy, PictOpSrc, in, None, next.picture, 0, 0, 0, 0, 0, 0, next.w, next.h);
        if (in == from) {
            XRenderSetPictureTransform(dpy, in, (XTransform *)&SAME);
            XRenderSetPictureFilter(dpy, in, FilterNearest, NULL, 0);
            XRenderChangePicture(dpy, in, CPRepeat, &none);
        }
        layer_free(&out);
        out = next;
        in = next.picture;
        sx = sy = 2;
        x = y = 0;
    }
    return out;
}

void picture_fill(Picture to, uint32_t argb, Rect r) {
    unsigned a = argb >> 24;
    XRenderColor c = {.red = (argb >> 16 & 255) * a * 257 / 255, .green = (argb >> 8 & 255) * a * 257 / 255,
                      .blue = (argb & 255) * a * 257 / 255, .alpha = a * 257};
    if (r.w > 0 && r.h > 0) XRenderFillRectangle(dpy, PictOpOver, to, &c, r.x, r.y, r.w, r.h);
}

void picture_over(Picture to, Picture from, Picture mask, int fx, int fy, Rect r) {
    if (r.w > 0 && r.h > 0) XRenderComposite(dpy, PictOpOver, from, mask, to, fx, fy, 0, 0, r.x, r.y, r.w, r.h);
}

void picture_copy(Picture to, Picture from, int fx, int fy, Rect r) {
    if (r.w > 0 && r.h > 0) XRenderComposite(dpy, PictOpSrc, from, None, to, fx, fy, 0, 0, r.x, r.y, r.w, r.h);
}
