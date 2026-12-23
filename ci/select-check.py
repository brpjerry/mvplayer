#!/usr/bin/env python3
# Picking albums, videos and queue tracks with Ctrl and Shift held, checked
# on the player itself over its --ipc socket (ci/smoke.sh makes the library,
# starts the player on it, offscreen and muted, and runs this). The library:
# albums "Album A" to "Album E", whose artists sort C A E B D, the first
# with four tracks; videos "Song 1" to "Song 5", where 2 is an orphan and 4
# waits for review.
# Usage: select-check.py <socket>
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

    def state(self):
        return json.loads(self("state"))

    # The state once `pred` holds, or as it stands when `timeout` is up.
    def wait(self, pred, timeout=5):
        deadline = time.time() + timeout
        while True:
            s = self.state()
            if pred(s) or time.time() > deadline:
                return s
            time.sleep(0.05)


player = None
failed = []


def check(name, got, wanted):
    ok = got == wanted
    print(("ok    " if ok else "FAIL  ") + name, got if ok else "%s, not %s" % (got, wanted))
    if not ok:
        failed.append(name)


# A real click in the middle of a card or queue row, with the keys held, once
# it has come to rest (cards and panels slide into place).
def mouse(what, row, keys=""):
    where = "card %s %d" % (what, row)
    before, at = None, player(where)
    deadline = time.time() + 10
    while (at != before or at == "not on show") and time.time() < deadline:
        time.sleep(0.2)
        before, at = at, player(where)
    player("click %s %s" % (at, keys))


# The letters of the albums picked, in the order they were picked.
def albums():
    return "".join(key[-1] for key in json.loads(player("selection"))["albums"])


# A click on a row of the albums on show, by the album's letter.
def album(letter, keys):
    rows = [title[-1] for title in json.loads(player("albums"))]
    player("select-album %d %s" % (rows.index(letter), keys))
    return albums()


# Bugs caught: 0, False positives: 0
def check_albums():
    mouse("album", 1, "shift")
    mouse("album", 0, "shift")
    check("albums: two clicks with Shift held", albums(), "AB")
    player("clear-selection")

    check("albums: Shift+click with nothing picked picks the one", album("C", "shift"), "C")
    check("albums: the next Shift+click picks from there", album("E", "shift"), "CDE")
    check("albums: another one replaces that range, backwards too", album("A", "shift"), "ABC")
    check("albums: nothing plays", player.state()["playing"], None)

    player("clear-selection")
    album("A", "ctrl")
    check("albums: Ctrl+click picks one by one", album("D", "ctrl"), "AD")
    check("albums: Ctrl+Shift+click adds the range", album("E", "ctrl+shift"), "ADE")
    check("albums: Shift+click leaves the range alone, from the last Ctrl+click", album("C", "shift"), "CD")

    player("key Escape")
    check("albums: Escape lets them go", albums(), "")
    check("albums: and the start of the range with them", album("B", "shift"), "B")
    check("albums: Ctrl+click on the only one picked lets it go", album("B", "ctrl"), "")
    check("albums: and a range does not start from it", album("D", "shift"), "D")

    # The start of the range is an album, wherever it is by now.
    player("clear-selection")
    album("B", "ctrl")
    player("album-sort artist")
    check("albums: sorted anew between the clicks, the range is of the order on show", album("E", "shift"), "EB")
    player("album-sort title")
    player("search Eli")  # the artist of album D
    check("albums: with its start filtered away, Shift+click picks the one", album("D", "shift"), "D")
    player("search")
    check("albums: which is the start from then on", album("B", "shift"), "BCD")
    player("search Cal")  # of album E
    check("albums: with Ctrl as well, the one is added to the rest", album("E", "ctrl+shift"), "BCDE")
    player("search")
    check("albums: and is the start in its turn", album("D", "shift"), "DE")

    # A plain click plays, and lets the picks and the start of the range go.
    check("albums: a plain click lets them go", album("A", "plain"), "")
    s = player.wait(lambda s: s["active"] and not s["loading"] and not s["paused"], 30)
    check("albums: and plays", (s["queueKind"], s["queueLength"]), ("track", 4))
    player("toggle")  # so that the queue stays where it is
    player.wait(lambda s: s["paused"])
    check("albums: a range does not start from before it", album("C", "shift"), "C")
    player("clear-selection")


# The queue's tracks picked, by their place in album A.
def queue_picks():
    ids = json.loads(player("selection"))["queue"]
    return [track_ids.index(i) + 1 if i in track_ids else "Album B's" for i in ids]


track_ids = []


