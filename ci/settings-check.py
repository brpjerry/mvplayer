#!/usr/bin/env python3
# The Settings window's layout, checked on the player itself over its --ipc
# socket (ci/smoke.sh starts the player offscreen on a small library with two
# music folders, Near and Far, and runs this): the row of tabs is at one place
# in every tab, and stays there while a folder is opened in the tree and while
# a notice comes and goes, in a large window and in the smallest; and a
# missing music folder is named above everything else in the Library tab.
# Usage: settings-check.py <socket> <base directory>
import json
import os
import socket
import sys
import time

TABS = ("library", "appearance", "playback", "import", "channels", "judge")


class Player:
    def __init__(self, path, timeout=60):
        deadline = time.time() + timeout
        while True:
            try:
                self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                self.sock.settimeout(5)  # a reply that never comes fails the check rather than hang it
                self.sock.connect(path)
                break
            except OSError:
                if time.time() > deadline:
                    raise
                time.sleep(0.5)
        self.lines = self.sock.makefile("rb")

    def __call__(self, line):
        self.sock.sendall((line + "\n").encode())
        return self.lines.readline().decode().rstrip("\n")

    def state(self):
        return json.loads(self("state"))

    # The state once `pred` holds, or as it stands when `timeout` is up.
    def wait(self, pred, timeout=10):
        deadline = time.time() + timeout
        while True:
            s = self.state()
            if pred(s) or time.time() > deadline:
                return s
            time.sleep(0.05)

    # Where things are in the Settings window once `pred` holds and nothing
    # has moved for a fifth of a second (a tab is laid out a frame after it is
    # chosen), and every place the row of tabs was seen at on the way.
    def places(self, pred=lambda p: True, timeout=10):
        deadline = time.time() + timeout
        seen, last, still = set(), None, 0
        while True:
            p = json.loads(self("settings-places"))
            seen.add(p["tabs"])
            still = still + 1 if p == last else 0
            last = p
            if (still >= 4 and pred(p)) or time.time() > deadline:
                return p, seen
            time.sleep(0.05)


def main():
    player, base = Player(sys.argv[1]), sys.argv[2]
    near, far = base + "/Near", base + "/Far"
    failed = []

    def check(name, ok, *shown):
        print(("ok    " if ok else "FAIL  ") + name, *shown)
        if not ok:
            failed.append(name)

    s = player.wait(lambda s: s["libraryTracks"] == 3 and not s["scanning"], 180)
    check("the library is up", s["libraryTracks"] == 3 and not s["scanning"], s["libraryTracks"])
    player("settings")
    s = player.wait(lambda s: s["settingsOpen"])
    check("the settings are open", s["settingsOpen"])

    for size in ("1440x900", "960x600"):
        width, height = map(int, size.split("x"))
        player("window-size " + size)
        s = player.wait(lambda s: s["height"] == height and s["width"] == width)
        check(size + ": the window has that size", s["height"] == height and s["width"] == width)

        # Bugs caught: 0, False positives: 0
        # One place for the row of tabs, whatever the tab's height.
        places = {}
        for tab in TABS:
            player("settings-tab " + tab)
            places[tab], _ = player.places()
        library = places["library"]
        check(size + ": the tabs are of different heights", len({p["height"] for p in places.values()}) > 1, [p["height"] for p in places.values()])
        check(size + ": the row of tabs is at one place in all of them", len({p["tabs"] for p in places.values()}) == 1, [p["tabs"] for p in places.values()])
        check(size + ": the panel is inside the window", all(p["top"] > 0 and p["top"] + p["height"] < height for p in places.values()))

        # Bugs caught: 0, False positives: 0
        # A folder opened and closed in the tree: the row of tabs stays, and
        # so does the folder's own row, which is under the pointer. In the
        # small window the panel is scrolled down for this.
        player("settings-tab library")
        player.places()
        if height == 600:
            check(size + ": a tall tab uses the window's height", library["height"] >= 0.9 * height, library["height"])
            player("settings-scroll 9999")
            check(size + ": scrolled down", player.state()["settingsY"] > 0, player.state()["settingsY"])
        before, row = player.places()[0], float(player("settings-folder " + near))
        check(size + ": the folder is on show", row > 0, row)
        for step in ("opened", "closed"):
            check(size + ": the folder is there to be " + step, player("folder-expand " + near) == "ok")
            # Taller with the folder's rows where the window has room for them,
            # as tall as before otherwise.
            grows = step == "opened" and height == 900
            fits = lambda p: p["height"] > before["height"] + 1 if grows else abs(p["height"] - before["height"]) < 1
            after, seen = player.places(fits)
            check(size + ": a folder " + step + ": the panel is as tall as it should be", fits(after), before["height"], after["height"])
            check(size + ": a folder " + step + ": the row of tabs stayed", seen == {library["tabs"]}, seen)
            now = float(player("settings-folder " + near))
            check(size + ": a folder " + step + ": its row stayed", abs(now - row) < 1, row, now)
        player("settings-scroll 0")

        # Bugs caught: 0, False positives: 0
        # A music folder goes missing while the tab is on show: its notice is
        # the first thing in the tab, and the row of tabs stays.
        os.rename(far, base + "-aside")
        player("rescan")
        after, seen = player.places(lambda p: p["notice"] >= 0, 60)
        check(size + ": the missing folder is named", [a["path"] for a in json.loads(player("away-folders"))] == [far])
        check(size + ": its notice is first in the tab", library["tabs"] < after["notice"] < after["music"] and after["notice"] == library["music"], after)
        check(size + ": the row of tabs stayed as it came", seen == {library["tabs"]}, seen)
        os.rename(base + "-aside", far)
        player.wait(lambda s: not s["scanning"], 60)
        player("rescan")
        after, seen = player.places(lambda p: p["notice"] < 0, 60)
        check(size + ": the folder is back, the notice gone", after["notice"] < 0 and after["music"] == library["music"], after)
        check(size + ": the row of tabs stayed as it went", seen == {library["tabs"]}, seen)
        player.wait(lambda s: not s["scanning"], 60)

    player("quit")
    print("settings check:", "ok" if not failed else "FAILED " + ", ".join(failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
