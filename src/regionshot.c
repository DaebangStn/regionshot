/* regionshot: freeze the screen, pick a region, window or monitor, get it on the clipboard, as a file and in the editor.
 *
 * Starting GL takes ~0.3 s, so one resident process keeps it, along with the clipboard; the command only pokes that one.
 *
 * What the user waits for comes first, the rest is done meanwhile:
 *   the key       the screen is copied on the graphics card, shown dimmed, and can be picked from at once;
 *   picking       the pixels are read back;
 *   the release   the editor is given the picked ones as shared memory and draws them, while here they are packed for
 *                 the clipboard and the file.
 * Between captures nothing of the size of a screen is kept, neither here nor on the graphics card. */
#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "bar.h"
#include "clipboard.h"
#include "file.h"
#include "ipc.h"
#include "pick.h"
#include "png.h"
#include "screen.h"

static const struct {
    const char *name;
    char message;
} COMMANDS[MODES] = {
    [AREA] = {"area", MSG_AREA},
    [WINDOW] = {"window", MSG_WINDOW},
    [SCREEN] = {"screen", MSG_SCREEN},
    [ALL] = {"all", MSG_ALL},
};

static bool with_editor = true;
static uint32_t *screen_px; /* the frozen screen's pixels, from when they are read to the end of the capture */

/* ---- one capture ---- */

static void read_screen(void) {
    screen_px = xmalloc((size_t)screen.w * screen.h * 4);
    layer_read(&screen, (Rect){0, 0, screen.w, screen.h}, screen_px);
}

static void forget_screen(void) {
    free(screen_px);
    screen_px = NULL;
    screen_release();
}

/* The picked pixels, in shared memory of just their size: the editor keeps it for as long as the capture is open. */
static Shared picked_pixels(const Picked *picked) {
    Rect r = picked->rect;
    Shared s = shared_new((size_t)r.w * r.h * 4);
    uint32_t *out = s.p;
    if (picked->own.pixmap) layer_read(&picked->own, (Rect){0, 0, r.w, r.h}, out);
    else if (!screen_px) layer_read(&screen, r, out);
    else for (int y = 0; y < r.h; y++)
        memcpy(out + (size_t)y * r.w, screen_px + (size_t)(r.y + y) * screen.w + r.x, (size_t)r.w * 4);
    return s;
}

/* Gives the pixels to the editor; false if none is running. */
static bool show_in_editor(const char *path, const Shared *pixels, int w, int h, Time when) {
    Message m = {.what = MSG_PICTURE, .w = w, .h = h, .time = when};
    snprintf(m.text, sizeof m.text, "%s", path);
    return ipc_tell(EDITOR_SOCKET, &m, pixels->fd);
}

/* The editor keeps what could not be saved, so here it is worth waiting for one that is only starting. */
static void report_unsaved(const char *path, int error, const Shared *pixels, int w, int h, Time when, bool shown) {
    enum { TRIES = 60, PAUSE_MS = 50 };
    Message m = {.what = MSG_PROBLEM, .error = error};
    warn("not saved: %s: %s", path, strerror(error));
    if (!with_editor) return;
    if (!shown) start_program("regionshot-edit", "--tray");
    for (int k = 0; k < TRIES && !shown; k++) {
        poll(NULL, 0, PAUSE_MS);
        shown = show_in_editor(path, pixels, w, h, when);
    }
    snprintf(m.text, sizeof m.text, "%s", path);
    ipc_tell(EDITOR_SOCKET, &m, -1);
}

static void finish(const Picked *picked) {
    int w = picked->rect.w, h = picked->rect.h;
    Shared pixels = picked_pixels(picked); /* before the overlay goes: that holds the X server up for a moment */
    trace("pixels");

    char path[PATH_MAX] = "";
    bool named = file_name(path, sizeof path);
    int error = errno;
    pick_close();
    forget_screen();
    bool shown = with_editor && show_in_editor(path, &pixels, w, h, picked->time);
    trace("handed over");

    Buf png = png_encode(pixels.p, w, w, h, dpi);
    clipboard_set(png, picked->time);
    trace("clipboard");
    bool saved = named && file_save(path, png);
    if (named) error = errno;
    trace("file");
    if (saved) fprintf(stderr, "%s %dx%d, %zu bytes\n", path, w, h, png.n);
    else report_unsaved(path, error, &pixels, w, h, picked->time, shown);
    if (saved && with_editor && !shown) start_program("regionshot-edit", path);
    shared_free(&pixels); /* the editor has its own hold on it */
}

