#include "list.h"

#include <string.h>

#include "shrink.h"

enum { MOST_ROWS = 300, THUMB_W = 208, THUMB_H = 140, THUMB_RADIUS = 6 };

static GtkWidget *list;
static GHashTable *hidden; /* names taken off the list; kept in ~/.config/regionshot/hidden */
static GThreadPool *workers;
static gboolean on_screen;

static const char *row_path(GtkListBoxRow *r) { return g_object_get_data(G_OBJECT(r), "path"); }
static GtkListBoxRow *row_at(int k) { return gtk_list_box_get_row_at_index(GTK_LIST_BOX(list), k); }

static GtkListBoxRow *row_of(const char *path, int *index) {
    GtkListBoxRow *r;
    for (int k = 0; (r = row_at(k)); k++)
        if (!strcmp(row_path(r), path)) {
            if (index) *index = k;
            return r;
        }
    return NULL;
}

static gboolean is_capture(const char *name) {
    static GRegex *re;
    if (!re) re = g_regex_new("^\\d{8}-\\d{6}(-\\d+)?(-edit)?\\.png$", 0, 0, NULL);
    return g_regex_match(re, name, 0, NULL);
}

/* ---- small pictures, made in the background ---- */

typedef struct {
    char *path;
    cairo_surface_t *image; /* the pixels, if they are at hand; else the file is read */
    GtkWidget *widget;
    int scale;
    cairo_surface_t *thumb; /* the result, or NULL */
} Job;

static cairo_surface_t *shrink_to_thumb(cairo_surface_t *image) {
    int w = cairo_image_surface_get_width(image), h = cairo_image_surface_get_height(image);
    double scale = MAX(1, MAX((double)w / THUMB_W, (double)h / THUMB_H)); /* never enlarged */
    int tw = MAX(1, (int)(w / scale + 0.5)), th = MAX(1, (int)(h / scale + 0.5));
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, tw, th);
    image_shrink((const uint32_t *)cairo_image_surface_get_data(image), cairo_image_surface_get_stride(image) / 4, w, h, scale,
                 (uint32_t *)cairo_image_surface_get_data(s), cairo_image_surface_get_stride(s) / 4, tw, th);
    cairo_surface_mark_dirty(s);
    return s;
}

static cairo_surface_t *round_corners(cairo_surface_t *image, int scale) {
    double w = cairo_image_surface_get_width(image), h = cairo_image_surface_get_height(image);
    double r = MIN(THUMB_RADIUS * scale, MIN(w, h) / 2);
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t *cr = cairo_create(s);
    cairo_arc(cr, w - r, r, r, -G_PI / 2, 0);
    cairo_arc(cr, w - r, h - r, r, 0, G_PI / 2);
    cairo_arc(cr, r, h - r, r, G_PI / 2, G_PI);
    cairo_arc(cr, r, r, r, G_PI, 1.5 * G_PI);
    cairo_set_source_surface(cr, image, 0, 0);
    cairo_fill(cr);
    cairo_destroy(cr);
    cairo_surface_set_device_scale(s, scale, scale);
    return s;
}

static gboolean job_done(gpointer data) { /* back in the main thread */
    Job *j = data;
    if (j->thumb) {
        gtk_image_set_from_surface(GTK_IMAGE(j->widget), j->thumb);
        cairo_surface_destroy(j->thumb);
    }
    g_object_unref(j->widget);
    g_free(j->path);
    g_free(j);
    return G_SOURCE_REMOVE;
}

static void work(gpointer data, gpointer unused) {
    (void)unused;
    Job *j = data;
    cairo_surface_t *image = j->image ? j->image : image_load(j->path);
    if (image) {
        cairo_surface_t *small = shrink_to_thumb(image);
        j->thumb = round_corners(small, j->scale);
        cairo_surface_destroy(small);
        cairo_surface_destroy(image);
    }
    g_idle_add(job_done, j);
}

