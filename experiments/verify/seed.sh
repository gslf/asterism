#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")"
model=../../models/qwen3.8-flash-next-q4q8.asterism.gguf
scores="${XDG_CACHE_HOME:-$HOME/.cache}/asterism/${model##*/}.$(stat -c %s "$model").scores"
cp "$scores" ../../build/verify/local.scores
