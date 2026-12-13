#!/usr/bin/env bash
# After confirm.sh, compare the same draft policy without the specialized products.
set -euo pipefail
cd "$(dirname "$0")"
d=../../build/verify
for rep in 1 2; do
  cp "$d/fixed.scores" "$d/local.scores"
  sed 's/\tn\t/\t7\t/' "$d/b$rep.tsv" >"$d/d$rep.tsv"
  "$d/paired" "$d/d$rep.tsv" R 65536 >"data/d$rep.csv" 2>"$d/d$rep.log"
done
