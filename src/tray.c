/* The tray icon: org.kde.StatusNotifierItem and its com.canonical.dbusmenu, spoken directly over D-Bus. */
#include <string.h>

#include "editor.h"
#include "ipc.h"

enum { M_ROOT, M_AREA, M_WINDOW, M_SCREEN, M_ALL, M_LINE, M_OPEN, M_QUIT, N_MENU };
static const struct {
    const char *label, *command; /* command: what regionshot is told to do */
    int message;
} MENU[N_MENU] = {
    [M_AREA] = {"영역 캡처", "area", MSG_AREA},
    [M_WINDOW] = {"창 캡처", "window", MSG_WINDOW},
    [M_SCREEN] = {"화면 하나 캡처", "screen", MSG_SCREEN},
    [M_ALL] = {"전체 화면 캡처", "all", MSG_ALL},
    [M_OPEN] = {"편집 창 열기", NULL, 0},
    [M_QUIT] = {"종료", NULL, 0},
};

static const char TRAY_XML[] =
    "<node><interface name='org.kde.StatusNotifierItem'>"
    "<property name='Category' type='s' access='read'/><property name='Id' type='s' access='read'/>"
    "<property name='Title' type='s' access='read'/><property name='Status' type='s' access='read'/>"
    "<property name='IconName' type='s' access='read'/><property name='Menu' type='o' access='read'/>"
    "<property name='ItemIsMenu' type='b' access='read'/>"
    "<method name='Activate'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
    "<method name='SecondaryActivate'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
    "</interface><interface name='com.canonical.dbusmenu'>"
    "<property name='Version' type='u' access='read'/><property name='TextDirection' type='s' access='read'/>"
    "<property name='Status' type='s' access='read'/><property name='IconThemePath' type='as' access='read'/>"
    "<method name='GetLayout'><arg type='i' direction='in'/><arg type='i' direction='in'/><arg type='as' direction='in'/>"
    "<arg type='u' direction='out'/><arg type='(ia{sv}av)' direction='out'/></method>"
    "<method name='GetGroupProperties'><arg type='ai' direction='in'/><arg type='as' direction='in'/><arg type='a(ia{sv})' direction='out'/></method>"
    "<method name='Event'><arg type='i' direction='in'/><arg type='s' direction='in'/><arg type='v' direction='in'/><arg type='u' direction='in'/></method>"
    "<method name='AboutToShow'><arg type='i' direction='in'/><arg type='b' direction='out'/></method>"
    "</interface></node>";

/* ---- what it does ---- */

static gboolean start_capture(gpointer id) {
    int k = GPOINTER_TO_INT(id);
    if (!ipc_tell(CAPTURE_SOCKET, &(Message){.what = MENU[k].message}, -1))
        start_program("regionshot", MENU[k].command); /* it is not running: the command starts it */
    return G_SOURCE_REMOVE;
}

static void quit(void) { /* the capture process as well */
    ipc_tell(CAPTURE_SOCKET, &(Message){.what = MSG_QUIT}, -1);
    style_save();
    g_application_quit(G_APPLICATION(ed.app));
}

static void on_menu(int id) {
    enum { MENU_FADES_MS = 300 }; /* it would be in the picture */
    if (id >= M_AREA && id <= M_ALL) g_timeout_add(MENU_FADES_MS, start_capture, GINT_TO_POINTER(id));
    else if (id == M_OPEN) window_show(NULL, NULL, 0);
    else if (id == M_QUIT) quit();
}

/* ---- the menu, as the tray asks for it ---- */

static GVariant *menu_properties(int id) {
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
    if (id == M_ROOT) g_variant_builder_add(&b, "{sv}", "children-display", g_variant_new_string("submenu"));
    else if (id == M_LINE) g_variant_builder_add(&b, "{sv}", "type", g_variant_new_string("separator"));
    else g_variant_builder_add(&b, "{sv}", "label", g_variant_new_string(MENU[id].label));
    return g_variant_builder_end(&b);
}

static GVariant *menu_layout(int parent) {
    GVariantBuilder children;
    g_variant_builder_init(&children, G_VARIANT_TYPE("av"));
    for (int k = M_AREA; parent == M_ROOT && k < N_MENU; k++)
        g_variant_builder_add(&children, "v", g_variant_new("(i@a{sv}av)", k, menu_properties(k), NULL));
    return g_variant_new("(u(i@a{sv}av))", 1, parent, menu_properties(CLAMP(parent, 0, N_MENU - 1)), &children);
}

