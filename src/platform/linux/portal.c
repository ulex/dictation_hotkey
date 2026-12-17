// GNOME Wayland: use the desktop's consent dialogs, never grab input devices.
#include "desktop.h"
#include <gio/gunixoutputstream.h>
#include <gio/gunixfdlist.h>

#define BUS "org.freedesktop.portal.Desktop"
#define PATH "/org/freedesktop/portal/desktop"
#define PORTAL "org.freedesktop.portal."
#define KEYS PORTAL "GlobalShortcuts"
#define REMOTE PORTAL "RemoteDesktop"
#define CLIP PORTAL "Clipboard"

static GDBusConnection *bus;
static char *shortcuts, *remote;
static gboolean ready;
static GBytes *selection;
static gint64 paste_deadline;
static const char *formats[] = { "text/plain;charset=utf-8", "text/plain", "UTF8_STRING", NULL };

enum Step { CREATE_KEYS, BIND, CREATE_INPUT, SELECT_INPUT, START_INPUT, LOGIN, STEPS };
static char *requests[STEPS];

// Methods return request object paths immediately. Consent is asynchronous:
// subscribe before calling, then match the Response on the GTK main context.
static GVariant *call(const char *interface, const char *method, GVariant *args) {
    g_autoptr(GError) error = NULL;
    GVariant *result = g_dbus_connection_call_sync(bus, BUS, PATH, interface, method, args, NULL,
                                                   G_DBUS_CALL_FLAGS_NONE, 1500, NULL, &error);
    // Only report shortcut setup calls here: clipboard/keyboard calls can be
    // inside a Rust controller callback and must not re-enter it.
    if (!result && (!strcmp(interface, KEYS) || !strcmp(method, "Register"))) {
        g_autofree char *name = g_dbus_error_get_remote_error(error);
        g_autofree char *message = g_strdup_printf("%s.%s failed: %s (%d)", interface, method,
                                                   name ? name : g_quark_to_string(error->domain), error->code);
        diagnostic(message);
    }
    return result;
}
static void close_session(char **handle) {
    if (*handle) g_dbus_connection_call(bus, BUS, *handle, PORTAL "Session", "Close", NULL,
        NULL, G_DBUS_CALL_FLAGS_NONE, 1500, NULL, NULL, NULL);
    g_clear_pointer(handle, g_free);
}
static void disable_input(void) {
    ready = FALSE;
    if (paste_deadline) paste_deadline = -1;
    close_session(&remote);
    g_clear_pointer(&selection, g_bytes_unref);
    insertion_status("Clipboard only", FALSE);
}
static void failed(enum Step step) {
    if (step == LOGIN) {
        dh_ui_error("GNOME did not approve the login change.");
    } else if (step <= BIND) {
        g_clear_pointer(&requests[BIND], g_free);
        close_session(&shortcuts);
        shortcut_status("Global shortcut not registered. Configure a custom shortcut below.");
    } else {
        disable_input();
        insertion_status("Keyboard and clipboard permission required for paste", FALSE);
    }
}
static void request(enum Step step, const char *method, GVariant *args) {
    const char *interface = step == LOGIN ? PORTAL "Background" : (step <= BIND ? KEYS : REMOTE);
    g_autoptr(GVariant) result = call(interface, method, args);
    if (!result) { failed(step); return; }
    g_variant_get(result, "(o)", &requests[step]);
}
static void create_session(enum Step step) {
    g_autofree char *token = g_strdup_printf("dh%u", g_random_int());
    GVariantBuilder options;
    g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&options, "{sv}", "session_handle_token", g_variant_new_string(token));
    request(step, "CreateSession", g_variant_new("(a{sv})", &options));
}
static void show_binding(GVariant *list) {
    const char *trigger = NULL;
    if (list && g_variant_n_children(list)) {
        g_autoptr(GVariant) pair = g_variant_get_child_value(list, 0);
        g_autoptr(GVariant) info = g_variant_get_child_value(pair, 1);
        g_variant_lookup(info, "trigger_description", "&s", &trigger);
        if (trigger && *trigger) {
            g_autofree char *label = g_strdup_printf("Global shortcut: %s", trigger);
            shortcut_status(label);
            return;
        }
    }
    shortcut_status("Choose a shortcut in GNOME Settings → Apps");
}
static void response(enum Step step, GVariant *data) {
    GVariantBuilder options;
    switch (step) {
    case CREATE_KEYS: {
        if (!g_variant_lookup(data, "session_handle", "s", &shortcuts)) { failed(step); break; }
        GVariantBuilder bindings;
        g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_init(&bindings, G_VARIANT_TYPE("a(sa{sv})"));
        g_variant_builder_add(&options, "{sv}", "description", g_variant_new_string("Toggle dictation"));
        g_variant_builder_add(&options, "{sv}", "preferred_trigger", g_variant_new_string("CTRL+ALT+d"));
        g_variant_builder_add(&bindings, "(sa{sv})", "toggle", &options);
        request(BIND, "BindShortcuts", g_variant_new("(oa(sa{sv})sa{sv})", shortcuts, &bindings, "", NULL));
        break;
    }
    case BIND: {
        g_autoptr(GVariant) list = g_variant_lookup_value(data, "shortcuts", G_VARIANT_TYPE("a(sa{sv})"));
        show_binding(list);
        break;
    }
    case CREATE_INPUT:
        if (!g_variant_lookup(data, "session_handle", "s", &remote)) { failed(step); break; }
        g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_add(&options, "{sv}", "types", g_variant_new_uint32(1)); // keyboard only
        request(SELECT_INPUT, "SelectDevices", g_variant_new("(oa{sv})", remote, &options));
        break;
    case SELECT_INPUT: {
        if (!remote) break;
        g_autoptr(GVariant) result = call(CLIP, "RequestClipboard", g_variant_new("(oa{sv})", remote, NULL));
        if (!result) { failed(step); break; }
        request(START_INPUT, "Start", g_variant_new("(osa{sv})", remote, "", NULL));
        break;
    }
    case START_INPUT: {
        guint devices = 0;
        gboolean clipboard = FALSE;
        g_variant_lookup(data, "devices", "u", &devices);
        g_variant_lookup(data, "clipboard_enabled", "b", &clipboard);
        if (!remote || !(devices & 1) || !clipboard) { failed(step); break; }
        ready = TRUE;
        insertion_status("Automatic paste enabled for this session", FALSE);
        break;
    }
    case LOGIN: {
        gboolean enabled = FALSE;
        if (g_variant_lookup(data, "autostart", "b", &enabled)) login_status(enabled);
        else failed(step);
        break;
    }
    default: break;
    }
}
void configure_shortcut(void) {
    if (requests[CREATE_KEYS] || requests[BIND]) {
        shortcut_help("Waiting for GNOME to finish registering the shortcut.", FALSE, FALSE);
        return;
    }
    if (!shortcuts) {
        shortcut_help("The shortcut portal is unavailable or permission was declined.", FALSE, TRUE);
        return;
    }
    // GlobalShortcuts v1 can bind and activate shortcuts, but only v2 has
    // ConfigureShortcuts. Don't destroy a working binding to reconfigure it.
    g_autoptr(GVariant) result = call(KEYS, "ConfigureShortcuts", g_variant_new("(osa{sv})", shortcuts, "", NULL));
    if (!result) {
        shortcut_help("The portal could not open the shortcut editor.", TRUE, TRUE);
        return;
    }
    // A successful reply only acknowledges the request, not that a dialog appeared.
    shortcut_help("Shortcut editor requested. If no dialog appears, use Settings.", TRUE, FALSE);
}
void toggle_insertion(void) {
    if (ready) { disable_input(); return; }
    insertion_status("Waiting for GNOME permission…", TRUE);
    create_session(CREATE_INPUT);
}
void request_login(gboolean enabled) {
    if (requests[LOGIN]) return;
    GVariantBuilder options;
    const char *argv[] = { "DictationHotkey", "--background", NULL };
    g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&options, "{sv}", "reason", g_variant_new_string("Listen for the dictation shortcut"));
    g_variant_builder_add(&options, "{sv}", "autostart", g_variant_new_boolean(enabled));
    g_variant_builder_add(&options, "{sv}", "commandline", g_variant_new_strv(argv, -1));
    request(LOGIN, "RequestBackground", g_variant_new("(sa{sv})", "", &options));
}

