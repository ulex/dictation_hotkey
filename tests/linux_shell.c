// Paired with linux_shell.js on a private session bus, not a live GNOME session.
#include "desktop.h"

static GMainLoop *loop;
static gboolean attached;
void diagnostic(const char *text) { g_error("%s", text); }
gboolean shell_direct(void) { return TRUE; }
int dh_can_insert(void) { return 0; }
int portal_output(const char *text, int mode) { g_assert_not_reached(); }

void shell_changed(gboolean connected) {
    if (!connected) return;
    attached = TRUE;
    g_assert_true(shell_bind("<Control><Alt>d"));
    g_assert_false(shell_bind("invalid"));
    g_assert_false(dh_begin_output()); // no local activation
    shell_status(1); // tell the fixture to simulate a panel activation
}
static void toggle(GSimpleAction *a, GVariant *arg, gpointer data) {
    g_assert_true(attached);
    g_assert_true(dh_begin_output());
    g_assert_true(dh_direct_output());
    // Another session-bus client cannot issue requests even while armed.
    g_autoptr(GDBusConnection) other = g_dbus_connection_new_for_address_sync(
        g_getenv("DBUS_SESSION_BUS_ADDRESS"), G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
        G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION, NULL, NULL, NULL);
    g_autoptr(GError) error = NULL;
    g_autoptr(GVariant) result = g_dbus_connection_call_sync(other,
        "org.gnome.Shell.Extensions.DictationHotkey", "/org/gnome/Shell/Extensions/DictationHotkey",
        "org.gnome.Shell.Extensions.DictationHotkey", "Commit", g_variant_new("(us)", 2, "untrusted"),
        NULL, G_DBUS_CALL_FLAGS_NONE, 1000, NULL, &error);
    g_assert_null(result);
    g_assert_error(error, G_DBUS_ERROR, G_DBUS_ERROR_ACCESS_DENIED);
    g_assert_cmpint(dh_output("café · Привет · 你好 🎤", 0), ==, 0);
    g_assert_cmpint(dh_output("wrong window", 0), !=, 0);
    g_assert_cmpint(dh_output("fallback", 2), ==, 0);
    shell_status(0);
    g_main_loop_quit(loop);
}
int main(void) {
    g_autoptr(GDBusConnection) bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    g_autoptr(GSimpleActionGroup) actions = g_simple_action_group_new();
    const GActionEntry entry = {.name = "toggle", .activate = toggle};
    g_action_map_add_action_entries(G_ACTION_MAP(actions), &entry, 1, NULL);
    g_assert_cmpuint(g_dbus_connection_export_action_group(bus, "/io/github/ulex/DictationHotkey",
        G_ACTION_GROUP(actions), NULL), >, 0);
    g_bus_own_name_on_connection(bus, APP_ID, G_BUS_NAME_OWNER_FLAGS_NONE, NULL, NULL, NULL, NULL);
    loop = g_main_loop_new(NULL, FALSE);
    shell_init(bus, FALSE);
    g_main_loop_run(loop);
    g_dbus_connection_flush_sync(bus, NULL, NULL);
    g_main_loop_unref(loop);
    return 0;
}
