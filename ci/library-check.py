#!/usr/bin/env python3
# Another video library is opened while the player runs, checked on the player
# itself over its --ipc socket (ci/smoke.sh makes the libraries, starts the
# player on the first, offscreen and muted, and runs this). Tracks and videos
# go by their numbers in one library's database: nothing that holds a number
# of the old library may be left to act on the new one. The two libraries are
# of the same four songs in the same music folder, numbered from 1 up:
#   first:  Ada 1, Ada 2, Ben 1, Ben 2   (video 1 is Ada 1's, 2 waits for a verdict on Ada 2)
#   second: Ben 1, Ben 2, Ada 1, Ada 2   (video 1 is Ben 1's, 2 waits for a verdict on Ben 2)
# While <hold file> exists, no YouTube search comes back.
# Usage: library-check.py <socket> <music folder> <first MV folder> <second MV folder> <hold file>
import json
import os
import socket
import sys
import time


class Player:
    def __init__(self, path, timeout=60):
        deadline = time.time() + timeout
        while True:
            try:
                self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                self.sock.settimeout(20)  # a reply that never comes fails the check rather than hang it
                self.sock.connect(path)
                break
            except OSError:
                if time.time() > deadline:
                    raise
                time.sleep(0.5)
        self.lines = self.sock.makefile("rb")

    def __call__(self, line):
        return self.at_once(line)[0]

    # Several commands, with nothing done between them.
    def at_once(self, *lines):
        self.sock.sendall("".join(line + "\n" for line in lines).encode())
        return [self.lines.readline().decode().rstrip("\n") for _ in lines]

    # The state once `pred` holds, or as it stands when `timeout` is up.
    def wait(self, pred, timeout=5):
        deadline = time.time() + timeout
        while True:
            s = json.loads(self("state"))
            if pred(s) or time.time() > deadline:
                return s
            time.sleep(0.05)


KEYS = ("mode", "playing", "active", "position", "loads", "queueLength", "pendingNext", "libraryTracks")


