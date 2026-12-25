#!/bin/bash
# The engine check: build engine/ for x86 and for big-endian MIPS (qemu), run replays with both renderers, and compare
# each hash stream with the golden one from local/upstream. Run in WSL.
#   be_check.sh [REPLAYS] [RENDERERS]      e.g. be_check.sh "1 2" "new old"     (defaults: 1, new old)
# Results go to local/check-engine/; a mismatch prints the first differing frame per column.
set -e
cd "$(dirname "$0")"
ROOT="$(cd ../.. && pwd)"
REPLAYS="${1:-1}"; RENDERERS="${2:-new old}"
OUT="$ROOT/local/check-engine"; mkdir -p "$OUT"
for arch in x86 be; do
  if [ $arch = be ]; then flags="VARIANT=engine BE=1"; bin="$HOME/alttp64-build/host/engine-be/harness"
  else flags="VARIANT=engine"; bin="$HOME/alttp64-build/host/engine/harness"; fi
  rm -f "$bin"
  ./build.sh $flags > "$OUT/build-$arch.log" 2>&1 || { tail -20 "$OUT/build-$arch.log"; exit 1; }
done
jobs=()
for n in $REPLAYS; do for r in $RENDERERS; do for t in engine engine-be; do jobs+=("$t $n $r"); done; done; done
printf '%s\n' "${jobs[@]}" | xargs -P "${JOBS:-8}" -L 1 bash -c '
  f=$(printf "%s/%s-%s-r%02d.txt" "'"$OUT"'" "$0" "$2" "$1"); ./run.sh "$0" "$1" "$2" "$f" > /dev/null 2> "$f.err" || echo "FAILED: $0 $1 $2 (exit $?), see $f.err"'
status=0
for n in $REPLAYS; do for r in $RENDERERS; do for t in engine engine-be; do
  f=$(printf "%s/%s-%s-r%02d.txt" "$OUT" "$t" "$r" "$n"); g=$(printf "%s/local/golden/upstream-%s-r%02d.txt" "$ROOT" "$r" "$n")
  if cmp -s "$f" "$g"; then echo "r$n $r $t: identical ($(wc -l < "$f") frames)"; continue; fi
  status=1
  paste -d" " "$f" "$g" | awk -v tag="r$n $r $t" '
    { if ($2 != $8 && !fs) fs = $1; if ($3 != $9 && !fp) fp = $1; if ($4 != $10 && !f15) f15 = $1; if ($5 != $11 && !fa) fa = $1 }
    $2 != $8 { s++ } $3 != $9 { p++ } $5 != $11 { a++ }
    END { printf "%s: DIFFERS  state %d (first %s)  frame24 %d (first %s)  audio %d (first %s)  lines %d\n", tag, s, fs, p, fp, a, fa, NR }'
done; done; done
exit $status
