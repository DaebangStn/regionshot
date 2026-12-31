/* regionshot: freeze the screen, drag a region, get it on the clipboard and in ~/Pictures.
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
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/cursorfont.h>
#include <X11/keysym.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

typedef struct { int x, y, w, h; } Rect;
typedef struct { uint8_t *p; size_t n; } Buf;
typedef struct Transfer { /* one INCR clipboard transfer in progress */
    Window win; Atom prop; Buf data; size_t off; struct Transfer *next;
} Transfer;

static Display *dpy;
static Window root, owner; /* owner: 1x1 window that holds the GL context and the clipboard */
static GLXFBConfig fbconfig;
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
static int dpi = 96;

static void die(const char *m) { fprintf(stderr, "regionshot: %s\n", m); exit(1); }
static double now_ms(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}
static void *xmalloc(size_t n) { void *p = malloc(n); if (!p) die("out of memory"); return p; }

/* A clipboard client may close its window mid-paste; that must not end the process. */
static int on_xerror(Display *d, XErrorEvent *e) {
    char m[128]; XGetErrorText(d, e->error_code, m, sizeof m);
    fprintf(stderr, "regionshot: X error: %s (request %d.%d)\n", m, e->request_code, e->minor_code);
    if (e->error_code == BadWindow) return 0;
    exit(1);
}

/* ---- PNG: rows Up-filtered, strips deflated in parallel and joined into one zlib stream ---- */

typedef struct { const uint32_t *px; int stride, w, y0, y1, last; uint8_t *out; size_t n, raw; uLong adler; } Strip;

static void *deflate_strip(void *arg) {
    Strip *s = arg;
    size_t row = 1 + (size_t)s->w * 3;
    s->raw = row * (s->y1 - s->y0);
    uint8_t *raw = xmalloc(s->raw), *o = raw;
    for (int y = s->y0; y < s->y1; y++) {
        const uint32_t *c = s->px + (size_t)y * s->stride, *u = y ? c - s->stride : NULL;
        *o++ = 2; /* filter: Up */
        for (int x = 0; x < s->w; x++) {
            uint32_t a = c[x], b = u ? u[x] : 0;
            *o++ = (a >> 16) - (b >> 16); *o++ = (a >> 8) - (b >> 8); *o++ = a - b;
        }
    }
    s->adler = adler32(adler32(0, NULL, 0), raw, s->raw);
    z_stream z = {0};
    if (deflateInit2(&z, 1, Z_DEFLATED, -15, 9, Z_DEFAULT_STRATEGY) != Z_OK) die("deflateInit2");
    size_t cap = deflateBound(&z, s->raw) + 64;
    s->out = xmalloc(cap);
    z.next_in = raw; z.avail_in = s->raw; z.next_out = s->out; z.avail_out = cap;
    int r = deflate(&z, s->last ? Z_FINISH : Z_FULL_FLUSH);
    if (r != (s->last ? Z_STREAM_END : Z_OK) || z.avail_in) die("deflate");
    s->n = z.total_out;
    deflateEnd(&z); free(raw);
    return NULL;
}

static uint8_t *put32(uint8_t *p, uint32_t v) { v = htonl(v); memcpy(p, &v, 4); return p + 4; }
static uint8_t *chunk(uint8_t *p, const char *type, const uint8_t *d, size_t n) {
    p = put32(p, n);
    uint8_t *t = p;
    memcpy(p, type, 4);
    if (d) memcpy(p + 4, d, n); /* NULL: the body is already in place */
    return put32(p + 4 + n, crc32(0, t, n + 4));
}

static Buf encode_png(const uint32_t *px, int stride, int w, int h) {
    enum { MAX = 16 };
    int n = h / 64 < 1 ? 1 : h / 64 > MAX ? MAX : h / 64;
    Strip s[MAX]; pthread_t th[MAX];
    for (int i = 0; i < n; i++) {
        s[i] = (Strip){.px = px, .stride = stride, .w = w, .y0 = (long)h * i / n, .y1 = (long)h * (i + 1) / n,
                       .last = i == n - 1};
        if (pthread_create(&th[i], NULL, deflate_strip, &s[i])) die("pthread_create");
    }
    size_t z = 2 + 4;
    for (int i = 0; i < n; i++) { pthread_join(th[i], NULL); z += s[i].n; }

    Buf b = {.p = xmalloc(z + 128)};
    uint8_t *p = b.p, hdr[13], phys[9];
    memcpy(p, "\x89PNG\r\n\x1a\n", 8); p += 8;
    put32(put32(hdr, w), h); memcpy(hdr + 8, "\x08\x02\0\0", 5); /* 8-bit RGB */
    p = chunk(p, "IHDR", hdr, 13);
    uint32_t ppm = dpi / 0.0254 + 0.5; /* the screen's real density, so 200 % captures paste at the size seen */
    put32(put32(phys, ppm), ppm); phys[8] = 1;
    p = chunk(p, "pHYs", phys, 9);
    uint8_t *d = p + 8;
    *d++ = 0x78; *d++ = 0x01;
    uLong ad = adler32(0, NULL, 0);
    for (int i = 0; i < n; i++) {
        memcpy(d, s[i].out, s[i].n); d += s[i].n;
        ad = adler32_combine(ad, s[i].adler, s[i].raw);
        free(s[i].out);
    }
    put32(d, ad);
    p = chunk(p, "IDAT", NULL, z);
    p = chunk(p, "IEND", NULL, 0);
    b.n = p - b.p;
    return b;
}

