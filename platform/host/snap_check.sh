#!/bin/bash
# The snapshot check: build the snapshot harness (make VARIANT=engine SNAP=1), run replays with both renderers, redraw
# every frame from snes64/render/ppu_state.h (platform/host/snapshot_check.c), and check that the hash stream still
# matches golden. Run in WSL.
#   snap_check.sh [REPLAYS] [RENDERERS]      e.g. snap_check.sh "1 2" "new old"     (defaults: 1-13, new old)
#   SNAP_INCREMENTAL=1 snap_check.sh ...     planes kept between frames (s64_planes_sync), as the console keeps them
# Results in local/check-picture/snap-<renderer>.txt (one line per replay); hash streams beside them.
set -e
cd "$(dirname "$0")"
ROOT="$(cd ../.. && pwd)"
REPLAYS="${1:-1 2 3 4 5 6 7 8 9 10 11 12 13}"; RENDERERS="${2:-new old}"
OUT="$ROOT/local/check-picture"; mkdir -p "$OUT"
./build.sh VARIANT=engine SNAP=1 > "$OUT/build-snap.log" 2>&1 || { tail -20 "$OUT/build-snap.log"; exit 1; }
for r in $RENDERERS; do rm -f "$OUT/snap-$r.txt"; done
jobs=()
for n in $REPLAYS; do for r in $RENDERERS; do jobs+=("$n $r"); done; done
printf '%s\n' "${jobs[@]}" | xargs -P "${JOBS:-8}" -L 1 bash -c '
  f=$(printf "%s/snap-%s-r%02d.txt" "'"$OUT"'" "$1" "$0")
  ./run.sh engine-snap "$0" "$1" "$f" --snap-report "'"$OUT"'/snap-$1.txt" > /dev/null 2> "$f.err" || echo "FAILED: $0 $1 (exit $?), see $f.err"'
status=0
for n in $REPLAYS; do for r in $RENDERERS; do
  f=$(printf "%s/snap-%s-r%02d.txt" "$OUT" "$r" "$n"); g=$(printf "%s/local/golden/upstream-%s-r%02d.txt" "$ROOT" "$r" "$n")
  if ! cmp -s "$f" "$g"; then echo "r$n $r: hash stream DIFFERS from golden"; status=1; fi
done; done
want=$(( $(wc -w <<< "$REPLAYS") * $(wc -w <<< "$RENDERERS") ))
good=0; for r in $RENDERERS; do good=$((good + $(grep -c "model.*different 0 (first -1), list overflow 0" "$OUT/snap-$r.txt" || true))); done
if [ $good != $want ]; then echo "MODEL DIFFERS: $good of $want runs have every frame identical"; status=1
else echo "model: all $want runs identical, every frame"; fi
if grep -h "NOT LISTED" $(for r in $RENDERERS; do echo "$OUT/snap-$r.txt"; done) | grep -v " 0 of them NOT LISTED"; then
  echo "video RAM the NMI changed and did not list (snapshot_check.c)"; status=1
fi
if grep -h "DRAWN OVER" $(for r in $RENDERERS; do echo "$OUT/snap-$r.txt"; done) | grep -v " 0 DRAWN OVER"; then
  echo "a build wrote what the frame before was still drawn from (snapshot_check.c)"; status=1
fi
for r in $RENDERERS; do echo "== $r"; sort -t' ' -k2 -n "$OUT/snap-$r.txt"; done
exit $status
