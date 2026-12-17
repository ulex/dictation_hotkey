// GTK runs on the main thread. Only dispatch and the timer enter Rust, and no
// adapter callback starts a nested main loop while Rust owns the controller.
#include "desktop.h"
#include <json-glib/json-glib.h>
#include <gio/gdesktopappinfo.h>
#include <dlfcn.h>

static GtkApplication *app;
static GtkWidget *window, *status, *binding, *permission, *enable, *settings;
static GtkWidget *batch, *terminal, *login, *record, *copy, *logs, *log_view;
static GtkWidget *shortcut_hint, *settings_button, *configure, *shortcut_key, *direct, *paste_hint;
static char *saved_key;
static gboolean saved_direct = TRUE;
static guint phase;
static gboolean app_panel;
static const char *fields[] = { "api_key", "model", "offline_model", "base_url" };
static GtkWidget *entries[G_N_ELEMENTS(fields)];
static const char *initial;
static void *context;
static void (*action)(void *, int, const char *);
static gboolean busy, sandbox, use_shift, saved_login, save_ok;
static GObject *indicator;
static void (*set_icon)(GObject *, const char *, const char *);
static void (*set_tray_status)(GObject *, int);

void dispatch(enum Action code) {
    if (busy && (code == SAVE || code == COPY_LAST || code == BATCH)) return;
    if (code == TOGGLE && !busy && gtk_application_get_active_window(app) &&
        gtk_window_is_active(gtk_application_get_active_window(app))) code = CLIPBOARD;
    action(context, code, NULL);
}
static void show_settings(void) {
    gtk_window_present(GTK_WINDOW(window));
}
static void hide_settings(void) { gtk_widget_hide(window); }
void dh_ui_error(const char *text) {
    save_ok = FALSE;
    gtk_label_set_text(GTK_LABEL(status), text);
    show_settings();
}
// Called only from GTK/portal callbacks, never from a Rust-to-GTK call.
void diagnostic(const char *text) {
    g_printerr("Dictation Hotkey: %s\n", text);
    action(context, DIAGNOSTIC, text);
}
void shortcut_status(const char *text) {
    gtk_label_set_text(GTK_LABEL(binding), text);
    gtk_widget_hide(shortcut_hint);
    gtk_widget_hide(settings_button);
}
static void open_settings(void) {
    char *args[] = { "gnome-control-center", app_panel ? "applications" : "keyboard",
                     app_panel ? APP_ID : NULL, NULL };
    g_autoptr(GError) error = NULL;
    if (!g_spawn_async(NULL, args, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, &error)) {
        g_autofree char *message = g_strdup_printf("Could not start GNOME Settings: %s", error->message);
        diagnostic(message);
        gtk_label_set_text(GTK_LABEL(status), "Could not open GNOME Settings. Follow the steps below.");
    }
}
void shortcut_help(const char *message, gboolean registered, gboolean launch) {
    // GNOME's Apps panel can only select an app with an installed desktop file.
    g_autoptr(GDesktopAppInfo) launcher = g_desktop_app_info_new(APP_ID ".desktop");
    app_panel = registered && (sandbox || launcher);
    g_autofree char *help = NULL;
    if (app_panel) {
        help = g_strdup_printf("%s\nSettings → Apps → Dictation Hotkey → Global Shortcuts", message);
    } else {
        g_autofree char *exe = g_file_read_link("/proc/self/exe", NULL);
        g_autofree char *command = sandbox ? g_strdup("flatpak run " APP_ID) :
            g_shell_quote(exe ? exe : "DictationHotkey");
        help = g_strdup_printf("%s\nSettings → Keyboard → View and Customize Shortcuts → Custom Shortcuts. "
                               "Use an unassigned key combination with this command:\n%s --toggle", message, command);
    }
    gtk_label_set_text(GTK_LABEL(shortcut_hint), help);
    gtk_widget_show(shortcut_hint);
    // A Flatpak must not try to launch a host executable. Leave the exact
    // instructions and selectable command visible even without the portal.
    gtk_widget_set_visible(settings_button, !sandbox);
    if (!sandbox && launch) open_settings();
}
void insertion_status(const char *text, gboolean pending) {
    gtk_label_set_text(GTK_LABEL(permission), text);
    gtk_button_set_label(GTK_BUTTON(enable), dh_can_insert() ? "Disable automatic paste" : "Enable automatic paste…");
    gtk_widget_set_sensitive(enable, !pending);
}
gboolean terminal_paste(void) { return use_shift; }
gboolean shell_direct(void) { return saved_direct; }

