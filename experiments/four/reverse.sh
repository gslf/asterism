#!/usr/bin/env bash
# Complete the A-B-B-A comparison after run.sh restart. Use the same hotlist and prompt order.
set -euo pipefail
cd "$(dirname "$0")"
d=../../build/four
for m in 3 0; do
  cp "$d/fixed.scores" "$d/local.scores"
  "$d/bench" "$d/restart-$m.tsv" "$d/unused.csv" >"data/reverse-$m.csv" 2>"$d/reverse-$m.log"
done
