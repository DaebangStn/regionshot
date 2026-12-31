#include "screen.h"

#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/glx.h>
#include <X11/Xutil.h>
#include <string.h>

#include "dpi.h"

Layer screen;
static bool with_gl;

typedef struct {
    GLXPixmap pixmap;
    GLuint texture;
} Bound; /* a pixmap as a texture */

static GLXFBConfig config; /* for pixmaps of the screen's depth */
#define GL_FUNCTIONS(X) \
    X(PFNGLXBINDTEXIMAGEEXTPROC, glXBindTexImageEXT) \
    X(PFNGLXRELEASETEXIMAGEEXTPROC, glXReleaseTexImageEXT) \
    X(PFNGLGENFRAMEBUFFERSPROC, glGenFramebuffers) \
    X(PFNGLBINDFRAMEBUFFERPROC, glBindFramebuffer) \
    X(PFNGLFRAMEBUFFERRENDERBUFFERPROC, glFramebufferRenderbuffer) \
    X(PFNGLCHECKFRAMEBUFFERSTATUSPROC, glCheckFramebufferStatus) \
    X(PFNGLGENRENDERBUFFERSPROC, glGenRenderbuffers) \
    X(PFNGLBINDRENDERBUFFERPROC, glBindRenderbuffer) \
    X(PFNGLRENDERBUFFERSTORAGEPROC, glRenderbufferStorage) \
    X(PFNGLDELETERENDERBUFFERSPROC, glDeleteRenderbuffers)
#define DECLARE(type, name) static type p_##name;
GL_FUNCTIONS(DECLARE)

