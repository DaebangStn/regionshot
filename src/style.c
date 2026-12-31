/* What each tool draws with, kept from one start to the next in ~/.config/regionshot/edit.ini. */
#include "editor.h"

static char *file_path(void) { return g_build_filename(g_get_user_config_dir(), "regionshot", "edit.ini", NULL); }
static void group_of(Tool t, char name[8]) { g_snprintf(name, 8, "%c", TOOLS[t].key); }

void style_load(void) {
    GKeyFile *f = g_key_file_new();
    char *path = file_path(), group[8];
    g_key_file_load_from_file(f, path, 0, NULL); /* none yet: the defaults */
    for (int t = 0; t < N_TOOLS; t++) {
        group_of(t, group);
        char *color = g_key_file_get_string(f, group, "color", NULL);
        double size = g_key_file_get_double(f, group, "size", NULL);
        if (!color || !gdk_rgba_parse(&ed.style[t].color, color)) gdk_rgba_parse(&ed.style[t].color, TOOLS[t].color);
        ed.style[t].size = size > 0 ? CLAMP(size, TOOLS[t].min, TOOLS[t].max) : TOOLS[t].size;
        g_free(color);
    }
    ed.fill = g_key_file_get_boolean(f, "all", "fill", NULL);
    g_key_file_unref(f);
    g_free(path);
}

void style_save(void) {
    GKeyFile *f = g_key_file_new();
    GError *error = NULL;
    char *path = file_path(), *dir = g_path_get_dirname(path), group[8];
    for (int t = 0; t < N_TOOLS; t++) {
        group_of(t, group);
        char *color = gdk_rgba_to_string(&ed.style[t].color);
        g_key_file_set_string(f, group, "color", color);
        g_key_file_set_double(f, group, "size", ed.style[t].size);
        g_free(color);
    }
    g_key_file_set_boolean(f, "all", "fill", ed.fill);
    g_mkdir_with_parents(dir, 0755);
    if (!g_key_file_save_to_file(f, path, &error)) {
        warn("%s", error->message);
        g_error_free(error);
    }
    g_key_file_unref(f);
    g_free(dir);
    g_free(path);
}
