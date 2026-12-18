#!/usr/bin/env python3
"""End-to-end test on a private session bus: a fake portal frontend, a fake xdph backend that runs the
real picker the way xdph does, and the real daemon watching the bus.

Usage: dbus-run-session -- python3 -I tests/integration.py <path to better-selector>
Exits 77 when python-gobject is missing. Touches nothing outside its temporary directory.
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time

try:
    import gi

    gi.require_version("Gio", "2.0")
    from gi.repository import Gio, GLib
except (ImportError, ValueError):
    sys.exit(77)

BINARY = os.path.abspath(sys.argv[1])
BACKEND = "org.freedesktop.impl.portal.desktop.hyprland"
FRONTEND = "org.freedesktop.portal.Desktop"
PATH = "/org/freedesktop/portal/desktop"

FRONTEND_XML = """<node><interface name='org.freedesktop.portal.ScreenCast'>
  <method name='SelectSources'><arg type='o' direction='in'/><arg type='a{sv}' direction='in'/>
    <arg type='o' direction='out'/></method>
  <method name='Start'><arg type='o' direction='in'/><arg type='s' direction='in'/>
    <arg type='a{sv}' direction='in'/><arg type='o' direction='out'/></method>
</interface></node>"""
BACKEND_XML = """<node><interface name='org.freedesktop.impl.portal.ScreenCast'>
  <method name='SelectSources'><arg type='o' direction='in'/><arg type='o' direction='in'/>
    <arg type='s' direction='in'/><arg type='a{sv}' direction='in'/>
    <arg type='u' direction='out'/><arg type='a{sv}' direction='out'/></method>