/* What is missing, or NULL. */
static const char *load_functions(void) {
#define LOAD(type, name) \
    if (!(p_##name = (type)glXGetProcAddress((const GLubyte *)#name))) return #name;
    GL_FUNCTIONS(LOAD)
    return NULL;
}

/* A config for pixmaps of the screen's depth, with its visual; NULL: there is none. */
static XVisualInfo *choose_config(void) {
    static const int WANT[] = {GLX_BIND_TO_TEXTURE_RGB_EXT, True, GLX_DRAWABLE_TYPE, GLX_PIXMAP_BIT | GLX_WINDOW_BIT,
                               GLX_BIND_TO_TEXTURE_TARGETS_EXT, GLX_TEXTURE_2D_BIT_EXT, GLX_X_RENDERABLE, True, None};
    int n = 0;
    GLXFBConfig *all = glXChooseFBConfig(dpy, DefaultScreen(dpy), WANT, &n);
    XVisualInfo *visual = NULL;
    for (int i = 0; i < n && !visual; i++) {
        visual = glXGetVisualFromFBConfig(dpy, all[i]);
        config = all[i];
        if (visual && visual->depth != root_depth) {
            XFree(visual);
            visual = NULL;
        }
    }
    if (all) XFree(all);
    return visual;
}

/* What is missing, or NULL. */
static const char *open_gl(void) {
    int error, event;
    if (!glXQueryExtension(dpy, &error, &event)) return "GLX";
    const char *extensions = glXQueryExtensionsString(dpy, DefaultScreen(dpy));
    if (!extensions || !strstr(extensions, "GLX_EXT_texture_from_pixmap")) return "GLX_EXT_texture_from_pixmap";
    XVisualInfo *visual = choose_config();
    if (!visual) return "a GL config of the screen's depth";

    XSetWindowAttributes a = {.colormap = XCreateColormap(dpy, root, visual->visual, AllocNone)};
    Window window = XCreateWindow(dpy, root, -1, -1, 1, 1, 0, visual->depth, InputOutput, visual->visual,
                                  CWColormap | CWBorderPixel, &a); /* the context needs one; it is never shown */
    GLXContext context = glXCreateNewContext(dpy, config, GLX_RGBA_TYPE, NULL, True);
    XFree(visual);
    if (!context || !glXMakeCurrent(dpy, window, context)) return "a GL context";
    const char *missing = load_functions();
    if (missing) return missing;

    GLuint framebuffer;
    p_glGenFramebuffers(1, &framebuffer);
    p_glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glEnable(GL_TEXTURE_2D);
    return NULL;
}

void screen_open(void) {
    const Visual *v = DefaultVisual(dpy, DefaultScreen(dpy));
    x_tolerate();
    const char *missing = open_gl();
    if (!x_went_well() && !missing) missing = "a GL that works";
    with_gl = !missing;
    if (with_gl) return;
    warn("the X server lacks %s: reading the screen without GL, which some drivers do slowly", missing);
    if (root_depth < 24 || v->red_mask != 0xff0000 || v->green_mask != 0xff00 || v->blue_mask != 0xff)
        die("the screen has %d bits per pixel in an order that is not supported", root_depth);
}

static Bound bind_pixmap(Pixmap p) {
    static const int as_texture[] = {GLX_TEXTURE_TARGET_EXT, GLX_TEXTURE_2D_EXT, GLX_TEXTURE_FORMAT_EXT,
                                     GLX_TEXTURE_FORMAT_RGB_EXT, None};
    Bound b;
    XSync(dpy, False); /* GL has its own way to the server: what was asked for so far has to be there first */
    b.pixmap = glXCreatePixmap(dpy, config, p, as_texture);
    glGenTextures(1, &b.texture);
    glBindTexture(GL_TEXTURE_2D, b.texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    p_glXBindTexImageEXT(dpy, b.pixmap, GLX_FRONT_LEFT_EXT, NULL);
    return b;
}

static void unbind_pixmap(Bound *b) {
    p_glXReleaseTexImageEXT(dpy, b->pixmap, GLX_FRONT_LEFT_EXT);
    glDeleteTextures(1, &b->texture);
    glXDestroyPixmap(dpy, b->pixmap);
}

void screen_freeze(void) {
    Window w;
    int x, y;
    unsigned width, height, border, depth;
    XGetGeometry(dpy, root, &w, &x, &y, &width, &height, &border, &depth); /* monitors may have changed */
    dpi = screen_dpi(dpy);
    ui = dpi / 96.0;
    screen = layer_new(width, height, root_depth);
    XGCValues v = {.subwindow_mode = IncludeInferiors, .graphics_exposures = False};
    GC gc = XCreateGC(dpy, root, GCSubwindowMode | GCGraphicsExposures, &v);
    XCopyArea(dpy, root, screen.pixmap, gc, 0, 0, width, height, 0, 0);
    XFreeGC(dpy, gc);
}

void screen_release(void) {
    layer_free(&screen);
    XFlush(dpy);
}

/* The texture is drawn into a framebuffer and that is read: reading the texture itself takes 150 ms. */
static void read_by_gl(const Layer *l, Rect part, uint32_t *out) {
    GLuint renderbuffer;
    Bound b = bind_pixmap(l->pixmap);
    p_glGenRenderbuffers(1, &renderbuffer);
    p_glBindRenderbuffer(GL_RENDERBUFFER, renderbuffer);
    p_glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, part.w, part.h);
    p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, renderbuffer);
    if (p_glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) die("GL framebuffer incomplete");
    glViewport(-part.x, -part.y, l->w, l->h); /* the part comes to lie on the framebuffer, the rest beside it */
    glBegin(GL_QUADS);
    glTexCoord2i(0, 0); glVertex2i(-1, -1);
    glTexCoord2i(1, 0); glVertex2i(1, -1);
    glTexCoord2i(1, 1); glVertex2i(1, 1);
    glTexCoord2i(0, 1); glVertex2i(-1, 1);
    glEnd();
    glReadPixels(0, 0, part.w, part.h, GL_BGRA, GL_UNSIGNED_BYTE, out);
    if (glGetError()) die("GL could not read the pixels back");
    p_glDeleteRenderbuffers(1, &renderbuffer);
    unbind_pixmap(&b);
    glFlush();
}

static void read_by_x(const Layer *l, Rect part, uint32_t *out) {
    XImage *image = XGetImage(dpy, l->pixmap, part.x, part.y, part.w, part.h, AllPlanes, ZPixmap);
    if (!image || image->bits_per_pixel != 32) die("the X server does not give the pixels");
    for (int y = 0; y < part.h; y++)
        memcpy(out + (size_t)y * part.w, image->data + (size_t)y * image->bytes_per_line, (size_t)part.w * 4);
    XDestroyImage(image);
}

void layer_read(const Layer *l, Rect part, uint32_t *out) { (with_gl ? read_by_gl : read_by_x)(l, part, out); }
