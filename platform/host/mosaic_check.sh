#!/bin/bash
# List the frames that end with mosaic on, per replay, and check them against the frames where the two renderers'
# pictures differ (from the golden streams). Uses the harness build in $BUILD (default host2).
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"; BUILD="${BUILD:-$HOME/alttp64-build/host2}"
D="$ROOT/local/dumps/mosaic"; mkdir -p "$D"
seq 1 13 | xargs -P 8 -I{} bash -c '"'"$BUILD"'/upstream/harness" --assets "'"$ROOT"'/local/assets/zelda3_assets.dat" \
  --saves "'"$ROOT"'/local/upstream" --replay {} --renderer new --out /dev/null --log-mosaic "'"$D"'/r$(printf %02d {}).txt" >/dev/null 2>&1'
for n in $(seq -w 1 13); do
  G="$ROOT/local/golden"
  paste -d' ' <(cut -d' ' -f1,3 "$G/upstream-old-r$n.txt") <(cut -d' ' -f3 "$G/upstream-new-r$n.txt") | awk '$2!=$3{print $1+0}' > "$D/diff-r$n.txt"
  cut -d' ' -f1 "$D/r$n.txt" > "$D/m-r$n.txt"
  d=$(wc -l < "$D/diff-r$n.txt"); m=$(wc -l < "$D/m-r$n.txt")
  dm=$(comm -12 <(sort "$D/diff-r$n.txt") <(sort "$D/m-r$n.txt") | wc -l)
  echo "r$n: differing frames $d, mosaic frames $m, differing and mosaic $dm, differing without mosaic $((d - dm)), mosaic without difference $((m - dm))"
done