static void save_png(Buf b, char *path, size_t cap) {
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
        if (fd < 0 && errno != EEXIST) { perror(path); return; } /* the clipboard still has the image */
    }
    for (size_t off = 0; off < b.n;) {
        ssize_t k = write(fd, b.p + off, b.n - off);
        if (k < 0) { perror(path); break; }
        off += k;
    }
    close(fd);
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
static uint32_t *read_pixmap(Pixmap p, int w, int h) {
    int attr[] = {GLX_TEXTURE_TARGET_EXT, GLX_TEXTURE_2D_EXT, GLX_TEXTURE_FORMAT_EXT, GLX_TEXTURE_FORMAT_RGB_EXT, None};
    uint32_t *px = xmalloc((size_t)w * h * 4);
    GLuint tex, rb;
    XSync(dpy, False);
    GLXPixmap gp = glXCreatePixmap(dpy, fbconfig, p, attr);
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

static void capture(void) {
    enum { EDGE = 2 };
    double t0 = now_ms(), t_shown = 0, t_read;
    int scr = DefaultScreen(dpy), depth = DefaultDepth(dpy, scr), dummy; unsigned W, H, u; Window dw;
    XGetGeometry(dpy, root, &dw, &dummy, &dummy, &W, &H, &u, &u); /* monitors may have changed */

    Pixmap bright = freeze(W, H), dim = XCreatePixmap(dpy, root, W, H, depth), back = XCreatePixmap(dpy, root, W, H, depth);
    GC gc = XCreateGC(dpy, bright, 0, NULL);
    XSetGraphicsExposures(dpy, gc, False);
    XSetForeground(dpy, gc, 0x3daee9);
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

    uint32_t *px = read_pixmap(bright, W, H); /* done long before the drag ends */
    t_read = now_ms() - t0;

    int pointer = 0, keyboard = 0, dragging = 0, done = 0, x0 = 0, y0 = 0;
    Rect sel = {0}, drawn = {0};
    Time when = CurrentTime;
    while (!done) {
        /* The hotkey's own grab lasts until the key is let go, so ask until both grabs are ours. */
        if (!pointer) pointer = XGrabPointer(dpy, win, False, ButtonPressMask | ButtonReleaseMask | PointerMotionMask,
                                             GrabModeAsync, GrabModeAsync, None, cross, CurrentTime) == GrabSuccess;
        if (!keyboard) keyboard = XGrabKeyboard(dpy, win, False, GrabModeAsync, GrabModeAsync, CurrentTime) == GrabSuccess;
        if (!pointer && now_ms() - t0 > 3000) { fprintf(stderr, "regionshot: another program holds the mouse\n"); break; }
        if (!XPending(dpy)) {
            struct pollfd f = {ConnectionNumber(dpy), POLLIN, 0};
            poll(&f, 1, pointer && keyboard ? -1 : 10);
            if (!XPending(dpy)) continue;
        }
        int moved = 0, mx = 0, my = 0;
        while (!done && XPending(dpy)) {
            XEvent e; XNextEvent(dpy, &e);
            if (e.type == Expose && e.xexpose.window == win) { if (!t_shown) t_shown = now_ms() - t0; }
            else if (e.type == KeyPress) { if (XLookupKeysym(&e.xkey, 0) == XK_Escape) done = -1; }
            else if (e.type == ButtonPress && e.xbutton.button == Button1) {
                dragging = 1; x0 = e.xbutton.x_root; y0 = e.xbutton.y_root;
            } else if (e.type == ButtonPress && e.xbutton.button == Button3) done = -1;
            else if (e.type == MotionNotify && dragging) { moved = 1; mx = e.xmotion.x_root; my = e.xmotion.y_root; }
            else if (e.type == ButtonRelease && e.xbutton.button == Button1 && dragging) {
                dragging = 0; sel = span(x0, y0, e.xbutton.x_root, e.xbutton.y_root); when = e.xbutton.time;
                if (sel.w > 3 && sel.h > 3) done = 1; /* a plain click selects nothing: keep waiting */
            } else on_event(&e);
        }
        if (moved && dragging && !done) {
            Rect r = span(x0, y0, mx, my), o = {r.x - EDGE, r.y - EDGE, r.w + 2 * EDGE, r.h + 2 * EDGE};
            XCopyArea(dpy, dim, back, gc, drawn.x, drawn.y, drawn.w, drawn.h, drawn.x, drawn.y);
            XFillRectangle(dpy, back, gc, o.x, o.y, o.w, o.h);
            XCopyArea(dpy, bright, back, gc, r.x, r.y, r.w, r.h, r.x, r.y);
            XCopyArea(dpy, back, win, gc, drawn.x, drawn.y, drawn.w, drawn.h, drawn.x, drawn.y);
            XCopyArea(dpy, back, win, gc, o.x, o.y, o.w, o.h, o.x, o.y);
            drawn = o;
            XFlush(dpy);
        }
    }
    double t1 = now_ms();
    XUngrabPointer(dpy, CurrentTime); XUngrabKeyboard(dpy, CurrentTime);
    XDestroyWindow(dpy, win); XFreeCursor(dpy, cross); XFreeGC(dpy, gc);
    XFreePixmap(dpy, bright); XFreePixmap(dpy, dim); XFreePixmap(dpy, back);
    XFlush(dpy);
    if (done == 1) {
        free(clip.p);
        clip = encode_png(px + (size_t)sel.y * W + sel.x, W, sel.w, sel.h);
        clip_time = when;
        XSetSelectionOwner(dpy, A_CLIPBOARD, owner, when);
        XFlush(dpy);
        double t2 = now_ms();
        char path[4096];
        save_png(clip, path, sizeof path);
        fprintf(stderr, "%s %dx%d %zu bytes; from the key: overlay %.1f ms, screen read %.1f ms; from the release: "
                "clipboard %.1f ms, file %.1f ms\n", path, sel.w, sel.h, clip.n, t_shown, t_read, t2 - t1, now_ms() - t1);
    }
    free(px);
}

/* ---- resident process and the command that pokes it ---- */

static int sock_addr(struct sockaddr_un *a) {
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX; /* abstract name: nothing on disk, gone with the process */
    int n = snprintf(a->sun_path + 1, sizeof a->sun_path - 1, "regionshot-%d-%s", getuid(), XDisplayName(NULL));
    return offsetof(struct sockaddr_un, sun_path) + 1 + n;
}

static int resident(int capture_now) {
    struct sockaddr_un a; int len = sock_addr(&a), s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (bind(s, (struct sockaddr *)&a, len) || listen(s, 4)) die("already running");
    if (!(dpy = XOpenDisplay(NULL))) die("no X display");
    XSetErrorHandler(on_xerror);
    root = DefaultRootWindow(dpy);
    A_CLIPBOARD = XInternAtom(dpy, "CLIPBOARD", False); A_TARGETS = XInternAtom(dpy, "TARGETS", False);
    A_TIMESTAMP = XInternAtom(dpy, "TIMESTAMP", False); A_PNG = XInternAtom(dpy, "image/png", False);
    A_INCR = XInternAtom(dpy, "INCR", False);
    const char *v = XGetDefault(dpy, "Xft", "dpi");
    if (v && atoi(v) > 0) dpi = atoi(v);
    init_gl();
    if (capture_now) capture();
    else { /* the first readback is slower than the rest: spend it now */
        int scr = DefaultScreen(dpy), W = DisplayWidth(dpy, scr), H = DisplayHeight(dpy, scr);
        Pixmap p = freeze(W, H);
        free(read_pixmap(p, W, H));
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
            if (cmd == 'c') capture();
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
    const char *o = argc > 1 ? argv[1] : "";
    if (!strcmp(o, "--resident")) return resident(0);
    if (!strcmp(o, "--quit")) return !poke('q');
    if (*o) { fprintf(stderr, "usage: regionshot              capture a region (starts the resident process if needed)\n"
                              "       regionshot --resident   wait for captures\n"
                              "       regionshot --quit       end the resident process\n"); return 2; }
    if (poke('c')) return 0;
    if (fork() > 0) return 0;
    setsid();
    return resident(1);
}
