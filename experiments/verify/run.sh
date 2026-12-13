#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")"
d=../../build/verify
case "$1" in
  scout) make "$d/bench"; bash seed.sh; "$d/bench" scout.tsv S 32768 >data/scout.csv 2>"$d/scout.log";;
  paired) make check && make || exit 1; bash seed.sh; "$d/paired" paired.tsv S 65536 >data/paired.csv 2>"$d/paired.log";;
  *) exit 2;;
esac
