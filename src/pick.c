#include "pick.h"

#include <X11/Xatom.h>
#include <X11/cursorfont.h>
#include <X11/keysym.h>
#include <X11/Xutil.h>
#include <poll.h>
#include <stdlib.h>

#include "screen.h"

enum { EDGE = 2, LEAST_DRAG = 3, GRAB_PATIENCE_MS = 3000 };
enum { MOUSE_EVENTS = ButtonPressMask | ButtonReleaseMask | PointerMotionMask };
#define DIM 0x80000000u
#define ACCENT 0xff0a84ffu

/* What a drawing depends on. If nothing of it has changed, there is nothing to draw. */
typedef struct {
    Mode mode;
    int hover;   /* the bar's button under the mouse, or -1 */
    int loaded;  /* thumbnails ready */
    const Target *target;
    Rect lit;    /* shown undimmed, before its edge is taken off */
} Look;

typedef struct {
    Mode mode;
    Window win;
    GC gc;
    Cursor cursor;
    Layer dim, back; /* the dimmed screen; what is drawn next, shown in one go */
    Targets windows, monitors;
    Rect full, bar, strip;
    int mx, my; /* the mouse */
    int x0, y0; /* where the button went down */
    bool dragging, pointer, keyboard, dirty;
    int pressed; /* the bar's button that is held down, or -1 */
    int loaded;  /* windows with a thumbnail so far; -1: window mode has not been used yet */
    Look shown;
    Rect drawn;  /* the lit part with its edge, as last drawn */
    bool strip_shown;
    enum { PICKING, PICKED, CANCELLED } state;
    Picked *out;
} Picker;
static Picker picker;

static Rect span(int x0, int y0, int x1, int y1) { /* both corner pixels included */
    return (Rect){x0 < x1 ? x0 : x1, y0 < y1 ? y0 : y1, abs(x1 - x0) + 1, abs(y1 - y0) + 1};
}

static bool same(Rect a, Rect b) { return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h; }

/* ---- opening and closing ---- */

static void open_overlay(Picker *p) {
    p->full = (Rect){0, 0, screen.w, screen.h};
    p->dim = layer_new(screen.w, screen.h, root_depth);
    p->back = layer_new(screen.w, screen.h, root_depth);
    picture_copy(p->dim.picture, screen.picture, 0, 0, p->full);
    picture_fill(p->dim.picture, DIM, p->full);
    p->cursor = XCreateFontCursor(dpy, XC_crosshair);
    XSetWindowAttributes a = {.override_redirect = True, .background_pixmap = p->dim.pixmap, .cursor = p->cursor,
                              .event_mask = ExposureMask | KeyPressMask | MOUSE_EVENTS};
    p->win = XCreateWindow(dpy, root, 0, 0, screen.w, screen.h, 0, root_depth, InputOutput,
                           DefaultVisual(dpy, DefaultScreen(dpy)),
                           CWOverrideRedirect | CWBackPixmap | CWCursor | CWEventMask, &a);
    XStoreName(dpy, p->win, APP_NAME);
    /* A window over the whole screen would make the compositor step aside, and take over again when it goes: each time
     * everything stands still for ~80 ms. */
    long keep_compositing = 2;
    XChangeProperty(dpy, p->win, XInternAtom(dpy, "_NET_WM_BYPASS_COMPOSITOR", False), XA_CARDINAL, 32, PropModeReplace,
                    (unsigned char *)&keep_compositing, 1);
    XGCValues v = {.graphics_exposures = False};
    p->gc = XCreateGC(dpy, p->back.pixmap, GCGraphicsExposures, &v);
    XMapRaised(dpy, p->win);
    XFlush(dpy);
}

void pick_close(void) {
    Picker *p = &picker;
    if (!p->win) return;
    XUngrabPointer(dpy, CurrentTime);
    XUngrabKeyboard(dpy, CurrentTime);
    XDestroyWindow(dpy, p->win);
    XFlush(dpy); /* gone from the screen before anything else is done */
    XFreeCursor(dpy, p->cursor);
    XFreeGC(dpy, p->gc);
    layer_free(&p->dim);
    layer_free(&p->back);
    bars_forget();
    targets_free(&p->windows);
    targets_free(&p->monitors);
    *p = (Picker){0};
}