// A reader can stall or disappear. Never block GTK writing to a clipboard pipe,
// and keep a snapshot until that reader finishes, even if a new delta arrives.
typedef struct {
    char *session;
    guint serial;
    GBytes *bytes;
    GCancellable *cancel;
    guint timer;
} Transfer;
static guint active;
static void write_done(const char *session, guint serial, gboolean success) {
    g_dbus_connection_call(bus, BUS, PATH, CLIP, "SelectionWriteDone",
        g_variant_new("(oub)", session, serial, success), NULL, G_DBUS_CALL_FLAGS_NONE, 1500, NULL, NULL, NULL);
}
static gboolean timeout(gpointer user) {
    Transfer *transfer = user;
    transfer->timer = 0;
    g_cancellable_cancel(transfer->cancel);
    return G_SOURCE_REMOVE;
}
static void written(GObject *stream, GAsyncResult *result, gpointer user) {
    Transfer *transfer = user;
    gboolean ok = g_output_stream_write_all_finish(G_OUTPUT_STREAM(stream), result, NULL, NULL);
    g_output_stream_close(G_OUTPUT_STREAM(stream), NULL, NULL);
    write_done(transfer->session, transfer->serial, ok);
    if (transfer->bytes == selection && paste_deadline > 0) paste_deadline = ok ? 0 : -1;
    if (transfer->timer) g_source_remove(transfer->timer);
    g_object_unref(transfer->cancel);
    g_bytes_unref(transfer->bytes);
    g_free(transfer->session);
    g_free(transfer);
    active--;
}
static void transfer_selection(GVariant *args) {
    const char *session, *mime;
    guint serial;
    g_variant_get(args, "(&o&su)", &session, &mime, &serial);
    if (g_strcmp0(session, remote)) return;
    if (!selection || active >= 4 || !g_strv_contains(formats, mime)) {
        write_done(session, serial, FALSE);
        return;
    }
    g_autoptr(GUnixFDList) fds = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_with_unix_fd_list_sync(bus, BUS, PATH, CLIP,
        "SelectionWrite", g_variant_new("(ou)", session, serial), G_VARIANT_TYPE("(h)"),
        G_DBUS_CALL_FLAGS_NONE, 1500, NULL, &fds, NULL, NULL);
    int index = -1;
    if (reply) g_variant_get(reply, "(h)", &index);
    int fd = fds && index >= 0 ? g_unix_fd_list_get(fds, index, NULL) : -1;
    if (fd < 0) { write_done(session, serial, FALSE); return; }
    active++;
    Transfer *transfer = g_new0(Transfer, 1);
    transfer->session = g_strdup(session);
    transfer->serial = serial;
    transfer->bytes = g_bytes_ref(selection);
    transfer->cancel = g_cancellable_new();
    transfer->timer = g_timeout_add_seconds(5, timeout, transfer);
    g_autoptr(GOutputStream) stream = g_unix_output_stream_new(fd, TRUE);
    g_output_stream_write_all_async(stream, g_bytes_get_data(selection, NULL), g_bytes_get_size(selection),
                                    G_PRIORITY_DEFAULT, transfer->cancel, written, transfer);
}

