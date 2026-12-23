#!/usr/bin/env python3
# The top bar, checked on the player itself over its --ipc socket with real
# clicks (ci/smoke.sh makes the library, starts the player on it, offscreen
# and muted, and runs this): that everything in it has its place in every
# window, and that the way to the review queue stays while the last verdict
# can be taken back there. The library: videos "One" and "Two" under review,
# with the judge's answers to both, in advice mode; two orphans; and tracks
# whose lookup does not end, so that the import's progress is on show.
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
    return player.bar(lambda p: p["bar"]["x"] + p["bar"]["width"] == width)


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
    p = resize(1700)
    fits("1700 px", p, ALWAYS | JUDGE)
    wide = {t["name"]: t["width"] for t in p["tools"]}
    check("1700 px: with their words", all(wide.get(t, 0) > 80 for t in ("review-all", "accept-all", "imports", "search")) and p["heading"] is not None, wide)

    for controls in ("off", "on"):  # (the window's own buttons in the bar, as on Windows)
        player("window-controls " + controls)
        also = {"window"} if controls == "on" else set()
        for width in (SMALLEST, 1280) if also else (SMALLEST, 1100, 1280):
            name = "%d px%s: " % (width, " with window buttons" if also else "")
            fits(name + "the tools", resize(width), ALWAYS | JUDGE | also)

            # Bugs caught: 0, False positives: 0
            # What "Accept all" asks has its place too, alone if it must; and
            # a double click there does not answer it with whatever button
            # comes up under the pointer.
            if "accept-all" in names(player.bar()["tools"]):
                click(pick("accept-all"))
            else:
                pick("sort")
                pick("accept-all", "menu")
            p = player.bar(lambda p: "question" in names(p["tools"]) and not p["menu"])
            alone = "mode" not in names(p["tools"])
            fits(name + "the question" + (" alone" if alone else ""), p, QUESTION | also | (set() if alone else ALWAYS))
            check(name + "nothing is carried out yet", player.state()["reviewCount"] == 2)
            time.sleep(0.5)  # (its buttons sleep that long)
            pick("cancel")
            check(name + "back to the tools", not QUESTION & names(player.bar(lambda p: "mode" in names(p["tools"]))["tools"]))

            # Bugs caught: 0, False positives: 0
            # The search box, folded to its icon or not, opens to be typed in.
            pick("search")
            p = player.bar(lambda p: p["tools"][-1 - len(also)]["width"] >= 140)
            check(name + "the search box opens", p["tools"][-1 - len(also)]["width"] >= 140 and not clashes(p), *clashes(p))
            player("key Escape")
            player.bar(lambda p: "mode" in names(p["tools"]))

            # Bugs caught: 0, False positives: 0
            # Over the player, with the Back button in the bar.
            player("play 0")
            player("expand")
            p = player.bar(lambda p: p["back"] is not None)
            check(name + "the player is up", p["back"] is not None)
            fits(name + "over the player", p, ALWAYS | JUDGE | also)
            player("stop")
            player.bar(lambda p: p["back"] is None)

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
    # The last video under review is judged and the section left: the way back
    # stays, and the verdict is taken back at its end.
    resize(1280)
    for left in (1, 0):
        time.sleep(0.6)  # (a card's buttons sleep for half a second after a verdict)
        player("click " + player("card video 0 reject"))
        check("judged, %d left" % left, player.wait(lambda s: s["reviewCount"] == left and s["undo"])["reviewCount"] == left)
    named = player("undo-button text")
    pick("review")
    check("the section is left", player.wait(lambda s: s["section"] == "library")["section"] == "library")
    pick("review")
    s = player.wait(lambda s: s["section"] == "review" and s["panelWidth"] == 320)
    check("the way back is still there", s["section"] == "review" and s["shown"] == 0, s["section"], s["shown"])
    check("and the Undo at its end", player("undo-button text") == named and named.startswith("Turned down"), player("undo-button text"))
    player("click " + player("undo-button"))
    s = player.wait(lambda s: s["reviewCount"] == 1)
    check("the verdict is taken back", s["reviewCount"] == 1 and s["shown"] == 1 and not s["undo"], s["reviewCount"], s["shown"], s["undo"])

    player("quit")
    print("top bar check:", "ok" if not failed else "FAILED " + ", ".join(failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
