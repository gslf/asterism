# ⁂ asterism

A local assistant written in C. Choose the built-in engine with SSD expert streaming, vLLM or Ollama. Use the browser, the terminal or the [HTTP API](docs/API.md).

## Install

Run one command in a terminal, then open **Asterism** from the applications menu or Windows Start. The installer works for the current user without admin rights. Choose the inference engine and model in the browser on first launch. Releases target Linux x64, Windows x64 and Windows 11 ARM64. The x64 binaries require AVX2, FMA and F16C.

**Linux x64**

```sh
curl -fsSL https://raw.githubusercontent.com/gslf/asterism/main/install.sh | sh
```

**Windows 10 and 11 · PowerShell**

```powershell
irm https://raw.githubusercontent.com/gslf/asterism/main/install.ps1 | iex
```

The launcher opens a browser and reuses the running server. It tries `127.0.0.1:8080` first. Closing the tab leaves the server running.

```sh
asterism launch    # start or reopen the desktop app
asterism stop      # stop the desktop server and its managed engine
asterism restart   # restart from disk, or start if stopped, without opening a new tab
```

Stop and restart refuse to interrupt active turns or model changes. After a rebuild, run `./asterism restart` from the checkout and refresh the tab. Stop a foreground `asterism serve` with Ctrl+C.

### Update or restore