static void make_thumb(GtkListBoxRow *row) {
    if (!on_screen || g_object_get_data(G_OBJECT(row), "asked")) return;
    g_object_set_data(G_OBJECT(row), "asked", row);
    Job *j = g_new0(Job, 1);
    j->path = g_strdup(row_path(row));
    j->widget = g_object_ref(g_object_get_data(G_OBJECT(row), "image"));
    j->scale = gtk_widget_get_scale_factor(list);
    if (ed.doc && ed.doc->image && !strcmp(ed.doc->path, j->path)) {
        j->image = cairo_surface_reference(ed.doc->image);
        g_object_set_data(G_OBJECT(row), "from memory", row);
    }
    g_thread_pool_push(workers, j, NULL);
}

void list_shown(void) {
    on_screen = TRUE;
    GtkListBoxRow *r;
    for (int k = 0; (r = row_at(k)); k++) make_thumb(r);
}

/* ---- rows ---- */

static void add_row(const char *name, int at) {
    GtkWidget *row = gtk_list_box_row_new(), *image = gtk_image_new(), *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
    char *stem = g_strndup(name, strlen(name) - strlen(".png")), *tip = g_strdup_printf("%s\n우클릭: 파일 경로 복사", name);
    GtkWidget *label = gtk_label_new(stem);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_START); /* the names differ at their ends */
    gtk_label_set_max_width_chars(GTK_LABEL(label), 1);
    gtk_widget_set_size_request(image, 104, 40);
    gtk_box_pack_start(GTK_BOX(box), image, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(row), box);
    gtk_widget_set_tooltip_text(row, tip);
    g_object_set_data_full(G_OBJECT(row), "path", g_build_filename(ed.folder, name, NULL), g_free);
    g_object_set_data(G_OBJECT(row), "image", image);
    gtk_widget_show_all(row);
    gtk_list_box_insert(GTK_LIST_BOX(list), row, at);
    make_thumb(GTK_LIST_BOX_ROW(row));
    g_free(tip);
    g_free(stem);
}

static int newest_first(gconstpointer a, gconstpointer b) { return strcmp(*(char *const *)b, *(char *const *)a); }

static GPtrArray *names_in_folder(void) {
    GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
    GDir *d = g_dir_open(ed.folder, 0, NULL);
    const char *name;
    while (d && (name = g_dir_read_name(d)))
        if (is_capture(name) && !g_hash_table_contains(hidden, name)) g_ptr_array_add(names, g_strdup(name));
    if (d) g_dir_close(d);
    g_ptr_array_sort(names, newest_first);
    if (names->len > MOST_ROWS) g_ptr_array_set_size(names, MOST_ROWS);
    return names;
}

void list_sync(void) { /* both are sorted: go down them side by side */
    GPtrArray *names = names_in_folder();
    GtkListBoxRow *r;
    for (guint k = 0; (r = row_at(k)) || k < names->len;) {
        const char *want = k < names->len ? names->pdata[k] : NULL, *have = r ? strrchr(row_path(r), '/') + 1 : NULL;
        int order = !have ? 1 : !want ? -1 : strcmp(want, have);
        if (order < 0) {
            gtk_widget_destroy(GTK_WIDGET(r));
            continue;
        }
        if (order > 0) add_row(want, k);
        k++;
    }
    g_ptr_array_unref(names);
}

void list_mark(void) {
    GtkListBoxRow *r = ed.doc ? row_of(ed.doc->path, NULL) : NULL;
    if (r) gtk_list_box_select_row(GTK_LIST_BOX(list), r);
    else gtk_list_box_unselect_all(GTK_LIST_BOX(list));
}

const char *list_newest(void) {
    GtkListBoxRow *r = row_at(0);
    return r ? row_path(r) : NULL;
}

static void on_folder(GFileMonitor *m, GFile *f, GFile *other, GFileMonitorEvent event, gpointer unused) {
    (void)m;
    (void)other;
    (void)unused;
    if (event == G_FILE_MONITOR_EVENT_CHANGED || event == G_FILE_MONITOR_EVENT_CREATED) return; /* not finished yet */
    char *path = g_file_get_path(f), *name = g_path_get_basename(path);
    if (is_capture(name)) {
        GtkListBoxRow *r = event == G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT ? row_of(path, NULL) : NULL;
        /* Written anew: a new row, with a new picture. Unless its picture was made from what is only now in the file. */
        if (r && g_object_get_data(G_OBJECT(r), "from memory")) g_object_set_data(G_OBJECT(r), "from memory", NULL);
        else if (r) gtk_widget_destroy(GTK_WIDGET(r));
        list_sync();
        list_mark();
    }
    g_free(name);
    g_free(path);
}

