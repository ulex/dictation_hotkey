// D-Bus adapter kept independent of Shell so it can be exercised on a private bus.
import Gio from 'gi://Gio';
import GLib from 'gi://GLib';

export const APP = 'io.github.ulex.DictationHotkey';
const NAME = 'org.gnome.Shell.Extensions.DictationHotkey';
const PATH = '/org/gnome/Shell/Extensions/DictationHotkey';
const XML = `<node><interface name="${NAME}">
  <method name="Bind"><arg type="s" direction="in"/><arg type="b" direction="out"/></method>
  <method name="Begin"><arg type="u" direction="in"/><arg type="b" direction="out"/></method>
  <method name="Commit"><arg type="u" direction="in"/><arg type="s" direction="in"/><arg type="b" direction="out"/></method>
  <method name="Copy"><arg type="s" direction="in"/><arg type="b" direction="out"/></method>
  <method name="Status"><arg type="u" direction="in"/></method>
</interface></node>`;

export class Companion {
    constructor(ui) {
        this.ui = ui;
        this._watch = Gio.bus_watch_name(Gio.BusType.SESSION, APP, Gio.BusNameWatcherFlags.NONE,
            (bus, name, owner) => this._connect(bus, owner), () => this._disconnect());
    }

    _connect(bus, owner) {
        this._disconnect();
        this._owner = owner;
        this._actions = Gio.DBusActionGroup.get(bus, owner, '/io/github/ulex/DictationHotkey');
        this._object = Gio.DBusExportedObject.wrapJSObject(XML, this);
        this._object.export(bus, PATH);
        this._name = Gio.bus_own_name_on_connection(bus, NAME, Gio.BusNameOwnerFlags.DO_NOT_QUEUE,
            null, null);
    }

    _disconnect() {
        this._owner = null;
        this._actions = null;
        this._armedWindow = null;
        this._target = null;
        this._armedUntil = 0;
        if (this._name)
            Gio.bus_unown_name(this._name);
        this._name = 0;
        this._object?.unexport();
        this._object = null;
        this.ui.unbind();
        this.ui.status(0);
    }

    destroy() {
        Gio.bus_unwatch_name(this._watch);
        this._disconnect();
    }

    // Only a local panel/shortcut gesture can arm direct insertion. Acquiring
    // the application bus name alone must not grant an arbitrary typing API.
    activate(action) {
        if (!this._actions)
            return;
        if (action === 'toggle') {
            this._armedWindow = this.ui.window();
            this._armedUntil = GLib.get_monotonic_time() + 2_000_000;
        }
        this._actions.activate_action(action, null);
    }

    _request(invocation, handler, empty = false) {
        if (!this._owner || invocation.get_sender() !== this._owner) {
            invocation.return_dbus_error('org.freedesktop.DBus.Error.AccessDenied', 'Not the active application');
            return;
        }
        let ok = false;
        try {
            ok = handler();
        } catch {
            // Never put dictated text in the journal or in an error reply.
            this._target = null;
        }
        invocation.return_value(empty ? null : new GLib.Variant('(b)', [Boolean(ok)]));
    }

    BindAsync([accelerator], invocation) {
        this._request(invocation, () => accelerator.length <= 128 &&
            /<(?:Primary|Control|Alt|Super)>/i.test(accelerator) && this.ui.bind(accelerator));
    }

    BeginAsync([id], invocation) {
        this._request(invocation, () => {
            const armed = this._armedUntil > GLib.get_monotonic_time();
            this._armedUntil = 0;
            this._target = armed && this.ui.window() === this._armedWindow ? this.ui.focus() : null;
            this._armedWindow = null;
            this._remaining = 262144;
            this._id = id;
            return this._target;
        });
    }

    CommitAsync([id, text], invocation) {
        this._request(invocation, () => {
            if (!this._target || this._id !== id)
                return false;
            const now = this.ui.focus();
            const bytes = text.length <= 3500 ? new TextEncoder().encode(text).length : 3501;
            if (!now || now.window !== this._target.window || now.input !== this._target.input ||
                !text || bytes > 3500 || bytes > this._remaining ||
                /[\x00-\x08\x0b-\x1f\x7f]/u.test(text) || (now.terminal && /[\n\t]/u.test(text))) {
                this._target = null;
                return false;
            }
            this._remaining -= bytes;
            this.ui.commit(text);
            return true; // Shell queued the commit; the client provides no receipt.
        });
    }

    CopyAsync([text], invocation) {
        this._request(invocation, () => text.length <= 262144 && this.ui.copy(text));
    }

    StatusAsync([state], invocation) {
        this._request(invocation, () => {
            if (state === 0) {
                this._target = null;
                this._armedWindow = null;
                this._armedUntil = 0;
            }
            this.ui.status(state);
        }, true);
    }
}
