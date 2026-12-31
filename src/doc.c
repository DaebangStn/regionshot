#include "doc.h"

#include <string.h>

#include "ipc.h"
#include "png.h"
#include "shrink.h"

static GHashTable *kept; /* path -> Doc: those with marks, and the one on the canvas */

/* ---- images ---- */

cairo_surface_t *image_load(const char *path) {
    cairo_surface_t *file = cairo_image_surface_create_from_png(path);
    if (cairo_surface_status(file)) {
        cairo_surface_destroy(file);
        return NULL;
    }
    if (cairo_image_surface_get_format(file) == CAIRO_FORMAT_RGB24) return file;
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, cairo_image_surface_get_width(file),
                                                    cairo_image_surface_get_height(file));
    cairo_t *cr = cairo_create(s); /* see-through parts become white */
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_paint(cr);
    cairo_set_source_surface(cr, file, 0, 0);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(file);
    cairo_surface_flush(s);
    return s;
}

cairo_surface_t *image_shrunk(cairo_surface_t *image, double scale, int w, int h) {
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
    image_shrink((const uint32_t *)cairo_image_surface_get_data(image), cairo_image_surface_get_stride(image) / 4,
                 cairo_image_surface_get_width(image), cairo_image_surface_get_height(image), scale,
                 (uint32_t *)cairo_image_surface_get_data(s), cairo_image_surface_get_stride(s) / 4, w, h);
    cairo_surface_mark_dirty(s);
    return s;
}

/* Letting go of a whole screen's pixels takes milliseconds: not now, when the next capture is about to be drawn. */
static gboolean destroy_image(gpointer image) {
    cairo_surface_destroy(image);
    return G_SOURCE_REMOVE;
}
static void drop_image(Doc *d) {
    if (d->image) g_idle_add_full(G_PRIORITY_LOW, destroy_image, g_steal_pointer(&d->image), NULL);
}

static void unshare(void *shared) {
    shared_free(shared);
    g_free(shared);
}

cairo_surface_t *image_from_shared(int fd, int w, int h) {
    static const cairo_user_data_key_t key;
    enum { MOST = 32767 }; /* cairo's limit */
    gboolean sane = w > 0 && h > 0 && w <= MOST && h <= MOST;
    Shared s;
    if (!shared_map(fd, sane ? (size_t)w * h * 4 : 0, &s)) return NULL;
    cairo_surface_t *image = cairo_image_surface_create_for_data(s.p, CAIRO_FORMAT_RGB24, w, h, w * 4);
    cairo_surface_set_user_data(image, &key, g_memdup2(&s, sizeof s), unshare);
    return image;
}

/* ---- states ---- */

static State *state_copy(const State *s) {
    State *copy = g_new(State, 1);
    *copy = (State){g_ptr_array_copy(s->items, item_copy, NULL), s->crop};
    g_ptr_array_set_free_func(copy->items, item_free);
    return copy;
}

static void state_free(gpointer state) {
    State *s = state;
    g_ptr_array_unref(s->items);
    g_free(s);
}

Item *doc_item(const Doc *d, int k) { return d->now->items->pdata[k]; }

void doc_remember(Doc *d, const void *tag) {
    if (!tag || tag != d->change) g_queue_push_tail(&d->undo, state_copy(d->now));
    d->change = tag;
    d->changed = TRUE;
    g_queue_clear_full(&d->redo, state_free);
}

static gboolean step(Doc *d, GQueue *from, GQueue *to) {
    if (g_queue_is_empty(from)) return FALSE;
    g_queue_push_tail(to, d->now);
    d->now = g_queue_pop_tail(from);
    d->change = NULL;
    d->changed = TRUE;
    return TRUE;
}
gboolean doc_undo(Doc *d) { return step(d, &d->undo, &d->redo); }
gboolean doc_redo(Doc *d) { return step(d, &d->redo, &d->undo); }

/* ---- documents ---- */

static void doc_free(gpointer doc) {
    Doc *d = doc;
    g_queue_clear_full(&d->undo, state_free);
    g_queue_clear_full(&d->redo, state_free);
    state_free(d->now);
    drop_image(d);
    g_free(d->path);
    g_free(d);
}

Doc *doc_open(const char *path, cairo_surface_t *image) {
    if (!kept) kept = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, doc_free);
    Doc *d = g_hash_table_lookup(kept, path);
    if (!image && d) image = g_steal_pointer(&d->image);
    if (!image && !(image = image_load(path))) return NULL;
    if (!d) {
        d = g_new0(Doc, 1);
        d->path = g_strdup(path);
        d->now = g_new(State, 1);
        d->now->items = g_ptr_array_new_with_free_func(item_free);
        d->now->crop = (Box){0, 0, cairo_image_surface_get_width(image), cairo_image_surface_get_height(image)};
        g_hash_table_insert(kept, d->path, d);
    }
    drop_image(d);
    d->image = image;
    return d;
}

void doc_close(Doc *d) {
    d->change = NULL;
    if (d->sole && d->changed) return;
    drop_image(d); /* its marks are small, its pixels are in the file */
    gboolean marked = !g_queue_is_empty(&d->undo) || !g_queue_is_empty(&d->redo);
    if (!marked || d->sole || !g_file_test(d->path, G_FILE_TEST_EXISTS)) g_hash_table_remove(kept, d->path);
}

void doc_saved(Doc *d, const char *path) {
    if (!strcmp(path, d->path)) d->sole = TRUE;
    else g_hash_table_remove(kept, path); /* marks made on what was there before */
    d->changed = FALSE;
}

void doc_not_written(const char *path) {
    Doc *d = kept ? g_hash_table_lookup(kept, path) : NULL;
    if (d) d->sole = d->changed = TRUE;
}

gboolean doc_unsaved(const Doc *d) { return d->sole && d->changed && !g_file_test(d->path, G_FILE_TEST_EXISTS); }

GPtrArray *doc_all_unsaved(void) {
    GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
    GHashTableIter it;
    gpointer d;
    if (!kept) return names;
    g_hash_table_iter_init(&it, kept);
    while (g_hash_table_iter_next(&it, NULL, &d))
        if (doc_unsaved(d)) g_ptr_array_add(names, g_path_get_basename(((Doc *)d)->path));
    return names;
}

Buf doc_encode(const Doc *d, int dpi) {
    Box c = d->now->crop;
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, c.w, c.h);
    cairo_t *cr = cairo_create(s);
    cairo_translate(cr, -c.x, -c.y);
    cairo_set_source_surface(cr, d->image, 0, 0);
    cairo_paint(cr);
    for (guint k = 0; k < d->now->items->len; k++) item_draw(cr, doc_item(d, k), d->image);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    Buf png = png_encode((const uint32_t *)cairo_image_surface_get_data(s), cairo_image_surface_get_stride(s) / 4,
                         cairo_image_surface_get_width(s), cairo_image_surface_get_height(s), dpi);
    cairo_surface_destroy(s);
    return png;
}
