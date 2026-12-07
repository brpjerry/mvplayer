#!/usr/bin/env bash
set -euo pipefail

runtime_dir="$(mktemp -d)"
trap 'rm -rf "$runtime_dir"' EXIT
chmod 0700 "$runtime_dir"

mvplayer-import --help >/dev/null
XDG_RUNTIME_DIR="$runtime_dir" QT_QPA_PLATFORM=offscreen mvplayer --help >/dev/null
