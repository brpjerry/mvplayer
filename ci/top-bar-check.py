#!/usr/bin/env python3
# The top bar, checked on the player itself over its --ipc socket with real
# clicks (ci/smoke.sh makes the library, starts the player on it, offscreen
# and muted, and runs this): that everything in it has its place in every
# window, and that the way to the review queue stays while the last verdict
# can be taken back there. The library: videos "One" and "Two" under review,
# with the judge's answers to both, in advice mode, only the first a sure one;
# two orphans; and tracks whose lookup does not end, so that the import's
# progress is on show.
# Usage: top-bar-check.py <socket>
import json
import socket
import sys
import time

SMALLEST = 960
ALWAYS = {"mode", "imports", "review", "orphans", "sort", "direction", "search"}
JUDGE = {"review-all", "accept-all"}
QUESTION = {"question", "go", "cancel"}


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

    # Where everything in the bar is, once `pred` holds and nothing has moved
    # for a tenth of a second (panels, the import's progress and the search
    # box slide).
    def bar(self, pred=lambda p: True, timeout=5):
        deadline = time.time() + timeout
        last, still = None, 0
        while True:
            p = json.loads(self("top-bar"))
            still = still + 1 if p == last else 0
            last = p
            if (still >= 3 and pred(p)) or time.time() > deadline:
                return p
            time.sleep(0.035)


player = None
failed = []


def check(name, ok, *shown):
    print(("ok    " if ok else "FAIL  ") + name, *shown)
    if not ok:
        failed.append(name)


def click(item):
    player("click %d %d" % (item["x"] + item["width"] / 2, item["y"] + item["height"] / 2))


# A click on a tool of the bar, or on a row of its menu.
def pick(name, where="tools"):
    found = [t for t in player.bar(lambda p: name in names(p[where]))[where] if t["name"] == name]
    if not found:
        raise SystemExit("no %s among the %s" % (name, where))
    click(found[0])
    return found[0]


def names(items):
    return {t["name"] for t in items}


def resize(width):
    player("window-size %dx700" % width)
    p = player.bar(lambda p: p["bar"]["x"] + p["bar"]["width"] == width)
    if p["bar"]["x"] + p["bar"]["width"] != width:
        raise SystemExit("the window does not get %d px wide: %s" % (width, p["bar"]))
    return p


# What is wrong with the places in the bar: something over its neighbor, the
# heading, the Back button, the panel beside the bar or the window's edge.
def clashes(p):
    left = p["bar"]["x"]
    row = [("the panel", left)]
    if p["back"]:
        row.append(("back", p["back"]["x"] + p["back"]["width"]))
    if p["heading"]:
        row.append(("the heading", p["heading"]["x"] + p["heading"]["width"]))
    wrong = []
    for tool in p["tools"]:
        name, end = max(row, key=lambda r: r[1])
        if tool["x"] < end + 2:
            wrong.append("%s over %s by %d px" % (tool["name"], name, end - tool["x"]))
        row.append((tool["name"], tool["x"] + tool["width"]))
    if row[-1][1] > left + p["bar"]["width"]:
        wrong.append("%s over the window's edge" % row[-1][0])
    if p["heading"] and p["heading"]["width"] < 90:
        wrong.append("no room for the heading")
    return wrong


# The same while everything moves to its place.
def clashes_on_the_way(duration=0.6):
    seen, until = set(), time.time() + duration
    while time.time() < until:
        seen |= {w.split(" by ")[0] for w in clashes(json.loads(player("top-bar")))}
        time.sleep(0.02)
    return sorted(seen)


# Everything that is wanted is in the bar, or in its menu, which is opened to
# see; and nothing in the bar is over anything else.
def fits(name, p, wanted):
    wrong = clashes(p)
    missing = wanted - names(p["tools"])
    if missing and "sort" in names(p["tools"]):
        pick("sort")
        missing -= names(player.bar(lambda b: b["menu"])["menu"])
        player("key Escape")
        player.bar(lambda b: not b["menu"])
    check(name, not wrong and not missing, *wrong, *(["missing: " + ", ".join(sorted(missing))] if missing else []))