# Bugs caught: 0, False positives: 0
def check_queue():
    # The ids of the four tracks, in the queue's order.
    for row in range(4):
        player("select-queue %d" % row)
    track_ids[:] = json.loads(player("selection"))["queue"]
    check("queue: Ctrl+click picks its tracks", len(set(track_ids)), 4)
    player("clear-selection")

    def click(row, keys):
        player("select-queue %d %s" % (row - 1, keys))
        return queue_picks()

    mouse("queue", 1, "shift")
    mouse("queue", 2, "shift")
    check("queue: two clicks with Shift held", queue_picks(), [2, 3])
    player("clear-selection")
    check("queue: Shift+click with nothing picked picks the one", click(3, "shift"), [3])
    check("queue: the next one picks from there", click(4, "shift"), [3, 4])
    check("queue: another one replaces that range, backwards too", click(2, "shift"), [2, 3])
    check("queue: Ctrl+Shift+click adds the range", click(4, "ctrl+shift"), [2, 3, 4])
    s = player.state()
    check("queue: the same track is loaded, and paused", (s["index"], s["paused"]), (0, True))

    check("queue: a plain click lets them go", click(3, "plain"), [])
    s = player.wait(lambda s: s["index"] == 2)
    check("queue: and plays that track", s["index"], 2)

    # Another album in the queue: the range has no start there.
    album("B", "plain")
    check("queue: the track of album B", player.state()["queueLength"], 1)
    check("queue: Ctrl+click picks it", click(1, "ctrl"), ["Album B's"])
    album("A", "plain")
    check("queue: album A again", player.state()["queueLength"], 4)
    check("queue: Shift+click there picks the one", click(3, "shift"), [3])
    player("clear-selection")
    player("stop")


# The videos picked, by the number in their title.
def video_picks():
    return sorted(videos[i] for i in json.loads(player("selection"))["videos"])


videos = {}


# Bugs caught: 0, False positives: 0
def check_videos():
    player("mode video")
    check("videos: the library, the one under review not in it", json.loads(player("order")), ["Song 1", "Song 2", "Song 3", "Song 5"])

    def click(title, keys):
        titles = json.loads(player("order"))
        return player("select-video %d %s" % (titles.index(title), keys))

    loads = player.state()["loads"]
    for title in ("Song 1", "Song 3", "Song 5"):
        click(title, "ctrl")
    videos.update(zip(json.loads(player("selection"))["videos"], (1, 3, 5)))
    player("clear-selection")

    click("Song 1", "shift")
    click("Song 5", "shift")
    check("videos: a range leaves out the orphan and the one under review", video_picks(), [1, 3, 5])
    player("video-menu 0")
    player.wait(lambda s: s["videoMenu"])
    player("video-menu-pick")
    deadline = time.time() + 10
    while not (tags := json.loads(player("tag-state")))["opened"] and time.time() < deadline:
        time.sleep(0.05)
    check("videos: Edit tags on one of them is for all of them", (tags["opened"], tags["files"], tags["subject"]), (True, 3, "3 songs"))
    player("tag-cancel")
    player.wait(lambda s: not s["tagEditor"])
    click("Song 2", "shift")
    check("videos: as does a range that ends on the orphan", video_picks(), [1])
    player("clear-selection")
    click("Song 2", "shift")
    check("videos: Shift+click on the orphan alone picks nothing", video_picks(), [])
    click("Song 5", "shift")
    click("Song 3", "shift")
    check("videos: nor does a range start there; backwards", video_picks(), [3, 5])

    # The other way round between the clicks: Song 5 is the first row now.
    player("clear-selection")
    click("Song 5", "ctrl")
    player("sort-direction desc")
    click("Song 3", "shift")
    check("videos: sorted anew between the clicks, the range is of the order on show", video_picks(), [3, 5])
    player("sort-direction asc")
    s = player.state()
    check("videos: nothing has played", (s["loads"], s["playing"]), (loads, None))

    player("section review")
    check("videos: the one that waits for review", json.loads(player("order")), ["Song 4"])
    click("Song 4", "shift")
    check("videos: Shift+click there changes nothing", video_picks(), [3, 5])
    click("Song 4", "ctrl+shift")
    check("videos: nor does Ctrl+Shift+click", video_picks(), [3, 5])
    check("videos: nor plays it", player.state()["loads"], loads)
    player("section library")

    click("Song 1", "plain")
    check("videos: a plain click lets them go", video_picks(), [])
    s = player.wait(lambda s: s["playing"] == "Song 1")
    check("videos: and plays", (s["playing"], s["queueKind"]), ("Song 1", "video"))

    # The player lies over the card of the video that plays.
    player("back")
    s = player.wait(lambda s: s["expand"] == 0 and s["anchor"] and not s["loading"], 20)
    check("videos: the player is back on its card", (s["expand"], s["anchor"] is not None, s["loading"]), (0, True, False))
    click("Song 3", "ctrl")
    mouse("video", 0, "shift")
    check("videos: Shift+click on the one that plays picks up to it", (video_picks(), player.state()["view"]), ([1, 3], "grid"))
    mouse("video", 0, "ctrl")
    check("videos: Ctrl+click lets it go again", (video_picks(), player.state()["view"]), ([3], "grid"))
    mouse("video", 0)
    check("videos: and a plain click lets go and brings the player back", (video_picks(), player.state()["view"]), ([], "player"))
    player("back")

    # Videos play on in the queue across the mode switch: no tracks to pick.
    player("mode music")
    check("queue: Shift+click on a video picks nothing", player("select-queue 2 shift"), "0")
    check("queue: and does not play it", player.state()["playing"], "Song 1")
    player("stop")


def main():
    global player
    player = Player(sys.argv[1])
    player("mode music")
    s = player.wait(lambda s: s["albumsShown"] == 5 and s["libraryTracks"] == 8 and not s["scanning"], 120)
    check("the library is up", (s["albumsShown"], s["libraryTracks"], s["total"]), (5, 8, 4))
    if not failed:
        check_albums()
        check_queue()
        check_videos()
    player("quit")
    print("select check:", "ok" if not failed else "FAILED " + ", ".join(failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