static void output_controls(void) {
    gboolean show_paste = !shell_available() || !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(direct));
    gtk_widget_set_visible(terminal, show_paste);
    gtk_widget_set_visible(enable, show_paste);
    gtk_widget_set_visible(permission, show_paste);
    gtk_widget_set_visible(paste_hint, show_paste);
}
static gboolean valid_key(guint key, GdkModifierType mods) {
    return (mods & (GDK_CONTROL_MASK | GDK_MOD1_MASK | GDK_SUPER_MASK)) && gtk_accelerator_valid(key, mods);
}
static gboolean capture_key(GtkWidget *widget, GdkEventKey *event, gpointer unused) {
    if (event->keyval == GDK_KEY_Tab || event->keyval == GDK_KEY_ISO_Left_Tab) return FALSE;
    if (event->keyval == GDK_KEY_Escape) {
        gtk_entry_set_text(GTK_ENTRY(widget), saved_key);
        return TRUE;
    }
    GdkModifierType mods = event->state & gtk_accelerator_get_default_mod_mask();
    guint key = gdk_keyval_to_lower(event->keyval);
    if (valid_key(key, mods)) {
        g_autofree char *value = gtk_accelerator_name(key, mods);
        gtk_entry_set_text(GTK_ENTRY(widget), value);
        gtk_label_set_text(GTK_LABEL(status), "Save settings to apply the new shortcut.");
    }
    return TRUE;
}
static void bind_shell(void) {
    shortcut_status(shell_bind(saved_key) ? "GNOME Shell shortcut — focus the field and press a new combination:" :
                            "Shortcut unavailable. Try another Ctrl, Alt or Super combination and save.");
}

