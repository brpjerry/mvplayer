#!/usr/bin/env python3
# The desktop's own dialogs for folders and files (src/ui/PortalDialog.cpp),
# checked on the player itself: this starts it, offscreen and muted, on a
# D-Bus session of its own, and is the desktop there, a stand-in for the file
# chooser portal that notes what it is asked and answers as told. No real
# portal can come up: that session knows no services, and has no display.
# Usage: portal-check.py <player> <work folder>
# Exits with 77 when the D-Bus tools or Python's D-Bus modules are missing.
import json
import os
import pathlib
import shutil
import socket
import subprocess
import sys
import time

try:
    import dbus
    import dbus.lowlevel
    import dbus.mainloop.glib
    import dbus.service
    from gi.repository import GLib
except ImportError:
    sys.exit(77)

BUS = """<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <type>session</type>
  <listen>unix:tmpdir=/tmp</listen>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
</busconfig>
"""
SERVICE = "org.freedesktop.portal.Desktop"
PATH = "/org/freedesktop/portal/desktop"


class Portal(dbus.service.Object):
    version = 4
    refuses = False      # OpenFile fails, as with no backend for it
    answers_first = None  # an answer given before OpenFile has returned

    def __init__(self, bus):
        super().__init__(bus, PATH)
        self.bus = bus
        self.asked = []  # (title, options, the request's object)

    @dbus.service.method("org.freedesktop.DBus.Properties", in_signature="ss", out_signature="v")
    def Get(self, interface, name):
        assert (interface, name) == ("org.freedesktop.portal.FileChooser", "version"), (interface, name)
        return dbus.UInt32(self.version)

    @dbus.service.method("org.freedesktop.portal.FileChooser", in_signature="ssa{sv}", out_signature="o", sender_keyword="sender")
    def OpenFile(self, parent, title, options, sender=None):
        if self.refuses:
            raise dbus.DBusException("no", name="org.freedesktop.portal.Error.Failed")
        request = "%s/request/%s/%s" % (PATH, sender[1:].replace(".", "_"), options["handle_token"])
        self.asked.append((str(title), options, request))
        if self.answers_first is not None:
            self.answer(0, self.answers_first)
        return dbus.ObjectPath(request)

    # The answer to the last request: 0 and what was chosen, or 1 (canceled).
    def answer(self, response, uri=None):
        signal = dbus.lowlevel.SignalMessage(self.asked[-1][2], "org.freedesktop.portal.Request", "Response")
        results = {"uris": dbus.Array([uri], signature="s")} if uri else {}
        signal.append(dbus.UInt32(response), dbus.Dictionary(results, signature="sv"), signature="ua{sv}")
        self.bus.send_message(signal)


def pump(seconds=0.02):
    end = time.time() + seconds
    while time.time() < end:
        while GLib.MainContext.default().iteration(False):
            pass
        time.sleep(0.005)


def wait(pred, timeout=10):
    end = time.time() + timeout
    while not (held := pred()) and time.time() < end:
        pump()
    return held


