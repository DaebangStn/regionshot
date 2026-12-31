#include "target.h"

#include <X11/extensions/Xcomposite.h>
#include <X11/extensions/Xrandr.h>
#include <stdlib.h>

#include "bar.h"
#include "screen.h"

/* ---- finding them ---- */

static bool on_this_workspace(Window w, long workspace) {
    enum { EVERYWHERE = 0xffffffff };
    unsigned long n;
    long *v = x_property(w, "_NET_WM_DESKTOP", &n);
    if (!v) return true;
    bool here = workspace < 0 || v[0] == workspace || (v[0] & 0xffffffff) == EVERYWHERE;
    XFree(v);
    return here;
}

static long current_workspace(void) {
    unsigned long n;
    long *v = x_property(root, "_NET_CURRENT_DESKTOP", &n), workspace = v ? v[0] : -1;
    if (v) XFree(v);
    return workspace;
}

static Window top_of(Window w) {
    Window r, parent, *children;
    unsigned n;
    while (XQueryTree(dpy, w, &r, &parent, &children, &n)) {
        if (children) XFree(children);
        if (!parent || parent == r) break;
        w = parent;
    }
    return w;
}

/* What the user takes for the window: without a shadow it draws itself, with a frame drawn around it. */
static Rect visible_rect(Window w, const XWindowAttributes *a) {
    Rect r = {0, 0, a->width, a->height};
    Window child;
    unsigned long n;
    int sign = 1;
    XTranslateCoordinates(dpy, w, root, 0, 0, &r.x, &r.y, &child);
    long *v = x_property(w, "_GTK_FRAME_EXTENTS", &n); /* left, right, top, bottom */
    if (!v) {
        sign = -1;
        v = x_property(w, "_NET_FRAME_EXTENTS", &n);
    }
    if (n == 4) {
        r.x += sign * v[0];
        r.y += sign * v[2];
        r.w -= sign * (v[0] + v[1]);
        r.h -= sign * (v[2] + v[3]);
    }
    if (v) XFree(v);
    return r;
}

Targets list_windows(void) {
    const Rect all = {0, 0, screen.w, screen.h};
    unsigned long n;
    long *ids = x_property(root, "_NET_CLIENT_LIST_STACKING", &n), workspace = current_workspace();
    Targets ts = {xmalloc((n + 1) * sizeof(Target)), 0};
    x_tolerate(); /* any of them may close meanwhile */
    for (long i = (long)n - 1; i >= 0; i--) {
        Window w = ids[i];
        XWindowAttributes a;
        if (x_has_atom(w, "_NET_WM_WINDOW_TYPE", "_NET_WM_WINDOW_TYPE_DESKTOP")) continue;
        if (x_has_atom(w, "_NET_WM_STATE", "_NET_WM_STATE_HIDDEN") || !on_this_workspace(w, workspace)) continue;
        if (!XGetWindowAttributes(dpy, w, &a) || a.map_state != IsViewable) continue;
        Target t = {.r = visible_rect(w, &a), .win = w, .top = top_of(w)};
        if (t.r.w <= 0 || t.r.h <= 0) continue;
        Rect on_screen = rect_meet(t.r, all);
        t.hidden = on_screen.w != t.r.w || on_screen.h != t.r.h;
        for (int j = 0; j < ts.n && !t.hidden; j++) {
            Rect shared = rect_meet(t.r, ts.t[j].r);
            t.hidden = shared.w > 0 && shared.h > 0;
        }
        ts.t[ts.n++] = t;
    }
    x_went_well();
    if (ids) XFree(ids);
    return ts;
}

Targets list_monitors(void) {
    int n;
    XRRMonitorInfo *m = XRRGetMonitors(dpy, root, True, &n);
    if (!m) n = 0;
    Targets ts = {xmalloc((n + 1) * sizeof(Target)), 0};
    for (int i = 0; i < n; i++) ts.t[ts.n++] = (Target){.r = {m[i].x, m[i].y, m[i].width, m[i].height}};
    if (m) XRRFreeMonitors(m);
    return ts;
}

void targets_free(Targets *ts) {
    for (int i = 0; i < ts->n; i++) {
        layer_free(&ts->t[i].own);
        layer_free(&ts->t[i].thumb);
        layer_free(&ts->t[i].mask);
    }
    free(ts->t);
    *ts = (Targets){0};
}

