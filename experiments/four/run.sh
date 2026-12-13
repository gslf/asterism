#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
d=../../build/four
case "${1:-}" in
  calibrate)
    make
    bash seed.sh
    "$d/cal" 2>"$d/cal.log"
    ../../tvenv/bin/python fit.py
    make bench
    ;;
  speed|quality)
    python3 plan.py
    bash seed.sh
    "$d/bench" "$1.tsv" "$d/$1-scores.csv" >"data/$1.csv" 2>"$d/$1.log"
    if [[ $1 == quality ]]; then cp "$d/quality-scores.csv" data/scores.csv; fi
    ;;
  restart)
    bash seed.sh
    cp "$d/local.scores" "$d/fixed.scores"
    for m in 0 3 2 4 1; do
      cp "$d/fixed.scores" "$d/local.scores"
      sed "s/\bX\b/$m/" restart.tsv >"$d/restart-$m.tsv"
      "$d/bench" "$d/restart-$m.tsv" "$d/unused.csv" > "data/restart-$m.csv" 2>"$d/restart-$m.log"
    done
    ;;
  *) echo 'Use calibrate, speed, quality or restart' >&2; exit 1;;
esac