static void place_bars(Picker *p) { /* on the monitor with the mouse */
    Window w;
    int x, y;
    unsigned mask;
    XQueryPointer(dpy, root, &w, &w, &p->mx, &p->my, &x, &y, &mask);
    const Target *monitor = target_at(p->monitors, p->mx, p->my);
    Rect m = monitor ? monitor->r : p->full;
    p->bar = bar_place(m);
    p->strip = strip_place(m, p->bar, p->windows.n);
}

/* The key's own grab lasts until it is let go, so this is asked again until both are ours. */
static void grab(Picker *p) {
    if (!p->pointer)
        p->pointer = XGrabPointer(dpy, p->win, False, MOUSE_EVENTS, GrabModeAsync, GrabModeAsync, None, p->cursor,
                                  CurrentTime) == GrabSuccess;
    if (!p->keyboard)
        p->keyboard = XGrabKeyboard(dpy, p->win, False, GrabModeAsync, GrabModeAsync, CurrentTime) == GrabSuccess;
}

/* ---- picking ---- */

static Target *under_mouse(const Picker *p) {
    if (p->mode == WINDOW) {
        int cell = strip_cell(p->strip, p->windows.n, p->mx, p->my);
        if (cell >= 0) return &p->windows.t[cell];
    }
    return target_at(p->mode == SCREEN ? p->monitors : p->windows, p->mx, p->my);
}

static void set_mode(Picker *p, Mode mode) {
    p->mode = mode;
    p->dirty = true;
    if (mode == ALL) {
        p->out->rect = p->full;
        p->state = PICKED;
    } else if (mode == WINDOW && p->loaded < 0) { /* all at one moment; their thumbnails follow one by one */
        for (int i = 0; i < p->windows.n; i++) target_freeze(&p->windows.t[i]);
        p->loaded = 0;
    }
}

static void take(Picker *p, Target *t) {
    target_freeze(t);
    Rect r = t->own.pixmap ? t->r : rect_meet(t->r, p->full);
    if (r.w <= 0 || r.h <= 0) return; /* wholly off the screen, and nobody has its content */
    p->out->rect = r;
    p->out->own = t->own;
    t->own = (Layer){0};
    p->state = PICKED;
}

static void on_release(Picker *p) {
    bool dragged = p->dragging;
    int button = p->pressed;
    p->dragging = false;
    p->pressed = -1;
    p->dirty = true;
    if (button >= 0) {
        set_mode(p, button);
        return;
    }
    Rect r = span(p->x0, p->y0, p->mx, p->my);
    if (dragged && r.w > LEAST_DRAG && r.h > LEAST_DRAG) {
        p->out->rect = rect_meet(r, p->full);
        p->state = PICKED;
        return;
    }
    Target *t = under_mouse(p); /* a click; where there is nothing to take, it does nothing */
    if (t) take(p, t);
}

static void on_key(Picker *p, XKeyEvent *e) {
    KeySym key = XLookupKeysym(e, 0);
    p->out->time = e->time;
    if (key == XK_Escape) p->state = CANCELLED;
    else if (key >= XK_1 && key < XK_1 + MODES && !p->dragging) set_mode(p, key - XK_1);
}

static void on_event(Picker *p, XEvent *e, void (*other)(XEvent *e)) {
    switch (e->type) {
    case Expose:
        p->drawn = p->full; /* all of it has to be copied again */
        p->dirty = true;
        break;
    case KeyPress:
        on_key(p, &e->xkey);
        break;
    case MotionNotify:
        p->mx = e->xmotion.x_root;
        p->my = e->xmotion.y_root;
        p->dirty = true;
        break;
    case ButtonPress:
        if (e->xbutton.button == Button3) p->state = CANCELLED;
        if (e->xbutton.button != Button1) break;
        p->mx = p->x0 = e->xbutton.x_root;
        p->my = p->y0 = e->xbutton.y_root;
        p->pressed = bar_button(p->bar, p->mx, p->my);
        p->dragging = p->pressed < 0 && p->mode == AREA;
        p->dirty = true;
        break;
    case ButtonRelease:
        if (e->xbutton.button != Button1) break;
        p->mx = e->xbutton.x_root;
        p->my = e->xbutton.y_root;
        p->out->time = e->xbutton.time;
        on_release(p);
        break;
    default:
        other(e);
    }
}

/* ---- drawing ---- */

static void copy_out(Picker *p, Rect r) {
    if (r.w > 0) XCopyArea(dpy, p->back.pixmap, p->win, p->gc, r.x, r.y, r.w, r.h, r.x, r.y);
}
static void dim_again(Picker *p, Rect r) {
    if (r.w > 0) XCopyArea(dpy, p->dim.pixmap, p->back.pixmap, p->gc, r.x, r.y, r.w, r.h, r.x, r.y);
}

