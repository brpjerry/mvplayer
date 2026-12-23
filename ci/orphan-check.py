#!/usr/bin/env python3
# Deleting orphaned videos and taking that back, checked on the player itself
# over its --ipc socket with real clicks (ci/smoke.sh makes the library, starts
# the player on it, offscreen and muted, and runs this): the Undo button above
# the cards, that no card moves for it, and the files on disk. The library:
# four videos "One" to "Four" whose tracks are gone, each with a picture and
# subtitles beside it in the MV folder's V/, and none under review.
# Usage: orphan-check.py <socket> <MV folder>
import json
import os
import socket
import sqlite3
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


def main():
    player = Player(sys.argv[1])
    videos = os.path.join(sys.argv[2], "V")
    aside = os.path.join(sys.argv[2], ".mvplayer", "undo")
    library = os.path.join(sys.argv[2], ".mvplayer", "library.db")
    failed = []

    def titles():
        return json.loads(player("order"))

    # Of which videos there are files, and how many: "One 3".
    def files():
        names = [f.split(".")[0] for f in os.listdir(videos)] if os.path.isdir(videos) else []
        return ["%s %d" % (n, names.count(n)) for n in sorted(set(names))]

    # What there is to take back, as the button on show says, or "".
    def named():
        return player("undo-button text") if player.state()["undo"] else ""

    # Waits until `got()` is `wanted`.
    def check(name, got, wanted, timeout=5):
        deadline = time.time() + timeout
        while (now := got()) != wanted and time.time() < deadline:
            time.sleep(0.05)
        print(("ok    " if now == wanted else "FAIL  ") + name, now if now == wanted else "%s, not %s" % (now, wanted))
        if now != wanted:
            failed.append(name)

    # Where something is, once it has come to rest (cards slide into place).
    def place(where):
        at, deadline = "", time.time() + 5
        while time.time() < deadline:
            was, at = at, player(where)
            if at == was and at[0].isdigit():
                return at
            time.sleep(0.1)
        raise SystemExit("%s: %s" % (where, at))

    # A click on the ✗ of a card. (Its buttons sleep for half a second after a
    # verdict, for a second click there would be of the next card.)
    def delete(title):
        time.sleep(0.6)
        player("click " + place("card video %d reject" % titles().index(title)))

    def undo():
        player("click " + place("undo-button"))

    def sql(statement):
        db = sqlite3.connect(library, timeout=20)
        db.execute(statement)
        db.commit()
        db.close()

    ALL = ["Four 3", "One 3", "Three 3", "Two 3"]
    player("section orphans")
    check("the orphans are up", lambda: (titles(), player.state()["scanning"]), (["Four", "One", "Three", "Two"], False), 60)
    check("nothing to take back", lambda: player("undo-button"), "not on show")

    # Bugs caught: 0, False positives: 0
    # The library cannot be saved: the card and its files stay, there is
    # nothing to take back, and the app says why until a change is saved.
    sql("CREATE TRIGGER full BEFORE DELETE ON videos BEGIN SELECT RAISE(ABORT, 'database or disk is full'); END")
    delete("One")
    check("not saved: the app says so", lambda: "disk is full" in player.state()["saveProblem"], True)
    check("the card and the files stay", lambda: (titles(), files(), named()), (["Four", "One", "Three", "Two"], ALL, ""))
    sql("DROP TRIGGER full")

    # Bugs caught: 0, False positives: 0
    # One is deleted: its files are gone from the folder, the others close up,
    # and none of them makes room for the button.
    cards = [place("card video %d" % i) for i in range(3)]
    delete("One")
    seen = set()
    end = time.time() + 1
    while time.time() < end:
        seen.add(player("card video 0"))
    check("deleted: the card and the files", lambda: (titles(), files()), (["Four", "Three", "Two"], ["Four 3", "Three 3", "Two 3"]))
    check("the button names it", named, "Deleted “One”")
    check("saved: nothing more is said", lambda: player.state()["saveProblem"], "")
    check("the card before it never moved", lambda: seen, {cards[0]})
    check("those after it close up to where cards were", lambda: [place("card video %d" % i) for i in range(3)], cards)
    undo()
    check("taken back: the card and the files", lambda: (titles(), files()), (["Four", "One", "Three", "Two"], ALL))
    check("and nothing more to take back", lambda: (named(), player("undo-button")), ("", "not on show"))
    check("where the cards were", lambda: [place("card video %d" % i) for i in range(3)], cards)

    # Bugs caught: 0, False positives: 0
    # One step, down to the last orphan: the button stays above the empty list.
    for title in ("Two", "Four", "Three", "One"):
        delete(title)
        check(title + " deleted", named, "Deleted “%s”" % title)
    check("none left", lambda: (titles(), files(), len(os.listdir(aside))), ([], [], 3))
    # (Back in the library, there is still a way to it.)
    player("section library")
    player("click " + place("section-button orphans"))
    check("the section is still there", lambda: player.state()["section"], "orphans")
    undo()
    check("only the last is taken back", lambda: (titles(), files(), player.state()["orphanCount"]), (["One"], ["One 3"], 1))

    # Bugs caught: 0, False positives: 0
    # The same step in the review panel, for there is only one.
    delete("One")
    player("section review")
    check("the review panel names it too", lambda: (player.state()["panel"], named()), (True, "Deleted “One”"))
    time.sleep(0.5)  # (the panel slides in)
    undo()
    check("taken back there", files, ["One 3"])
    player("section orphans")
    check("among the orphans", titles, ["One"])

    # Bugs caught: 0, False positives: 0
    # The app closes: what was deleted is deleted.
    delete("One")
    check("deleted once more", lambda: (files(), len(os.listdir(aside))), ([], 3))
    player("quit")
    check("nothing is left of it", lambda: (files(), os.path.exists(aside)), ([], False), 20)

    print("orphan check:", "ok" if not failed else "FAILED " + ", ".join(failed))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