Target *target_at(Targets ts, int x, int y) {
    for (int i = 0; i < ts.n; i++)
        if (rect_has(ts.t[i].r, x, y)) return &ts.t[i];
    return NULL;
}

/* ---- their content ---- */

static bool composited(void) { return XGetSelectionOwner(dpy, XInternAtom(dpy, "_NET_WM_CM_S0", False)) != None; }

/* A window under others has its whole content only in the compositor's pixmap. It is put on the frozen screen, so that
 * rounded corners and see-through parts show what is behind them. */
void target_freeze(Target *t) {
    if (!t->win || !t->hidden || t->own.pixmap || t->loaded || !composited()) return;
    XWindowAttributes a;
    bool whole = false;
    x_tolerate();
    if (XGetWindowAttributes(dpy, t->top, &a) && a.map_state == IsViewable) {
        int x = t->r.x - a.x, y = t->r.y - a.y;
        whole = x >= 0 && y >= 0 && x + t->r.w <= a.width && y + t->r.h <= a.height;
        if (whole) {
            Rect to = {0, 0, t->r.w, t->r.h};
            t->own = layer_new(to.w, to.h, root_depth);
            picture_copy(t->own.picture, screen.picture, t->r.x, t->r.y, to);
            Pixmap content = XCompositeNameWindowPixmap(dpy, t->top);
            Picture p = XRenderCreatePicture(dpy, content, XRenderFindVisualFormat(dpy, a.visual), 0, NULL);
            picture_over(t->own.picture, p, None, x, y, to);
            XRenderFreePicture(dpy, p);
            XFreePixmap(dpy, content);
        }
    }
    if (!x_went_well() && whole) { /* closed in the middle of it */
        x_tolerate();
        layer_free(&t->own);
        x_went_well();
    }
}

/* The program's own icon at size x size: from the smallest that is large enough, else from the largest. */
static Layer load_icon(Window w, int size) {
    unsigned long n, best = 0;
    long *v = x_property(w, "_NET_WM_ICON", &n), have = 0;
    for (unsigned long i = 0; i + 2 < n;) { /* width, height, pixels; again and again */
        long iw = v[i], ih = v[i + 1];
        if (iw < 1 || ih < 1 || iw > 2048 || ih > 2048 || i + 2 + iw * ih > n) break;
        if (iw == ih && (have < size ? iw > have : iw >= size && iw < have)) {
            have = iw;
            best = i + 2;
        }
        i += 2 + iw * ih;
    }
    Layer icon = {0};
    if (have) {
        uint32_t *px = xmalloc((size_t)have * have * 4);
        for (long i = 0; i < have * have; i++) {
            uint32_t c = v[best + i], a = c >> 24, o = a << 24;
            for (int s = 0; s < 24; s += 8) o |= (c >> s & 255) * a / 255 << s;
            px[i] = o;
        }
        Layer full = layer_upload(px, have, have);
        icon = layer_shrink(full.picture, (Rect){0, 0, have, have}, size, size, 32);
        layer_free(&full);
        free(px);
    }
    if (v) XFree(v);
    return icon;
}

void target_load(Target *t, int most_w, int most_h, int icon) {
    if (t->loaded) return;
    t->loaded = true;
    const Rect all = {0, 0, screen.w, screen.h};
    Rect part = t->own.pixmap ? (Rect){0, 0, t->r.w, t->r.h} : rect_meet(t->r, all);
    if (part.w <= 0 || part.h <= 0) return;
    double f = 1, fw = (double)most_w / part.w, fh = (double)most_h / part.h;
    if (fw < f) f = fw;
    if (fh < f) f = fh;
    int w = part.w * f, h = part.h * f;
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    t->thumb = layer_shrink(t->own.pixmap ? t->own.picture : screen.picture, part, w, h, root_depth);
    t->mask = rounded_layer(w, h, 4, 0xffffff);
    if (w <= icon + 8 || h <= icon + 8) return;
    x_tolerate();
    Layer i = load_icon(t->win, icon);
    if (i.pixmap) picture_over(t->thumb.picture, i.picture, None, 0, 0, (Rect){(w - icon) / 2, h - icon - 4, icon, icon});
    layer_free(&i);
    x_went_well();
}