static void signal_received(GDBusConnection *conn, const char *sender, const char *path,
                            const char *iface, const char *name, GVariant *args, gpointer user) {
    if (!strcmp(iface, PORTAL "Request")) {
        for (int step = 0; step < STEPS; step++) {
            if (g_strcmp0(path, requests[step])) continue;
            g_clear_pointer(&requests[step], g_free);
            guint code;
            g_autoptr(GVariant) data = NULL;
            g_variant_get(args, "(u@a{sv})", &code, &data);
            if (code && step <= BIND) {
                g_autofree char *message = g_strdup_printf("GlobalShortcuts.%s response: %u",
                    step == BIND ? "BindShortcuts" : "CreateSession", code);
                diagnostic(message);
            }
            if (code) failed(step); else response(step, data);
            return;
        }
    } else if (!strcmp(iface, PORTAL "Session")) {
        if (!g_strcmp0(path, remote)) disable_input();
        if (!g_strcmp0(path, shortcuts)) {
            diagnostic("GNOME closed the global shortcut session.");
            failed(BIND);
        }
    } else if (!strcmp(iface, CLIP)) {
        transfer_selection(args);
    } else if (!strcmp(iface, KEYS)) {
        const char *session;
        g_variant_get_child(args, 0, "&o", &session);
        if (g_strcmp0(shortcuts, session)) return;
        if (!strcmp(name, "Activated")) {
            const char *id;
            g_variant_get_child(args, 1, "&s", &id);
            if (!strcmp(id, "toggle")) dispatch(TOGGLE);
        }
        if (!strcmp(name, "ShortcutsChanged")) {
            g_autoptr(GVariant) list = g_variant_get_child_value(args, 1);
            show_binding(list);
        }
    }
}
void portal_register(GDBusConnection *connection) {
    bus = connection;
    g_autoptr(GVariant) registered = call("org.freedesktop.host.portal.Registry", "Register",
                                          g_variant_new("(sa{sv})", APP_ID, NULL));
}
void portal_init(GDBusConnection *connection) {
    bus = connection;
    const char *interfaces[] = { PORTAL "Request", PORTAL "Session", KEYS, CLIP };
    const char *signals[] = { "Response", "Closed", NULL, "SelectionTransfer" };
    for (guint i = 0; i < G_N_ELEMENTS(interfaces); i++)
        g_dbus_connection_signal_subscribe(bus, BUS, interfaces[i], signals[i], NULL, NULL,
            G_DBUS_SIGNAL_FLAGS_NONE, signal_received, NULL, NULL);
}
void portal_shortcuts(gboolean enabled) {
    if (enabled) {
        if (!shortcuts && !requests[CREATE_KEYS]) create_session(CREATE_KEYS);
        return;
    }
    for (int step = CREATE_KEYS; step <= BIND; step++) {
        if (!requests[step]) continue;
        g_dbus_connection_call(bus, BUS, requests[step], PORTAL "Request", "Close", NULL,
            NULL, G_DBUS_CALL_FLAGS_NONE, 1500, NULL, NULL, NULL);
        g_clear_pointer(&requests[step], g_free);
    }
    close_session(&shortcuts);
}

