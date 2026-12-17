// Optional GNOME Shell companion. Only send text to the pinned unique peer;
// never broadcast it or route an in-flight session to a replacement extension.
#include "desktop.h"

#define SHELL_NAME "org.gnome.Shell.Extensions.DictationHotkey"
#define SHELL_PATH "/org/gnome/Shell/Extensions/DictationHotkey"

static GDBusConnection *bus;
static char *owner;
static guint discovery, generation, recording_generation, recording_id;
static gboolean sandbox, direct;

static gboolean request(const char *method, GVariant *parameters) {
    g_autoptr(GVariant) result = g_dbus_connection_call_sync(bus, owner, SHELL_PATH, SHELL_NAME,
        method, parameters, G_VARIANT_TYPE("(b)"), G_DBUS_CALL_FLAGS_NO_AUTO_START, 750, NULL, NULL);
    gboolean accepted = FALSE;
    if (result) g_variant_get(result, "(b)", &accepted);
    return accepted;
}

gboolean shell_available(void) { return owner != NULL; }
gboolean shell_bind(const char *shortcut) {
    return owner && request("Bind", g_variant_new("(s)", shortcut));
}
void shell_status(guint state) {
    if (!state) direct = FALSE;
    if (owner) g_dbus_connection_call(bus, owner, SHELL_PATH, SHELL_NAME, "Status",
        g_variant_new("(u)", state), NULL, G_DBUS_CALL_FLAGS_NO_AUTO_START, 750, NULL, NULL, NULL);
}

static void appeared(GDBusConnection *conn, const char *name, const char *peer, gpointer unused) {
    // Native apps can additionally check the Shell's well-known name. Flatpak
    // sees only the companion name, not the general org.gnome.Shell API.
    if (!sandbox) {
        g_autoptr(GVariant) reply = g_dbus_connection_call_sync(conn, "org.freedesktop.DBus",
            "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetNameOwner",
            g_variant_new("(s)", "org.gnome.Shell"), G_VARIANT_TYPE("(s)"),
            G_DBUS_CALL_FLAGS_NONE, 750, NULL, NULL);
        const char *shell = NULL;
        if (reply) g_variant_get(reply, "(&s)", &shell);
        if (g_strcmp0(shell, peer)) {
            diagnostic("Ignoring a companion not owned by GNOME Shell.");
            return;
        }
    }
    g_clear_handle_id(&discovery, g_source_remove);
    owner = g_strdup(peer);
    generation++;
    shell_changed(TRUE);
}
static void vanished(GDBusConnection *conn, const char *name, gpointer unused) {
    if (!owner) return;
    g_clear_pointer(&owner, g_free);
    shell_changed(FALSE);
}
static gboolean standalone(gpointer unused) {
    discovery = 0;
    shell_changed(FALSE);
    return G_SOURCE_REMOVE;
}
void shell_init(GDBusConnection *connection, gboolean flatpak) {
    bus = connection;
    sandbox = flatpak;
    // The extension watches the GtkApplication name; allow it to attach before
    // asking for a second, conflicting binding via GlobalShortcuts.
    discovery = g_timeout_add(750, standalone, NULL);
    g_bus_watch_name_on_connection(bus, SHELL_NAME, G_BUS_NAME_WATCHER_FLAGS_NONE,
                                   appeared, vanished, NULL, NULL);
}

int dh_direct_output(void) { return direct; }
int dh_begin_output(void) {
    direct = owner && shell_direct();
    if (!direct) return dh_can_insert();
    recording_generation = generation;
    recording_id++;
    return request("Begin", g_variant_new("(u)", recording_id));
}
int dh_output(const char *text, int mode) {
    // If the Shell suspended us (e.g. on lock), leave the result in Copy Last
    // Text, not a new peer's clipboard. Explicit Copy is available once idle.
    if (direct && (!owner || recording_generation != generation)) return 1;
    if (mode == 2 && owner)
        return !request("Copy", g_variant_new("(s)", text));
    if (mode == 2 || !direct) return portal_output(text, mode);
    // Never replay a possibly committed chunk on a timeout or transport error.
    return !request("Commit", g_variant_new("(us)", recording_id, text));
}
