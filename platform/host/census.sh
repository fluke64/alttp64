#!/bin/bash
# Census of every reference replay (census build, whole-line renderer), then merge the counts into a report.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
C="$ROOT/local/census"; mkdir -p "$C" "$ROOT/local/golden/census"
seq 1 13 | xargs -P "${JOBS:-8}" -I{} bash -c '
  n={}; t=$(printf "r%02d" $n)
  "'"$ROOT"'/platform/host/run.sh" upstream-census $n new "'"$ROOT"'/local/golden/census/upstream-census-new-$t.txt" \
    --census "'"$C"'/$t.tsv.part" > /dev/null 2>> "'"$ROOT"'/local/logs/census.log" && mv "'"$C"'/$t.tsv.part" "'"$C"'/$t.tsv"'
python3 "$ROOT/platform/host/census_report.py" "$C" "$ROOT/docs"
echo census done
