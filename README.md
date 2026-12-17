# ⁂ asterism

**Inference engine & harness in C for Qwen3.8-Flash-Next (125B parameters, 6B active), with SSD expert streaming.** On NVIDIA systems it can split work across the CPU and GPU, keeping frequently used experts and dense projections in VRAM.

Qwen3.8-Flash-Next is a hybrid model:
- 48 layers: 36 Gated DeltaNet (linear attention with a recurrent state) and 12 sparse QSA attention layers;
- 4-stream hyper-connections instead of a single residual;
- a 512-expert MoE in every layer (top-10);
- a 51 GB hashed n-gram embedding;
- an MTP layer for speculative decoding.

On the reference machine (Core Ultra 7 265U, 62 GB of RAM) it decodes 9.8 tokens/s, 12.0 with MTP speculative decoding (`asterism bench --tokens 160`, warm expert cache, greedy).


## Install

One command installs the program and downloads the model (125 GB). You need an x86-64 CPU with AVX2, about 64 GB of RAM and about 130 GB of free disk.

Linux:

```sh
curl -fsSL https://raw.githubusercontent.com/gslf/asterism/main/install.sh | sh
```

Windows 10 and 11, in PowerShell:

```powershell
irm https://raw.githubusercontent.com/gslf/asterism/main/install.ps1 | iex
```

It puts everything in the `asterism` folder of your home folder. If the download stops, run the command again: it goes on from where it was. The same command later updates the program and keeps the model.

Then start it: `~/asterism/asterism serve` on Linux, `start.cmd` in that folder on Windows. When it prints `serving on http://127.0.0.1:8080` (after about a minute), open <http://127.0.0.1:8080> in your browser. Press `Ctrl+C` to stop it.