</interface></node>"""

work = tempfile.mkdtemp(prefix="bs-integration-")
env = dict(os.environ)
env.update(
    XDG_RUNTIME_DIR=work,
    XDG_STATE_HOME=os.path.join(work, "state"),
    XDG_CONFIG_HOME=os.path.join(work, "config"),
    HYPRLAND_INSTANCE_SIGNATURE="none",
)
env.pop("WAYLAND_DISPLAY", None)
env.pop("DISPLAY", None)

state_file = os.path.join(work, "state", "better-selector", "state.json")
os.makedirs(os.path.dirname(state_file))
app = os.path.basename(os.path.realpath(sys.executable))
with open(state_file, "w") as f:
    json.dump(
        {
            "bindings": [
                {
                    "id": "seeded01",
                    "app": app,
                    "token": "TOKEN-1",
                    "created": 1,
                    "last_used": int(time.time()),
                    "rule": {"kind": "window", "class": "kitty", "title": "logs", "exe": "", "initial_class": "",
                             "initial_title": ""},
                }
            ],
            "last": {},
        },
        f,
    )

address = Gio.dbus_address_get_for_bus_sync(Gio.BusType.SESSION, None)


def connection():
    flags = Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION
    return Gio.DBusConnection.new_for_address_sync(address, flags, None, None)


def own(conn, name):
    conn.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "RequestName",
                   GLib.Variant("(su)", (name, 0)), None, Gio.DBusCallFlags.NONE, -1, None)


frontend, backend, client = connection(), connection(), connection()
window_list = {"value": ""}
picker_runs = []


def backend_call(conn, sender, path, iface, method, params, invocation):
    # Like xdph: the picker runs inside the call, the reply follows.
    picker_env = dict(env, XDPH_WINDOW_SHARING_LIST=window_list["value"])
    run = subprocess.run([BINARY, "--allow-token"], env=picker_env, capture_output=True, text=True, timeout=20)
    picker_runs.append((run.returncode, run.stdout.strip()))
    invocation.return_value(GLib.Variant("(ua{sv})", (0 if run.stdout.strip() else 1, {})))


def frontend_call(conn, sender, path, iface, method, params, invocation):
    request = PATH + "/request/" + sender[1:].replace(".", "_") + "/"
    if method == "SelectSources":
        session, options = params.unpack()
        options.pop("restore_token", None)  # the real frontend replaces it with restore_data
        backend_options = {k: GLib.Variant("u", v) for k, v in options.items()}
        frontend.call(BACKEND, PATH, "org.freedesktop.impl.portal.ScreenCast", "SelectSources",
                      GLib.Variant("(oosa{sv})", (request + "sel", session, "", backend_options)),
                      None, Gio.DBusCallFlags.NONE, -1, None, lambda *_: selected.append(True))
        invocation.return_value(GLib.Variant("(o)", (request + "sel",)))
    else:
        session, _parent, options = params.unpack()
        handle = request + options["handle_token"]
        invocation.return_value(GLib.Variant("(o)", (handle,)))
        frontend.emit_signal(sender, handle, "org.freedesktop.portal.Request", "Response",
                             GLib.Variant("(ua{sv})", (0, {"restore_token": GLib.Variant("s", "TOKEN-2")})))


selected = []
frontend.register_object(PATH, Gio.DBusNodeInfo.new_for_xml(FRONTEND_XML).interfaces[0], frontend_call, None, None)
backend.register_object(PATH, Gio.DBusNodeInfo.new_for_xml(BACKEND_XML).interfaces[0], backend_call, None, None)
own(frontend, FRONTEND)
own(backend, BACKEND)

daemon = subprocess.Popen([BINARY, "--daemon"], env=env)
loop = GLib.MainLoop()
context = loop.get_context()


def spin(seconds, until=lambda: False):
    end = time.monotonic() + seconds
    while time.monotonic() < end and not until():
        context.iteration(False)
        time.sleep(0.005)


failures = []


def check(condition, what):
    if not condition:
        failures.append(what)


def select_sources(session, token):
    options = {"persist_mode": GLib.Variant("u", 2), "types": GLib.Variant("u", 2)}
    if token:
        options["restore_token"] = GLib.Variant("s", token)
    selected.clear()
    runs = len(picker_runs)
    client.call(FRONTEND, PATH, "org.freedesktop.portal.ScreenCast", "SelectSources",
                GLib.Variant("(oa{sv})", (session, options)), None, Gio.DBusCallFlags.NONE, -1, None, None)
    spin(25, lambda: bool(selected))
    return picker_runs[runs] if len(picker_runs) > runs else None


try:
    spin(5, lambda: os.path.exists(os.path.join(work, "better-selector.sock")))
    check(os.path.exists(os.path.join(work, "better-selector.sock")), "the daemon did not create its socket")
    spin(0.3)

    # The remembered window is open: picked without a dialog.
    window_list["value"] = "11[HC>]kitty[HT>]logs[HE>]161[HA>]12[HC>]firefox[HT>]News[HE>]162[HA>]"
    run = select_sources(PATH + "/session/one", "TOKEN-1")
    check(run == (0, "[SELECTION]r/window:11"), f"open window: picker gave {run}")

    # Start hands out a new token; the binding follows it.
    # Asynchronous: the fake frontend answers from this same main loop.
    client.call(FRONTEND, PATH, "org.freedesktop.portal.ScreenCast", "Start",
                GLib.Variant("(osa{sv})", (PATH + "/session/one", "", {"handle_token": GLib.Variant("s", "st1")})),
                None, Gio.DBusCallFlags.NONE, -1, None, None)
    spin(1.0)
    with open(state_file) as f:
        check(json.load(f)["bindings"][0]["token"] == "TOKEN-2", "the new restore token was not stored")

    # The window is closed: no dialog, no selection.
    window_list["value"] = "12[HC>]firefox[HT>]News[HE>]162[HA>]"
    run = select_sources(PATH + "/session/two", "TOKEN-2")
    check(run == (1, ""), f"closed window: picker gave {run}")

    status = subprocess.run([BINARY, "--status"], env=env, capture_output=True, text=True, timeout=10)
    check("seeded01" in status.stdout and "waiting" in status.stdout, f"status: {status.stdout!r}")
    forget = subprocess.run([BINARY, "--forget", "seeded01"], env=env, timeout=10)
    check(forget.returncode == 0, "forget failed")
    listing = subprocess.run([BINARY, "--bindings"], env=env, capture_output=True, text=True, timeout=10)
    check("No remembered sources" in listing.stdout, f"bindings after forget: {listing.stdout!r}")
finally:
    daemon.terminate()
    daemon.wait(timeout=5)
    shutil.rmtree(work, ignore_errors=True)

if failures:
    print("\n".join("FAIL: " + f for f in failures))
    sys.exit(1)
print("integration test passed")
