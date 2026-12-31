/* regionshot: freeze the screen, pick a region, window or monitor, get it on the clipboard and in ~/Pictures.
 *
 * XGetImage / XShmGetImage read at ~55 MB/s on the NVIDIA X driver (1.2 s for two 4K monitors), so the
 * screen is copied into a pixmap on the GPU and read back through GL (GLX_EXT_texture_from_pixmap, ~30 ms).
 * GL start-up costs ~0.3 s, so one resident process keeps the context; `regionshot` only pokes it.
 */
#define _GNU_SOURCE
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/glx.h>
#include <X11/Xatom.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>
#include <X11/extensions/Xcomposite.h>
#include <X11/extensions/Xrandr.h>
#include <X11/keysym.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <time.h>

#include "shared.h"

typedef struct { int x, y, w, h; } Rect;
typedef struct Transfer { /* one INCR clipboard transfer in progress */
    Window win; Atom prop; Buf data; size_t off; struct Transfer *next;
} Transfer;

static Display *dpy;
static Window root, owner; /* owner: 1x1 window that holds the GL context and the clipboard */
static GLXFBConfig fbconfig, fbconfig32; /* for pixmaps of the screen's depth, and of windows with an alpha channel */
static PFNGLXBINDTEXIMAGEEXTPROC bind_tex;
static PFNGLXRELEASETEXIMAGEEXTPROC release_tex;
static PFNGLBINDFRAMEBUFFERPROC bind_fb;
static PFNGLFRAMEBUFFERRENDERBUFFERPROC attach_rb;
static PFNGLCHECKFRAMEBUFFERSTATUSPROC check_fb;
static PFNGLGENRENDERBUFFERSPROC gen_rb;
static PFNGLBINDRENDERBUFFERPROC bind_rb;
static PFNGLRENDERBUFFERSTORAGEPROC size_rb;
static PFNGLDELETERENDERBUFFERSPROC del_rb;
static Atom A_CLIPBOARD, A_TARGETS, A_TIMESTAMP, A_PNG, A_INCR;
static Buf clip;
static Time clip_time;
static Transfer *transfers;
static int dpi, edit = 1; /* edit: open each capture in the editor */

static double now_ms(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

/* A clipboard client may close its window mid-paste; that must not end the process. */
static int window_reads, window_gone; /* while other programs' windows are read, one that closes is no reason to end */
static int on_xerror(Display *d, XErrorEvent *e) {
    if (window_reads) { window_gone = 1; return 0; }
    char m[128]; XGetErrorText(d, e->error_code, m, sizeof m);
    fprintf(stderr, "regionshot: X error: %s (request %d.%d)\n", m, e->request_code, e->minor_code);
    if (e->error_code == BadWindow) return 0;
    exit(1);
}

static int save_png(Buf b, char *path, size_t cap) {
    const char *dir = getenv("REGIONSHOT_DIR");
    char base[3072], stamp[32];
    if (dir) snprintf(base, sizeof base, "%s", dir);
    else snprintf(base, sizeof base, "%s/Pictures", getenv("HOME"));
    time_t t = time(NULL);
    strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", localtime(&t));
    int fd = -1;
    for (int i = 1; fd < 0; i++) { /* several captures within one second get -2, -3, ... */
        if (i == 1) snprintf(path, cap, "%s/%s.png", base, stamp);
        else snprintf(path, cap, "%s/%s-%d.png", base, stamp, i);
        fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd < 0 && errno != EEXIST) { perror(path); return 0; } /* the clipboard still has the image */
    }
    for (size_t off = 0; off < b.n;) {
        ssize_t k = write(fd, b.p + off, b.n - off);
        if (k < 0) { perror(path); close(fd); return 0; }
        off += k;
    }
    close(fd);
    return 1;
}

/* The editor is its own program beside this one; a running one takes the file over (GApplication).
 * "--tray" for a path starts it with only its tray icon. */
static void open_editor(char *path, Time when) {
    char exe[4096], id[64];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 20);
    if (n < 0) return perror("/proc/self/exe");
    exe[n] = 0; /* only its folder: once a new version is installed over a running one, the name ends in " (deleted)" */
    strcpy(strrchr(exe, '/'), "/regionshot-edit");
    snprintf(id, sizeof id, "regionshot_TIME%lu", when); /* lets the window manager give it the focus */
    if (when != CurrentTime) setenv("DESKTOP_STARTUP_ID", id, 1);
    sigset_t chld; sigemptyset(&chld); sigaddset(&chld, SIGCHLD);
    posix_spawnattr_t at; posix_spawnattr_init(&at);
    posix_spawnattr_setsigdefault(&at, &chld); posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGDEF);
    char *argv[] = {exe, path, NULL}; pid_t pid;
    int e = posix_spawn(&pid, exe, NULL, &at, argv, environ);
    if (e) fprintf(stderr, "regionshot: %s: %s\n", exe, strerror(e));
    posix_spawnattr_destroy(&at);
}

/* ---- clipboard ---- */

static void drop_transfers(Window w, Atom prop) { /* prop None: every transfer of that window */
    for (Transfer **t = &transfers; *t;) {
        if ((*t)->win == w && (prop == None || (*t)->prop == prop)) {
            Transfer *dead = *t; *t = dead->next; free(dead->data.p); free(dead);
        } else t = &(*t)->next;
    }
}

static size_t max_property(void) {
    long n = XExtendedMaxRequestSize(dpy); if (!n) n = XMaxRequestSize(dpy);
    size_t b = (size_t)n * 4 - 256;
    return b > (1 << 20) ? (1 << 20) : b;
}

