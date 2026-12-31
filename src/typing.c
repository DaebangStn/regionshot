/* The text view only takes the keys (it knows input methods, selection, clipboard) and is itself invisible: what is
 * typed is drawn by the same code as finished text, so nothing moves when typing ends. */
#include "typing.h"

#include <math.h>
#include <string.h>

#include "canvas.h"

static GtkWidget *view;
static GtkCssProvider *css;
static P at;
static int item = -1;
static char *preedit; /* the syllable being composed */

gboolean typing(void) { return view != NULL; }
gboolean typing_has_focus(void) { return view && gtk_widget_has_focus(view); }
int typing_item(void) { return view ? item : -1; }

static double size_now(void) { return item >= 0 ? doc_item(ed.doc, item)->size : ed.style[TEXT].size; }

typedef struct {
    char *text; /* with the syllable being composed */
    int caret, from, to; /* from .. to: selected, or being composed; all in bytes */
} Typed;

static Typed typed(void) {
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    GtkTextIter begin, end, caret, bound;
    gtk_text_buffer_get_bounds(buffer, &begin, &end);
    gtk_text_buffer_get_iter_at_mark(buffer, &caret, gtk_text_buffer_get_insert(buffer));
    gtk_text_buffer_get_iter_at_mark(buffer, &bound, gtk_text_buffer_get_selection_bound(buffer));
    char *before = gtk_text_buffer_get_text(buffer, &begin, &caret, FALSE);
    char *after = gtk_text_buffer_get_text(buffer, &caret, &end, FALSE);
    char *selection = gtk_text_buffer_get_text(buffer, &begin, &bound, FALSE);
    int here = strlen(before), other = strlen(selection), composing = preedit ? strlen(preedit) : 0;
    Typed t = {.text = g_strconcat(before, preedit ? preedit : "", after, NULL), .caret = here + composing};
    t.from = composing ? here : MIN(here, other);
    t.to = composing ? here + composing : MAX(here, other);
    g_free(before);
    g_free(after);
    g_free(selection);
    return t;
}

void typing_draw(cairo_t *cr) {
    if (!view) return;
    Typed t = typed();
    double size = size_now();
    PangoLayout *l = text_layout(cr, t.text, size);
    double y = at.y + text_top(l, size);
    if (t.to > t.from) {
        PangoAttrList *attrs = pango_attr_list_new();
        PangoAttribute *mark = pango_attr_background_new(0x0a0a, 0x8484, 0xffff), *alpha = pango_attr_background_alpha_new(0x5000);
        mark->start_index = alpha->start_index = t.from;
        mark->end_index = alpha->end_index = t.to;
        pango_attr_list_insert(attrs, mark);
        pango_attr_list_insert(attrs, alpha);
        pango_layout_set_attributes(l, attrs);
        pango_attr_list_unref(attrs);
    }
    gdk_cairo_set_source_rgba(cr, item >= 0 ? &doc_item(ed.doc, item)->color : &ed.style[TEXT].color);
    cairo_move_to(cr, at.x, y);
    pango_cairo_show_layout(cr, l);

    PangoRectangle r;
    double unit = PANGO_SCALE;
    pango_layout_index_to_pos(l, t.caret, &r);
    cairo_set_source_rgb(cr, 0x0a / 255.0, 0x84 / 255.0, 1);
    cairo_rectangle(cr, at.x + r.x / unit, y + r.y / unit, 1.5 / canvas_unit(), r.height / unit);
    cairo_fill(cr);
    g_object_unref(l);
    g_free(t.text);
}

void typing_place(void) {
    if (!view) return;
    double size = size_now(), unit = canvas_unit();
    char number[G_ASCII_DTOSTR_BUF_SIZE];
    char *rules = g_strdup_printf("textview, textview text, textview text selection { background: transparent; color: transparent; "
                                  "caret-color: transparent; font-family: Sans; font-weight: bold; font-size: %spx; }",
                                  g_ascii_formatd(number, sizeof number, "%.2f", size * unit));
    gtk_css_provider_load_from_data(css, rules, -1, NULL);
    g_free(rules);
    P q = canvas_from_image(at);
    gtk_layout_move(canvas_layout(), view, round(q.x), round(q.y));

    /* A text view does not grow with its text by itself; the 4 letters of room keep it from scrolling before it has. */
    Typed t = typed();
    Item *like = item_new(TEXT, at, &ed.style[TEXT].color, size, FALSE);
    like->text = t.text;
    Box b = item_box(like);
    item_free(like);
    gtk_widget_set_size_request(view, (b.w + 4 * size) * unit, b.h * unit);
    gtk_widget_queue_draw(GTK_WIDGET(canvas_layout()));
}

static void unscroll(GtkWidget *v) {
    gtk_adjustment_set_value(gtk_scrollable_get_hadjustment(GTK_SCROLLABLE(v)), 0);
    gtk_adjustment_set_value(gtk_scrollable_get_vadjustment(GTK_SCROLLABLE(v)), 0);
}

static void on_preedit(GtkTextView *v, const char *s, gpointer unused) {
    (void)v;
    (void)unused;
    g_free(preedit);
    preedit = g_strdup(s);
    typing_place();
}

void typing_begin(P where, int existing) {
    item = ed.selected = existing;
    at = where;
    css = gtk_css_provider_new();
    view = gtk_text_view_new();
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    gtk_style_context_add_provider(gtk_widget_get_style_context(view), GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_USER);
    gtk_layout_put(canvas_layout(), view, 0, 0);
    if (existing >= 0) gtk_text_buffer_set_text(buffer, doc_item(ed.doc, existing)->text, -1);
    g_signal_connect_after(view, "size-allocate", G_CALLBACK(unscroll), NULL);
    g_signal_connect(view, "preedit-changed", G_CALLBACK(on_preedit), NULL);
    g_signal_connect(buffer, "changed", G_CALLBACK(typing_place), NULL);
    g_signal_connect(buffer, "mark-set", G_CALLBACK(typing_place), NULL); /* the caret */
    typing_place();
    gtk_widget_show(view);
    gtk_widget_grab_focus(view);
    window_refresh();
}

static void keep(const char *text) {
    if (item < 0) {
        if (!*text) return;
        doc_remember(ed.doc, NULL);
        Item *i = item_new(TEXT, at, &ed.style[TEXT].color, ed.style[TEXT].size, FALSE);
        i->text = g_strdup(text);
        g_ptr_array_add(ed.doc->now->items, i);
        ed.selected = ed.doc->now->items->len - 1;
        return;
    }
    if (!strcmp(text, doc_item(ed.doc, item)->text)) return;
    doc_remember(ed.doc, NULL);
    if (*text) {
        Item *i = doc_item(ed.doc, item);
        g_free(i->text);
        i->text = g_strdup(text);
    } else { /* all of it deleted */
        g_ptr_array_remove_index(ed.doc->now->items, item);
        ed.selected = -1;
    }
}

void typing_end(void) {
    if (!view) return;
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    GtkTextIter begin, end;
    if (preedit && *preedit) gtk_text_buffer_insert_at_cursor(buffer, preedit, -1); /* a syllable not finished yet */
    gtk_text_buffer_get_bounds(buffer, &begin, &end);
    char *text = g_strchomp(gtk_text_buffer_get_text(buffer, &begin, &end, FALSE));
    GtkWidget *gone = view;
    view = NULL; /* first: destroying it calls back here */
    gtk_widget_destroy(gone);
    g_clear_object(&css);
    g_clear_pointer(&preedit, g_free);
    keep(text);
    g_free(text);
    canvas_focus();
    window_refresh();
}
