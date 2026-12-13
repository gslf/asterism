#!/usr/bin/env bash
# Identical initial resident expert list for each launch. Each request is new to the process.
set -euo pipefail
cd "$(dirname "$0")"
d=../../build/verify
variant=${1:?pass variant}
width=${2:?pass width}
bash seed.sh
cp "$d/local.scores" "$d/fixed.scores"
for pass in a1 b1 c1 c2 b2 a2; do
  cp "$d/fixed.scores" "$d/local.scores"
  mode=0
  if [[ $pass == b* ]]; then mode=$variant; fi
  if [[ $pass == c* ]]; then mode=g; fi
  action=R
  if [[ $pass == a1 ]]; then action=W; fi
  sed "s/\bX\b/$mode/" holdout.tsv > "$d/$pass.tsv"
  if [[ $pass == ?2 ]]; then tac "$d/$pass.tsv" >"$d/other.tsv"; mv "$d/other.tsv" "$d/$pass.tsv"; fi
  sed "s/\bX\b/$mode/" answer.tsv >>"$d/$pass.tsv"
  "$d/paired" "$d/$pass.tsv" "$action" "$width" >"data/$pass.csv" 2>"$d/$pass.log"
done
