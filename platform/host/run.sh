#!/bin/bash
# Run the harness on one replay. run.sh VARIANT[-SUFFIX] REPLAY RENDERER OUTFILE [more harness args]
# e.g. run.sh upstream 1 old local/golden/upstream-old-r01.txt
# A variant ending in -be is a big-endian MIPS build and runs under qemu-mips.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BIN="$HOME/alttp64-build/host/$1/harness"
EMU=(); case "$1" in *-be) EMU=(qemu-mips) ;; esac
REPLAY="$2"; RENDERER="$3"; OUTFILE="$4"; shift 4
exec "${EMU[@]}" "$BIN" --assets "$ROOT/local/assets/zelda3_assets.dat" --saves "$ROOT/local/upstream" \
  --replay "$REPLAY" --renderer "$RENDERER" --out "$OUTFILE" "$@"
