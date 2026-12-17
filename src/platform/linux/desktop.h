#pragma once
#include <gtk/gtk.h>

#define APP_ID "io.github.ulex.DictationHotkey"

enum Action { TOGGLE = 1, STOP, COPY_LAST, BATCH, SAVE, POLL, CANCEL, CLIPBOARD, LOGS, DIAGNOSTIC };
void dispatch(enum Action action);
void dh_ui_error(const char *text);
void diagnostic(const char *text);
void shortcut_status(const char *description);
void shortcut_help(const char *message, gboolean registered, gboolean open_settings);
void insertion_status(const char *description, gboolean pending);
gboolean terminal_paste(void);
void login_status(gboolean enabled);

void portal_register(GDBusConnection *connection);
void portal_init(GDBusConnection *connection);
void portal_shortcuts(gboolean enabled);
void configure_shortcut(void);
void toggle_insertion(void);
void request_login(gboolean enabled);
int dh_can_insert(void);
int portal_output(const char *text, int mode);

void shell_init(GDBusConnection *connection, gboolean flatpak);
gboolean shell_available(void);
gboolean shell_bind(const char *shortcut);
void shell_status(guint state);
void shell_changed(gboolean connected);
gboolean shell_direct(void);
int dh_begin_output(void);
int dh_direct_output(void);
int dh_output(const char *text, int mode);
int dh_paste_state(void);