/* ---- names taken off ---- */

static char *hidden_path(void) { return g_build_filename(g_get_user_config_dir(), "regionshot", "hidden", NULL); }

static void load_hidden(void) {
    char *path = hidden_path(), *text = NULL;
    hidden = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    if (g_file_get_contents(path, &text, NULL, NULL)) {
        char **names = g_strsplit(text, "\n", -1);
        for (char **n = names; *n; n++) {
            char *file = g_build_filename(ed.folder, *n, NULL);
            if (**n && g_file_test(file, G_FILE_TEST_EXISTS)) g_hash_table_add(hidden, g_strdup(*n)); /* deleted ones are forgotten */
            g_free(file);
        }
        g_strfreev(names);
        g_free(text);
    }
    g_free(path);
}

static void save_hidden(void) {
    char *path = hidden_path(), *dir = g_path_get_dirname(path);
    GString *text = g_string_new(NULL);
    GHashTableIter it;
    gpointer name;
    GError *error = NULL;
    g_hash_table_iter_init(&it, hidden);
    while (g_hash_table_iter_next(&it, &name, NULL)) g_string_append_printf(text, "%s\n", (char *)name);
    g_mkdir_with_parents(dir, 0755);
    if (!g_file_set_contents(path, text->str, text->len, &error)) {
        warn("%s", error->message);
        g_error_free(error);
    }
    g_string_free(text, TRUE);
    g_free(dir);
    g_free(path);
}

const char *list_dismiss(const char *path) {
    int k = 0;
    if (row_of(path, &k)) {
        g_hash_table_add(hidden, g_path_get_basename(path));
        save_hidden();
        list_sync();
    } /* else a file from elsewhere: it is just closed */
    GtkListBoxRow *next = row_at(k);
    if (!next && k) next = row_at(k - 1);
    return next ? row_path(next) : NULL;
}

void list_restore(const char *path) {
    char *name = g_path_get_basename(path);
    if (g_hash_table_remove(hidden, name)) save_hidden();
    g_free(name);
}

/* ---- the widget ---- */

static void on_row(GtkListBox *l, GtkListBoxRow *r, gpointer unused) {
    (void)l;
    (void)unused;
    window_open(row_path(r), NULL);
}

static gboolean on_press(GtkWidget *l, GdkEventButton *e, gpointer unused) { /* right click: copy the file's path */
    (void)unused;
    if (e->type != GDK_BUTTON_PRESS || e->button != GDK_BUTTON_SECONDARY) return FALSE;
    GtkListBoxRow *r = gtk_list_box_get_row_at_y(GTK_LIST_BOX(l), e->y);
    if (!r) return FALSE;
    gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), row_path(r), -1);
    window_toast("파일 경로를 복사했습니다");
    return TRUE;
}

GtkWidget *list_new(void) {
    load_hidden();
    workers = g_thread_pool_new(work, NULL, 4, FALSE, NULL);
    GFile *folder = g_file_new_for_path(ed.folder);
    GFileMonitor *monitor = g_file_monitor_directory(folder, G_FILE_MONITOR_NONE, NULL, NULL); /* lives as long as we do */
    if (monitor) g_signal_connect(monitor, "changed", G_CALLBACK(on_folder), NULL);
    g_object_unref(folder);

    list = gtk_list_box_new();
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(list), TRUE);
    gtk_widget_add_events(list, GDK_BUTTON_PRESS_MASK);
    g_signal_connect(list, "row-activated", G_CALLBACK(on_row), NULL);
    g_signal_connect(list, "button-press-event", G_CALLBACK(on_press), NULL);
    GtkWidget *strip = gtk_scrolled_window_new(NULL, NULL);
    gtk_style_context_add_class(gtk_widget_get_style_context(strip), "strip");
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(strip), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(strip), list);
    return strip;
}