static void on_selection_request(XSelectionRequestEvent *r) {
    Atom prop = r->property ? r->property : r->target;
    XSelectionEvent ev = {.type = SelectionNotify, .requestor = r->requestor, .selection = r->selection,
                          .target = r->target, .property = prop, .time = r->time};
    if (!clip.p) ev.property = None;
    else if (r->target == A_TARGETS) {
        Atom t[] = {A_TARGETS, A_TIMESTAMP, A_PNG};
        XChangeProperty(dpy, r->requestor, prop, XA_ATOM, 32, PropModeReplace, (uint8_t *)t, 3);
    } else if (r->target == A_TIMESTAMP) {
        long t = clip_time;
        XChangeProperty(dpy, r->requestor, prop, XA_INTEGER, 32, PropModeReplace, (uint8_t *)&t, 1);
    } else if (r->target == A_PNG && clip.n <= max_property()) {
        XChangeProperty(dpy, r->requestor, prop, A_PNG, 8, PropModeReplace, clip.p, clip.n);
    } else if (r->target == A_PNG) {
        long n = clip.n;
        drop_transfers(r->requestor, prop);
        Transfer *t = xmalloc(sizeof *t);
        *t = (Transfer){.win = r->requestor, .prop = prop, .data = {xmalloc(clip.n), clip.n}, .next = transfers};
        memcpy(t->data.p, clip.p, clip.n);
        transfers = t;
        XSelectInput(dpy, r->requestor, PropertyChangeMask | StructureNotifyMask);
        XChangeProperty(dpy, r->requestor, prop, A_INCR, 32, PropModeReplace, (uint8_t *)&n, 1);
    } else ev.property = None;
    XSendEvent(dpy, r->requestor, False, 0, (XEvent *)&ev);
}

static void on_property_delete(XPropertyEvent *e) { /* the reader took a chunk: send the next, empty = end */
    for (Transfer *t = transfers; t; t = t->next) {
        if (t->win != e->window || t->prop != e->atom) continue;
        size_t k = t->data.n - t->off, m = max_property();
        if (k > m) k = m;
        XChangeProperty(dpy, t->win, t->prop, A_PNG, 8, PropModeReplace, t->data.p + t->off, k);
        t->off += k;
        if (!k) drop_transfers(t->win, t->prop);
        return;
    }
}

static void on_event(XEvent *e) {
    if (e->type == SelectionRequest) on_selection_request(&e->xselectionrequest);
    else if (e->type == PropertyNotify && e->xproperty.state == PropertyDelete) on_property_delete(&e->xproperty);
    else if (e->type == DestroyNotify) drop_transfers(e->xdestroywindow.window, None);
    else if (e->type == SelectionClear) { free(clip.p); clip = (Buf){0}; }
}

/* ---- screen ---- */

static void init_gl(void) {
    int scr = DefaultScreen(dpy), n;
    if (!strstr(glXQueryExtensionsString(dpy, scr), "GLX_EXT_texture_from_pixmap"))
        die("the X server's GL has no GLX_EXT_texture_from_pixmap");
    int want[] = {GLX_BIND_TO_TEXTURE_RGB_EXT, True, GLX_DRAWABLE_TYPE, GLX_PIXMAP_BIT | GLX_WINDOW_BIT,
                  GLX_BIND_TO_TEXTURE_TARGETS_EXT, GLX_TEXTURE_2D_BIT_EXT, GLX_X_RENDERABLE, True, None};
    GLXFBConfig *c = glXChooseFBConfig(dpy, scr, want, &n);
    XVisualInfo *vi = NULL;
    for (int i = 0; i < n && !vi; i++) {
        vi = glXGetVisualFromFBConfig(dpy, c[i]);
        if (vi && vi->depth != DefaultDepth(dpy, scr)) { XFree(vi); vi = NULL; }
        fbconfig = c[i];
    }
    if (!vi) die("no GL config matches the screen depth");
    int want32[] = {GLX_BIND_TO_TEXTURE_RGBA_EXT, True, GLX_DRAWABLE_TYPE, GLX_PIXMAP_BIT,
                    GLX_BIND_TO_TEXTURE_TARGETS_EXT, GLX_TEXTURE_2D_BIT_EXT, GLX_X_RENDERABLE, True, None};
    int n32;
    GLXFBConfig *c32 = glXChooseFBConfig(dpy, scr, want32, &n32);
    for (int i = 0; i < n32 && !fbconfig32; i++) {
        XVisualInfo *v = glXGetVisualFromFBConfig(dpy, c32[i]);
        if (v && v->depth == 32) fbconfig32 = c32[i];
        if (v) XFree(v);
    }
    if (c32) XFree(c32);
    XSetWindowAttributes a = {.colormap = XCreateColormap(dpy, root, vi->visual, AllocNone)};
    owner = XCreateWindow(dpy, root, -1, -1, 1, 1, 0, vi->depth, InputOutput, vi->visual, CWColormap | CWBorderPixel, &a);
    GLXContext cx = glXCreateNewContext(dpy, fbconfig, GLX_RGBA_TYPE, NULL, True);
    if (!cx || !glXMakeCurrent(dpy, owner, cx)) die("no GL context");
#define GET(var, name) var = (__typeof__(var))glXGetProcAddress((const GLubyte *)name)
    GET(bind_tex, "glXBindTexImageEXT"); GET(release_tex, "glXReleaseTexImageEXT");
    GET(bind_fb, "glBindFramebuffer"); GET(attach_rb, "glFramebufferRenderbuffer");
    GET(check_fb, "glCheckFramebufferStatus"); GET(gen_rb, "glGenRenderbuffers");
    GET(bind_rb, "glBindRenderbuffer"); GET(size_rb, "glRenderbufferStorage"); GET(del_rb, "glDeleteRenderbuffers");
    PFNGLGENFRAMEBUFFERSPROC GET(gen_fb, "glGenFramebuffers");
    GLuint fb;
    gen_fb(1, &fb);
    bind_fb(GL_FRAMEBUFFER, fb);
    glEnable(GL_TEXTURE_2D);
    XFree(vi); XFree(c);
}

