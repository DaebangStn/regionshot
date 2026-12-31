/* regionshot-edit: look through the captures in ~/Pictures and mark them up.
 *
 * One process, which stays in the tray: closing the window only hides it, with the marks kept. Captures come from the
 * capture process as shared memory, files from the command line. */
#include <gdk/gdkx.h>
#include <glib-unix.h>
#include <string.h>

#include "editor.h"
#include "ipc.h"

Editor ed = {.selected = -1, .tool = RECT};
static gboolean tray_only; /* started by the capture process: no window yet */

static void on_message(const Message *m, int fd) {
    if (m->what == MSG_PICTURE) {
        cairo_surface_t *image = image_from_shared(fd, m->w, m->h);
        trace("received");
        if (image) window_show(m->text, image, m->time);
        else warn("a capture that is not one");
        return;
    }
    if (fd >= 0) close(fd);
    if (m->what == MSG_PROBLEM) {
        window_show(NULL, NULL, 0);
        window_toast("%s", m->text);
    }
}

static gboolean on_connection(int listener, GIOCondition condition, gpointer unused) {
    (void)condition;
    (void)unused;
    int s = ipc_accept(listener), fd;
    static Message m;
    if (s < 0) return G_SOURCE_CONTINUE;
    if (ipc_receive(s, &m, &fd)) on_message(&m, fd);
    close(s);
    return G_SOURCE_CONTINUE;
}

static void on_startup(GApplication *app, gpointer unused) {
    (void)unused;
    const char *folder = g_getenv("REGIONSHOT_DIR");
    g_application_hold(app); /* lives on without a window */
    ed.folder = folder ? g_strdup(folder) : g_build_filename(g_get_home_dir(), "Pictures", NULL);
    style_load();
    int listener = ipc_listen(EDITOR_SOCKET);
    if (listener >= 0) g_unix_fd_add(listener, G_IO_IN, on_connection, NULL);
    else warn("captures will come as files only: another program has the editor's socket");
    tray_start(g_application_get_dbus_connection(app));
}

static void on_activate(GApplication *app, gpointer unused) {
    (void)app;
    (void)unused;
    if (!tray_only) window_show(NULL, NULL, 0);
    tray_only = FALSE;
}

static void on_open(GApplication *app, GFile **files, int n, const char *hint, gpointer unused) {
    (void)app;
    (void)hint;
    (void)unused;
    char *path = g_file_get_path(files[n - 1]);
    if (path) window_show(path, NULL, 0);
    g_free(path);
}

int main(int argc, char **argv) {
    gdk_set_allowed_backends("x11");
    ed.app = gtk_application_new("io.github." APP_NAME ".Edit", G_APPLICATION_HANDLES_OPEN);
    GApplication *app = G_APPLICATION(ed.app);
    g_signal_connect(app, "startup", G_CALLBACK(on_startup), NULL);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
    g_signal_connect(app, "open", G_CALLBACK(on_open), NULL);
    if (argc > 1 && !strcmp(argv[1], "--tray")) {
        tray_only = TRUE;
        argc = 1;
        GError *error = NULL;
        if (!g_application_register(app, NULL, &error)) {
            warn("%s", error->message);
            return 1;
        }
        if (g_application_get_is_remote(app)) return 0; /* already there */
    }
    return g_application_run(app, argc, argv);
}
