#!/usr/bin/env python3
# The player in a Linux desktop's media controls (src/ui/MediaSession.cpp,
# MPRIS): this starts it, offscreen and muted, on a D-Bus session of its own,
# and is the desktop there. That goes by what it was told: it reads everything
# when the player appears and then hears of the changes. What the same check
# is on Windows: media-controls-check.ps1.
# Usage: media-controls-check.py <player> <work folder>
# (<work folder>/lib-media: the album "Probes" by Ann, "One" (90 s) and "Two"
# (80 s), without a cover; mvlib-media: the video of "One" (120 s);
# media-cover.jpg: the album's cover, for later)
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
    import dbus.mainloop.glib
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
SERVICE = "org.mpris.MediaPlayer2.mvplayer"
PATH = "/org/mpris/MediaPlayer2"
PLAYER = "org.mpris.MediaPlayer2.Player"
PROPERTIES = "org.freedesktop.DBus.Properties"


def wait(pred, timeout=15):
    end = time.time() + timeout
    while not (held := pred()) and time.time() < end:
        while GLib.MainContext.default().iteration(False):
            pass
        time.sleep(0.01)
    return held


def check_all(player_exe, work):
    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    bus = dbus.SessionBus()
    told = {}  # the player's properties as the desktop knows them
    lengths = []  # (title, seconds) each time it was told of what plays
    failed = []

    def check(name, ok, seen=""):
        print(("ok    " if ok else "FAIL  ") + name, "" if ok else seen, flush=True)
        if not ok:
            failed.append(name)

    def controls():
        return bus.get_object(SERVICE, PATH, introspect=False)

    def owner_changed(owner):
        told.clear()
        if owner:
            told.update(controls().GetAll(PLAYER, dbus_interface=PROPERTIES))

    bus.watch_name_owner(SERVICE, owner_changed)

    def changed(interface, values, _gone):
        if interface == PLAYER:
            told.update(values)
            if "Metadata" in values:
                lengths.append((about("xesam:title"), length()))

    bus.add_signal_receiver(changed, "PropertiesChanged", PROPERTIES, path=PATH)

    def about(key):
        return told.get("Metadata", {}).get(key)

    def length():
        return (about("mpris:length") or 0) / 1e6

    player = subprocess.Popen([player_exe, "--config", f"{work}/media.conf", "--music-dir", f"{work}/lib-media", "--mv-dir", f"{work}/mvlib-media",
                               "--ipc", f"{work}/media.sock", "--mute"])
    try:
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.settimeout(20)
        assert wait(lambda: player.poll() is None and sock.connect_ex(f"{work}/media.sock") == 0, 30), "the player did not start"
        lines = sock.makefile("rb")

        def ipc(line):
            sock.sendall((line + "\n").encode())
            return lines.readline().decode().rstrip("\n")

        def state():
            return json.loads(ipc("state"))

        # The player says itself how long what it plays is, and where it is.
        def plays(title, seconds):
            s = state()
            return s["playingNow"] and s["playing"] == title and abs(s["duration"] - seconds) < 1 and s["position"] > 0.2

        assert wait(lambda: (s := state())["libraryTracks"] == 2 and not s["scanning"] and not s["busy"], 60), "the library was not read"
        check("idle, it is not listed", not told and not bus.name_has_owner(SERVICE), told)

        # An album whose cover is made while it plays.
        ipc("mode music")
        ipc("auto-accent on")
        wait(lambda: state()["albumsShown"] == 1)
        ipc("play-album 0")
        check("playing, it is listed", wait(lambda: plays("One", 90) and told.get("PlaybackStatus") == "Playing"), told)
        check("title and artist", about("xesam:title") == "One" and about("xesam:artist") == ["Ann"] and about("xesam:album") == "Probes", told)
        check("a song's length", wait(lambda: abs(length() - state()["duration"]) < 0.01), (length(), state()["duration"]))
        check("no cover yet", about("mpris:artUrl") is None and state()["trackAccent"] == "", told)
        loads = state()["loads"]
        time.sleep(1.1)  # (the folder has to be newer than the note that it has no picture: CoverCache)
        shutil.copy(f"{work}/media-cover.jpg", f"{work}/lib-media/P/cover.jpg")
        ipc("rescan")
        check("the cover, once it is made", wait(lambda: about("mpris:artUrl")), told)
        check("the app shows it too, and has its color", wait(lambda: state()["trackAccent"] != ""))
        check("and the song played on", state()["loads"] == loads and plays("One", 90), state())
        cover = about("mpris:artUrl")
        dbus.Interface(controls(), PLAYER).Next()
        check("the next song has it too", wait(lambda: about("xesam:title") == "Two") and cover and about("mpris:artUrl") == cover, told)

        # The song's video in its place: it is half a minute longer.
        ipc("video-follows on")
        ipc("play-album 0")
        wait(lambda: plays("One", 120))
        check("the video's length", state()["videoUp"] and wait(lambda: abs(length() - state()["duration"]) < 0.01), (length(), state()["duration"]))
        desktop = dbus.Interface(controls(), PLAYER)
        desktop.SetPosition(dbus.ObjectPath(about("mpris:trackid")), dbus.Int64(100_000_000))
        check("a seek past the song's length", wait(lambda: 100 <= state()["position"] < 110), state()["position"])
        ipc("seek 87")
        check("just before the song's end", wait(lambda: 87 <= state()["position"] < 90), state()["position"])
        desktop.Seek(dbus.Int64(8_000_000))
        # (Not waited for as long as it takes to get there without a jump.)
        check("a jump past it", wait(lambda: 94 < state()["position"] < 105, 3) and state()["playing"] == "One", state()["position"])
        desktop.Seek(dbus.Int64(60_000_000))
        check("a jump past the video's end is the next song", wait(lambda: plays("Two", 80)) and about("xesam:title") == "Two", state())
        check("with its own length", wait(lambda: abs(length() - state()["duration"]) < 0.01), (length(), state()["duration"]))
        check("and never with that of what played before", all(abs(told_length - 80) < 1 for title, told_length in lengths if title == "Two"), lengths)

        desktop.Stop()
        check("stop, and it is not listed", wait(lambda: not told and not bus.name_has_owner(SERVICE)), told)
        ipc("quit")
        check("it quits without an error", player.wait(20) == 0, player.returncode)
    finally:
        if player.poll() is None:
            player.kill()
    print("media controls check:", "ok" if not failed else "FAILED " + ", ".join(failed))
    return 1 if failed else 0


def main():
    player_exe, work = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
    if len(sys.argv) > 3:
        return check_all(player_exe, work)
    if not shutil.which("dbus-run-session"):
        return 77
    run = os.path.join(work, "media-run")
    os.makedirs(run, mode=0o700, exist_ok=True)
    conf = os.path.join(run, "bus.conf")
    pathlib.Path(conf).write_text(BUS)
    env = {k: v for k, v in os.environ.items() if k not in ("WAYLAND_DISPLAY", "DISPLAY", "DBUS_SESSION_BUS_ADDRESS", "QT_QPA_PLATFORMTHEME")}
    env.update(QT_QPA_PLATFORM="offscreen", QT_QUICK_BACKEND="software", XDG_RUNTIME_DIR=run)
    return subprocess.run(["dbus-run-session", "--config-file=" + conf, "--", sys.executable, __file__, player_exe, work, "inside"], env=env, timeout=180).returncode


if __name__ == "__main__":
    sys.exit(main())
