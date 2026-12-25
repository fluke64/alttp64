#!/bin/bash
# Hash all 13 reference replays with one harness build and both renderers, 8 at a time.
# golden.sh VARIANT [RENDERERS]   e.g. golden.sh upstream "old new"; output local/golden/VARIANT-RENDERER-rNN.txt
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
VARIANT="$1"; RENDERERS="${2:-old new}"
OUTDIR="${OUTDIR:-$ROOT/local/golden}"; LOGDIR="$ROOT/local/logs"
mkdir -p "$OUTDIR" "$LOGDIR"
jobs=()
for r in $RENDERERS; do for n in $(seq 1 13); do jobs+=("$r $n"); done; done
printf '%s\n' "${jobs[@]}" | xargs -P "${JOBS:-8}" -L 1 bash -c '
  r=$0; n=$1; f=$(printf "%s/%s-%s-r%02d.txt" "'"$OUTDIR"'" "'"$VARIANT"'" "$r" "$n")
  "'"$ROOT"'/platform/host/run.sh" "'"$VARIANT"'" "$n" "$r" "$f.part" > /dev/null 2>> "'"$LOGDIR"'/golden-'"$VARIANT"'.log" && mv "$f.part" "$f"'
echo "done: $VARIANT $RENDERERS"
cat "$LOGDIR/golden-$VARIANT.log"
