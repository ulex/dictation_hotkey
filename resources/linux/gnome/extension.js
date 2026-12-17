import Clutter from 'gi://Clutter';
import Meta from 'gi://Meta';
import Shell from 'gi://Shell';
import St from 'gi://St';
import {Extension} from 'resource:///org/gnome/shell/extensions/extension.js';
import * as Layout from 'resource:///org/gnome/shell/ui/layout.js';
import * as Main from 'resource:///org/gnome/shell/ui/main.js';
import * as PanelMenu from 'resource:///org/gnome/shell/ui/panelMenu.js';
import * as PopupMenu from 'resource:///org/gnome/shell/ui/popupMenu.js';
import {Companion} from './bridge.js';

export default class DictationHotkey extends Extension {
    enable() {
        this._panel = new PanelMenu.Button(0, 'Dictation Hotkey');
        this._icon = new St.Icon({style_class: 'system-status-icon'});
        this._panel.add_child(this._icon);
        const menu = this._panel.menu;
        this._record = menu.addAction('Start dictation', () =>
            this._bridge.activate(this._state === 1 ? 'stop' : 'toggle'));
        this._clipboard = menu.addAction('Record to clipboard', () => this._bridge.activate('clipboard'));
        this._copy = menu.addAction('Copy last text', () => this._bridge.activate('copy-last'));
        menu.addMenuItem(new PopupMenu.PopupSeparatorMenuItem());
        menu.addAction('Settings', () => this._bridge.activate('settings'));
        menu.addAction('Logs', () => this._bridge.activate('logs'));
        menu.addAction('Quit Dictation Hotkey', () => this._bridge.activate('quit'));
        this._panel.hide();
        Main.panel.addToStatusArea(this.uuid, this._panel);
        this._activated = global.display.connect('accelerator-activated', (_display, id) => {
            if (this._binding && id === this._binding && Main.actionMode === Shell.ActionMode.NORMAL)
                this._bridge.activate(this._state === 1 ? 'stop' : 'toggle');
        });
        this._createOverlay();
        this._bridge = new Companion(this);
    }

    disable() {
        global.display.disconnect(this._activated);
        this._bridge.destroy(); // resets status to idle before destroying the UI
        this._overlay.destroy();
        this._overlay = this._monitor = this._overlayIcon = this._overlayLabel = null;
        this._panel.destroy();
        this._bridge = this._panel = this._icon = this._record = this._clipboard = this._copy = null;
    }

    bind(accelerator) {
        this._panel.show();
        if (this._binding && accelerator === this._accelerator)
            return true;
        const id = global.display.grab_accelerator(accelerator, Meta.KeyBindingFlags.IGNORE_AUTOREPEAT);
        if (id === Meta.KeyBindingAction.NONE)
            return false;
        this.unbind();
        this._binding = id;
        this._accelerator = accelerator;
        Main.wm.allowKeybinding(Meta.external_binding_name_for_action(id), Shell.ActionMode.NORMAL);
        this._panel.show();
        return true;
    }

    unbind() {
        if (this._binding) {
            global.display.ungrab_accelerator(this._binding);
            this._binding = 0;
        }
        this._panel.hide();
    }

    _createOverlay() {
        // Shell chrome stays above fullscreen clients without opening a Wayland
        // toplevel or taking keyboard or pointer input from the dictation target.
        this._monitor = new Layout.MonitorConstraint();
        this._overlay = new St.Widget({
            visible: false, reactive: false,
            constraints: this._monitor,
            layout_manager: new Clutter.BinLayout(),
            style: 'padding-bottom: 24px;',
        });
        const badge = new St.BoxLayout({
            x_expand: true, x_align: Clutter.ActorAlign.CENTER,
            y_expand: true, y_align: Clutter.ActorAlign.END,
            style: 'background-color: rgba(25, 25, 28, 0.94); color: white; ' +
                'border-radius: 24px; padding: 8px 16px; spacing: 8px; font-weight: bold;',
        });
        this._overlayIcon = new St.Icon({icon_size: 16});
        this._overlayLabel = new St.Label({y_align: Clutter.ActorAlign.CENTER});
        badge.add_child(this._overlayIcon);
        badge.add_child(this._overlayLabel);
        this._overlay.add_child(badge);
        Main.layoutManager.addTopChrome(this._overlay, {affectsInputRegion: false, trackFullscreen: false});
    }

    _syncOverlay() {
        const show = this._state === 1 || this._state === 2;
        if (show === this._overlay.visible)
            return;

        if (show) {
            // Pick the display once per session, even if focus changes before processing.
            const monitor = Main.layoutManager.focusMonitor;
            if (monitor)
                this._monitor.index = monitor.index;
            else
                this._monitor.primary = true;
            // Like GNOME's own OSD, suspend fullscreen bypass only while visible.
            global.compositor.disable_unredirect();
        } else {
            global.compositor.enable_unredirect();
        }
        this._overlay.visible = show;
    }

    status(state) {
        this._state = state;
        this._icon.icon_name = ['audio-input-microphone-symbolic', 'media-record-symbolic',
            'content-loading-symbolic'][state];
        this._icon.style = state === 1 ? 'color: #ff5050;' : null;
        this._record.label.text = ['Start dictation', 'Stop recording', 'Processing…'][state];
        this._record.setSensitive(state !== 2);
        this._clipboard.setSensitive(state === 0);
        this._copy.setSensitive(state === 0);
        this._overlayIcon.icon_name = this._icon.icon_name;
        this._overlayIcon.style = this._icon.style;
        this._overlayLabel.text = state === 1 ? 'Recording' : 'Processing…';
        this._syncOverlay();
    }

    window() {
        return global.display.focus_window;
    }

    focus() {
        const im = Main.inputMethod;
        const window = this.window();
        if (Main.actionMode !== Shell.ActionMode.NORMAL || Main.sessionMode.isLocked ||
            !window || window.get_client_type() !== Meta.WindowClientType.WAYLAND ||
            !im?.currentFocus || im.hasPreedit() ||
            im.content_purpose === Clutter.InputContentPurpose.PASSWORD ||
            (im.content_hints & (Clutter.InputContentHintFlags.HIDDEN_TEXT | Clutter.InputContentHintFlags.SENSITIVE_DATA)))
            return null;
        return {window, input: im.currentFocus,
            terminal: im.content_purpose === Clutter.InputContentPurpose.TERMINAL};
    }

    commit(text) {
        Main.inputMethod.commit(text);
    }

    copy(text) {
        if (Main.sessionMode.isLocked)
            return false;
        St.Clipboard.get_default().set_text(St.ClipboardType.CLIPBOARD, text);
        return true;
    }
}
