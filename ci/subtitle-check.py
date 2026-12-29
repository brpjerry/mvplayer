"""Exercise the standalone subtitle command with smoke.sh's interrupted video."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

cli = Path(sys.argv[1]).resolve()
work = Path(sys.argv[2]).resolve()
root = work / "subtitle-check"
root.mkdir()
video = root / "Video [clip].mkv"
shutil.copyfile(work / "mv.mkv", video)
uploader = video.with_suffix(".en.srt")
uploader.write_text("1\n00:00:01,010 --> 00:00:02,000\nUno\n\n2\n00:00:03,000 --> 00:00:04,000\nDos\n")
before = uploader.read_bytes()


def run(*args, success=True, mode=""):
    env = dict(os.environ, PATH=str(root) + os.pathsep + os.environ["PATH"], SUB_TEST=mode)
    p = subprocess.run([cli, "generate-subtitles", video, *args], env=env, capture_output=True,
                       encoding="utf-8", errors="replace", timeout=45)
    assert p.returncode == (0 if success else 1), (args, p.stdout, p.stderr)
    assert uploader.read_bytes() == before


# Bugs caught: 0, False positives: 0
# A lyric crossing the inserted scene stops there and resumes after the gap.
lrc = root / "song.lrc"
lrc.write_text("[ar:Someone]\n[00:04.5][00:35.500]Repeat\n[00:06]\n[00:23]Split\n[00:27]\n[00:38]\n")
translation = root / "translation.txt"
translation.write_text("Again\nBreak\nAgain\n")
offline = ["--lyrics", lrc, "--track", work / "track.flac", "--translation", translation, "--bilingual"]
run(*offline)
srt = video.with_suffix(".en-x-astra.srt")
record = srt.with_suffix(".json")
lines = json.loads(record.read_bytes())["cues"]
assert [c["translation"] for c in lines] == ["Again", "Break", "Break", "Again"], lines
for cue, (start, end) in zip(lines, [(7500, 9000), (26000, 28000), (32000, 34000), (42500, 45000)]):
    assert abs(cue["start_ms"] - start) < 160 and abs(cue["end_ms"] - end) < 160, cue
assert "Repeat\nAgain" in srt.read_text()

# Bugs caught: 0, False positives: 0
# Protect both files independently and reject malformed translations and language codes.
original = record.read_bytes()
srt.unlink()
run(*offline, success=False)
assert record.read_bytes() == original and not srt.exists()
record.unlink()
srt.write_text("user edit")
run(*offline, success=False)
assert srt.read_text() == "user edit" and not record.exists()
translation.write_text("Partial\n")
run(*offline, "--translate-to", "fr", success=False)
run(*offline, "--translate-to", "../bad", success=False)
assert not video.with_suffix(".fr-x-astra.srt").exists()

# Bugs caught: 1, False positives: 0
# Keep punctuation and line breaks in Vorbis lyric tags and read the
# song identity from the stream. Ignore the BOM and neutralize SRT markup.
track = root / "tagged.opus"
subprocess.run(["ffmpeg", "-v", "error", "-i", work / "track.flac", "-metadata",
                "lyrics=[00:05]Una;\n[00:08]Dos\n[00:10]", "-metadata", "artist=Sample",
                "-metadata", "title=Example", "-c:a", "libopus", track], check=True, timeout=30)
translation.write_bytes(b"\xef\xbb\xbfOne\r\n{\\i1}<b>Two</b>\r\n")
run("--track", track, "--translation", translation, "--bilingual", "--translate-to", "pt-BR")
data = json.loads(video.with_suffix(".pt-BR-x-astra.json").read_bytes())
assert data["song"] == {"title": "Example", "artist": "Sample"}
assert [c["original"] for c in data["cues"]] == ["Una;", "Dos"]
assert data["cues"][0]["translation"] == "One"
rendered = video.with_suffix(".pt-BR-x-astra.srt").read_text(encoding="utf-8")
assert "Two" in rendered and not any(char in rendered for char in "{\\<")

if os.name == "nt":
    sys.exit(0)  # PATH stand-in below uses a shebang.

# Bugs caught: 0, False positives: 0
# A real stdio exchange, including separate research and listening requests.
fake = root / "codex"
shutil.copyfile(Path(__file__).with_name("subtitle-codex.py"), fake)
fake.chmod(0o755)
run("--research", "--artist", "Example", "--title", "Example", "--frames", "--translate-to", "de",
    "--bilingual", "--romanize", mode="listen")
run("--research", "--artist", "Example", "--title", "Example", "--translate-to", "fr",
    success=False, mode="no-search")
assert not video.with_suffix(".fr-x-astra.srt").exists()
data = json.loads(video.with_suffix(".de-x-astra.json").read_bytes())
assert data["research"]["sources"] == [{"title": "Test", "url": "https://example.org/reference"}]
assert data["cues"][0]["uncertain"]
assert "Uno\nUno\nEins" in video.with_suffix(".de-x-astra.srt").read_text()

# Bugs caught: 0, False positives: 0
# Timed lyrics stay text-only. The model cannot retime or replace the original.
run("--lyrics", uploader, "--translate-to", "it", mode="timed")
data = json.loads(video.with_suffix(".it-x-astra.json").read_bytes())
assert [(c["original"], c["start_ms"]) for c in data["cues"]] == [("Uno", 1010), ("Dos", 3000)]

# Bugs caught: 0, False positives: 0
# No output on a failed turn, an invalid timestamp, mismatched IDs or missing auth.
for mode in ["failed", "overlap", "reorder", "signed-out"]:
    options = ["--lyrics", uploader] if mode == "reorder" else []
    run(*options, "--translate-to", "nl", mode=mode, success=False)
    assert not list(root.glob("*.nl-x-astra.*"))
