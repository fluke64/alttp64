#!/bin/bash
# Run every reference replay under ASan + UBSan (the SAN=1 build) with both renderers, 8 at a time.
#   sanitize.sh [VARIANT]      upstream (default) or engine; build first with build.sh SAN=1 [VARIANT=engine]
# Hash streams go to local/golden/san/ (to check the sanitizer build behaves the same); findings to local/logs/san/
# (upstream) or local/logs/san-engine/.
# ASan continues past errors (halt_on_error=0, built with -fsanitize-recover=address); asan_dedupe.awk keeps the
# first report per site and counts the rest. UBSan reports each site once by itself.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
VARIANT="${1:-upstream}"
OUT="$ROOT/local/golden/san"; LOG="$ROOT/local/logs/san$([ "$VARIANT" = upstream ] || echo "-$VARIANT")"
mkdir -p "$OUT" "$LOG"
export UBSAN_OPTIONS=print_stacktrace=1
export ASAN_OPTIONS=detect_leaks=0:halt_on_error=0
export ROOT OUT LOG VARIANT
for r in new old; do for n in $(seq 1 13); do echo "$r $n"; done; done | xargs -P "${JOBS:-8}" -L 1 bash -c '
  r=$0; n=$1; tag=$(printf "%s-r%02d" "$r" "$n")
  { "$ROOT/platform/host/run.sh" "$VARIANT-san" "$n" "$r" "$OUT/$VARIANT-san-$tag.txt" > /dev/null; echo "EXIT $?"; } 2>&1 \
    | awk -v ROOT="$ROOT" -f "$ROOT/platform/host/asan_dedupe.awk" > "$LOG/$tag.log"'
echo done
