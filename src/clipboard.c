#include "clipboard.h"

#include <X11/Xatom.h>
#include <stdlib.h>
#include <string.h>

#include "x11.h"

#ifndef CLIPBOARD_NAME
#define CLIPBOARD_NAME "CLIPBOARD"
#endif

/* One piecewise transfer in progress; with its own copy, as the clipboard may change meanwhile. */
typedef struct Transfer {
    Window win;
    Atom property;
    Buf data;
    size_t sent;
    struct Transfer *next;
} Transfer;

static Window owner;
static Buf held;
static Time held_since;
static Transfer *transfers;
static Atom CLIPBOARD, TARGETS, TIMESTAMP, PNG, INCR;

void clipboard_open(Window w) {
    owner = w;
    CLIPBOARD = XInternAtom(dpy, CLIPBOARD_NAME, False);
    TARGETS = XInternAtom(dpy, "TARGETS", False);
    TIMESTAMP = XInternAtom(dpy, "TIMESTAMP", False);
    PNG = XInternAtom(dpy, "image/png", False);
    INCR = XInternAtom(dpy, "INCR", False);
}

void clipboard_set(Buf png, Time when) {
    free(held.p);
    held = png;
    held_since = when;
    XSetSelectionOwner(dpy, CLIPBOARD, owner, when);
    XFlush(dpy);
}

Buf clipboard_get(void) { return held; }

static size_t largest_property(void) {
    long units = XExtendedMaxRequestSize(dpy);
    if (!units) units = XMaxRequestSize(dpy);
    size_t bytes = (size_t)units * 4 - 256;
    return bytes > 1 << 20 ? 1 << 20 : bytes;
}

static void drop_transfers(Window w, Atom property) { /* None: every transfer of that window */
    for (Transfer **t = &transfers; *t;) {
        Transfer *it = *t;
        if (it->win == w && (property == None || it->property == property)) {
            *t = it->next;
            free(it->data.p);
            free(it);
        } else t = &it->next;
    }
}

static void begin_transfer(Window w, Atom property) {
    long n = held.n;
    drop_transfers(w, property);
    Transfer *t = xmalloc(sizeof *t);
    *t = (Transfer){.win = w, .property = property, .data = {xmalloc(held.n), held.n}, .next = transfers};
    memcpy(t->data.p, held.p, held.n);
    transfers = t;
    x_tolerate();
    XSelectInput(dpy, w, PropertyChangeMask | StructureNotifyMask);
    XChangeProperty(dpy, w, property, INCR, 32, PropModeReplace, (uint8_t *)&n, 1);
    if (!x_went_well()) drop_transfers(w, None); /* the window is gone, and nothing would ever tell */
}

static bool answer(const XSelectionRequestEvent *r, Atom property) {
    if (!held.p) return false;
    if (r->target == TARGETS) {
        Atom all[] = {TARGETS, TIMESTAMP, PNG};
        XChangeProperty(dpy, r->requestor, property, XA_ATOM, 32, PropModeReplace, (uint8_t *)all, 3);
    } else if (r->target == TIMESTAMP) {
        long t = held_since;
        XChangeProperty(dpy, r->requestor, property, XA_INTEGER, 32, PropModeReplace, (uint8_t *)&t, 1);
    } else if (r->target != PNG) return false;
    else if (held.n > largest_property()) begin_transfer(r->requestor, property);
    else XChangeProperty(dpy, r->requestor, property, PNG, 8, PropModeReplace, held.p, held.n);
    return true;
}

static void on_request(const XSelectionRequestEvent *r) {
    Atom property = r->property ? r->property : r->target; /* None: a very old client */
    XSelectionEvent e = {.type = SelectionNotify, .requestor = r->requestor, .selection = r->selection,
                         .target = r->target, .time = r->time};
    e.property = answer(r, property) ? property : None;
    XSendEvent(dpy, r->requestor, False, 0, (XEvent *)&e);
}

static void on_piece_taken(const XPropertyEvent *e) { /* send the next; an empty one says that was all */
    for (Transfer *t = transfers; t; t = t->next) {
        if (t->win != e->window || t->property != e->atom) continue;
        size_t n = t->data.n - t->sent, most = largest_property();
        if (n > most) n = most;
        XChangeProperty(dpy, t->win, t->property, PNG, 8, PropModeReplace, t->data.p + t->sent, n);
        t->sent += n;
        if (!n) drop_transfers(t->win, t->property);
        return;
    }
}

void clipboard_event(XEvent *e) {
    if (e->type == SelectionRequest) on_request(&e->xselectionrequest);
    else if (e->type == PropertyNotify && e->xproperty.state == PropertyDelete) on_piece_taken(&e->xproperty);
    else if (e->type == DestroyNotify) drop_transfers(e->xdestroywindow.window, None);
    else if (e->type == SelectionClear && XGetSelectionOwner(dpy, CLIPBOARD) != owner) {
        /* Someone else has copied something; and that was not, by the time this is read, followed by a capture. */
        free(held.p);
        held = (Buf){0};
    }
}
