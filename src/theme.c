/* The window's look. */
#include "options.h"

static const char CSS[] =
    "window, .bar, .strip, .strip list { background: #1e1e20; color: #ececee; }"
    ".bar { border: none; box-shadow: none; min-height: 48px; padding: 0 8px; }"
    ".bar button { background: none; border: none; box-shadow: none; border-radius: 8px; min-width: 20px; min-height: 20px; padding: 7px; color: #a8a8ad; }"
    ".bar button:hover { background: #2c2c2f; color: #ffffff; }"
    ".bar button:checked { background: #3a3a3e; color: #ffffff; }"
    ".bar button:disabled { color: #4a4a4e; }"
    ".bar button.main { background: #0a84ff; color: #ffffff; padding: 6px 16px; font-weight: 600; }"
    ".bar button.main:hover { background: #3a9bff; }"
    ".strip { border: none; padding: 4px; }"
    ".strip row { padding: 5px; margin: 2px; border-radius: 10px; background: none; border: 2px solid transparent; }"
    ".strip row label { font-size: 10px; color: #a8a8ad; } .strip row:selected label { color: #ffffff; }"
    ".strip row:hover { background: #2c2c2f; }"
    ".strip row:selected { border-color: #0a84ff; background: none; }"
    ".pill { background: rgba(44, 44, 47, 0.96); border: 1px solid rgba(255, 255, 255, 0.08); border-radius: 22px; padding: 8px 16px; color: #ececee; }"
    ".swatch { min-width: 18px; min-height: 18px; padding: 0; margin: 3px; border-radius: 12px; border: 1px solid rgba(255, 255, 255, 0.25); box-shadow: none; background-image: none; }"
    ".swatch.on { box-shadow: 0 0 0 2px #2c2c2f, 0 0 0 4px #ffffff; }"
    ".pill button.flat { background: none; border: none; box-shadow: none; border-radius: 8px; min-width: 20px; min-height: 20px; padding: 4px; color: #a8a8ad; }"
    ".pill button.flat:hover { background: #3a3a3e; } .pill button.flat:checked { background: #48484c; color: #ffffff; }"
    ".pill scale { padding: 0 4px; } .pill scale trough { min-height: 4px; border: none; border-radius: 2px; background: #55555a; }"
    ".pill scale highlight { background: #ececee; border: none; border-radius: 2px; }"
    ".pill scale slider { min-width: 14px; min-height: 14px; margin: -6px; border: none; border-radius: 8px; background: #ffffff; box-shadow: none; }";

void theme_load(void) {
    GtkCssProvider *p = gtk_css_provider_new();
    GString *s = g_string_new(CSS);
    options_css(s);
    gtk_css_provider_load_from_data(p, s->str, -1, NULL);
    gtk_style_context_add_provider_for_screen(gdk_screen_get_default(), GTK_STYLE_PROVIDER(p), GTK_STYLE_PROVIDER_PRIORITY_USER);
    g_string_free(s, TRUE);
    g_object_unref(p);
    g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", TRUE, NULL);
}
