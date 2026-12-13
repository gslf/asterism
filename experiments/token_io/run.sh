#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
model=models/qwen3.8-flash-next-q4q8.asterism.gguf
scores="${XDG_CACHE_HOME:-$HOME/.cache}/asterism/${model##*/}.$(stat -c %s "$model").scores"
dir=$(mktemp -d build/token_io/run.XXXXXXXX)
echo "Results: $dir" >&2
if [[ -f $scores ]]; then cp "$scores" "$dir/local.scores"; fi
build/token_io/compare "$model" "$dir/local.scores" "$@" > "$dir/results.jsonl" 2> "$dir/log"
