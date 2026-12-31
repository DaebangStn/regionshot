/* regionshot-edit: look through the captures and mark them up.
 *
 * One process, which stays in the tray: closing the window only hides it, with the marks kept. Captures come from the
 * capture process as shared memory, files from the command line. */
#include <gdk/gdkx.h>
#include <glib-unix.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "editor.h"
#include "folder.h"
#include "ipc.h"
#include "list.h"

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
        doc_not_written(m->text);
        window_show(NULL, NULL, 0);
        list_sync();
        list_mark();
        window_toast("저장하지 못했습니다 (클립보드에는 있습니다): %s", g_strerror(m->error));
    }
}

static gboolean on_connection(int listener, GIOCondition condition, gpointer unused) {
    int s = ipc_accept(listener), fd;
    static Message m;
    if (s < 0) return G_SOURCE_CONTINUE;
    if (ipc_receive(s, &m, &fd)) on_message(&m, fd);
    close(s);
    return G_SOURCE_CONTINUE;
}

static void on_startup(GApplication *app, gpointer unused) {
    g_application_hold(app); /* lives on without a window */
    char folder[PATH_MAX];
    if (!captures_folder(folder, sizeof folder)) die("the captures' folder has too long a name");
    ed.folder = g_strdup(folder);
    style_load();
    int listener = ipc_listen(EDITOR_SOCKET);
    if (listener >= 0) g_unix_fd_add(listener, G_IO_IN, on_connection, NULL);
    else warn("captures will come as files only: another program has the editor's socket");
    tray_start(g_application_get_dbus_connection(app));
}

static void on_activate(GApplication *app, gpointer unused) {
    if (!tray_only) window_show(NULL, NULL, 0);
    tray_only = FALSE;
}

static void on_open(GApplication *app, GFile **files, int n, const char *hint, gpointer unused) {
    char *path = g_file_get_path(files[n - 1]);
    if (path) window_show(path, NULL, 0);
    g_free(path);
}

int main(int argc, char **argv) {
    if (argc > 1 && !strcmp(argv[1], "--version")) return puts("regionshot-edit " VERSION) < 0;
    gdk_set_allowed_backends("x11");
    ed.app = gtk_application_new("io.github.daebangstn." APP_NAME, G_APPLICATION_HANDLES_OPEN);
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