static Look look(const Picker *p) {
    Look l = {.mode = p->mode, .hover = p->dragging ? -1 : bar_button(p->bar, p->mx, p->my), .loaded = p->loaded};
    if (p->dragging) l.lit = span(p->x0, p->y0, p->mx, p->my);
    else if (l.hover < 0 && (l.target = under_mouse(p))) l.lit = l.target->r;
    return l;
}

static void draw(Picker *p) {
    Look now = look(p);
    const Look *was = &p->shown;
    p->dirty = false;
    if (!same(p->drawn, p->full) && now.mode == was->mode && now.hover == was->hover && now.loaded == was->loaded &&
        now.target == was->target && same(now.lit, was->lit)) return;
    p->shown = now;

    /* The edge lies around a dragged region but inside a window or monitor, whose own edge may be the screen's. */
    Rect lit = now.lit, edge = now.lit;
    if (now.target) lit = (Rect){lit.x + 2 * EDGE, lit.y + 2 * EDGE, lit.w - 4 * EDGE, lit.h - 4 * EDGE};
    else if (lit.w) edge = (Rect){lit.x - EDGE, lit.y - EDGE, lit.w + 2 * EDGE, lit.h + 2 * EDGE};
    bool strip = p->strip.w && p->mode == WINDOW, strip_was = p->strip_shown;

    dim_again(p, p->drawn);
    dim_again(p, p->bar);
    if (strip || strip_was) dim_again(p, p->strip);
    picture_fill(p->back.picture, ACCENT, edge);
    /* In window mode a window is shown whole, over those that cover it. In area mode it is not: a drag takes what is on
     * the screen. */
    if (p->mode == WINDOW && now.target && now.target->own.pixmap)
        picture_copy(p->back.picture, now.target->own.picture, lit.x - now.lit.x, lit.y - now.lit.y, lit);
    else picture_copy(p->back.picture, screen.picture, lit.x, lit.y, lit);
    if (strip) strip_draw(p->back.picture, p->strip, p->windows, now.target);
    if (p->bar.w && !p->dragging) bar_draw(p->back.picture, p->bar, p->mode, now.hover);

    copy_out(p, p->drawn);
    copy_out(p, edge);
    copy_out(p, p->bar);
    if (strip || strip_was) copy_out(p, p->strip);
    XFlush(dpy);
    p->drawn = edge;
    p->strip_shown = strip;
}

/* ---- the loop ---- */

/* Something useful to do while no event waits; false: nothing. */
static bool work(Picker *p, void (**idle)(void)) {
    if (!p->pointer) return false;
    if (*idle) {
        (*idle)();
        *idle = NULL;
        return true;
    }
    if (p->loaded < 0 || p->loaded >= p->windows.n) return false;
    strip_load(p->strip, p->windows, p->loaded++);
    p->dirty = true;
    return true;
}

bool pick(Mode mode, Picked *picked, void (*idle)(void), void (*other)(XEvent *e)) {
    double start = now_ms();
    Picker *p = &picker;
    *p = (Picker){.loaded = -1, .pressed = -1, .out = picked};
    *picked = (Picked){.time = CurrentTime};
    open_overlay(p);
    p->drawn = p->full;
    p->windows = list_windows();
    p->monitors = list_monitors();
    place_bars(p);
    set_mode(p, mode);
    bool ready = false;
    while (p->state == PICKING) {
        if (!p->pointer || !p->keyboard) grab(p);
        if (!p->pointer && now_ms() - start > GRAB_PATIENCE_MS) {
            warn("another program holds the mouse");
            p->state = CANCELLED;
        }
        while (p->state == PICKING && XPending(dpy)) {
            XEvent e;
            XNextEvent(dpy, &e);
            on_event(p, &e, other);
        }
        if (p->state != PICKING) break;
        if (p->dirty) draw(p);
        if (!ready && p->pointer) {
            ready = true;
            XSync(dpy, False); /* there, and not only asked for */
            trace("overlay ready");
        }
        if (XPending(dpy) || work(p, &idle)) continue;
        struct pollfd f = {ConnectionNumber(dpy), POLLIN, 0};
        poll(&f, 1, p->pointer && p->keyboard ? -1 : 10);
    }
    trace("picked");
    return p->state == PICKED;
}