def main():
    player = Player(sys.argv[1])
    music, first, second, hold = sys.argv[2:6]
    failed = []

    # Waits for `pred`, and says whether it came. Gives the state.
    def check(name, pred, timeout=5, also=()):
        s = player.wait(pred, timeout)
        ok = bool(pred(s))
        print(("ok    " if ok else "FAIL  ") + name, {k: s.get(k) for k in KEYS + tuple(also)})
        if not ok:
            failed.append(name)
        return s

    def ready(tracks=4):
        return lambda s: s["libraryTracks"] == tracks and not s["scanning"] and not s["busy"]

    def open_library(folder):
        player("mv-dir " + folder)

    def nothing_plays(s):
        return (s["playing"] is None and not s["active"] and not s["loading"] and s["queueLength"] == 0 and s["index"] == -1
                and s["pendingNext"] == -1 and s["view"] == "grid")

    def play_album(row, title):
        player("mode music")
        player("play-album %d 0" % row)
        return check(title + " plays", lambda s: s["playing"] == title and s["active"] and s["position"] > 0.2 and s["queueLength"] == 2, 20)

    check("the first library is up", ready(), 60)

    # Bugs caught: 0, False positives: 0
    # Another base directory, and a rescan, are the same library: it plays on.
    before = play_album(0, "Ada 1")
    for name, command, tracks in (("a narrower base directory", "base-dir " + os.path.join(music, "Ada"), 2),
                                  ("the wider one again", "base-dir " + music, 4), ("all of it ticked again", "check-folder " + music, 4),
                                  ("a rescan", "rescan", 4)):
        player(command)
        s = check(name + " is read", ready(tracks), 20)
        before = check(name + ": the same track plays on", lambda s: s["playing"] == "Ada 1" and s["queueLength"] == 2
                       and s["loads"] == before["loads"] and s["active"] and not s["paused"] and s["position"] > before["position"] + 0.1)

    # Bugs caught: 0, False positives: 0
    # Another library: nothing plays, and no row of the queue is left whose
    # number is another song's now (its tags were edited in that song's file).
    player("select-queue 1")
    player("queue-menu 1")
    check("a queue track is picked, the menu of another is open", lambda s: s["selectedQueue"] == 1 and s["queueMenu"], also=("selectedQueue", "queueMenu"))
    open_library(second)
    check("the second library: nothing plays, the queue is empty", nothing_plays)
    check("nothing is picked, the menu is closed", lambda s: s["selectedQueue"] == 0 and not s["queueMenu"], also=("selectedQueue", "queueMenu"))
    player("queue-menu 0")
    player.wait(lambda s: s["queueMenu"], 1)
    player("queue-menu-pick")
    s = player.wait(lambda s: s["tagEditor"], 1)
    check("no way from the old queue to the tag editor", lambda s: not s["tagEditor"], 0)
    if s["tagEditor"]:
        edit = json.loads(player("tag-state"))
        print("      “Edit tags” of “%s” is about the file of “%s”" % (edit["subject"], edit["fields"][0]["value"]))
        player("tag-cancel")
    check("the second library is read", ready(), 20)

    # Bugs caught: 0, False positives: 0
    # Its own albums play, and "Music video" of a track is on its way to the
    # video (the track fades out first) when the library goes.
    play_album(1, "Ben 1")
    player("music-video")
    check("the video takes over", lambda s: s["queueKind"] == "video", also=("queueKind", "loading"))
    open_library(first)
    check("the first library: nothing plays", nothing_plays)
    time.sleep(1)  # (longer than the fade)
    check("and nothing comes after all", nothing_plays, 0)
    check("the first library is read", ready(), 20)

    # Bugs caught: 0, False positives: 0
    # Whatever is open for a video, a track or an album closes. (The desktop's
    # folder dialog leaves the window free, so any of it can be.)
    folders = [second, first]
    for name, mode, command, key in (("the tag editor", "music", "tag-editor tracks 1", "tagEditor"),
                                     ("a channel's dialog", "video", "channel-dialog 2 deny", "channelDialog"),
                                     ("the dialog to replace a video", "video", "replace-dialog 1", "replaceDialog"),
                                     ("an album's menu", "music", "album-menu 0", "albumMenu"),
                                     ("a video's menu", "video", "video-menu 0", "videoMenu"),
                                     ("the sidebar's menu", "video", "reimport-menu ", "sidebarMenu")):
        player("mode " + mode)
        player(command)
        check(name + " is open", lambda s: s[key], also=(key,))
        if key == "tagEditor":
            player("tag-set GENRE Wrong")
        open_library(folders[0])
        check(name + " closes with its library", lambda s: not s[key], also=(key,))
        if key == "tagEditor":
            answer = player("tag-save")
            print(("ok    " if answer == "nothing to write" else "FAIL  ") + "and writes nothing:", answer)
            if answer != "nothing to write":
                failed.append("the tag editor writes nothing")
        check("the next library is read", ready(), 20)
        folders.reverse()

    # Bugs caught: 0, False positives: 0
    # The review panel is about the first in the queue, which has the same
    # number in both libraries; and the popup of a video goes with it.
    player("mode video")
    player("section review")
    check("the review panel: the first library's", lambda s: s["panelVideo"] == 2 and s["panelTitle"] == "Ada 2" and s["panelFile"].endswith("/Ada/2.flac"),
          also=("panelVideo", "panelTitle", "panelFile"))
    player("play 0")
    check("it plays", lambda s: s["active"] and not s["loading"] and s["panelPlaying"], 20)
    player("mode music")
    player("sources")
    check("its popup is open over the albums", lambda s: s["sourcesOpen"], also=("sourcesOpen",))
    open_library(second)
    check("the second library: nothing plays, the popup is closed", lambda s: nothing_plays(s) and not s["sourcesOpen"], also=("sourcesOpen",))
    player("mode video")
    check("the review panel: the second library's", lambda s: s["panelVideo"] == 2 and s["panelTitle"] == "Ben 2" and s["panelFile"].endswith("/Ben/2.flac"),
          also=("panelVideo", "panelTitle", "panelFile"))
    check("the second library is read again", ready(), 20)

    # Bugs caught: 0, False positives: 0
    # The same with the review panel on show, and with the import panel open:
    # it lists the tracks without a video, which are as many in both.
    player("imports on")
    check("the import panel: the second library's", lambda s: sorted(s["noVideo"]) == ["Ada 1", "Ada 2"], also=("noVideo",))
    open_library(first)
    check("the import panel: the first library's", lambda s: sorted(s["noVideo"]) == ["Ben 1", "Ben 2"], also=("noVideo",))
    check("the review panel too", lambda s: s["panel"] and s["panelVideo"] == 2 and s["panelTitle"] == "Ada 2" and s["panelFile"].endswith("/Ada/2.flac"),
          also=("panelVideo", "panelTitle", "panelFile"))
    player("imports off")
    check("the first library is read again", ready(), 20)
    open_library(second)
    check("and the second", ready(), 20)

    # Bugs caught: 0, False positives: 0
    # What was under way in the old library ends with it, and is not told of
    # the next one: the search for a replacement, and lookups that had only
    # just begun (they stayed in the import panel, searching for good).
    open(hold, "w").close()
    player("replace-dialog 1")
    check("a search is under way", lambda s: s["replacing"] and s["replaceStage"] != "", 10, also=("replacing", "replaceStage"))
    open_library(first)
    check("the first library: no search", lambda s: not s["replacing"] and s["replaceStage"] == "", also=("replacing", "replaceStage"))
    check("the first library is read once more", ready(), 20)
    queued = player.at_once("reimport-album 0", "reimport-album 1", "mv-dir " + second)
    print("      lookups queued in the first library:", queued[:2])
    check("the second library: no lookups", lambda s: ready()(s) and s["jobs"] == 0, 20, also=("jobs", "busy"))
    os.remove(hold)

    player("quit")
    print("library check:", "ok" if not failed else "FAILED " + ", ".join(failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
