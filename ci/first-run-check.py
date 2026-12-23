#!/usr/bin/env python3
# The first run, checked on the player itself over its --ipc socket: from an
# empty configuration to the base directory, to the folders ticked under it
# (the welcome page's second step, which stays until Continue), to the grid,
# and what the empty video grid and the import panel say there; and that what
# is for the library on show does nothing beside the welcome page. It starts
# and ends the player itself, since what is remembered from one run to the
# next is part of it.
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
import sqlite3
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


KEYS = ("welcome", "emptyGrid", "emptyText", "importsText", "musicDirs", "libraryTracks", "counts", "scanning")
NOT_FOUND = "could be found"  # only said once every track was looked up
UNTICKED = "No folder is ticked"
# What the controls beside the grid change.
USED = ("mode", "facet", "albumFacet", "sidebar", "section", "sortMode", "albumSort", "sortDescending", "albumDescending",
        "musicPanelOn", "sortMenu", "tagsMenu", "sidebarMenu", "importsOpen", "settingsShown")


def main():
    work, command = os.path.abspath(sys.argv[1]), sys.argv[2:]
    music, ada, spare = (os.path.join(work, d) for d in ("music", "music/Ada", "spare"))
    hold, fail = os.path.join(work, "hold"), os.path.join(work, "fail")
    failed = []
    player = None
    log = open(os.path.join(work, "log"), "ab")

    def start(library, settings=None):
        nonlocal player
        if player:
            player.end()
        player = Player(command + ["--config", os.path.join(work, (settings or library) + ".conf"), "--mv-dir", os.path.join(work, library)],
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

    # Why the grid is empty. Where no track is to be looked up, the import
    # panel says the same.
    def grid(kind):
        def agree(s):
            return kind not in ("unticked", "noTracks", "unavailable") or s["emptyText"].split(". ")[0] in s["importsText"]
        return lambda s: (s["welcome"] == "" and s["emptyGrid"] == kind and (NOT_FOUND in s["emptyText"]) == (kind == "notFound")
                          and (UNTICKED in s["importsText"]) == (kind == "unticked") and agree(s))

    # A lookup is under way, and not just a scan that may lead to one.
    def looking(s):
        return grid("looking")(s) and not s["scanning"] and s["counts"].get("pending", 0) > 0

    # A click on a tool of the top bar, `across` its width, or on a row of the
    # sidebar. The tools slide as the search box, the import's progress or a
    # panel changes its width: they are clicked once they have been still for
    # a tenth of a second.
    def tool(name, across=0.5):
        last, still, deadline = None, 0, time.time() + 5
        while still < 3 and time.time() < deadline:
            places = json.loads(player("top-bar"))["tools"]
            still = still + 1 if places == last else 0
            last = places
            time.sleep(0.035)
        t = {t["name"]: t for t in last}[name]
        return "click %d %d" % (t["x"] + across * t["width"], t["y"] + t["height"] / 2)

    def row(name, click="click"):
        return "%s %d %d" % (click, *json.loads(player("sidebar-places"))[name])

    # The controls that are for the library on show: how each is used, and what
    # that changes ("focus": what has the keyboard).
    def controls(mode):
        both = [("search", lambda: tool("search"), "focus"), ("sort", lambda: tool("sort"), "sortMenu"),
                ("the tag selector", lambda: row("tags"), "tagsMenu"), ("the filter", lambda: row("filter"), "focus"),
                ("Ctrl+M", lambda: "key Ctrl+M", "mode"), ("Ctrl+Tab", lambda: "key Ctrl+Tab", "mode"),
                ("Ctrl+F", lambda: "key Ctrl+F", "focus"), ("/", lambda: "key /", "focus")]
        if mode == "music":
            return both + [("Videos", lambda: tool("mode", 0.25), "mode"), ("the direction", lambda: tool("direction"), "albumDescending"),
                           ("Recently Added", lambda: row("recent"), "albumFacet"), ("a listed artist", lambda: row("row"), "albumFacet"),
                           ("the panel's switch", lambda: "click " + player("panel-switch"), "musicPanelOn")]
        return both + [("Music", lambda: tool("mode", 0.75), "mode"), ("the direction", lambda: tool("direction"), "sortDescending"),
                       ("Recently Added", lambda: row("recent"), "facet"), ("a right click on All Videos", lambda: row("all", "rclick"), "sidebarMenu"),
                       ("the way to review", lambda: tool("review"), "section"), ("the way to the orphans", lambda: tool("orphans"), "section")]

    # What a click or a key changes.
    def use(line):
        def look():
            s = json.loads(player("state"))
            return dict({k: s[k] for k in USED}, focus=player("focus"))
        before = look()
        player(line)
        after = look()
        return {k for k in after if after[k] != before[k]}

    # Everything put back, and closed.
    def rest(mode):
        for line in ("key Escape", "mode " + mode, "facet all", "album-facet all", "section library", "music-panel on", "imports off", "settings off"):
            player(line)
        player.wait(lambda s: not any(s[k] for k in ("sortMenu", "tagsMenu", "sidebarMenu", "importsOpen", "settingsShown"))
                    and player("focus") == "QQuickRootItem")

    def used(name, line, wanted):
        changed = use(line)
        ok = wanted in changed if wanted else not changed
        print(("ok    " if ok else "FAIL  ") + name, sorted(changed))
        if not ok:
            failed.append(name)

    # None of them does anything (else the next one has a fresh start).
    def off(where, mode):
        rest(mode)
        for name, how, _ in controls(mode):
            used("%s, %s: %s does nothing" % (where, mode, name), how(), None)
            if failed:
                rest(mode)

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
        check("nothing ticked yet: the import panel says so", lambda s: UNTICKED in s["importsText"])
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

        # Bugs caught: 0, False positives: 1
        # Beside the welcome page no library is on show: what would sort,
        # search, narrow or switch it does nothing, by click or by key, and
        # works from Continue on. What is not about that works all along:
        # Settings, and the import button where there is something to see. (The
        # settings are lost, and the video library is there from before, with
        # an orphan and a video under review. It cannot save a verdict.)
        start("spare-videos")
        player("base-dir " + music)
        player.wait(lambda s: s["libraryTracks"] == 3 and not s["scanning"], 30)
        player.end()
        player = None
        with sqlite3.connect(os.path.join(work, "spare-videos", ".mvplayer", "library.db")) as db:
            for name, review in (("waits", 1), ("orphan", 0)):
                with open(os.path.join(work, "spare-videos", name + ".mkv"), "w") as f:
                    f.write("made up")
                db.execute("INSERT INTO videos (yt_id, yt_title, title, artist, path, duration, review, added_at) VALUES (?, ?, ?, 'Sam', ?, 60, ?, 1)",
                           (name, name, name, name + ".mkv", review))
            waits, = db.execute("SELECT id FROM videos WHERE yt_id = 'waits'").fetchone()
            db.execute("INSERT INTO candidates (video_id, track_key) SELECT ?, CASE WHEN recording > 0 THEN recording ELSE -id END FROM tracks WHERE title = 'Third'", (waits,))
            db.execute("CREATE TRIGGER full BEFORE DELETE ON videos BEGIN SELECT RAISE(ABORT, 'database or disk is full'); END")
        db.close()
        start("spare-videos", "lost")
        check("the settings lost: the base directory is asked for", lambda s: s["welcome"] == "base" and s["reviewCount"] == 1 and s["orphanCount"] == 1)
        off("no library yet", "video")
        used("no library yet: nor does the import button", tool("imports"), None)
        used("no library yet: Settings opens", row("settings"), "settingsShown")
        rest("video")
        player("reject %d" % waits)
        check("a verdict that cannot be saved", lambda s: s["saveProblem"] != "")
        used("no library yet: the import button tells of it", tool("imports"), "importsOpen")
        rest("video")
        player("base-dir " + music)
        player("check-folder " + os.path.join(music, "Cal"))
        check("a lookup is under way beside the folders", lambda s: s["welcome"] == "folders" and s["status"].startswith("Finding videos"), 30)
        for mode in ("video", "music"):
            off("the folders", mode)
            used("the folders, %s: Settings opens" % mode, row("settings"), "settingsShown")
            rest(mode)
            used("the folders, %s: the import button opens its panel" % mode, tool("imports"), "importsOpen")
        rest("video")
        answer("Continue, to that library", "welcome-continue", "ok")
        for mode in ("video", "music"):
            rest(mode)
            for name, how, wanted in controls(mode):
                used("Continue, %s: %s works" % (mode, name), how(), wanted)
                rest(mode)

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