static GVariant *menu_group(GVariant *args) {
    GVariantBuilder all;
    GVariantIter *ids;
    int id;
    g_variant_get(args, "(aias)", &ids, NULL);
    g_variant_builder_init(&all, G_VARIANT_TYPE("a(ia{sv})"));
    while (g_variant_iter_next(ids, "i", &id))
        if (id >= 0 && id < N_MENU) g_variant_builder_add(&all, "(i@a{sv})", id, menu_properties(id));
    g_variant_iter_free(ids);
    return g_variant_new("(a(ia{sv}))", &all);
}

static void on_call(GDBusConnection *bus, const char *from, const char *path, const char *interface, const char *method,
                    GVariant *args, GDBusMethodInvocation *call, gpointer unused) {
    (void)bus;
    (void)from;
    (void)path;
    (void)interface;
    (void)unused;
    GVariant *answer = NULL;
    int id = -1;
    if (!strcmp(method, "GetLayout")) {
        g_variant_get_child(args, 0, "i", &id);
        answer = menu_layout(id);
    } else if (!strcmp(method, "GetGroupProperties")) answer = menu_group(args);
    else if (!strcmp(method, "AboutToShow")) answer = g_variant_new("(b)", FALSE);
    else if (!strcmp(method, "Event")) {
        const char *kind;
        g_variant_get_child(args, 0, "i", &id);
        g_variant_get_child(args, 1, "&s", &kind);
        if (strcmp(kind, "clicked")) id = -1;
    }
    gboolean event = !strcmp(method, "Event"); /* `call` is gone once it is answered */
    if (!strcmp(method, "Activate")) id = M_OPEN;
    else if (!strcmp(method, "SecondaryActivate")) id = M_AREA;
    else if (!event) id = -1;
    g_dbus_method_invocation_return_value(call, answer);
    if (id == M_AREA && !event) start_capture(GINT_TO_POINTER(M_AREA)); /* no menu to wait for */
    else if (id >= 0) on_menu(id);
}

static GVariant *on_get(GDBusConnection *bus, const char *from, const char *path, const char *interface, const char *name,
                        GError **error, gpointer unused) {
    (void)bus;
    (void)from;
    (void)path;
    (void)error;
    (void)unused;
    if (!strcmp(name, "Menu")) return g_variant_new_object_path("/StatusNotifierItem/Menu");
    if (!strcmp(name, "ItemIsMenu")) return g_variant_new_boolean(FALSE);
    if (!strcmp(name, "Version")) return g_variant_new_uint32(3);
    if (!strcmp(name, "IconThemePath")) return g_variant_new_strv(NULL, 0);
    if (!strcmp(name, "Category")) return g_variant_new_string("ApplicationStatus");
    if (!strcmp(name, "IconName")) return g_variant_new_string("applets-screenshooter-symbolic");
    if (!strcmp(name, "TextDirection")) return g_variant_new_string("ltr");
    if (!strcmp(name, "Status")) return g_variant_new_string(strstr(interface, "dbusmenu") ? "normal" : "Active");
    return g_variant_new_string(APP_NAME); /* Id, Title */
}

/* ---- finding the tray ---- */

/* Each time one appears: at login it may start after us, and gnome-shell can restart. */
static void on_tray(GDBusConnection *bus, const char *name, const char *owner, gpointer unused) {
    (void)owner;
    (void)unused;
    g_dbus_connection_call(bus, name, "/StatusNotifierWatcher", name, "RegisterStatusNotifierItem",
                           g_variant_new("(s)", "/StatusNotifierItem"), NULL, 0, -1, NULL, NULL, NULL);
}

void tray_start(GDBusConnection *bus) {
    static const GDBusInterfaceVTable table = {.method_call = on_call, .get_property = on_get};
    if (!bus) {
        warn("no D-Bus session, so no tray icon");
        return;
    }
    GDBusNodeInfo *n = g_dbus_node_info_new_for_xml(TRAY_XML, NULL);
    g_dbus_connection_register_object(bus, "/StatusNotifierItem", n->interfaces[0], &table, NULL, NULL, NULL);
    g_dbus_connection_register_object(bus, "/StatusNotifierItem/Menu", n->interfaces[1], &table, NULL, NULL, NULL);
    g_dbus_node_info_unref(n);
    g_bus_watch_name_on_connection(bus, "org.kde.StatusNotifierWatcher", 0, on_tray, NULL, NULL, NULL);
}
