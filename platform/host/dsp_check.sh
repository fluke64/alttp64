#!/bin/bash
# The sound check: the sound through snes64/audio's DSP (platform/dsp_glue.c). Builds engine/ with S64DSP=1 for x86 and
# for big-endian MIPS (qemu), runs replays on the whole-line renderer and compares every hash column with the golden
# stream from local/upstream; also prints the DSP's own counters (echo overlaps, writes past 0x7f, reset mismatches),
# which must all be 0. Run in WSL:
#   dsp_check.sh [REPLAYS] [ARCHS] [MODE]   e.g. dsp_check.sh "1 2" x86 job  (defaults: 1..13, "x86 be", s64)
# MODE: s64 (the DSP as calls come), job (a frame at a time) or split (that in two halves; platform/dsp_glue.c).
# Results go to local/check-sound/.
set -e
cd "$(dirname "$0")"
ROOT="$(cd ../.. && pwd)"
REPLAYS="${1:-1 2 3 4 5 6 7 8 9 10 11 12 13}"; ARCHS="${2:-x86 be}"; MODE="${3:-s64}"
OUT="$ROOT/local/check-sound"; mkdir -p "$OUT"
targets=()
for arch in $ARCHS; do
  if [ $arch = be ]; then flags="VARIANT=engine S64DSP=1 BE=1"; t=engine-dsp-be
  else flags="VARIANT=engine S64DSP=1"; t=engine-dsp; fi
  rm -f "$HOME/alttp64-build/host/$t/harness"
  ./build.sh $flags > "$OUT/build-$arch.log" 2>&1 || { tail -20 "$OUT/build-$arch.log"; exit 1; }
  targets+=("$t")
done
jobs=()
for n in $REPLAYS; do for t in "${targets[@]}"; do jobs+=("$t $n"); done; done
printf '%s\n' "${jobs[@]}" | xargs -P "${JOBS:-8}" -L 1 bash -c '
  f=$(printf "%s/%s-'"$MODE"'-new-r%02d.txt" "'"$OUT"'" "$0" "$1"); ./run.sh "$0" "$1" new "$f" --dsp '"$MODE"' > /dev/null 2> "$f.err" || echo "FAILED: $0 $1 (exit $?), see $f.err"'
status=0
for n in $REPLAYS; do for t in "${targets[@]}"; do
  f=$(printf "%s/%s-%s-new-r%02d.txt" "$OUT" "$t" "$MODE" "$n"); g=$(printf "%s/local/golden/upstream-new-r%02d.txt" "$ROOT" "$n")
  counters=$(grep -o 's64dsp echo overlaps.*' "$f.err" || echo 's64dsp counters missing')
  case "$counters" in *"overlaps 0, writes past 0x7f 0, reset mismatches 0") ;; *) status=1 ;; esac
  if cmp -s "$f" "$g"; then echo "r$n $t: identical ($(wc -l < "$f") frames); $counters"; continue; fi
  status=1
  paste -d" " "$f" "$g" | awk -v tag="r$n $t" -v c="$counters" '
    { if ($2 != $8 && !fs) fs = $1; if ($3 != $9 && !fp) fp = $1; if ($5 != $11 && !fa) fa = $1 }
    $2 != $8 { s++ } $3 != $9 { p++ } $5 != $11 { a++ }
    END { printf "%s: DIFFERS  state %d (first %s)  frame24 %d (first %s)  audio %d (first %s)  lines %d; %s\n", tag, s, fs, p, fp, a, fa, NR, c }'
done; done
echo "$([ $status = 0 ] && echo 'DSP CHECK PASSED' || echo 'DSP CHECK FAILED')"
exit $status
