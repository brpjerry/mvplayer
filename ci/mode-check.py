#!/usr/bin/env python3
# The two libraries, checked on the player itself over its --ipc socket
# (ci/smoke.sh starts the player, offscreen and muted, on a library with
# videos in each section of the grid, and runs this): whichever section of
# the video library is on show, the music library has its own list in the
# sidebar and no review panel, and the way back brings the section's again;
# a video under review that plays on over the albums keeps its popup.
# Usage: mode-check.py <socket>
import json
import socket
import sys
import time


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

    # The state once `pred` holds, or as it stands when `timeout` is up.
    def wait(self, pred, timeout=5):
        deadline = time.time() + timeout
        while True:
            s = json.loads(self("state"))
            if pred(s) or time.time() > deadline:
                return s
            time.sleep(0.05)


KEYS = ("mode", "section", "sidebarSection", "sidebarRows", "sidebarMenu", "panel", "panelPlaying", "playing", "paused", "sourcesOpen", "sourcesFile", "shown", "gridColumns", "contentY")
# How many album artists each list has (ci/smoke.sh): no two alike, so that
# the number says whose list it is.
MUSIC = 1
SECTIONS = {"library": 3, "review": 4, "orphans": 2}


def main():
    player = Player(sys.argv[1])
    failed = []

    # Waits for `pred`, and says whether it came. Gives the state.
    def check(name, pred, timeout=5):
        s = player.wait(pred, timeout)
        ok = bool(pred(s))
        print(("ok    " if ok else "FAIL  ") + name, {k: s.get(k) for k in KEYS})
        if not ok:
            failed.append(name)
        return s

    player("mode video")  # (the mode is remembered, and the scrub check left the other one)
    check("the library is up", lambda s: s["reviewCount"] == 40 and s["orphanCount"] == 2 and s["albumsShown"] == 1 and not s["scanning"], 60)

    # Bugs caught: 0, False positives: 0
    def own_list(section):
        return lambda s: (s["mode"] == "video" and s["sidebarSection"] == section and s["sidebarRows"] == SECTIONS[section]
                          and s["panel"] == (section == "review"))
    for section in SECTIONS:
        player("section " + section)
        check(section + ": its list", own_list(section))
        player("mode music")
        check(section + ", then music: the albums' list, no review panel",
              lambda s: s["mode"] == "music" and s["sidebarSection"] == "library" and s["sidebarRows"] == MUSIC and not s["panel"])
        player("mode video")
        check(section + ", and back: its list again", own_list(section))

    # Bugs caught: 0, False positives: 0
    # Beside the panel the control bar has no popup, over the albums it does,
    # with the music file of the candidate on show.
    player("section review")
    player("play 0")
    check("a video under review plays, the panel is about it", lambda s: s["active"] and not s["loading"] and s["position"] > 0.2 and s["panelPlaying"], 30)
    player("toggle")  # (it stays the one that plays)
    check("and is paused", lambda s: s["paused"] and s["playing"])
    player("sources")
    check("no popup beside the panel", lambda s: s["panel"] and not s["sourcesOpen"])
    player("mode music")
    player("sources")
    check("over the albums: the popup, with its music file",
          lambda s: s["playing"] and not s["panel"] and s["sourcesOpen"] and (s["sourcesFile"] or "").endswith("02.flac"))
    player("mode video")
    check("and back: the panel in its place", lambda s: s["panel"] and s["panelPlaying"] and not s["sourcesOpen"])

    # Bugs caught: 0, False positives: 0
    # The bar's "+N" goes to another video under review: out of the albums,
    # and out of a search that leaves it out.
    player("mode music")
    player("search Scrub")
    check("the album found, no video under review", lambda s: s["mode"] == "music" and s["albumsShown"] == 1 and s["shown"] == 0)
    there = int(player("elsewhere"))
    check("+N over the albums: the review queue, all of it", lambda s: there > 0 and own_list("review")(s) and s["shown"] == s["reviewCount"])

    # Bugs caught: 0, False positives: 0
    # The card is in view, also far down in a window that has fewer columns
    # since the grid was last on show.
    last = json.loads(player("candidates %d" % player.wait(lambda s: s["panelVideo"] > 0)["panelVideo"]))[0]["elsewhere"][-1]
    player("resize 1900 720")
    wide = check("wide", lambda s: s["width"] == 1900 and s["gridColumns"] > 3)
    player("mode music")
    check("the albums, the grid gone", lambda s: s["mode"] == "music" and not s["panel"])
    time.sleep(0.4)  # (its fade)
    player("resize 1100 720")
    check("narrow", lambda s: s["width"] == 1100)
    row = int(player("reveal %d" % last))

    def in_view(s):
        top = row // s["gridColumns"] * s["cellHeight"] - (s["contentY"] - s["originY"])
        return s["gridColumns"] < wide["gridColumns"] and -s["cellHeight"] / 2 < top < s["gridHeight"] - s["cellHeight"] / 2
    time.sleep(0.6)  # (the grid settles)
    check("the card asked for is in view", lambda s: row > 20 and s["mode"] == "video" and in_view(s))
    player("stop")

    # Bugs caught: 0, False positives: 0
    # The sidebar's "Re-import N videos" counts videos; over the albums the
    # number was one of albums, and the videos those of the section left.
    player("mode music")
    player("reimport-menu Sam")
    check("no re-import of videos from the albums' list", lambda s: s["mode"] == "music" and not s["sidebarMenu"])
    player("mode video")
    player("section library")
    check("the video library", own_list("library"))
    player("reimport-menu Sam")
    check("re-import from the videos' list", lambda s: s["sidebarMenu"])

    player("quit")
    print("mode check:", "ok" if not failed else "FAILED " + ", ".join(failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
