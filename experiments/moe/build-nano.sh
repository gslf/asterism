#!/usr/bin/env bash
# Run from the repository root. Build an isolated CPU worker and A/B kernels.
set -euo pipefail
revision=9bee005774b5366bc7c2c1202785b70b9169ec28
src=build/llama-src
out=build/llama-cpu
jobs=${JOBS:-6}
curl_args=(-q -fsSL --retry 4)
if [[ -n ${INTERFACE:-} ]]; then curl_args+=(--interface "if!$INTERFACE"); fi
mkdir -p build/reference
if [[ ! -d $src ]]; then
    archive="build/llama-$revision.tar.gz"
    curl "${curl_args[@]}" "https://codeload.github.com/ggml-org/llama.cpp/tar.gz/$revision" -o "$archive"
    mkdir "$src"
    tar -xf "$archive" -C "$src" --strip-components=1
    patch -d "$src" -p1 < experiments/moe/nemochonk.patch
    cmake -S "$src" -B "$out" -DGGML_NATIVE=ON -DLLAMA_BUILD_UI=OFF -DLLAMA_BUILD_TESTS=OFF \
        -DLLAMA_BUILD_EXAMPLES=OFF -DCMAKE_BUILD_TYPE=Release
    cmake --build "$out" -j "$jobs" --target ggml-cpu
    cp -L "$out/bin/libggml-cpu.so" build/reference/libggml-cpu.so.1
    patch -d "$src" -p1 < experiments/moe/mxfp4.patch
fi
for change in nemochonk mxfp4; do
    patch -d "$src" --dry-run --reverse -f -p1 < "experiments/moe/$change.patch"
done
cmake --build "$out" -j "$jobs" --target llama-server llama-bench llama-perplexity
for name in gdp mxfp4; do
    "${CXX:-g++}" -std=c++17 -O3 "experiments/moe/$name.cpp" -I"$src/ggml/include" \
        -L"$out/bin" -Wl,-rpath,"$PWD/$out/bin" -lggml-cpu -lggml-base -ldl -o "build/$name"
done
