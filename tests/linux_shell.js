// Exercise the real companion service with a fake Shell input method and panel.
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';
import {Companion} from '../resources/linux/gnome/bridge.js';

const loop = new GLib.MainLoop(null, false);
const field = {window: {}, input: {}, terminal: false};
let copied, committed, started = false;
const ui = {
    bind(key) { return key === '<Control><Alt>d'; },
    unbind() {},
    window() { return field.window; },
    focus() { return {...field}; },
    commit(text) {
        committed = text;
        field.window = {}; // next delta must not follow focus into this window
    },
    copy(text) { copied = text; return true; },
    status(state) {
        if (state === 1) {
            started = true;
            bridge.activate('toggle');
        } else if (started && state === 0) {
            started = false;
            loop.quit();
        }
    },
};
const name = Gio.bus_own_name_on_connection(Gio.DBus.session, 'org.gnome.Shell', 0, null, null);
const bridge = new Companion(ui);
loop.run();
bridge.destroy();
Gio.bus_unown_name(name);
if (committed !== 'café · Привет · 你好 🎤' || copied !== 'fallback')
    throw new Error('Unexpected text delivery');
