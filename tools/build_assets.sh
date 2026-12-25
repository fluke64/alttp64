#!/bin/bash
# Build zelda3_assets.dat from the player's ROM with upstream's restool, into local/assets/.
# On Linux or in WSL. Uses an untouched clone of zelda3 (local/upstream, at the commit in engine/UPSTREAM) and a venv in
# local/venv. Only the tests and the .z64 of tools/build-n64.sh need it: tools/make_cartridge.py and the page make their own.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ROM="${1:-$ROOT/local/rom/alttp.sfc}"
VENV="$ROOT/local/venv"
if [ ! -f "$ROOT/local/upstream/assets/restool.py" ]; then
  echo "no zelda3 in $ROOT/local/upstream: clone it there, at the commit in engine/UPSTREAM"; exit 2
fi
if [ ! -x "$VENV/bin/python" ]; then
  python3 -m venv "$VENV"
  "$VENV/bin/pip" install -q -r "$ROOT/local/upstream/requirements.txt"
fi
"$VENV/bin/python" "$ROOT/local/upstream/assets/restool.py" --extract-from-rom -r "$ROM"
mkdir -p "$ROOT/local/assets"
mv "$ROOT/local/upstream/zelda3_assets.dat" "$ROOT/local/assets/zelda3_assets.dat"
ls -l "$ROOT/local/assets/zelda3_assets.dat"
sha1sum "$ROOT/local/assets/zelda3_assets.dat"