int dh_can_insert(void) { return ready; }
static gboolean key(gint symbol, gboolean down) {
    g_autoptr(GVariant) reply = call(REMOTE, "NotifyKeyboardKeysym",
        g_variant_new("(oa{sv}iu)", remote, NULL, symbol, (guint)down));
    return reply != NULL;
}
// Do not replace an advertised chunk until a clipboard reader has requested it.
int dh_paste_state(void) {
    if (!paste_deadline) return 0;
    if (g_get_monotonic_time() < paste_deadline) return 1;
    paste_deadline = 0;
    return -1;
}
int portal_output(const char *text, int mode) {
    if (ready) {
        GVariantBuilder options;
        g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_add(&options, "{sv}", "mime_types", g_variant_new_strv(formats, -1));
        g_autoptr(GVariant) reply = call(CLIP, "SetSelection", g_variant_new("(oa{sv})", remote, &options));
        if (reply) {
            g_clear_pointer(&selection, g_bytes_unref);
            selection = g_bytes_new(text, strlen(text));
            if (mode == 2) return 0;
            gboolean shift = terminal_paste();
            gboolean ok = key(GDK_KEY_Control_L, TRUE);
            if (shift && ok) ok = key(GDK_KEY_Shift_L, TRUE);
            if (ok) {
                ok = key(GDK_KEY_v, TRUE);
                ok &= key(GDK_KEY_v, FALSE);
            }
            if (shift) ok &= key(GDK_KEY_Shift_L, FALSE);
            ok &= key(GDK_KEY_Control_L, FALSE);
            if (ok) {
                paste_deadline = g_get_monotonic_time() + 2 * G_USEC_PER_SEC;
                return 0;
            }
        }
        disable_input();
    }
    // Never synthesize paste against an unverified, possibly stale, clipboard.
    if (mode != 2) return 1;
    gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), text, -1);
    // Compositors may ignore background selection changes without an input serial.
    // Always offer the focused Copy Last Text button when we cannot confirm it.
    GtkWindow *window = gtk_application_get_active_window(GTK_APPLICATION(g_application_get_default()));
    return !window || !gtk_window_is_active(window);
}
