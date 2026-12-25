#!/bin/bash
# For each replay: the ranges of frames where the two renderers' pictures differ (from the golden streams), and
# PPM dumps of the first differing frame from both renderers into local/dumps/render-diff/.
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
G="$ROOT/local/golden"; D="$ROOT/local/dumps/render-diff"; mkdir -p "$D"
for n in $(seq -w 1 13); do
  a="$G/upstream-old-r$n.txt"; b="$G/upstream-new-r$n.txt"
  [ -f "$a" ] && [ -f "$b" ] || continue
  frames=$(paste -d' ' <(cut -d' ' -f1,3 "$a") <(cut -d' ' -f3 "$b") | awk '$2!=$3{print $1+0}')
  [ -z "$frames" ] && { echo "r$n: identical"; continue; }
  ranges=$(echo "$frames" | awk 'NR==1{s=$1;p=$1;next} $1==p+1{p=$1;next} {printf "%d-%d ", s, p; s=$1; p=$1} END{printf "%d-%d", s, p}')
  first=$(echo "$frames" | head -1)
  echo "r$n: $(echo "$frames" | wc -l) frames: $ranges"
  for r in old new; do
    "$ROOT/platform/host/run.sh" upstream $((10#$n)) $r /dev/null --frames $((first + 1)) --dump-frames $first --dump-dir "$D" >/dev/null 2>&1
  done
done
