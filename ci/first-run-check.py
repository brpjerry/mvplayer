#!/usr/bin/env python3
# The first run, checked on the player itself over its --ipc socket: from an
# empty configuration to the base directory, to the folders ticked under it
# (the welcome page's second step, which stays until Continue), to the grid,
# and what the empty video grid says there. It starts and ends the player
# itself, since what is remembered from one run to the next is part of it.
# ci/smoke.sh gives it a folder of its own to work in, with
#   music/Ada, Ben, Cal   a song each, the first two of one album
#   yt-dlp                the stand-in, which finds nothing: it waits while
#                         there is a file "hold", and fails while there is
#                         one "fail"
# Usage: first-run-check.py <folder> <player command...>
import json
import os
import shutil
import socket
import subprocess
import sys
import time


class Player:
    def __init__(self, command, path, log, timeout=60):
        self.process = subprocess.Popen(command + ["--ipc", path], stdout=log, stderr=log)
        deadline = time.time() + timeout
        while True:
            try:
                self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                self.sock.settimeout(5)  # a reply that never comes fails the check rather than hang it
                self.sock.connect(path)
                break
            except OSError:
                if time.time() > deadline or self.process.poll() is not None:
                    self.process.kill()
                    self.process.wait()
                    raise
                time.sleep(0.1)
        self.lines = self.sock.makefile("rb")

    def __call__(self, line):
        self.sock.sendall((line + "\n").encode())
        return self.lines.readline().decode().rstrip("\n")

    # The state once `pred` holds, or as it stands when `timeout` is up.
    def wait(self, pred, timeout=5):
        deadline = time.time() + timeout
        while True:
            s = json.loads(self("state"))
            if pred(s) or time.time() > deadline:
                return s
            time.sleep(0.05)

    def end(self):
        self("quit")
        if self.process.wait(20) != 0:
            raise SystemExit("the player ended with %d when told to quit" % self.process.returncode)


KEYS = ("welcome", "emptyGrid", "emptyText", "musicDirs", "libraryTracks", "counts", "scanning")
NOT_FOUND = "could be found"  # only said once every track was looked up