// A shell banner does not become the keyboard focus, unlike a new Wayland
// toplevel. Stop remains actionable in the GNOME notification list.
static void notify(const char *text, gboolean recording) {
    g_autoptr(GNotification) notice = g_notification_new("Dictation Hotkey");
    g_notification_set_body(notice, text);
    if (recording) {
        g_notification_set_priority(notice, G_NOTIFICATION_PRIORITY_HIGH);
        g_notification_add_button(notice, "Stop", "app.stop");
    } else g_notification_add_button(notice, "Settings", "app.settings");
    g_application_send_notification(G_APPLICATION(app), "recording", notice);
}
void dh_ui_status(const char *text, int active) {
    if (!app) return; // controller tests run without a display
    gboolean recording = active && g_str_has_prefix(text, "Recording");
    if (!active) phase = 0;
    else if (!strcmp(text, "Processing…")) phase = 2;
    else if (recording && phase != 2) phase = 1;
    shell_status(phase);
    gtk_label_set_text(GTK_LABEL(status), text);
    gtk_widget_set_sensitive(settings, !active);
    gtk_widget_set_sensitive(copy, !active);
    gtk_button_set_label(GTK_BUTTON(record), active ? "Stop" : "Record to clipboard");
    if (indicator) set_icon(indicator, active ? "media-record" : "audio-input-microphone", text);
    if (recording || !active) {
        if (!active && !strcmp(text, "Ready"))
            g_application_withdraw_notification(G_APPLICATION(app), "recording");
        else notify(text, recording);
    } else if (busy && !strcmp(text, "Processing…")) {
        g_application_withdraw_notification(G_APPLICATION(app), "recording");
    }
    busy = active;
}
void dh_ui_log(const char *text) {
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(log_view)), text, -1);
    gtk_window_present(GTK_WINDOW(logs));
}
int dh_ui_config(const char *json) {
    g_autoptr(JsonParser) parser = json_parser_new();
    if (!json_parser_load_from_data(parser, json, -1, NULL)) return 0;
    JsonObject *obj = json_node_get_object(json_parser_get_root(parser));
    const char *value = json_object_get_string_member_with_default(obj, "linux_accelerator", "<Control><Alt>d");
    guint key;
    GdkModifierType mods;
    gtk_accelerator_parse(value, &key, &mods);
    if (!valid_key(key, mods)) value = "<Control><Alt>d";
    if (shell_available() && g_strcmp0(value, saved_key)) {
        if (!shell_bind(value)) {
            shortcut_status("Shortcut unavailable — the previous binding was kept. Try another combination.");
            return 0;
        }
        shortcut_status("GNOME Shell shortcut — focus the field and press a new combination:");
    }
    g_free(saved_key);
    saved_key = g_strdup(value);
    gtk_entry_set_text(GTK_ENTRY(shortcut_key), saved_key);
    saved_direct = json_object_get_boolean_member_with_default(obj, "linux_direct", TRUE);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(direct), saved_direct);
    for (guint i = 0; i < G_N_ELEMENTS(fields); i++)
        gtk_entry_set_text(GTK_ENTRY(entries[i]), json_object_get_string_member(obj, fields[i]));
    use_shift = !strcmp(json_object_get_string_member(obj, "paste_shortcut"), "ctrl_shift_v");
    saved_login = json_object_get_boolean_member(obj, "start_at_login");
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(batch), json_object_get_boolean_member(obj, "offline_mode"));
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(terminal), use_shift);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(login), saved_login);
    save_ok = TRUE;
    gtk_label_set_text(GTK_LABEL(status), "Settings saved");
    return 1;
}
static void save(void) {
    g_autoptr(JsonNode) node = json_node_new(JSON_NODE_OBJECT);
    JsonObject *obj = json_object_new();
    json_node_take_object(node, obj);
    for (guint i = 0; i < G_N_ELEMENTS(fields); i++)
        json_object_set_string_member(obj, fields[i], gtk_entry_get_text(GTK_ENTRY(entries[i])));
    json_object_set_boolean_member(obj, "offline_mode", gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(batch)));
    json_object_set_string_member(obj, "paste_shortcut",
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(terminal)) ? "ctrl_shift_v" : "ctrl_v");
    gboolean start = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(login));
    if (!sandbox) json_object_set_boolean_member(obj, "start_at_login", start);
    if (shell_available()) {
        json_object_set_string_member(obj, "linux_accelerator", gtk_entry_get_text(GTK_ENTRY(shortcut_key)));
        json_object_set_boolean_member(obj, "linux_direct", gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(direct)));
    }
    g_autofree char *patch = json_to_string(node, FALSE);
    save_ok = FALSE;
    action(context, SAVE, patch);
    if (sandbox && save_ok && start != saved_login) request_login(start);
}
void login_status(gboolean enabled) {
    action(context, SAVE, enabled ? "{\"start_at_login\":true}" : "{\"start_at_login\":false}");
}
static void stop_action(GSimpleAction *a, GVariant *v, gpointer data) { dispatch(STOP); }
static void settings_action(GSimpleAction *a, GVariant *v, gpointer data) { show_settings(); }
static void quit(void) {
    g_application_withdraw_notification(G_APPLICATION(app), "recording");
    g_application_quit(G_APPLICATION(app));
}
static void panel_action(GSimpleAction *a, GVariant *v, gpointer data) {
    const char *name = g_action_get_name(G_ACTION(a));
    if (!strcmp(name, "toggle")) dispatch(TOGGLE);
    else if (!strcmp(name, "clipboard") && !busy) dispatch(CLIPBOARD);
    else if (!strcmp(name, "copy-last")) dispatch(COPY_LAST);
    else if (!strcmp(name, "logs")) dispatch(LOGS);
    else if (!strcmp(name, "quit")) quit();
}
static void clicked(GtkWidget *widget, gpointer data) { dispatch(GPOINTER_TO_INT(data)); }
static void toggle_record(void) { dispatch(busy ? STOP : CLIPBOARD); }
static gboolean pressed(GtkWidget *widget, GdkEventKey *key, gpointer unused) {
    if (key->keyval != GDK_KEY_Escape || !busy) return FALSE;
    dispatch(STOP);
    return TRUE;
}
static GtkWidget *add(GtkWidget *box, GtkWidget *child) {
    gtk_box_pack_start(GTK_BOX(box), child, FALSE, FALSE, 0);
    return child;
}
static GtkWidget *label(GtkWidget *box, const char *text) {
    GtkWidget *widget = add(box, gtk_label_new(text));
    gtk_label_set_xalign(GTK_LABEL(widget), 0);
    gtk_label_set_line_wrap(GTK_LABEL(widget), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(widget), 54);
    return widget;
}
static GtkWidget *button(GtkWidget *box, const char *title, GCallback callback, int code) {
    GtkWidget *widget = add(box, gtk_button_new_with_label(title));
    g_signal_connect(widget, "clicked", callback, GINT_TO_POINTER(code));
    return widget;
}
static void tray_unavailable(GDBusConnection *bus, const char *name, gpointer data) {
    if (!shell_available()) diagnostic("No tray host detected. Enable the Dictation Hotkey GNOME Shell extension for a panel icon.");
}
static void tray(void) {
    // GNOME Shell doesn't ship a tray. Use Ayatana if installed, but always
    // provide the same actions from the app window and launcher.
    if (sandbox) {
        diagnostic("Tray integration is available in the native build, not the Flatpak.");
        return;
    }
    g_bus_watch_name_on_connection(g_application_get_dbus_connection(G_APPLICATION(app)),
        "org.kde.StatusNotifierWatcher", G_BUS_NAME_WATCHER_FLAGS_NONE, NULL, tray_unavailable, NULL, NULL);
    void *lib = dlopen("libayatana-appindicator3.so.1", RTLD_LOCAL | RTLD_NOW);
    if (!lib) lib = dlopen("libappindicator3.so.1", RTLD_LOCAL | RTLD_NOW);
    if (!lib) {
        diagnostic("Tray unavailable: install the Ayatana AppIndicator GTK 3 library and restart Dictation Hotkey.");
        return;
    }
    GObject *(*create)(const char *, const char *, int) = dlsym(lib, "app_indicator_new");
    set_tray_status = dlsym(lib, "app_indicator_set_status");
    void (*set_menu)(GObject *, GtkMenu *) = dlsym(lib, "app_indicator_set_menu");
    set_icon = dlsym(lib, "app_indicator_set_icon_full");
    if (create && set_tray_status && set_menu && set_icon)
        indicator = create(APP_ID, "audio-input-microphone", 0);
    if (!indicator) { diagnostic("Tray unavailable: AppIndicator initialization failed."); return; }
    GtkWidget *menu = gtk_menu_new();
    const struct { const char *name; GCallback cb; int code; } actions[] = {
        { "Toggle dictation", G_CALLBACK(clicked), TOGGLE },
        { "Record to clipboard", G_CALLBACK(clicked), CLIPBOARD },
        { "Stop", G_CALLBACK(clicked), STOP },
        { "Copy last text", G_CALLBACK(clicked), COPY_LAST },
        { "Switch realtime / batch", G_CALLBACK(clicked), BATCH },
        { "Settings", G_CALLBACK(show_settings), 0 },
        { "Logs", G_CALLBACK(clicked), LOGS },
        { "Quit", G_CALLBACK(quit), 0 },
    };
    for (guint i = 0; i < G_N_ELEMENTS(actions); i++) {
        GtkWidget *item = gtk_menu_item_new_with_label(actions[i].name);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
        g_signal_connect(item, "activate", actions[i].cb, GINT_TO_POINTER(actions[i].code));
    }
    gtk_widget_show_all(menu);
    set_menu(indicator, GTK_MENU(menu));
    set_tray_status(indicator, 1);
}
void shell_changed(gboolean connected) {
    static gboolean had_shell;
    gtk_widget_set_sensitive(configure, TRUE);
    gtk_widget_set_visible(configure, !connected);
    gtk_widget_set_visible(shortcut_key, connected);
    gtk_widget_set_visible(direct, connected);
    output_controls();
    if (indicator) set_tray_status(indicator, !connected);
    if (connected) {
        portal_shortcuts(FALSE);
        bind_shell();
        shell_status(phase);
    } else {
        if (had_shell && busy) dispatch(STOP);
        // GNOME unloads extensions when locked. Do not start a consent dialog
        // on the lock screen or race the returning extension for its binding.
        if (had_shell) {
            shortcut_status("GNOME extension disconnected. Restart the app for portal shortcuts.");
        } else {
            tray();
            portal_shortcuts(TRUE);
        }
    }
    had_shell = connected;
}
static GtkWidget *toplevel(const char *title) {
    GtkWidget *top = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(top), title);
    gtk_window_set_icon_name(GTK_WINDOW(top), "audio-input-microphone");
    g_signal_connect(top, "delete-event", G_CALLBACK(gtk_widget_hide_on_delete), NULL);
    g_signal_connect(top, "key-press-event", G_CALLBACK(pressed), NULL);
    return top;
}
static void startup(GApplication *application, gpointer user) {
    const GActionEntry entries_actions[] = {
        { .name = "stop", .activate = stop_action }, { .name = "settings", .activate = settings_action },
        { .name = "toggle", .activate = panel_action }, { .name = "clipboard", .activate = panel_action },
        { .name = "copy-last", .activate = panel_action }, { .name = "logs", .activate = panel_action },
        { .name = "quit", .activate = panel_action }
    };
    g_action_map_add_action_entries(G_ACTION_MAP(app), entries_actions, G_N_ELEMENTS(entries_actions), NULL);
    window = toplevel("Dictation Hotkey");
    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(body), 18);
    GtkWidget *viewport = gtk_scrolled_window_new(NULL, NULL);
    gtk_window_set_default_size(GTK_WINDOW(window), 480, 680);
    gtk_container_add(GTK_CONTAINER(window), viewport);
    gtk_container_add(GTK_CONTAINER(viewport), body);
    status = label(body, "");
    GtkWidget *bar = add(body, gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6));
    record = button(bar, "Record to clipboard", G_CALLBACK(toggle_record), 0);
    copy = button(bar, "Copy last text", G_CALLBACK(clicked), COPY_LAST);
    button(bar, "Logs", G_CALLBACK(clicked), LOGS);
    settings = add(body, gtk_box_new(GTK_ORIENTATION_VERTICAL, 8));
    GtkWidget *grid = add(settings, gtk_grid_new());
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 10);
    const char *titles[] = { "Mistral API key", "Realtime model", "Batch model", "Realtime URL" };
    for (guint i = 0; i < G_N_ELEMENTS(fields); i++) {
        GtkWidget *caption = gtk_label_new(titles[i]);
        gtk_label_set_xalign(GTK_LABEL(caption), 0);
        gtk_grid_attach(GTK_GRID(grid), caption, 0, i, 1, 1);
        entries[i] = gtk_entry_new();
        gtk_entry_set_max_length(GTK_ENTRY(entries[i]), 4096);
        gtk_entry_set_visibility(GTK_ENTRY(entries[i]), i != 0);
        if (i) gtk_entry_set_placeholder_text(GTK_ENTRY(entries[i]), "Mistral default");
        gtk_widget_set_hexpand(entries[i], TRUE);
        gtk_grid_attach(GTK_GRID(grid), entries[i], 1, i, 1, 1);
    }
    batch = add(settings, gtk_check_button_new_with_label("Batch mode — transcribe after stopping"));
    direct = add(settings, gtk_check_button_new_with_label("Direct Unicode insertion via GNOME Shell"));
    gtk_widget_set_no_show_all(direct, TRUE);
    g_signal_connect(direct, "toggled", G_CALLBACK(output_controls), NULL);
    terminal = add(settings, gtk_check_button_new_with_label("Paste with Ctrl+Shift+V instead of Ctrl+V"));
    login = add(settings, gtk_check_button_new_with_label("Start in the background at login"));
    button(settings, "Save settings", G_CALLBACK(save), 0);
    binding = label(settings, "Shortcut: Ctrl+Alt+D requested");
    configure = button(settings, "Configure global shortcut…", G_CALLBACK(configure_shortcut), 0);
    gtk_widget_set_sensitive(configure, FALSE);
    shortcut_key = add(settings, gtk_entry_new());
    gtk_editable_set_editable(GTK_EDITABLE(shortcut_key), FALSE);
    gtk_widget_set_no_show_all(shortcut_key, TRUE);
    g_signal_connect(shortcut_key, "key-press-event", G_CALLBACK(capture_key), NULL);
    shortcut_hint = label(settings, "");
    gtk_label_set_selectable(GTK_LABEL(shortcut_hint), TRUE);
    gtk_label_set_line_wrap_mode(GTK_LABEL(shortcut_hint), PANGO_WRAP_WORD_CHAR);
    settings_button = button(settings, "Open GNOME Settings", G_CALLBACK(open_settings), 0);
    gtk_widget_set_no_show_all(shortcut_hint, TRUE);
    gtk_widget_set_no_show_all(settings_button, TRUE);
    permission = label(settings, "Clipboard only");
    enable = button(settings, "Enable automatic paste…", G_CALLBACK(toggle_insertion), 0);
    paste_hint = label(body, "Automatic paste replaces the clipboard. Keep the target text field focused while dictating.");
    bar = add(body, gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6));
    button(bar, "Hide", G_CALLBACK(hide_settings), 0);
    button(bar, "Quit", G_CALLBACK(quit), 0);
    gtk_widget_show_all(viewport);
    logs = toplevel("Dictation Hotkey — Logs");
    gtk_window_set_default_size(GTK_WINDOW(logs), 660, 380);
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(logs), scroll);
    log_view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(log_view), FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(log_view), GTK_WRAP_WORD_CHAR);
    gtk_container_add(GTK_CONTAINER(scroll), log_view);
    gtk_widget_show_all(scroll);
    dh_ui_config(initial);
    gtk_label_set_text(GTK_LABEL(status), *gtk_entry_get_text(GTK_ENTRY(entries[0])) ? "Ready" : "Enter your Mistral API key and save settings.");
    GDBusConnection *bus = g_application_get_dbus_connection(application);
    portal_init(bus);
    shell_init(bus, sandbox);
}
static gboolean tick(gpointer user) {
    if (busy) dispatch(POLL);
    return G_SOURCE_CONTINUE;
}
static int command_line(GApplication *application, GApplicationCommandLine *cmd, gpointer user) {
    int argc;
    g_auto(GStrv) args = g_application_command_line_get_arguments(cmd, &argc);
    const char *opt = argc > 1 ? args[1] : "--settings";
    if (!strcmp(opt, "--toggle")) dispatch(TOGGLE);
    else if (!strcmp(opt, "--stop")) dispatch(STOP);
    else if (!strcmp(opt, "--clipboard")) dispatch(CLIPBOARD);
    else if (!strcmp(opt, "--quit")) quit();
    else if (strcmp(opt, "--background")) show_settings();
    return 0;
}
int dh_run(void *state, void (*callback)(void *, int, const char *), const char *config, const char *command) {
    context = state;
    action = callback;
    initial = config;
    sandbox = g_file_test("/.flatpak-info", G_FILE_TEST_EXISTS);
    g_set_prgname(APP_ID);
    g_set_application_name("Dictation Hotkey");
    g_autoptr(GDBusConnection) session = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
    if (!session) return 1;
    // GTK itself can consult the Settings portal while opening the display.
    // Native callers must associate their app ID before the first portal call.
    if (!sandbox) portal_register(session);
    if (!gtk_init_check(NULL, NULL)) return 1;
    app = gtk_application_new(APP_ID, G_APPLICATION_HANDLES_COMMAND_LINE);
    g_signal_connect(app, "startup", G_CALLBACK(startup), NULL);
    g_signal_connect(app, "command-line", G_CALLBACK(command_line), NULL);
    char *argv[] = { "DictationHotkey", (char *)command, NULL };
    guint timer = g_timeout_add(40, tick, NULL);
    int result = g_application_run(G_APPLICATION(app), 2, argv);
    g_source_remove(timer);
    g_object_unref(app);
    return result;
}
