#include "screen.h"

#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/glx.h>
#include <X11/Xutil.h>
#include <string.h>

#include "dpi.h"

Layer screen;
Window gl_window;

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

static void load_functions(void) {
#define LOAD(type, name) \
    if (!(p_##name = (type)glXGetProcAddress((const GLubyte *)#name))) die("GL has no " #name);
    GL_FUNCTIONS(LOAD)
}

void screen_open(void) {
    int scr = DefaultScreen(dpy), n = 0;
    const char *extensions = glXQueryExtensionsString(dpy, scr);
    if (!extensions || !strstr(extensions, "GLX_EXT_texture_from_pixmap"))
        die("the X server's GL has no GLX_EXT_texture_from_pixmap");
    const int want[] = {GLX_BIND_TO_TEXTURE_RGB_EXT, True, GLX_DRAWABLE_TYPE, GLX_PIXMAP_BIT | GLX_WINDOW_BIT,
                        GLX_BIND_TO_TEXTURE_TARGETS_EXT, GLX_TEXTURE_2D_BIT_EXT, GLX_X_RENDERABLE, True, None};
    GLXFBConfig *all = glXChooseFBConfig(dpy, scr, want, &n);
    XVisualInfo *visual = NULL;
    for (int i = 0; i < n && !visual; i++) {
        visual = glXGetVisualFromFBConfig(dpy, all[i]);
        config = all[i];
        if (visual && visual->depth != root_depth) {
            XFree(visual);
            visual = NULL;
        }
    }
    if (!visual) die("no GL config matches the screen depth");

    XSetWindowAttributes a = {.colormap = XCreateColormap(dpy, root, visual->visual, AllocNone)};
    gl_window = XCreateWindow(dpy, root, -1, -1, 1, 1, 0, visual->depth, InputOutput, visual->visual,
                              CWColormap | CWBorderPixel, &a);
    GLXContext context = glXCreateNewContext(dpy, config, GLX_RGBA_TYPE, NULL, True);
    if (!context || !glXMakeCurrent(dpy, gl_window, context)) die("no GL context");
    XFree(visual);
    XFree(all);

    load_functions();
    GLuint framebuffer;
    p_glGenFramebuffers(1, &framebuffer);
    p_glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glEnable(GL_TEXTURE_2D);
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
void layer_read(const Layer *l, Rect part, uint32_t *out) {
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