/* Drawn into a renderbuffer first: glGetTexImage straight from the bound pixmap takes 150 ms, this ~10 ms. */
static uint32_t *read_pixmap(Pixmap p, int w, int h, int depth) {
    int attr[] = {GLX_TEXTURE_TARGET_EXT, GLX_TEXTURE_2D_EXT, GLX_TEXTURE_FORMAT_EXT,
                  depth == 32 ? GLX_TEXTURE_FORMAT_RGBA_EXT : GLX_TEXTURE_FORMAT_RGB_EXT, None};
    uint32_t *px = xmalloc((size_t)w * h * 4);
    GLuint tex, rb;
    XSync(dpy, False);
    GLXPixmap gp = glXCreatePixmap(dpy, depth == 32 ? fbconfig32 : fbconfig, p, attr);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    bind_tex(dpy, gp, GLX_FRONT_LEFT_EXT, NULL);
    gen_rb(1, &rb);
    bind_rb(GL_RENDERBUFFER, rb);
    size_rb(GL_RENDERBUFFER, GL_RGBA8, w, h);
    attach_rb(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    if (check_fb(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) die("GL framebuffer incomplete");
    glViewport(0, 0, w, h);
    glBegin(GL_QUADS);
    glTexCoord2i(0, 0); glVertex2i(-1, -1); glTexCoord2i(1, 0); glVertex2i(1, -1);
    glTexCoord2i(1, 1); glVertex2i(1, 1);   glTexCoord2i(0, 1); glVertex2i(-1, 1);
    glEnd();
    glReadPixels(0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, px);
    GLenum err = glGetError();
    release_tex(dpy, gp, GLX_FRONT_LEFT_EXT);
    glDeleteTextures(1, &tex);
    del_rb(1, &rb);
    glXDestroyPixmap(dpy, gp);
    glFlush();
    if (err) die("GL readback failed");
    return px;
}

static Pixmap freeze(int w, int h) {
    Pixmap p = XCreatePixmap(dpy, root, w, h, DefaultDepth(dpy, DefaultScreen(dpy)));
    XGCValues v = {.subwindow_mode = IncludeInferiors};
    GC gc = XCreateGC(dpy, root, GCSubwindowMode, &v);
    XCopyArea(dpy, root, p, gc, 0, 0, w, h, 0, 0);
    XFreeGC(dpy, gc);
    return p;
}

static Rect span(int x0, int y0, int x1, int y1) { /* both corner pixels included */
    return (Rect){x0 < x1 ? x0 : x1, y0 < y1 ? y0 : y1, abs(x1 - x0) + 1, abs(y1 - y0) + 1};
}

/* ---- what can be picked: windows and monitors ---- */

enum Mode { AREA = 'c', WINDOW = 'w', SCREEN = 's', ALL = 'f' }; /* the letters are the resident's commands */
static const char MODES[] = {AREA, WINDOW, SCREEN, ALL};

typedef struct {
    Rect r; Window win, top; int covered; /* top: the window's child of the root, frame included */
    Pixmap frozen; int w, h, depth, at_x, at_y; /* its own content when window mode began; r starts at at_x, at_y in it */
    uint32_t *px; Pixmap pic; /* the same as pixels and as a picture for the screen, r.w x r.h */
    uint32_t *thumb; int tw, th, loaded;
} Target;
typedef struct { Target *t; int n; } Targets;

static int meet(Rect a, Rect b) { return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h; }
static int inside(Rect r, int x, int y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

static long *prop(Window w, const char *name, unsigned long *n) { /* a list of 32-bit values, or NULL; XFree it */
    Atom type; int fmt; unsigned long left; unsigned char *v = NULL;
    *n = 0;
    if (XGetWindowProperty(dpy, w, XInternAtom(dpy, name, False), 0, 1 << 20, False, AnyPropertyType, &type, &fmt, n, &left, &v)) return NULL;
    if (v && (fmt != 32 || !*n)) { XFree(v); v = NULL; *n = 0; }
    return (long *)v;
}
static int has_atom(Window w, const char *name, const char *atom) {
    unsigned long n; long *v = prop(w, name, &n), a = XInternAtom(dpy, atom, False); int yes = 0;
    for (unsigned long i = 0; i < n; i++) yes |= v[i] == a;
    if (v) XFree(v);
    return yes;
}

static Targets list_windows(int W, int H) { /* those on this workspace, topmost first */
    unsigned long n, k; long *ids = prop(root, "_NET_CLIENT_LIST_STACKING", &n), *v, here = -1;
    Targets ts = {xmalloc((n + 1) * sizeof(Target)), 0};
    if ((v = prop(root, "_NET_CURRENT_DESKTOP", &k))) { here = v[0]; XFree(v); }
    for (long i = (long)n - 1; i >= 0; i--) {
        Window w = ids[i], child, r, parent, *kids; unsigned kn; XWindowAttributes a;
        int off = has_atom(w, "_NET_WM_WINDOW_TYPE", "_NET_WM_WINDOW_TYPE_DESKTOP") || has_atom(w, "_NET_WM_STATE", "_NET_WM_STATE_HIDDEN");
        if ((v = prop(w, "_NET_WM_DESKTOP", &k))) { off |= here >= 0 && v[0] != here && (v[0] & 0xffffffff) != 0xffffffff; XFree(v); }
        if (off || !XGetWindowAttributes(dpy, w, &a) || a.map_state != IsViewable) continue;
        Target t = {.r = {0, 0, a.width, a.height}, .win = w, .top = w};
        XTranslateCoordinates(dpy, w, root, 0, 0, &t.r.x, &t.r.y, &child);
        /* left, right, top, bottom: a shadow the window draws itself, or a frame drawn around it */
        int sign = 1;
        if (!(v = prop(w, "_GTK_FRAME_EXTENTS", &k))) { sign = -1; v = prop(w, "_NET_FRAME_EXTENTS", &k); }
        if (k == 4) t.r = (Rect){t.r.x + sign * v[0], t.r.y + sign * v[2], t.r.w - sign * (v[0] + v[1]), t.r.h - sign * (v[2] + v[3])};
        if (v) XFree(v);
        while (XQueryTree(dpy, t.top, &r, &parent, &kids, &kn)) {
            if (kids) XFree(kids);
            if (!parent || parent == r) break;
            t.top = parent;
        }
        t.covered = t.r.x < 0 || t.r.y < 0 || t.r.x + t.r.w > W || t.r.y + t.r.h > H;
        for (int j = 0; j < ts.n; j++) t.covered |= meet(t.r, ts.t[j].r);
        if (t.r.w > 0 && t.r.h > 0) ts.t[ts.n++] = t;
    }
    if (ids) XFree(ids);
    return ts;
}

static Targets list_monitors(void) {
    int n; XRRMonitorInfo *m = XRRGetMonitors(dpy, root, True, &n);
    Targets ts = {xmalloc((n + 1) * sizeof(Target)), 0};
    for (int i = 0; i < n; i++) ts.t[ts.n++] = (Target){.r = {m[i].x, m[i].y, m[i].width, m[i].height}};
    if (m) XRRFreeMonitors(m);
    return ts;
}

static Target *target_at(Targets ts, int x, int y) {
    for (int i = 0; i < ts.n; i++) if (inside(ts.t[i].r, x, y)) return &ts.t[i];
    return NULL;
}

/* A window under others, or partly off the screen, has its whole content only in the compositor's pixmap. Copy that: the
 * driver does not let a second program bind the very pixmap the compositor has bound (BadAlloc on NVIDIA). */
static void freeze_window(Target *t) {
    XWindowAttributes a;
    if (!t->covered || t->frozen || t->loaded || XGetSelectionOwner(dpy, XInternAtom(dpy, "_NET_WM_CM_S0", False)) == None) return; /* no compositor */
    XSync(dpy, False); window_reads = 1; window_gone = 0;
    if (XGetWindowAttributes(dpy, t->top, &a) && a.map_state == IsViewable && (a.depth != 32 || fbconfig32)) {
        t->at_x = t->r.x - a.x; t->at_y = t->r.y - a.y; t->w = a.width; t->h = a.height; t->depth = a.depth;
        if (t->at_x >= 0 && t->at_y >= 0 && t->at_x + t->r.w <= a.width && t->at_y + t->r.h <= a.height) {
            Pixmap p = XCompositeNameWindowPixmap(dpy, t->top);
            t->frozen = XCreatePixmap(dpy, root, a.width, a.height, a.depth);
            GC gc = XCreateGC(dpy, t->frozen, 0, NULL);
            XCopyArea(dpy, p, t->frozen, gc, 0, 0, a.width, a.height, 0, 0);
            XFreeGC(dpy, gc); XFreePixmap(dpy, p);
        }
    }
    XSync(dpy, False); window_reads = 0;
    if (window_gone && t->frozen) { XFreePixmap(dpy, t->frozen); t->frozen = None; }
}

static XImage *as_image(uint32_t *px, int w, int h) {
    int scr = DefaultScreen(dpy);
    return XCreateImage(dpy, DefaultVisual(dpy, scr), DefaultDepth(dpy, scr), ZPixmap, 0, (char *)px, w, h, 32, 0);
}

static uint32_t *shrink(const uint32_t *px, int stride, int w, int h, int tw, int th) { /* each pixel the mean of those it covers */
    uint32_t *o = xmalloc((size_t)tw * th * 4);
    for (int j = 0; j < th; j++)
        for (int i = 0; i < tw; i++) {
            int x0 = (long)i * w / tw, x1 = (long)(i + 1) * w / tw, y0 = (long)j * h / th, y1 = (long)(j + 1) * h / th;
            unsigned long c[4] = {0}, n = 0;
            if (x1 <= x0) x1 = x0 + 1;
            if (y1 <= y0) y1 = y0 + 1;
            for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++, n++) {
                uint32_t p = px[(size_t)y * stride + x];
                for (int k = 0; k < 4; k++) c[k] += p >> 8 * k & 255;
            }
            o[(size_t)j * tw + i] = c[0] / n | c[1] / n << 8 | c[2] / n << 16 | (uint32_t)(c[3] / n) << 24;
        }
    return o;
}

/* The pixels, the picture and the thumbnail (at most tw x th, with the program's icon) of one window. */
static void load_window(Target *t, const uint32_t *screen, int W, int H, int tw, int th, int icon) {
    t->loaded = 1;
    int rw = t->r.w, rh = t->r.h;
    if (t->frozen) {
        uint32_t *own = read_pixmap(t->frozen, t->w, t->h, t->depth);
        XFreePixmap(dpy, t->frozen); t->frozen = None;
        t->px = xmalloc((size_t)rw * rh * 4);
        for (int y = 0; y < rh; y++) {
            uint32_t *o = t->px + (size_t)y * rw, *in = own + (size_t)(y + t->at_y) * t->w + t->at_x;
            int sy = t->r.y + y;
            for (int x = 0; x < rw; x++) { /* premultiplied: rounded corners and see-through parts show the screen behind */
                uint32_t c = in[x], a = t->depth == 32 ? c >> 24 : 255; int sx = t->r.x + x;
                if (a < 255) {
                    uint32_t b = sx >= 0 && sy >= 0 && sx < W && sy < H ? screen[(size_t)sy * W + sx] : 0, v = 0;
                    for (int s = 0; s < 24; s += 8) { uint32_t m = (c >> s & 255) + ((b >> s & 255) * (255 - a) + 127) / 255; v |= (m > 255 ? 255 : m) << s; }
                    c = v;
                }
                o[x] = c | 0xff000000;
            }
        }
        free(own);
        t->pic = XCreatePixmap(dpy, root, rw, rh, DefaultDepth(dpy, DefaultScreen(dpy)));
        GC gc = XCreateGC(dpy, t->pic, 0, NULL);
        XImage *im = as_image(t->px, rw, rh);
        XPutImage(dpy, t->pic, gc, im, 0, 0, 0, 0, rw, rh);
        im->data = NULL; XDestroyImage(im); XFreeGC(dpy, gc);
    }
    /* without content of its own: the part of it on the screen */
    int x = t->px || t->r.x > 0 ? 0 : -t->r.x, y = t->px || t->r.y > 0 ? 0 : -t->r.y;
    int w = t->px ? rw : (t->r.x + rw > W ? W - t->r.x : rw) - x, h = t->px ? rh : (t->r.y + rh > H ? H - t->r.y : rh) - y;
    if (w <= 0 || h <= 0) return;
    double f = fmin(fmin((double)tw / w, (double)th / h), 1);
    t->tw = fmax(w * f, 1); t->th = fmax(h * f, 1);
    t->thumb = shrink(t->px ? t->px : screen + (size_t)(t->r.y + y) * W + t->r.x + x, t->px ? rw : W, w, h, t->tw, t->th);
    XSync(dpy, False); window_reads = 1; /* the icon: the smallest that is large enough, else the largest */
    unsigned long n, best = 0; long *v = prop(t->win, "_NET_WM_ICON", &n), size = 0;
    for (unsigned long i = 0; i + 2 < n;) {
        long iw = v[i], ih = v[i + 1];
        if (iw < 1 || ih < 1 || iw > 2048 || ih > 2048 || i + 2 + iw * ih > n) break;
        if (iw == ih && (size < icon ? iw > size : iw >= icon && iw < size)) { size = iw; best = i + 2; }
        i += 2 + iw * ih;
    }
    if (size && t->tw > icon + 8 && t->th > icon + 8) {
        uint32_t *in = xmalloc((size_t)size * size * 4);
        for (long i = 0; i < size * size; i++) { /* premultiply, so that shrinking does not bleed */
            uint32_t c = v[best + i], a = c >> 24, o = a << 24;
            for (int s = 0; s < 24; s += 8) o |= (c >> s & 255) * a / 255 << s;
            in[i] = o;
        }
        uint32_t *ic = shrink(in, size, size, size, icon, icon);
        for (int j = 0; j < icon; j++) for (int i = 0; i < icon; i++) {
            uint32_t *o = t->thumb + (size_t)(t->th - icon - 4 + j) * t->tw + (t->tw - icon) / 2 + i, c = ic[j * icon + i], b = *o, r = 0;
            for (int s = 0; s < 24; s += 8) { uint32_t m = (c >> s & 255) + (b >> s & 255) * (255 - (c >> 24)) / 255; r |= (m > 255 ? 255 : m) << s; }
            *o = r;
        }
        free(ic); free(in);
    }
    if (v) XFree(v);
    XSync(dpy, False); window_reads = 0;
}

static void free_targets(Targets ts) {
    for (int i = 0; i < ts.n; i++) {
        if (ts.t[i].frozen) XFreePixmap(dpy, ts.t[i].frozen);
        if (ts.t[i].pic) XFreePixmap(dpy, ts.t[i].pic);
        free(ts.t[i].px); free(ts.t[i].thumb);
    }
    free(ts.t);
}

/* ---- the bar to pick the mode: four icons, drawn by distance functions so that it needs no toolkit ---- */

enum { BTN = 44, BAR_PAD = 6, BAR_W = 4 * BTN + 2 * BAR_PAD, BAR_H = BTN + 2 * BAR_PAD }; /* at 96 dpi */

static double rrect(double x, double y, double hw, double hh, double r) { /* signed distance to a rounded box around 0 */
    double qx = fabs(x) - hw + r, qy = fabs(y) - hh + r;
    return hypot(fmax(qx, 0), fmax(qy, 0)) + fmin(fmax(qx, qy), 0) - r;
}
static double line(double d) { return fabs(d) - 0.75; } /* the outline of a shape, 1.5 wide */
static double icon(int mode, double x, double y) {
    switch (mode) {
    case AREA: { double d = line(rrect(x, y, 9, 7, 2)); return fabs(x) < 3.2 || fabs(y) < 1.8 ? fmax(d, fmin(3.2 - fabs(x), 1.8 - fabs(y)) > 0 ? 1 : 0.6) : d; }
    case WINDOW: return fmin(line(rrect(x, y, 9, 7, 2)), rrect(x, y + 4, 9, 0.75, 0));
    case SCREEN: return fmin(line(rrect(x, y + 1.5, 9, 6, 1.5)), rrect(x, y - 7.5, 4, 0.75, 0.75));
    default: return fmin(fmin(line(rrect(x + 5.6, y + 1.5, 4.6, 5, 1.2)), line(rrect(x - 5.6, y + 1.5, 4.6, 5, 1.2))), rrect(x, y - 7.5, 6, 0.75, 0.75));
    }
}
static uint32_t mix(uint32_t a, uint32_t b, double t) { /* t of b over a */
    uint32_t o = 0;
    t = fmin(fmax(t, 0), 1);
    for (int s = 0; s < 24; s += 8) o |= (uint32_t)((a >> s & 255) * (1 - t) + (b >> s & 255) * t + 0.5) << s;
    return o;
}

typedef struct { const uint32_t *px; int W; Rect lit; const Target *t; } Behind; /* what is on the overlay under the bars */
static uint32_t behind(const Behind *b, int x, int y) {
    if (inside(b->lit, x, y)) return (b->t && b->t->px ? b->t->px[(size_t)(y - b->t->r.y) * b->t->r.w + x - b->t->r.x] : b->px[(size_t)y * b->W + x]) & 0xffffff;
    return (x + y) & 1 ? b->px[(size_t)y * b->W + x] & 0xffffff : 0; /* the dimming checkerboard */
}
static uint32_t panel(uint32_t c, double d, double k) { /* the bars' own surface; d: distance to its edge */
    return mix(mix(c, 0x55555a, 0.5 - d * k), 0x2c2c2f, 0.5 - (d + 1) * k);
}
static void put(Drawable to, GC gc, uint32_t *px, Rect r) {
    XImage *im = as_image(px, r.w, r.h);
    XPutImage(dpy, to, gc, im, 0, 0, r.x, r.y, r.w, r.h);
    XDestroyImage(im); /* and px */
}

static void draw_bar(Drawable to, GC gc, const Behind *under, Rect bar, int mode, int hover) {
    double k = dpi / 96.0;
    uint32_t *o = xmalloc((size_t)bar.w * bar.h * 4);
    for (int j = 0; j < bar.h; j++)
        for (int i = 0; i < bar.w; i++) {
            double x = (i + 0.5) / k, y = (j + 0.5) / k - BAR_H / 2.0;
            uint32_t c = panel(behind(under, bar.x + i, bar.y + j), rrect(x - BAR_W / 2.0, y, BAR_W / 2.0, BAR_H / 2.0, 16), k);
            int b = floor((x - BAR_PAD) / BTN);
            if (b >= 0 && b < 4) {
                double bx = x - BAR_PAD - (b + 0.5) * BTN; int on = MODES[b] == mode;
                if (on || b == hover) c = mix(c, on ? 0x0a84ff : 0x48484c, 0.5 - rrect(bx, y, BTN / 2.0 - 2, BTN / 2.0 - 2, 10) * k);
                c = mix(c, on ? 0xffffff : 0xd0d0d4, 0.5 - icon(MODES[b], bx, y) * k);
            }
            o[(size_t)j * bar.w + i] = c;
        }
    put(to, gc, o, bar);
}

/* ---- the strip above the bar in window mode: every window, also those nothing can be seen of ---- */

enum { CELL_W = 168, CELL_H = 105, CELL_GAP = 10, STRIP_PAD = 12, ICON = 28 }; /* at 96 dpi */

static int cell_width(int n, int room) { /* of n windows, in pixels */
    double k = dpi / 96.0; int w = (room - 2 * STRIP_PAD * k + CELL_GAP * k) / n - CELL_GAP * k;
    return fmin(CELL_W * k, w);
}
static int cell_at(Rect strip, int n, int x, int y) { /* a gap belongs to its left neighbour */
    double k = dpi / 96.0;
    return n && inside(strip, x, y) ? (int)fmin(fmax((x - strip.x - STRIP_PAD * k) * n / (strip.w - 2 * STRIP_PAD * k + CELL_GAP * k), 0), n - 1) : -1;
}
static void draw_strip(Drawable to, GC gc, const Behind *under, Rect r, Targets ts, const Target *hot) {
    double k = dpi / 96.0; int cw = cell_width(ts.n, r.w), ch = CELL_H * k;
    uint32_t *o = xmalloc((size_t)r.w * r.h * 4);
    for (int j = 0; j < r.h; j++)
        for (int i = 0; i < r.w; i++)
            o[(size_t)j * r.w + i] = panel(behind(under, r.x + i, r.y + j), rrect((i + 0.5 - r.w / 2.0) / k, (j + 0.5 - r.h / 2.0) / k, r.w / 2.0 / k, r.h / 2.0 / k, 16), k);
    for (int n = 0; n < ts.n; n++) {
        const Target *t = &ts.t[n]; if (!t->thumb) continue;
        double cx = STRIP_PAD * k + n * (cw + CELL_GAP * k) + cw / 2.0, cy = STRIP_PAD * k + ch / 2.0;
        int x0 = cx - t->tw / 2.0, y0 = cy - t->th / 2.0, m = 4 * k;
        for (int j = -m; j < t->th + m; j++)
            for (int i = -m; i < t->tw + m; i++) {
                if (x0 + i < 0 || y0 + j < 0 || x0 + i >= r.w || y0 + j >= r.h) continue;
                uint32_t *p = &o[(size_t)(y0 + j) * r.w + x0 + i];
                double d = rrect((i + 0.5 - t->tw / 2.0) / k, (j + 0.5 - t->th / 2.0) / k, t->tw / 2.0 / k, t->th / 2.0 / k, 4);
                if (t == hot) *p = mix(*p, 0x0a84ff, 0.5 - (d - 3) * k);
                if (i >= 0 && j >= 0 && i < t->tw && j < t->th) *p = mix(*p, t->thumb[(size_t)j * t->tw + i] & 0xffffff, 0.5 - d * k);
            }
    }
    put(to, gc, o, r);
}

/* ---- capture ---- */

static void capture(int mode) {
    enum { EDGE = 2 };
    double t0 = now_ms(), t_shown = 0, t_read;
    int scr = DefaultScreen(dpy), depth = DefaultDepth(dpy, scr), dummy; unsigned W, H, u; Window dw;
    XGetGeometry(dpy, root, &dw, &dummy, &dummy, &W, &H, &u, &u); /* monitors may have changed */
    Rect full = {0, 0, W, H}, sel = full;
    uint32_t *own = NULL; /* the picked window's own pixels, sel.w wide */
    Time when = CurrentTime;
    int done = 0;
    double t1 = t0;

    Pixmap bright = freeze(W, H);
    uint32_t *px;
    if (mode == ALL) { px = read_pixmap(bright, W, H, depth); t_read = now_ms() - t0; done = 1; }
    else {
        Pixmap dim = XCreatePixmap(dpy, root, W, H, depth), back = XCreatePixmap(dpy, root, W, H, depth);
        GC gc = XCreateGC(dpy, bright, 0, NULL);
        XSetGraphicsExposures(dpy, gc, False);
        XSetForeground(dpy, gc, 0x0a84ff);
        XCopyArea(dpy, bright, dim, gc, 0, 0, W, H, 0, 0);
        /* Dim with a black checkerboard: core X only, and even at 4K / 200 % where single pixels are not seen. */
        static const char checker[] = {1, 2};
        Pixmap st = XCreateBitmapFromData(dpy, root, checker, 2, 2);
        XGCValues sv = {.foreground = 0, .fill_style = FillStippled, .stipple = st};
        GC shade = XCreateGC(dpy, dim, GCForeground | GCFillStyle | GCStipple, &sv);
        XFillRectangle(dpy, dim, shade, 0, 0, W, H);
        XFreeGC(dpy, shade); XFreePixmap(dpy, st);
        XCopyArea(dpy, dim, back, gc, 0, 0, W, H, 0, 0);

        Cursor cross = XCreateFontCursor(dpy, XC_crosshair);
        XSetWindowAttributes a = {.override_redirect = True, .background_pixmap = dim, .cursor = cross,
                                  .event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask | PointerMotionMask | KeyPressMask};
        Window win = XCreateWindow(dpy, root, 0, 0, W, H, 0, depth, InputOutput, DefaultVisual(dpy, scr),
                                   CWOverrideRedirect | CWBackPixmap | CWCursor | CWEventMask, &a);
        XStoreName(dpy, win, "regionshot");
        XMapRaised(dpy, win);
        XFlush(dpy);

        px = read_pixmap(bright, W, H, depth); /* done long before anything is picked */
        t_read = now_ms() - t0;

        Targets windows = list_windows(W, H), monitors = list_monitors();
        int mx, my;
        XQueryPointer(dpy, root, &dw, &dw, &mx, &my, &dummy, &dummy, &u);
        /* the bar: at the foot of the monitor with the mouse */
        double k = dpi / 96.0;
        const Target *mon = target_at(monitors, mx, my);
        Rect m = mon ? mon->r : full, bar = {0, 0, BAR_W * k, BAR_H * k};
        bar.x = m.x + (m.w - bar.w) / 2; bar.y = m.y + m.h - bar.h - 48 * k;
        int has_bar = bar.x >= 0 && bar.y >= 0 && bar.w <= m.w;
        int room = m.w - 48 * k, cw = windows.n ? cell_width(windows.n, room) : 0, load = -1; /* load: the next window to read; -1: not in window mode yet */
        Rect strip = {0, 0, windows.n * (cw + CELL_GAP * k) - CELL_GAP * k + 2 * STRIP_PAD * k, (CELL_H + 2 * STRIP_PAD) * k};
        strip.x = m.x + (m.w - strip.w) / 2; strip.y = bar.y - strip.h - 12 * k;
        int has_strip = has_bar && windows.n && cw >= 40 * k && strip.y >= m.y, strip_shown = 0;

        int pointer = 0, keyboard = 0, dragging = 0, x0 = 0, y0 = 0, dirty = 1, on_bar = -1, pressed_bar = -1;
        const Target *shown = NULL; int shown_state = -1; /* what the last drawing was of */
        Rect lit = {0}, drawn = {0}; /* lit: what is shown undimmed; drawn: the same with its edge, as last drawn */
        while (!done) {
            /* The hotkey's own grab lasts until the key is let go, so ask until both grabs are ours. */
            if (!pointer) pointer = XGrabPointer(dpy, win, False, ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
                                                 GrabModeAsync, GrabModeAsync, None, cross, CurrentTime) == GrabSuccess;
            if (!keyboard) keyboard = XGrabKeyboard(dpy, win, False, GrabModeAsync, GrabModeAsync, CurrentTime) == GrabSuccess;
            if (!pointer && now_ms() - t0 > 3000) { fprintf(stderr, "regionshot: another program holds the mouse\n"); break; }
            if (mode == WINDOW && load < 0) { for (int i = 0; i < windows.n; i++) freeze_window(&windows.t[i]); load = 0; }
            if (!XPending(dpy) && !dirty && pointer && keyboard && load >= 0 && load < windows.n) { /* one at a time, between events */
                Target *t = &windows.t[load++];
                if (!t->loaded) load_window(t, px, W, H, cw, CELL_H * k, ICON * k);
                dirty = 1;
            }
            if (!XPending(dpy) && !dirty) {
                struct pollfd f = {ConnectionNumber(dpy), POLLIN, 0};
                poll(&f, 1, pointer && keyboard ? -1 : 10);
                if (!XPending(dpy)) continue;
            }
            while (!done && XPending(dpy)) {
                XEvent e; XNextEvent(dpy, &e);
                if (e.type == Expose && e.xexpose.window == win) { if (!t_shown) t_shown = now_ms() - t0; dirty = 1; drawn = full; }
                else if (e.type == KeyPress) {
                    KeySym key = XLookupKeysym(&e.xkey, 0);
                    if (key == XK_Escape) done = -1;
                    else if (key >= XK_1 && key <= XK_4 && !dragging) { mode = MODES[key - XK_1]; dirty = 1; }
                    when = e.xkey.time;
                } else if (e.type == MotionNotify) { mx = e.xmotion.x_root; my = e.xmotion.y_root; dirty = 1; }
                else if (e.type == ButtonPress && e.xbutton.button == Button3) done = -1;
                else if (e.type == ButtonPress && e.xbutton.button == Button1) {
                    mx = x0 = e.xbutton.x_root; my = y0 = e.xbutton.y_root;
                    pressed_bar = has_bar && inside(bar, mx, my) ? (int)fmin(fmax(((mx - bar.x) / k - BAR_PAD) / BTN, 0), 3) : -1;
                    dragging = pressed_bar < 0 && mode == AREA;
                    dirty = 1;
                } else if (e.type == ButtonRelease && e.xbutton.button == Button1) {
                    mx = e.xbutton.x_root; my = e.xbutton.y_root; when = e.xbutton.time; dirty = 1;
                    if (pressed_bar >= 0) mode = MODES[pressed_bar];
                    else if (dragging) {
                        sel = span(x0, y0, mx, my);
                        if (sel.w > 3 && sel.h > 3) done = 1;
                    }
                    if (pressed_bar < 0 && !done) { /* a click: the window or monitor; nothing there: keep waiting */
                        int c = mode == WINDOW && has_strip ? cell_at(strip, windows.n, mx, my) : -1;
                        Target *t = c >= 0 ? &windows.t[c] : target_at(mode == SCREEN ? monitors : windows, mx, my);
                        if (t) {
                            if (mode == AREA) freeze_window(t);
                            if (mode != SCREEN && !t->loaded) load_window(t, px, W, H, cw, CELL_H * k, ICON * k);
                            sel = t->r; own = t->px; t->px = NULL; done = 1;
                        }
                    }
                    dragging = 0; pressed_bar = -1;
                } else on_event(&e);
            }
            if (mode == ALL && !done) { sel = full; done = 1; }
            if (done || !dirty) continue;
            dirty = 0;
            on_bar = has_bar && !dragging && inside(bar, mx, my) ? (int)fmin(fmax(((mx - bar.x) / k - BAR_PAD) / BTN, 0), 3) : -1;
            int cell = mode == WINDOW && has_strip ? cell_at(strip, windows.n, mx, my) : -1;
            Target *t = dragging || on_bar >= 0 ? NULL : cell >= 0 ? &windows.t[cell] : target_at(mode == SCREEN ? monitors : windows, mx, my);
            int raised = mode == WINDOW && t && t->pic; /* shown whole, over those that cover it; not in area mode, where a drag takes what is on the screen */
            int state = (mode << 8 | (on_bar + 1) << 4 | dragging) + (load + 1) * 65536;
            if (!dragging && drawn.w != (int)W && t == shown && state == shown_state) continue; /* the mouse moved, nothing else did */
            shown = t; shown_state = state;
            lit = dragging ? span(x0, y0, mx, my) : t ? t->r : (Rect){0};
            Rect o = lit.w ? (Rect){lit.x - EDGE, lit.y - EDGE, lit.w + 2 * EDGE, lit.h + 2 * EDGE} : (Rect){0};
            if (t) { /* the edge inside: a monitor's or maximized window's own edge is the screen's */
                o = lit; lit = (Rect){lit.x + 2 * EDGE, lit.y + 2 * EDGE, lit.w - 4 * EDGE, lit.h - 4 * EDGE};
            }
            XCopyArea(dpy, dim, back, gc, drawn.x, drawn.y, drawn.w, drawn.h, drawn.x, drawn.y);
            if (has_bar) XCopyArea(dpy, dim, back, gc, bar.x, bar.y, bar.w, bar.h, bar.x, bar.y);
            if (strip_shown) XCopyArea(dpy, dim, back, gc, strip.x, strip.y, strip.w, strip.h, strip.x, strip.y);
            if (o.w) {
                XFillRectangle(dpy, back, gc, o.x, o.y, o.w, o.h);
                if (raised) XCopyArea(dpy, t->pic, back, gc, lit.x - t->r.x, lit.y - t->r.y, lit.w, lit.h, lit.x, lit.y);
                else XCopyArea(dpy, bright, back, gc, lit.x, lit.y, lit.w, lit.h, lit.x, lit.y);
            }
            Behind under = {px, W, lit, raised ? t : NULL}; int strip_was = strip_shown;
            strip_shown = has_strip && mode == WINDOW;
            if (strip_shown) draw_strip(back, gc, &under, strip, windows, t);
            if (has_bar && !dragging) draw_bar(back, gc, &under, bar, mode, on_bar);
            XCopyArea(dpy, back, win, gc, drawn.x, drawn.y, drawn.w, drawn.h, drawn.x, drawn.y);
            if (o.w) XCopyArea(dpy, back, win, gc, o.x, o.y, o.w, o.h, o.x, o.y);
            if (has_bar) XCopyArea(dpy, back, win, gc, bar.x, bar.y, bar.w, bar.h, bar.x, bar.y);
            if (strip_shown || strip_was) XCopyArea(dpy, back, win, gc, strip.x, strip.y, strip.w, strip.h, strip.x, strip.y);
            drawn = o;
            XFlush(dpy);
        }
        t1 = now_ms();
        XUngrabPointer(dpy, CurrentTime); XUngrabKeyboard(dpy, CurrentTime);
        XDestroyWindow(dpy, win); XFreeCursor(dpy, cross); XFreeGC(dpy, gc);
        XFreePixmap(dpy, dim); XFreePixmap(dpy, back);
        free_targets(windows); free_targets(monitors);
    }
    XFreePixmap(dpy, bright);
    XFlush(dpy);
    if (done == 1) {
        int bw = sel.w, at = 0;
        if (!own) { /* the frozen screen, within its bounds */
            int x = sel.x < 0 ? 0 : sel.x, y = sel.y < 0 ? 0 : sel.y;
            int r = sel.x + sel.w > (int)W ? (int)W : sel.x + sel.w, b = sel.y + sel.h > (int)H ? (int)H : sel.y + sel.h;
            sel = (Rect){x, y, r - x, b - y}; bw = W; at = y * (int)W + x;
        }
        free(clip.p);
        clip = encode_png((own ? own : px) + at, bw, sel.w, sel.h, dpi);
        free(own);
        clip_time = when;
        XSetSelectionOwner(dpy, A_CLIPBOARD, owner, when);
        XFlush(dpy);
        double t2 = now_ms();
        char path[4096];
        int saved = save_png(clip, path, sizeof path);
        fprintf(stderr, "%s %dx%d %zu bytes; from the key: overlay %.1f ms, screen read %.1f ms; from the release: "
                "clipboard %.1f ms, file %.1f ms\n", path, sel.w, sel.h, clip.n, t_shown, t_read, t2 - t1, now_ms() - t1);
        if (saved && edit) open_editor(path, when);
    }
    free(px);
}

/* ---- resident process and the command that pokes it ---- */

/* The editor hands its result over, so the clipboard outlives the editor's window. */
static void take_png(int c) {
    Buf b = {0}; size_t cap = 0; ssize_t k;
    do {
        if (b.n == cap && !(b.p = realloc(b.p, cap = cap ? cap * 2 : 1 << 20))) die("out of memory");
        k = read(c, b.p + b.n, cap - b.n);
        if (k > 0) b.n += k;
    } while (k > 0);
    if (k < 0 || b.n < 8 || memcmp(b.p, "\x89PNG", 4)) { free(b.p); return; }
    free(clip.p);
    clip = b; clip_time = CurrentTime;
    XSetSelectionOwner(dpy, A_CLIPBOARD, owner, CurrentTime);
    XSync(dpy, False);
}

static int resident(int mode) { /* mode: capture at once; 0: wait */
    struct sockaddr_un a; int len = sock_addr(&a), s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (bind(s, (struct sockaddr *)&a, len) || listen(s, 4)) die("already running");
    if (!(dpy = XOpenDisplay(NULL))) die("no X display");
    XSetErrorHandler(on_xerror);
    signal(SIGCHLD, SIG_IGN); signal(SIGPIPE, SIG_IGN);
    root = DefaultRootWindow(dpy);
    A_CLIPBOARD = XInternAtom(dpy, "CLIPBOARD", False); A_TARGETS = XInternAtom(dpy, "TARGETS", False);
    A_TIMESTAMP = XInternAtom(dpy, "TIMESTAMP", False); A_PNG = XInternAtom(dpy, "image/png", False);
    A_INCR = XInternAtom(dpy, "INCR", False);
    dpi = screen_dpi(dpy);
    init_gl();
    if (edit) open_editor("--tray", CurrentTime);
    if (mode) capture(mode);
    else { /* the first readback is slower than the rest: spend it now */
        int scr = DefaultScreen(dpy), W = DisplayWidth(dpy, scr), H = DisplayHeight(dpy, scr);
        Pixmap p = freeze(W, H);
        free(read_pixmap(p, W, H, DefaultDepth(dpy, scr)));
        XFreePixmap(dpy, p);
    }
    for (;;) {
        while (XPending(dpy)) { XEvent e; XNextEvent(dpy, &e); on_event(&e); }
        struct pollfd f[2] = {{ConnectionNumber(dpy), POLLIN, 0}, {s, POLLIN, 0}};
        poll(f, 2, -1);
        if (f[0].revents & (POLLHUP | POLLERR)) die("X server gone");
        if (!(f[1].revents & POLLIN)) continue;
        int c = accept4(s, NULL, NULL, SOCK_CLOEXEC); char cmd = 0;
        struct ucred who; socklen_t n = sizeof who;
        if (c < 0) continue;
        if (!getsockopt(c, SOL_SOCKET, SO_PEERCRED, &who, &n) && who.uid == getuid() && read(c, &cmd, 1) == 1) {
            if (cmd == 'q') return 0;
            if (cmd && memchr(MODES, cmd, sizeof MODES)) capture(cmd);
            if (cmd == 'p') { take_png(c); if (write(c, "k", 1) < 0) perror("editor"); }
        }
        close(c);
    }
}

static int poke(char cmd) {
    struct sockaddr_un a; int len = sock_addr(&a), s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    int ok = !connect(s, (struct sockaddr *)&a, len) && write(s, &cmd, 1) == 1;
    close(s);
    return ok;
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[argc - 1], "--no-edit")) { edit = 0; argc--; }
    const char *o = argc > 1 ? argv[1] : "";
    if (!strcmp(o, "--resident")) return resident(0);
    if (!strcmp(o, "--quit")) return !poke('q');
    static const char *NAMES[] = {"area", "window", "screen", "all"};
    int mode = *o ? 0 : AREA;
    for (int i = 0; i < 4; i++) if (!strcmp(o, NAMES[i])) mode = MODES[i];
    if (!mode) {
        fprintf(stderr, "usage: regionshot [area|window|screen|all]   pick a region (default), window or monitor; all: every monitor at once\n"
                        "       regionshot --resident                 wait for captures (the line above starts this if needed)\n"
                        "       regionshot --quit                     end the resident process\n"
                        "       --no-edit at the end of the first two: no editor and no tray icon\n");
        return 2;
    }
    if (poke(mode)) return 0;
    if (fork() > 0) return 0;
    setsid();
    return resident(mode);
}
