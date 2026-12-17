"""Development-only GNOME portal contract check. Uses a private bus, not the desktop."""
import os
import pathlib
import shlex
import subprocess
import sys
import tempfile

from gi.repository import Gio, GLib

ROOT = pathlib.Path(__file__).resolve().parents[1]
PORTAL = 'org.freedesktop.portal.'
PATH = '/org/freedesktop/portal/desktop'
SESSION = PATH + '/session/fixture'
V = GLib.Variant


def serve(exe):
    bus = Gio.bus_get_sync(Gio.BusType.SESSION, None)
    loop = GLib.MainLoop()
    keys = []
    pipes = []
    done = False
    configure_calls = 0

    def handle(conn, sender, path, interface, method, args, invocation):
        nonlocal done, configure_calls
        data = {}
        if method == 'CreateSession':
            assert args[0]['session_handle_token']
            data['session_handle'] = V('s', SESSION + interface.split('.')[-1])
        elif method == 'BindShortcuts':
            assert args[1][0][1]['preferred_trigger'] == 'CTRL+ALT+d'
            data['shortcuts'] = V('a(sa{sv})', [('toggle', {'trigger_description': V('s', 'Ctrl+Alt+D')})])
        elif method == 'ConfigureShortcuts':
            assert args[0] == SESSION + 'GlobalShortcuts'
            configure_calls += 1
            if configure_calls == 1:
                invocation.return_dbus_error('org.freedesktop.DBus.Error.UnknownMethod', 'v1 fixture')
            else:
                invocation.return_value(None)
                conn.emit_signal(sender, args[0], PORTAL + 'Session', 'Closed', V('(a{sv})', ({},)))
            return
        elif method == 'SelectDevices':
            assert args[1]['types'] == 1
        elif method == 'Start':
            data = {'devices': V('u', 1), 'clipboard_enabled': V('b', True)}
        elif method == 'SelectionWrite':
            read, write = os.pipe()
            pipes.append(read)
            fds = Gio.UnixFDList.new()
            index = fds.append(write)
            os.close(write)
            invocation.return_value_with_unix_fd_list(V('(h)', (index,)), fds)
            return
        else:
            invocation.return_value(None)
            if method == 'SetSelection':
                assert 'text/plain' in args[1]['mime_types']
            elif method == 'NotifyKeyboardKeysym':
                keys.append((args[2], args[3]))
                if len(keys) == 4:
                    assert keys == [(65507, 1), (118, 1), (118, 0), (65507, 0)]
                    conn.emit_signal(sender, PATH, PORTAL + 'Clipboard', 'SelectionTransfer',
                                     V('(osu)', (args[0], 'text/plain', 17)))
            elif method == 'SelectionWriteDone':
                assert args[1] == 17 and args[2]
                assert os.read(pipes[0], 1024).decode() == 'Hello 🎤'
                os.close(pipes[0])
                done = True
                conn.emit_signal(sender, args[0], PORTAL + 'Session', 'Closed', V('(a{sv})', ({},)))
            return
        request = PATH + '/request/' + method
        invocation.return_value(V('(o)', (request,)))
        conn.emit_signal(sender, request, PORTAL + 'Request', 'Response', V('(ua{sv})', (0, data)))
        if method == 'BindShortcuts':
            conn.emit_signal(sender, PATH, interface, 'Activated', V('(osta{sv})', (args[0], 'toggle', 1, {})))

    methods = {
        'GlobalShortcuts': {'CreateSession': 'a{sv}:o', 'BindShortcuts': 'o a(sa{sv}) s a{sv}:o',
                            'ConfigureShortcuts': 'o s a{sv}:'},
        'RemoteDesktop': {'CreateSession': 'a{sv}:o', 'SelectDevices': 'o a{sv}:o',
                          'Start': 'o s a{sv}:o', 'NotifyKeyboardKeysym': 'o a{sv} i u:'},
        'Clipboard': {'RequestClipboard': 'o a{sv}:', 'SetSelection': 'o a{sv}:',
                      'SelectionWrite': 'o u:h', 'SelectionWriteDone': 'o u b:'},
    }
    for interface, spec in methods.items():
        xml = f'<node><interface name="{PORTAL}{interface}">'
        for method, signature in spec.items():
            xml += f'<method name="{method}">'
            for direction, types in zip(('in', 'out'), signature.split(':')):
                for kind in types.split():
                    xml += f'<arg type="{kind}" direction="{direction}"/>'
            xml += '</method>'
        node = Gio.DBusNodeInfo.new_for_xml(xml + '</interface></node>')
        bus.register_object(PATH, node.interfaces[0], handle)
    result = bus.call_sync('org.freedesktop.DBus', '/org/freedesktop/DBus', 'org.freedesktop.DBus',
                           'RequestName', V('(su)', (PORTAL + 'Desktop', 4)), None,
                           Gio.DBusCallFlags.NONE, 2000, None)
    assert result[0] == 1
    child = subprocess.Popen([exe], env={**os.environ, 'DH_MOCK_PORTAL': '1'})

    def exited(pid, status):
        child.returncode = os.waitstatus_to_exitcode(status)
        loop.quit()

    GLib.child_watch_add(GLib.PRIORITY_DEFAULT, child.pid, exited)
    GLib.timeout_add_seconds(8, lambda: loop.quit())
    loop.run()
    if child.returncode is None:
        child.kill()
        child.wait()
    assert done and child.returncode == 0, 'mock portal transaction failed'


if __name__ == '__main__':
    if len(sys.argv) > 1:
        serve(sys.argv[1])
    else:
        with tempfile.TemporaryDirectory() as tmp:
            exe = tmp + '/portal-test'
            flags = subprocess.check_output(['pkg-config', '--cflags', '--libs', 'gtk+-3.0', 'gio-unix-2.0'], text=True)
            subprocess.run(['cc', '-Isrc/platform/linux', 'tests/linux_portal.c', 'src/platform/linux/portal.c',
                            '-o', exe, *shlex.split(flags)], check=True, cwd=ROOT)
            subprocess.run(['dbus-run-session', '--', sys.executable, __file__, exe], check=True)
