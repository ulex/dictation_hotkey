// Link the real portal adapter to a fake UI, with no GTK display or audio device.
#include "desktop.h"

static gboolean bound, activated, reported;
static int help_count;
void diagnostic(const char *text) {
    if (strstr(text, "ConfigureShortcuts failed: org.freedesktop.DBus.Error.UnknownMethod")) reported = TRUE;
}
void shortcut_help(const char *message, gboolean registered, gboolean open_settings) {
    g_assert_true(*message != 0);
    // Pending, unsupported v1, accepted v2, then a closed shortcut session.
    g_assert_cmpint(registered, ==, help_count == 1 || help_count == 2);
    g_assert_cmpint(open_settings, ==, help_count == 1 || help_count == 3);
    help_count++;
}
void dispatch(enum Action action) { activated = action == TOGGLE; }
void shortcut_status(const char *text) { bound = !strcmp(text, "Global shortcut: Ctrl+Alt+D"); }
void insertion_status(const char *text, gboolean pending) {}
void dh_ui_error(const char *text) { g_error("%s", text); }
void login_status(gboolean enabled) { g_assert_not_reached(); }
gboolean terminal_paste(void) { return FALSE; }

int main(void) {
    if (!g_getenv("DH_MOCK_PORTAL")) return 1;
    g_autoptr(GDBusConnection) bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    g_assert_nonnull(bus);
    portal_init(bus);
    portal_shortcuts(TRUE);
    g_assert_cmpint(help_count, ==, 0); // Never launch Settings automatically at startup.
    configure_shortcut();
    while (!activated) g_main_context_iteration(NULL, TRUE);
    g_assert_true(bound);
    configure_shortcut();
    g_assert_true(reported);
    g_assert_true(bound); // Unsupported configuration must preserve the hotkey.
    configure_shortcut();
    while (bound) g_main_context_iteration(NULL, TRUE);
    configure_shortcut();
    g_assert_cmpint(help_count, ==, 4);
    g_assert_false(dh_can_insert());
    g_assert_cmpint(portal_output("not authorized", 0), !=, 0);
    toggle_insertion();
    while (!dh_can_insert()) g_main_context_iteration(NULL, TRUE);
    g_assert_cmpint(portal_output("Hello 🎤", 0), ==, 0);
    g_assert_cmpint(dh_paste_state(), ==, 1);
    while (dh_can_insert()) g_main_context_iteration(NULL, TRUE);
    g_assert_cmpint(dh_paste_state(), ==, 0);
    g_assert_cmpint(portal_output("permission revoked", 0), !=, 0);
    return 0;
}