def check_all(player_exe, work):
    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    bus = dbus.SessionBus()
    player = subprocess.Popen([player_exe, "--config", f"{work}/app.conf", "--mv-dir", f"{work}/videos", "--ipc", f"{work}/s", "--mute"])
    failed = []

    def check(name, ok, seen=""):
        print(("ok    " if ok else "FAIL  ") + name, "" if ok else seen)
        if not ok:
            failed.append(name)

    try:
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.settimeout(5)
        assert wait(lambda: player.poll() is None and sock.connect_ex(f"{work}/s") == 0, 30), "the player did not start"
        lines = sock.makefile("rb")

        def ipc(line):
            sock.sendall((line + "\n").encode())
            return lines.readline().decode().rstrip("\n")

        def base_dir():
            return json.loads(ipc("state"))["baseDir"]

        def art():
            return json.loads(ipc("tag-state"))["art"]

        # Names that a URI has to spell out.
        first, second = (pathlib.Path(work, name) for name in ("Mu\u015bic & #1 100%25", "Other"))
        first.mkdir()
        second.mkdir()

        # The buttons are in Settings, and a dialog gets its window from there.
        ipc("settings")
        wait(lambda: json.loads(ipc("state"))["settingsOpen"])
        ipc("choose videos")
        check("no portal: Qt's dialog", wait(lambda: ipc("choosing videos") == "qt"))

        name = dbus.service.BusName(SERVICE, bus, allow_replacement=True)
        portal = Portal(bus)
        ipc("choose base")
        check("a folder is asked for", wait(lambda: len(portal.asked) == 1))
        title, options, _ = portal.asked[-1]
        check("with its title, as a folder, modal",
              title == "Select the base directory of your music" and options["directory"] == True and options["modal"] == True, portal.asked[-1])
        check("no start folder where there is none, no filters", "current_folder" not in options and "filters" not in options, options)
        ipc("choose base")
        pump(0.3)
        check("one dialog at a time", len(portal.asked) == 1, portal.asked)
        portal.answer(0, first.as_uri())
        check("the answer is the base directory", wait(lambda: base_dir() == str(first)), base_dir())
        check("and Qt's dialog stayed away", ipc("choosing base") == "no")

        ipc("choose base")
        check("asked again", wait(lambda: len(portal.asked) == 2))
        start = bytes(portal.asked[-1][1].get("current_folder", []))
        check("it starts where the last one was", start == os.fsencode(first) + b"\0", start)
        portal.answer(1)
        pump(0.3)
        check("canceled: nothing changes", base_dir() == str(first) and ipc("choosing base") == "no", base_dir())

        portal.answers_first = "file://" + str(second)
        ipc("choose base")
        check("an answer as fast as it can be is not missed", wait(lambda: base_dir() == str(second)), base_dir())
        portal.answers_first = None

        ipc("choose picture")
        check("a file is asked for", wait(lambda: len(portal.asked) == 4))
        title, options, _ = portal.asked[-1]
        filters = [(str(n), [(int(kind), str(p)) for kind, p in patterns]) for n, patterns in options.get("filters", [])]
        check("with its title, as a file", title == "Choose a picture" and options["directory"] == False, portal.asked[-1])
        check("with its filters, whatever the case of the ending",
              [n for n, _ in filters] == ["Pictures", "All files"] and {(0, "*.[jJ][pP][gG]"), (0, "*.[pP][nN][gG]")} <= set(filters[0][1])
              and filters[1][1] == [(0, "*")], filters)
        portal.answer(0, (second / "cover.png").as_uri())
        check("the answer is the picture", wait(lambda: art().endswith("/Other/cover.png")), art())

        # The editor goes on to another song while the dialog is up.
        ipc("tag-editor tracks 1")
        ipc("choose picture")
        asked = wait(lambda: len(portal.asked) == 5)
        ipc("tag-editor tracks 2")
        portal.answer(0, (second / "cover.png").as_uri())
        pump(0.3)
        check("a picture chosen for one song is not another's", asked and art() == "", (asked, art()))

        # Another portal takes over while the first one's dialog is up.
        ipc("choose base")
        asked = wait(lambda: len(portal.asked) == 6)
        pump(0.3)
        bus = dbus.SessionBus(private=True)
        name = dbus.service.BusName(SERVICE, bus, replace_existing=True)
        portal = Portal(bus)
        pump(0.3)
        ipc("choose base")
        check("a portal that is gone does not block the next dialog", asked and wait(lambda: len(portal.asked) == 1), (asked, len(portal.asked)))
        portal.answer(1)

        portal.refuses = True
        ipc("choose cookies")
        check("a portal that refuses: Qt's dialog", wait(lambda: ipc("choosing cookies") == "qt"))
        portal.refuses = False
        portal.version = 2
        ipc("choose folder")
        check("a portal too old for folders: Qt's dialog", wait(lambda: ipc("choosing folder") == "qt") and len(portal.asked) == 1)

        # Bugs caught: 0, False positives: 0
        # The welcome page's own button. The page is still up: Continue was
        # never pressed.
        portal.version = 4
        portal.answers_first = first.as_uri()
        ipc("choose welcome")
        check("the welcome page: the folder chosen, and its folders to tick",
              wait(lambda: base_dir() == str(first)) and json.loads(ipc("state"))["welcome"] == "folders", base_dir())
        ipc("quit")
        check("it quits without an error", player.wait(15) == 0, player.returncode)
        del name
    finally:
        if player.poll() is None:
            player.kill()
    print("portal check:", "ok" if not failed else "FAILED " + ", ".join(failed))
    return 1 if failed else 0


def main():
    player_exe, work = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
    if len(sys.argv) > 3:
        return check_all(player_exe, work)
    if not shutil.which("dbus-run-session"):
        return 77
    os.makedirs(os.path.join(work, "run"), mode=0o700, exist_ok=True)
    conf = os.path.join(work, "bus.conf")
    pathlib.Path(conf).write_text(BUS)
    env = {k: v for k, v in os.environ.items() if k not in ("WAYLAND_DISPLAY", "DISPLAY", "DBUS_SESSION_BUS_ADDRESS", "QT_QPA_PLATFORMTHEME")}
    env.update(QT_QPA_PLATFORM="offscreen", QT_QUICK_BACKEND="software", XDG_RUNTIME_DIR=os.path.join(work, "run"))
    return subprocess.run(["dbus-run-session", "--config-file=" + conf, "--", sys.executable, __file__, player_exe, work, "inside"], env=env, timeout=120).returncode


if __name__ == "__main__":
    sys.exit(main())