static void capture(Mode mode) {
    trace("command");
    Picked picked = {.time = CurrentTime};
    screen_freeze();
    bool done = mode == ALL || pick(mode, &picked, read_screen, clipboard_event);
    if (mode == ALL) picked.rect = (Rect){0, 0, screen.w, screen.h};
    if (done) finish(&picked);
    else {
        pick_close();
        forget_screen();
    }
    layer_free(&picked.own);
}

/* ---- the resident process ---- */

/* The editor hands over what it has drawn, so that the clipboard outlives its window. */
static void take_png(int from, int fd) {
    Shared s;
    if (!shared_map(fd, 8, &s)) return;
    if (!memcmp(s.p, "\x89PNG", 4)) {
        Buf png = {xmalloc(s.n), s.n};
        memcpy(png.p, s.p, s.n);
        clipboard_set(png, CurrentTime);
        XSync(dpy, False);
        ipc_send(from, &(Message){.what = MSG_DONE}, -1);
    }
    shared_free(&s);
}

static bool on_message(int listener) { /* false: quit */
    int s = ipc_accept(listener), fd = -1;
    Message m;
    if (s < 0) return true;
    if (!ipc_receive(s, &m, &fd)) m.what = 0;
    if (m.what == MSG_CLIPBOARD) take_png(s, fd);
    else if (fd >= 0) close(fd);
    close(s);
    for (int mode = 0; mode < MODES; mode++)
        if (m.what == COMMANDS[mode].message) capture(mode);
    return m.what != MSG_QUIT;
}

static int run(int first) { /* first: a mode to capture at once, or -1 */
    int listener = ipc_listen(CAPTURE_SOCKET);
    if (listener < 0) die("already running");
    signal(SIGPIPE, SIG_IGN);
    x_open();
    screen_open();
    clipboard_open(own_window);
    if (with_editor) start_program("regionshot-edit", "--tray");
    if (first >= 0) capture(first);
    else { /* the first readback is slower than all others: spend it now */
        uint32_t pixel;
        screen_freeze();
        layer_read(&screen, (Rect){0, 0, 1, 1}, &pixel);
        screen_release();
    }
    for (;;) {
        while (XPending(dpy)) {
            XEvent e;
            XNextEvent(dpy, &e);
            clipboard_event(&e);
        }
        struct pollfd f[2] = {{ConnectionNumber(dpy), POLLIN, 0}, {listener, POLLIN, 0}};
        if (poll(f, 2, -1) < 0 && errno != EINTR) die("poll: %s", strerror(errno));
        if (f[0].revents & (POLLHUP | POLLERR)) die("the X server is gone");
        if (f[1].revents & POLLIN && !on_message(listener)) return 0;
    }
}

/* ---- the command ---- */

static int usage(FILE *to) {
    fputs("usage: regionshot [area|window|screen|all]   pick a region (default), window or monitor; all: every monitor at once\n"
          "       regionshot --resident                 wait for captures (the line above starts this if needed)\n"
          "       regionshot --quit                     end the resident process\n"
          "       --no-edit at the end of the first two: no editor and no tray icon\n"
          "       regionshot --version | --help\n", to);
    return to == stdout ? 0 : 2;
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[argc - 1], "--no-edit")) {
        with_editor = false;
        argc--;
    }
    if (argc > 2) return usage(stderr);
    const char *what = argc > 1 ? argv[1] : COMMANDS[AREA].name;
    if (!strcmp(what, "--help")) return usage(stdout);
    if (!strcmp(what, "--version")) return puts("regionshot " VERSION) < 0;
    if (!strcmp(what, "--quit")) return !ipc_tell(CAPTURE_SOCKET, &(Message){.what = MSG_QUIT}, -1);
    if (getenv("WAYLAND_DISPLAY")) die("this is a Wayland session, whose screen an X11 program cannot see");
    if (!strcmp(what, "--resident")) return run(-1);
    int mode = 0;
    while (mode < MODES && strcmp(what, COMMANDS[mode].name)) mode++;
    if (mode == MODES) return usage(stderr);
    if (ipc_tell(CAPTURE_SOCKET, &(Message){.what = COMMANDS[mode].message}, -1)) return 0;
    pid_t child = fork(); /* none running: this becomes it */
    if (child < 0) die("fork: %s", strerror(errno));
    if (child > 0) return 0;
    setsid();
    return run(mode);
}
