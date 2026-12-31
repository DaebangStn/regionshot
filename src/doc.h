/* An open capture: its untouched image, the marks on it and a crop. Undo is a stack of copies of that small state. */
#pragma once
#include "base.h"
#include "item.h"

typedef struct {
    GPtrArray *items; /* of Item, the topmost last */
    Box crop;
} State;

typedef struct {
    char *path;
    cairo_surface_t *image; /* RGB24; only while the document is on the canvas */
    State *now;
    GQueue undo, redo; /* of State */
    const void *change; /* see doc_remember */
    gboolean sole;      /* the image here is the only one: its file has been saved over, or could not be written */
    gboolean changed;   /* and there are marks, or all of it, that no file has */
} Doc;

cairo_surface_t *image_load(const char *path);            /* NULL: it cannot */
cairo_surface_t *image_shrunk(cairo_surface_t *image, double scale, int w, int h); /* see image_shrink */
cairo_surface_t *image_from_shared(int fd, int w, int h); /* the same; takes fd over */

/* Opens a capture. image: its pixels, or NULL to load the file; taken over. Marks made earlier are still there.
 * NULL: the file cannot be read. */
Doc *doc_open(const char *path, cairo_surface_t *image);
void doc_close(Doc *d); /* off the canvas; its marks are kept until the program ends, if there is a file they belong to */
void doc_not_written(const char *path); /* the capture process could not save it */
gboolean doc_unsaved(const Doc *d);     /* there is no file of it */
GPtrArray *doc_all_unsaved(void);       /* the names of their files, had they been written */
void doc_saved(Doc *d, const char *path); /* to be called when the marked image has been written there */

Item *doc_item(const Doc *d, int k);
/* To be called before each change. Consecutive changes with the same tag (turning a slider) make one undo step; NULL:
 * a step of its own. */
void doc_remember(Doc *d, const void *tag);
gboolean doc_undo(Doc *d);
gboolean doc_redo(Doc *d);
Buf doc_encode(const Doc *d, int dpi); /* as a PNG, marks and crop applied */