- Linux needs `curl` and a C library 2.36 or newer (Debian 12, Ubuntu 24.04, Fedora 38).
- To install by hand, take the archive from the [releases](https://github.com/gslf/asterism/releases), unpack it and run `asterism serve`: the first start downloads the model.
- To build the program yourself, see [Building and using](#building-and-using). To build the model files from the official weights, see [Get the model and convert it](#get-the-model-and-convert-it).

## Building and using

Use an x86-64 CPU with AVX2, FMA and F16C. AVX-VNNI accelerates supported kernels when the CPU has it (`ASTERISM_VNNI=0` turns it off). Allow about 64 GB of RAM for the reference configuration. The model is `models/qwen3.8-flash-next-q4q8.asterism.gguf` beside the program (`-m PATH` for another place). When it is missing, `serve`, `run` and `bench` download it from [Hugging Face](https://huggingface.co/gioeleslfierro/qwen3.8-flash-next-asterism); `asterism download` only downloads it.

### Windows 10 and 11

Use a 64-bit LLVM-MinGW toolchain with Clang 21, OpenMP and winpthreads, libpng and libjpeg-turbo 3, CMake 3.21 or later, and MinGW Make. Put the toolchain's `bin` directory on `PATH` for both the build and the runtime DLLs. The web UI also needs `wasm-ld` (LLVM's lld) on `PATH`. The assistant's tools that run programs are not available on Windows yet. To build CUDA support, install the NVIDIA CUDA Toolkit and its supported Visual Studio x64 C++ build tools before configuring. CMake detects `nvcc` and the host compiler.

```powershell
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_C_COMPILER=clang
cmake --build build --parallel
ctest --test-dir build --output-on-failure
.\build\asterism.exe serve
```

Windows uses overlapped SSD reads with I/O completion ports for expert streaming. Warm-start scores and prompt snapshots live under `%LOCALAPPDATA%\asterism`.

### Linux

Install GCC 15 or later (or Clang 19 with `make CC=clang-19`), liburing, libpng, libjpeg-turbo 3 and OpenMP. The web UI is C compiled to WebAssembly: it needs `clang` and `lld` (`wasm-ld`). The assistant uses `bash` and `curl`. The default build detects `nvcc` on `PATH`. On Arch Linux:

```sh
sudo pacman -S --needed gcc make clang lld liburing libpng libjpeg-turbo curl python
make
./asterism serve
```

### Automatic CUDA selection

Keep `asterism_cuda.dll` or `libasterism_cuda.so` beside the executable. The runtime detects a compatible NVIDIA driver and GPU (compute capability 7.5 or newer). The default Q4Q8 model can use CUDA for these operations.

- The input and output projections in DeltaNet and sparse attention use GPU-resident Q8G weights. Related input projections share a transfer. Larger prompt batches use INT8 Tensor Cores. Recurrent state, sparse attention scoring and the KV cache stay on the CPU.
- Routed Q4L experts run both projections and the intermediate activation on the GPU when their weights are resident. The CPU computes the remaining experts while the GPU works. At startup, the cache targets all free VRAM reported by CUDA after the other inference allocations. Warm-start scores seed the VRAM cache, and repeated routes can displace colder entries. With free VRAM slots, prompt processing also admits experts by frequency within each layer. Its per-layer transfer budget leaves room for the generated continuation. When the warm set exceeds the RAM budget, the engine uses both tiers to retain more distinct experts. A prompt batch assigning 12 or more tokens to the same expert uses the existing CPU GEMM for that expert.
- The shared Q8G expert and the four-stream hyper-connection mixers can also run on the GPU for short batches. The runtime checks the output head against the CPU and measures the full projection, including transfers. It separately times the exact F16 candidate rows when the two-stage head is active.

With automatic placement, the engine times complete draft and verification steps. After two warm-up steps it compares CPU and hybrid execution for eight steps, extending to sixteen when the difference is small. The decision is specific to the draft count. If the CPU wins while the GPU cache is cold, the engine repeats calibration once more than 512 additional experts are resident. The server exposes the selected placement and actual dispatch counts at `/v1/diag`. Missing CUDA support falls back to CPU inference.

Set `ASTERISM_CUDA=0` to force CPU inference (PowerShell: `$env:ASTERISM_CUDA="0"`). Clear it with `Remove-Item Env:ASTERISM_CUDA` to restore automatic selection. For a CPU-only executable configure CMake with `-DASTERISM_CUDA=OFF`. On Linux `make CUDA=0` skips building the optional module.

### Using the server

Open <http://127.0.0.1:8080> once the server prints `serving on http://127.0.0.1:8080`.

- **Start-up** takes about a minute: the dense weights load, then the expert cache is warmed with the experts used in earlier sessions (on Linux, `~/.cache/asterism/`).
- **The first answers are slower** while the cache adapts to what you ask.
- **Stop** with `Ctrl+C`. The server saves which experts were used, so the next start is faster.

### The web UI

- **Projects and sessions** are in the sidebar. A project can have a work folder; chats outside any project go to **Chat**.
- **The mode** (manual, auto, full) decides which tool calls need your OK. [The assistant](docs/AGENT.md) explains the tools.
- **Thinking** sets the reasoning effort. The built-in assistant allows up to 128 reasoning tokens per reply at *low*, 384 at *medium* and 1536 at *high*. *None* answers directly. Context summaries use at most 96 reasoning tokens.
- **While it works** you can send another message: the model reads it at its next step. Longer tasks show their plan above the message box.
- **Interface tests** on Linux can exercise local web games, desktop windows and terminal screens with real inputs. See [the assistant guide](docs/AGENT.md) for dependencies and examples.
- **Undo changes** under a reply puts back the files that turn changed.
- **Pictures** (PNG, JPEG) you attach are shown to the model, and so are the screenshots the assistant takes. Each costs up to 640 tokens and about 10 seconds to read.
- **Long sessions** are compacted when they fill the context: a summary replaces the oldest messages for the model, and the whole session stays saved.
- **Asters** are agents that run on a schedule, e.g. every hour check something and act on it.
- **Settings** connects a Telegram bot, to use the assistant from your phone.
- **Monitor** shows live speed, expert-cache hit rate, MTP acceptance and where each token's time goes.

### Assistant limits

By default a turn can use up to 32,768 generated tokens and 64 steps. There is no wall-clock limit unless you set one. An explicit time limit includes approval waits. Each regular reply can use up to 8,192 tokens. Summaries and retries share the turn budget. Set `ASTERISM_TURN_TOKENS` or `ASTERISM_TURN_SECONDS` to a positive integer up to 1,000,000 before starting the server to change the respective turn limit. With an external model, the assistant requests a reply limit and estimates usage if the server omits it.

The assistant receives reminders as the budget runs low, when a plan goes stale and after edits without a check. On a time or token stop, a session note reports tool outcomes and open plan steps. Repeated identical calls, consecutive failures and edits that undo each other can stop a turn earlier. The session keeps the files and messages. You can inspect them, send a follow-up or use Undo. Pending steps stay visible when a plan update lists several active steps. Only the first stays active.

### The terminal

```sh
./asterism chat
```

It works in the project whose folder holds the current folder, else in Chat. Add a message to ask once and exit. `./asterism run --effort medium` is a plain chat with the model, without tools or a server.

### Other programs

The same server is an OpenAI-compatible API at `http://127.0.0.1:8080/v1` (any API key works unless `--api-key` is set), and an Anthropic-style one at `/v1/messages`. It supports tool calls, so an agent harness can give the model its own tools (running code, reading files, etc.), and pictures as `data:` URLs.

```sh
curl http://127.0.0.1:8080/v1/chat/completions -H 'Content-Type: application/json' \
  -d '{"messages":[{"role":"user","content":"Ciao!"}],"reasoning_effort":"medium"}'
```

### Memory

The engine sizes its expert cache automatically and leaves max(10 GB, 30% of RAM) to the rest of the system. If the minimum cache does not fit, startup stops with a clear error. On the 62 GB reference machine that gives the cache about 35 GiB (57% of the experts) and the whole engine about 42 GB.

- **`Killed` at start-up, or a sluggish desktop**, means the system ran short of memory: close other large programs, or give the engine less with `--cache 30G` or a larger `--ram-reserve`.
- **On a machine doing nothing else**, `--ram-reserve 8` leaves more room to the cache, which is faster.



## References
- **Architecture overview.** [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).
- **Diagnostics.** [docs/DIAGNOSTICS.md](docs/DIAGNOSTICS.md)
- **OpenAI-compatible API**: chat (reasoning, tools, streaming), completions. [docs/API.md](docs/API.md)
- **Precision and speed.** [Weight formats and calibration](docs/QUANTIZATION.md).
- **SSD expert streaming.** One 4 KiB-aligned blob per expert, Linux `io_uring` + `O_DIRECT` or Windows I/O completion ports, an LRFU cache, router lookahead prefetch, and missing experts computed in arrival order. [docs/STREAMING.md](docs/STREAMING.md)
- **MTP speculative decoding** with exact speculative sampling. Greedy CPU decoding with a Q4L screening head adapts the draft length. Rejection swaps buffers to restore the 113 MB recurrent state. [docs/SPECULATIVE.md](docs/SPECULATIVE.md)



## Get the model and convert it

The converted files are on [Hugging Face](https://huggingface.co/gioeleslfierro/qwen3.8-flash-next-asterism). To convert them yourself you need about 300 GB of free disk.

`tools/hfget.py` downloads the official FP8 checkpoint in priority order: dense weights first, then the n-gram table, then the experts layer by layer. It resumes after interruptions. The converter can start while the download is still running.

```sh
mkdir -p models && chattr +C models          # btrfs: no CoW/compression, so O_DIRECT works
python3 -I tools/hfget.py Qwen/Qwen3.8-Flash-Next-FP8 models/Qwen3.8-Flash-Next-FP8   # --skip-vision: no pictures

# 1. the exact recipe (also the reference for the others)
./asterism convert --src models/Qwen3.8-Flash-Next-FP8 --out models/qwen3.8-flash-next-q8.asterism.gguf --head F16 --embed F16

# 2. importance matrix: input statistics of every matrix on a calibration text (token ids, comma-separated)
ASTERISM_IMATRIX=qwen38.imx ./asterism dump -m models/qwen3.8-flash-next-q8.asterism.gguf --exact-head --tokens @calib.txt --last 1 --out /dev/null

# 3. the recommended recipe
./asterism convert --src models/Qwen3.8-Flash-Next-FP8 --out models/qwen3.8-flash-next-q4q8.asterism.gguf --imatrix qwen38.imx --experts Q4L --dense Q8G --hc Q8G --shared Q8G --ple Q8G --router F16 --head F16 --screen Q4L --embed F16

# 4. the vision encoder (F16: smaller formats change what it sees)
./asterism convert --src models/Qwen3.8-Flash-Next-FP8 --out models/qwen3.8-flash-next-vision.asterism.gguf --vision
```



## License

The code is under the MIT license ([LICENSE](LICENSE)).

- `src/unicode_tables.inc` is generated from the Unicode Character Database (© Unicode, Inc., Unicode License v3).
- The model weights are not part of this repository and are under their own license (see the model card).
