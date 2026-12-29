#!/usr/bin/env python3
"""Offline Codex app-server double for subtitle-check.py."""
import json
import os
from pathlib import Path
import sys


def send(**message):
    print(json.dumps(message), flush=True)


mode = os.environ["SUB_TEST"]
search = 'web_search="live"' in sys.argv
for line in sys.stdin:
    msg = json.loads(line)
    method = msg["method"]
    args = msg.get("params")
    if method == "initialized":
        continue
    if method == "initialize":
        result = {}
    elif method == "account/read":
        result = {"account": {"type": "apikey" if mode == "signed-out" else "chatgpt"}}
    elif method == "config/read":
        result = {"config": {"mcp_servers": {"unrelated": {}}}}
    elif method == "thread/start":
        assert args["config"]["mcp_servers.unrelated.enabled"] is False
        assert args["sandbox"] == "read-only" and args["approvalPolicy"] == "never" and args["ephemeral"]
        result = {"thread": {"id": "thread"}, "model": args["model"]}
    elif method == "turn/start":
        send(id=msg["id"], result={"turn": {"id": "turn"}})
        task, *media = args["input"]
        info = json.loads(task["text"])
        if search:
            if mode != "no-search":
                send(method="item/completed", params={"turnId": "turn", "item": {"type": "webSearch"}})
            assert info == {"artist": "Example", "title": "Example"} and not media
            output = {"context": "Background", "sources": [
                {"title": "Test", "url": "https://example.org/reference"}, {"title": "Bad", "url": "file:///bad"}]}
        elif mode in ("timed", "reorder"):
            assert not media and [c["original"] for c in info["lines"]] == ["Uno", "Dos"]
            output = {"cues": [{"id": i, "translation": "Line", "uncertain": False}
                               for i in ([0, 1] if mode == "timed" else [1, 0])]}
        else:
            assert 'web_search="disabled"' in sys.argv
            assert media[0]["type"] == "localAudio" and Path(media[0]["path"]).read_bytes()[:4] == b"RIFF"
            cue = {"start_ms": 1200, "end_ms": 2100, "original": "Uno", "translation": "Eins", "uncertain": True}
            if mode == "listen":
                assert info["context"] == "Background"
                assert len(media) > 1 and all(x["type"] == "localImage" and Path(x["path"]).is_file() for x in media[1:])
                cue["romanized"] = "Uno"
            output = {"cues": [cue, cue] if mode == "overlap" else [cue]}
        send(method="item/completed", params={"turnId": "turn", "item": {
            "type": "agentMessage", "text": json.dumps(output)}})
        send(method="turn/completed", params={"turn": {
            "id": "turn", "status": "failed" if mode == "failed" else "completed"}})
        continue
    else:
        raise ValueError(method)
    send(id=msg["id"], result=result)
