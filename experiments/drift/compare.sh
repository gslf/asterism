#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
model=models/qwen3.8-flash-next-q4q8.asterism.gguf
scores="${XDG_CACHE_HOME:-$HOME/.cache}/asterism/${model##*/}.$(stat -c %s "$model").scores"
dir=$(mktemp -d build/drift/ab.XXXXXXXX)
echo "Results: $dir" >&2
cp "$scores" "$dir/original.scores"
echo 'rep,limit,task,tokens,prefill_s,decode_s,drafted,accepted,ssd_verify_bytes,wait_verify_s,ids' > "$dir/ab.csv"
for run in 1:10 1:5 2:5 2:10; do
    cp "$dir/original.scores" "$dir/local.scores"
    build/drift/prefetch "$model" "$dir/local.scores" "${run#*:}" "${run%:*}" >> "$dir/ab.csv" 2>> "$dir/log"
done
