#!/bin/bash
# Summarise the sanitizer run: unique UBSan sites, ASan sites with occurrence counts, exit codes, and whether the
# sanitizer build's hash streams match the golden ones.   san_summary.sh [VARIANT]   (upstream or engine)
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
VARIANT="${1:-upstream}"; LOG="$ROOT/local/logs/san$([ "$VARIANT" = upstream ] || echo "-$VARIANT")"
echo "== UBSan runtime errors: source site and kind (addresses dropped), number of runs that hit it"
grep -h 'runtime error:' "$LOG"/*.log | sed -E 's#^.*/(local/upstream|engine)/##; s/address 0x[0-9a-f]+/address/' \
  | sort | uniq -c | sort -rn
echo "== ASan sites: occurrences summed over runs"
grep -h '^ASAN-SITE' "$LOG"/*.log | awk -F'\t' '{n[$3] += $2; r[$3]++} END {for (k in n) printf "%10d occurrences in %2d runs  %s\n", n[k], r[k], k}' | sort -rn
echo "== First ASan report of each site"
grep -h -A6 'ERROR: AddressSanitizer' "$LOG"/*.log | sed -E "s#$ROOT/##" | awk '/ERROR: AddressSanitizer/{k=$0; sub(/==[0-9]+==/,"",k); sub(/on address.*/,"",k)} {print}' | head -60
echo "== Exit codes"
grep -h '^EXIT' "$LOG"/*.log | sort | uniq -c
echo "== Hash streams against golden"
same=0; total=0
for f in "$ROOT"/local/golden/san/$VARIANT-san-*.txt; do
  b=$(basename "$f" .txt); b=${b#$VARIANT-san-}; r=${b%-r*}; n=${b#*-r}; total=$((total + 1))
  if cmp -s "$f" "$ROOT/local/golden/upstream-$r-r$n.txt"; then same=$((same + 1)); else echo "$b DIFFERENT"; fi
done
echo "$same of $total identical to golden"
