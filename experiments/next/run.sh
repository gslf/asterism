#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
make
python3 plan.py
for study in "${@:-screen}"; do
  case "$study" in screen|confirm|quality|third) ;; *) echo "Unknown plan $study" >&2; exit 1 ;; esac
  bash seed.sh
  sha256sum ../../build/next/local.scores data/mask.bin > "data/$study.sha256"
  ../../build/next/bench "$study.tsv" > "data/$study.csv" 2> "../../build/next/$study.log"
  if [[ "$study" == third ]]; then python3 third.py; continue; fi
  python3 analyze.py "$study"
  if [[ "$study" != quality ]]; then python3 effects.py "$study"; fi
done
if [[ "$*" == "screen confirm quality" ]]; then python3 report.py; fi