Open **Settings → System → Updates** to check [GitHub Releases](https://github.com/gslf/asterism/releases), update and restart, or restore the previous version. Models, settings and chats stay outside the release folder.

- Linux uses `$XDG_DATA_HOME/asterism` (normally `~/.local/share/asterism`). It needs glibc 2.36 or newer, curl, tar, sha256sum and xdg-open for the browser.
- Windows uses `%LOCALAPPDATA%\Asterism` and the system PowerShell and curl.
- Set `ASTERISM_DIR` to choose a different installation folder. An existing `asterism` folder under your home directory containing the old program and models is reused by default. Exit the old server before reinstalling.

## Choose an engine and model

Open **Settings → Model → Inference**, select a compatible pair and choose **Activate**. Asterism downloads missing files and prepares the runtime. [Reuse existing Qwen4 and NemoChonk weights](docs/MOE.md#reuse-local-weights) to skip the download. You can search and manage conversations while the model loads.

| Engine | Catalog models | Local requirements |
|---|---|---|
| `asterism-inferenz` | `qwen3.8-flash-next` (124.5 GB including vision) | Custom Asterism GGUF. Streams experts from SSD. The RAM budget includes 12 GiB for model and working memory plus an adaptive expert cache. Use `--cache` to set the cache explicitly. |
| `asterism-inferenz` | `qwen4-35b-a3b` (42.34 GB) | [Qwen4 GGUF](https://huggingface.co/gioeleslfierro/qwen4-35b-a3b-asterism) for Linux x64 CPU. Allow 8 GiB for working memory plus an adaptive expert cache up to 17 GiB. |
| `asterism-inferenz` | `nemochonk-nano-95b-a7b-preview` (56.09 GB) | [NemoChonk GGUF](https://huggingface.co/gioeleslfierro/nemochonk-nano-95b-a7b-preview-asterism) for Linux x64 CPU with memory-mapped MXFP4 experts. Allow 40 GiB plus system overhead, preferably 64 GiB or more. |
| `vllm` | `qwen2.5-1.5b-instruct`, `qwen2.5-7b-instruct` | SafeTensors. Prefer [CUDA capability 7.5+](https://docs.vllm.ai/en/latest/getting_started/installation/gpu/) with 8 or 22 GiB available VRAM. Otherwise use the [CPU build](https://docs.vllm.ai/en/latest/getting_started/installation/cpu/) with 12 or 26 GiB available RAM respectively. The CPU wheel requires glibc 2.39+ and a supported CPU (AVX2 on x86-64). |
| `ollama` | `qwen2.5-1.5b-instruct`, `qwen2.5-3b-instruct` | Q4_K_M GGUF with an [import template](https://docs.ollama.com/import). Runs on CPU or uses GPU acceleration supported by the installed Ollama build. The host memory budgets are 4 and 6 GiB. |

On Linux, install `zstd` for Ollama. On Windows, vLLM needs a default WSL2 distribution with NVIDIA access for CUDA. For vLLM on x86-64 CPU, install GCC and G++ in Linux or WSL.

```sh
asterism models
asterism models --engine ollama
asterism download --engine ollama --model qwen2.5-3b-instruct
asterism run --engine ollama --model qwen2.5-3b-instruct -p "Hello"
asterism serve --engine vllm --model qwen2.5-7b-instruct
asterism serve --engine asterism-inferenz --model qwen3.8-flash-next
```

CLI flags override the saved selection for one invocation. Use `--model-url http://HOST:PORT/v1` for an existing endpoint. Rebuild after editing the [catalog](models.json).

The default built-in model uses [Flash Next weights](https://huggingface.co/gioeleslfierro/qwen3.8-flash-next-asterism). Pass `-m PATH` for a [local conversion](docs/QUANTIZATION.md#get-the-model-and-convert-it).

## Conversations and access

- Search sessions with Ctrl+K (⌘K on Mac), or run `asterism chat` in a terminal.
- Use the trash icon to delete a session. **Project settings → Delete project** removes all its sessions, managed files, memory, rules and scheduled tasks. The external work folder stays intact. **Clear Chat** preserves the default project.
- [Remote access](docs/AGENT.md#remote-access) shares the assistant, its projects and its tools with other devices.
- [API → Generate key](docs/API.md#api-dashboard) creates a key for an inference client. Copy it when it appears. Completions allow anonymous requests until you generate a key or set `--api-key`. Revoking the last generated key keeps authentication enabled.

## Build from source

### Linux

Install GCC 15 or later (or Clang 19 with `make CC=clang-19`), liburing, OpenSSL (libcrypto), libpng, libjpeg-turbo 3, PCRE2 (8-bit) and OpenMP. The web UI is C compiled to WebAssembly: it needs `clang` and `lld` (`wasm-ld`). The assistant uses `bash` and `curl`. The default build detects `nvcc` on `PATH`. On Arch Linux:

```sh
sudo pacman -S --needed gcc make clang lld pcre2 liburing openssl libpng libjpeg-turbo curl python
make
./asterism serve
```

### Windows 10 and 11

Use a 64-bit LLVM-MinGW toolchain with Clang 21, OpenMP and winpthreads, libpng and libjpeg-turbo 3, CMake 3.21 or later, and MinGW Make. Put the toolchain's `bin` directory on `PATH` for both the build and the runtime DLLs. The web UI also needs `wasm-ld` (LLVM's lld) on `PATH`. The assistant's tools that run programs are not available on Windows yet. To build CUDA support, install the NVIDIA CUDA Toolkit and its supported Visual Studio x64 C++ build tools before configuring. CMake detects `nvcc` and the host compiler.

```powershell
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_C_COMPILER=clang
cmake --build build --parallel
ctest --test-dir build --output-on-failure
.\build\asterism.exe serve
```

For **Windows 11 ARM64 / RTX Spark N1X**, use native MSYS2 CLANGARM64 packages, the ARM64 Visual Studio C++ tools and the [Windows ARM64 CUDA Toolkit](https://docs.nvidia.com/rtx-spark/rtx-spark-porting-guide/latest/porting/build.html) (the release build targets CUDA 13.4.2). Run the build in an ARM64 developer environment. CMake detects ARM64, uses SIMDe for NEON kernels and compiles the CUDA module for [SM 12.1](https://developer.nvidia.com/cuda/gpus). CMake fetches pinned SIMDe 0.8.2 if necessary. Set `-DSIMDE_INCLUDE_DIR=PATH` to an offline directory containing `simde/x86`. Keep the executable, CUDA DLL and other DLLs on the same architecture. Run `ctest --test-dir build -R cuda_parity --output-on-failure` on the target machine and check that the test runs without a skip.

### CPU and CUDA

Keep `asterism_cuda.dll` or `libasterism_cuda.so` beside the executable. Flash Next uses CUDA for supported operations after its numerical checks pass. Set `ASTERISM_CUDA=0` to force CPU inference. See [CPU and CUDA diagnostics](docs/DIAGNOSTICS.md#cpu-and-cuda).

## Guides

- [Assistant and permissions](docs/AGENT.md) · [API](docs/API.md) · [Sampling and Explorer](docs/API.md#sampling-and-explorer)
- [Qwen4 and NemoChonk Nano](docs/MOE.md) · [Architecture](docs/ARCHITECTURE.md) · [Diagnostics](docs/DIAGNOSTICS.md) · [Quantization](docs/QUANTIZATION.md) · [Expert streaming](docs/STREAMING.md) · [Speculative decoding](docs/SPECULATIVE.md)

## License

The code is under the MIT license ([LICENSE](LICENSE)).

- `src/unicode_tables.inc` is generated from the Unicode Character Database (© Unicode, Inc., Unicode License v3).
- The model weights are not part of this repository and are under their own license (see the model card).