def main():
    work, command = os.path.abspath(sys.argv[1]), sys.argv[2:]
    music, ada, spare = (os.path.join(work, d) for d in ("music", "music/Ada", "spare"))
    hold, fail = os.path.join(work, "hold"), os.path.join(work, "fail")
    failed = []
    player = None
    log = open(os.path.join(work, "log"), "ab")

    def start(library):
        nonlocal player
        if player:
            player.end()
        player = Player(command + ["--config", os.path.join(work, library + ".conf"), "--mv-dir", os.path.join(work, library)],
                        os.path.join(work, "s"), log)

    # Waits for `pred`, and says whether it came.
    def check(name, pred, timeout=5):
        s = player.wait(pred, timeout)
        ok = bool(pred(s))
        print(("ok    " if ok else "FAIL  ") + name, {k: s.get(k) for k in KEYS})
        if not ok:
            failed.append(name)

    def answer(name, line, wanted):
        said = player(line)
        print(("ok    " if said == wanted else "FAIL  ") + name, repr(said))
        if said != wanted:
            failed.append(name)

    def grid(kind):
        return lambda s: s["welcome"] == "" and s["emptyGrid"] == kind and (NOT_FOUND in s["emptyText"]) == (kind == "notFound")

    # A lookup is under way, and not just a scan that may lead to one.
    def looking(s):
        return grid("looking")(s) and not s["scanning"] and s["counts"].get("pending", 0) > 0

    try:
        # Bugs caught: 0, False positives: 0
        # Base directory, then the folders, which stay until Continue: when
        # one is ticked, and when the run ends before that.
        open(hold, "w").close()
        start("videos")
        check("an empty configuration: the base directory is asked for", lambda s: s["welcome"] == "base")
        answer("nothing to continue to yet", "welcome-continue", "no such button")
        player("base-dir " + music)
        check("then the folders under it", lambda s: s["welcome"] == "folders" and s["musicDirs"] == [])
        check("the music is read meanwhile", lambda s: s["libraryTracks"] == 3, 30)
        names = [os.path.basename(row["path"]) for row in json.loads(player("folder-tree"))]
        if names != ["music", "Ada", "Ben", "Cal"]:
            failed.append("the folders to tick: %s" % names)
        player("check-folder " + ada)
        check("one ticked: it is a video folder, and the step stays", lambda s: s["welcome"] == "folders" and s["musicDirs"] == [ada])
        start("videos")
        check("ended before Continue: the step again, with the tick", lambda s: s["welcome"] == "folders" and s["musicDirs"] == [ada])
        answer("Continue", "welcome-continue", "ok")

        # Bugs caught: 0, False positives: 0
        # Only a library whose every track was looked up is told that no
        # video could be found.
        check("the grid, while its track is looked up", looking, 30)
        os.remove(hold)
        check("looked up, and nothing found", grid("notFound"), 30)
        start("videos")
        check("the next start: the grid, no step", grid("notFound"), 30)
        player("uncheck-folder " + ada)
        check("nothing ticked", grid("unticked"), 30)
        player("facet recent")
        check("the same in Recently Added", grid("unticked"))
        player("facet all")
        player("settings-tab playback")
        player("empty-folders")
        s = player.wait(lambda s: s["settingsOpen"])
        if not (s["settingsOpen"] and s["settingsTab"] == "library"):
            failed.append("its button opens Settings at the library")
        player("settings off")
        open(hold, "w").close()
        player("lookup-album 0")
        check("nothing ticked, an album asked for", looking, 30)
        player("unlookup-album 0")
        os.remove(hold)
        check("and no more", grid("unticked"), 30)
        player("reimport-path " + os.path.join(music, "Ben"))
        check("nothing ticked, a track re-imported by hand", grid("notFound"), 30)
        open(fail, "w").close()
        player("check-folder " + os.path.join(music, "Cal"))
        check("a lookup that failed is still to come", lambda s: grid("later")(s) and s["counts"].get("failed", 0) > 0, 30)

        # Bugs caught: 0, False positives: 0
        # Ticked while the music is still being read for the first time (sent
        # in one go, so that no scan can end in between): at no moment is the
        # folder said to have no music.
        os.remove(fail)
        open(hold, "w").close()
        start("hasty")
        player.sock.sendall(("base-dir %s\ncheck-folder %s\nwelcome-continue\n" % (music, ada)).encode())
        said = [player.lines.readline() for _ in range(3)]
        kinds = set()
        check("ticked during the first scan", lambda s: kinds.add(s["emptyGrid"]) or looking(s), 30)
        if said[-1] != b"ok\n" or kinds != {"looking"}:
            failed.append("ticked during the first scan, the grid said: %s" % sorted(kinds))

        # Bugs caught: 0, False positives: 0
        # A video folder that cannot be made: not the music's fault.
        open(os.path.join(work, "broken"), "w").close()
        start("broken")
        player("base-dir " + music)
        player("check-folder " + ada)
        player("welcome-continue")
        check("no video library", grid("unavailable"))

        # Bugs caught: 0, False positives: 0
        # A base directory with no music, and one that is missing at the next
        # start (a drive not mounted): there is a way on from both.
        os.mkdir(spare)
        start("empty")
        player("base-dir " + spare)
        check("a base directory without music: the folders", lambda s: s["welcome"] == "folders")
        answer("and on, with none ticked", "welcome-continue", "ok")
        check("to the grid", grid("unticked"))
        player("check-folder " + spare)
        check("ticked, with no music in it", grid("noTracks"))
        player.end()
        player = None
        os.rmdir(spare)
        start("empty")
        check("missing: said so", lambda s: s["welcome"] == "missing")
        answer("nothing behind the page", "welcome-continue", "no such button")
        os.mkdir(spare)
        player("rescan")
        check("back, and looked for again: the grid", grid("noTracks"))
        player.end()
        player = None
        os.rmdir(spare)
        start("empty")
        os.mkdir(spare)
        player("base-dir " + spare)
        check("back, and selected again: the grid", grid("noTracks"))
        player.end()
        player = None
        os.rmdir(spare)
        start("drive")
        player("base-dir " + spare)
        check("selected, and gone", lambda s: s["welcome"] == "missing" and not s["scanning"])
        shutil.copytree(ada, spare)
        player("settings")
        player.wait(lambda s: s["settingsOpen"])
        player("settings off")
        check("back, and found by Settings: its music is read", lambda s: s["welcome"] == "folders" and s["libraryTracks"] == 1, 30)
        shutil.rmtree(spare)
        start("empty")
        player("base-dir " + music)
        check("another one selected: its folders", lambda s: s["welcome"] == "folders" and s["musicDirs"] == [] and s["libraryTracks"] == 3, 30)
        os.rename(music, music + "-away")
        player("rescan")
        check("gone while it runs: said so", lambda s: s["welcome"] == "missing")
        start("empty")
        check("missing before Continue, its music known: said so", lambda s: s["welcome"] == "missing")
        answer("and on to that library", "welcome-continue", "ok")
        check("to the grid", grid("unticked"))
        player.end()
        player = None
    finally:
        if player:
            player.process.kill()
    print("first run check:", "ok" if not failed else "FAILED " + ", ".join(failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