def main():
    global player
    player = Player(sys.argv[1])
    player("section review")
    s = player.wait(lambda s: s["reviewCount"] == 2 and s["orphanCount"] == 2 and s["panel"] and s["status"].startswith("Finding videos"), 60)
    check("everything is on show", s["reviewCount"] == 2 and s["orphanCount"] == 2 and s["panel"] and s["status"].startswith("Finding videos"),
          s["reviewCount"], s["orphanCount"], s["panel"], s["status"])

    # Bugs caught: 0, False positives: 0
    # With the review panel beside the bar, in every window from the smallest
    # on, and with room for it all, everything with its words.
    for width in range(SMALLEST, 1500, 60):
        fits("%d px" % width, resize(width), ALWAYS | JUDGE)
    # (How much room that is hangs on the font. Without one, as in a bare
    # container, Qt draws boxes, and those are wide.)
    for width in range(1700, 3300, 300):
        p = resize(width)
        wide = {t["name"]: t["width"] for t in p["tools"]}
        worded = all(wide.get(t, 0) > 80 for t in ("review-all", "accept-all", "imports", "search")) and p["heading"] is not None
        if worded:
            break
    fits("%d px" % width, p, ALWAYS | JUDGE)
    check("%d px: with their words" % width, worded, wide)

    for controls in ("off", "on"):  # (the window's own buttons in the bar, as on Windows)
        player("window-controls " + controls)
        also = {"window"} if controls == "on" else set()
        for width in (SMALLEST, 1280) if also else (SMALLEST, 1100, 1280):
            name = "%d px%s: " % (width, " with window buttons" if also else "")
            fits(name + "the tools", resize(width), ALWAYS | JUDGE | also)

            # Bugs caught: 0, False positives: 0
            # What "Accept all" asks has its place too, alone if it must; and
            # a click right after the first does nothing, be it on the button
            # that comes up in the bar, on another row of the menu while that
            # fades out, or on the card that the menu uncovers.
            button = [t for t in player.bar()["tools"] if t["name"] == "accept-all"]
            if button:
                start = time.time()
                click(button[0])
                click(button[0])
                go = [t for t in json.loads(player("top-bar"))["tools"] if t["name"] == "go"]
                if time.time() - start < 0.4:  # (else it would be ready, on a slow machine)
                    click(go[0])
            else:
                pick("sort")
                row = [t for t in player.bar(lambda p: p["menu"])["menu"] if t["name"] == "accept-all"][0]
                x, y = [int(n) for n in player("card video 0 reject").split()]
                x = min(max(x, row["x"] + 2), row["x"] + row["width"] - 2)
                y = min(max(y, row["y"] + 2), row["y"] + row["height"] - 2)
                player("click %d %d" % (x, y))
                player("click %d %d" % (x, y))
                time.sleep(0.2)  # (the menu is gone by then)
                player("click %d %d" % (x, y))
            time.sleep(0.5)  # (the bar waits that long)
            p = player.bar(lambda p: "question" in names(p["tools"]) and not p["menu"])
            alone = "mode" not in names(p["tools"])
            fits(name + "the question" + (" alone" if alone else ""), p, QUESTION | also | (set() if alone else ALWAYS))
            check(name + "nothing is carried out yet", player.state()["reviewCount"] == 2)
            pick("cancel")
            check(name + "back to the tools", not QUESTION & names(player.bar(lambda p: "mode" in names(p["tools"]))["tools"]))

            # Bugs caught: 0, False positives: 0
            # The search box, folded to its icon or not, opens to be typed in,
            # is emptied with its ✕, and makes room at once for the tools that
            # come back.
            pick("search")
            p = player.bar(lambda p: p["tools"][-1 - len(also)]["width"] >= 140)
            check(name + "the search box opens", p["tools"][-1 - len(also)]["width"] >= 140 and not clashes(p), *clashes(p))
            player("type wo")
            box = player.bar(lambda p: p["tools"][-1 - len(also)]["text"] == "wo")["tools"][-1 - len(also)]
            player("click %d %d" % (box["x"] + box["width"] - 18, box["y"] + box["height"] / 2))
            p = player.bar(lambda p: p["tools"][-1 - len(also)]["text"] == "")
            check(name + "its ✕ empties it", box["text"] == "wo" and p["tools"][-1 - len(also)]["text"] == "" and p["tools"][-1 - len(also)]["width"] >= 140,
                  box["text"], p["tools"][-1 - len(also)])
            player("key Escape")
            over = clashes_on_the_way()
            check(name + "the search box closes", "mode" in names(player.bar()["tools"]) and not over, *over)

            # Bugs caught: 0, False positives: 0
            # Over the player, with the Back button in the bar.
            player("play 0")
            player("expand")
            p = player.bar(lambda p: p["back"] is not None)
            check(name + "the player is up", p["back"] is not None)
            fits(name + "over the player", p, ALWAYS | JUDGE | also)
            player("stop")
            over = clashes_on_the_way()
            check(name + "back from the player", player.bar(lambda p: p["back"] is None)["back"] is None and not over, *over)

            # Bugs caught: 0, False positives: 0
            # Over the albums, beside the music panel.
            player("mode music")
            p = player.bar(lambda p: "review" not in names(p["tools"]))
            fits(name + "over the albums", p, ALWAYS - {"review", "orphans"} | also)
            player("mode video")
            player.bar(lambda p: "sort" in names(p["tools"]) and p["bar"]["x"] > 500)
    player("window-controls off")

    # Bugs caught: 0, False positives: 0
    # The tools in the menu do there what they do in the bar.
    player("window-controls on")
    resize(SMALLEST)
    pick("sort")
    before = player.state()["sortDescending"]
    pick("direction", "menu")
    check("in the menu: the direction", player.wait(lambda s: s["sortDescending"] != before)["sortDescending"] != before)
    pick("orphans", "menu")
    check("in the menu: the orphans", player.wait(lambda s: s["section"] == "orphans")["section"] == "orphans")
    player("window-controls off")
    player("section review")

    # Bugs caught: 0, False positives: 0
    # The menu opened again right after a pick takes the next one: its place
    # is closed only to the second click of a double one.
    resize(1280)
    button = pick("sort")
    rows = {t["name"]: t for t in player.bar(lambda p: p["menu"])["menu"]}
    click(rows["sort-artist"])
    click(rows["sort-title"])
    check("a second click on the menu picks nothing", player.state()["sortMode"] == "artist", player.state()["sortMode"])
    player.wait(lambda s: not s["sortMenu"])  # (until then its button closes it)
    click(button)
    click(rows["sort-title"])
    check("opened again at once, it takes a pick", player.state()["sortMode"] == "title", player.state()["sortMode"])
    player.bar(lambda p: not p["menu"])

    # Bugs caught: 0, False positives: 0
    # What "Accept all" asks is carried out by Go, once that has waited: the
    # judge is sure of one of the two.
    resize(1280)
    pick("accept-all")
    player.bar(lambda p: "go" in names(p["tools"]))
    time.sleep(0.6)
    pick("go")
    check("Go carries it out", player.wait(lambda s: s["reviewCount"] < 2 and s["undo"])["reviewCount"] == 1)

    # Bugs caught: 0, False positives: 0
    # The last video under review is judged and the section left: the way back
    # stays, and the verdict is taken back at its end.
    time.sleep(0.6)  # (the cards close up)
    title = json.loads(player("order 1"))[0]
    player("click " + player("card video 0 reject"))
    deadline = time.time() + 10
    while True:  # (the Undo is there once the video is out of the queue)
        s, named = player.state(), player("undo-button text")
        if s["reviewCount"] == 0 and title in named or time.time() > deadline:
            break
        time.sleep(0.05)
    check("the last one is judged", s["reviewCount"] == 0 and named.startswith("Turned down") and title in named, title, named)
    pick("review")
    check("the section is left", player.wait(lambda s: s["section"] == "library")["section"] == "library")
    pick("review")
    s = player.wait(lambda s: s["section"] == "review" and s["panelWidth"] == 320)
    check("the way back is still there", s["section"] == "review" and s["shown"] == 0, s["section"], s["shown"])
    check("and the Undo at its end", player("undo-button text") == named, player("undo-button text"))
    player("click " + player("undo-button"))
    s = player.wait(lambda s: s["reviewCount"] == 1)
    check("the verdict is taken back", s["reviewCount"] == 1 and json.loads(player("order 5")) == [title] and not s["undo"], s["reviewCount"], s["shown"], s["undo"])

    player("quit")
    print("top bar check:", "ok" if not failed else "FAILED " + ", ".join(failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
