# ⁂ asterism

**A local assistant in C with a choice of [inference engines and models](#choose-an-engine-and-model).** Use the built-in `asterism-inferenz` engine, vLLM or Ollama. The built-in engine runs Qwen3.8-Flash-Next (125B parameters, 6B active) with SSD expert streaming. It prefers CUDA for supported operations and keeps frequently used experts and dense projections in VRAM.

Qwen3.8-Flash-Next is a hybrid model:
- 48 layers: 36 Gated DeltaNet (linear attention with a recurrent state) and 12 sparse QSA attention layers;
- 4-stream hyper-connections instead of a single residual;
- a 512-expert MoE in every layer (top-10);
- a 51 GB hashed n-gram embedding;
- an MTP layer for speculative decoding.

On the reference machine (Core Ultra 7 265U, 62 GB of RAM) it decodes 9.8 tokens/s, 12.0 with MTP speculative decoding (`asterism bench --tokens 160`, warm expert cache, greedy).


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

The native launcher starts a local server in the background and opens the default browser. It tries `127.0.0.1:8080` first and chooses a free port if needed. Opening the shortcut again reuses the running instance. Closing the tab leaves the server running. Use **Settings → Updates → Stop Asterism** to quit. There is no system service or automatic startup at login.

### Update or restore

In **Settings → Updates**, choose **Check for updates** to contact [GitHub Releases](https://github.com/gslf/asterism/releases). Review the release notes and choose **Update and restart**. The installer checks the archive against the published SHA-256 checksum and stages the program in its own folder. The launcher waits for the new server to answer on the same port. A failed startup restores the old server automatically. Use **Restore** to switch back manually. Wait for active runs and model downloads to finish before restarting.

- Linux uses `$XDG_DATA_HOME/asterism` (normally `~/.local/share/asterism`). It needs glibc 2.36 or newer, curl, tar, sha256sum and xdg-open for the browser.
- Windows uses `%LOCALAPPDATA%\Asterism` and the system PowerShell and curl.
- Set `ASTERISM_DIR` to choose a different installation folder. An existing `asterism` folder under your home directory containing the old program and models is reused by default. Exit the old server before reinstalling.
- The program lives under `releases/VERSION`. Models, settings and conversations stay outside these folders. Restoring a version switches program files only. Reinstalling also refreshes the desktop launcher.
- To use a portable copy, unpack a release archive and run `asterism-launch` or `asterism launch`. Use `asterism serve` for a foreground server. Applying updates from the browser requires a desktop installation.

## Choose an engine and model

On first launch, `serve` opens **Settings → Inference** if the default local model and a saved selection are both absent. Use `asterism serve --setup` to open settings without loading weights at any time.

1. Pick an engine and model in **Settings → Inference** on the server computer. The list shows only pairs that pass local checks. The model details show the download size, disk footprint and estimated RAM and VRAM in decimal GB. Ollama's disk figure includes its private import. The first install can need extra temporary space.
2. **Benchmark hardware** is optional. It measures CPU arithmetic and RAM bandwidth, reads a disposable 32 MiB file on the model volume with uncached I/O, and measures CUDA arithmetic and VRAM copy bandwidth when the CUDA module and device are available. It does not need the weights. Scores stay in memory until the next benchmark or server restart.
3. **Activate** fetches missing files, installs a missing runtime under the current account and starts the chosen model on a private loopback port. **Download only** just fetches weights. The web server stays up, including when a new model fails to load.

**Downloads** appears in Settings and in the sidebar on other pages. Each active model file or runtime package has its own progress bar. Model downloads include the bytes already on disk when resuming. Installer percentages come from curl or uv. If the installer reports a transfer without a total, the bar shows activity until a percentage is available. Extraction and startup have separate status messages.

The sidebar shows separate **Engine** and **Model** lights. Red means unavailable or selected but not loaded, yellow means installation or loading is underway, and green means ready. Selecting a different model in Settings previews its status. During activation the lights follow the requested pair, including any rollback. The built-in engine shows the percentage of resident weights read from disk, followed by **Initializing** while it prepares caches and devices. The lights stay green during normal inference.

Asterism accepts switches between turns. During preparation the old engine can still serve requests. If it is busy at handover, retry once the request is complete. During the actual swap, inference pauses while the old process releases memory. Asterism saves the new default only after successful startup and tries to relaunch the previous model on failure. Existing conversations, projects and files remain in the same data folder. Use the same `--data DIR` across launches.

| Engine | Catalog models | Local requirements |
|---|---|---|
| `asterism-inferenz` | `qwen3.8-flash-next` (124.5 GB including vision) | Custom Asterism GGUF. Streams experts from SSD. The RAM budget includes 12 GiB for model and working memory plus an adaptive expert cache. Use `--cache` to set the cache explicitly. |
| `vllm` | `qwen2.5-1.5b-instruct`, `qwen2.5-7b-instruct` | SafeTensors. Prefer [CUDA capability 7.5+](https://docs.vllm.ai/en/latest/getting_started/installation/gpu/) with 8 or 22 GiB available VRAM. Otherwise use the [CPU build](https://docs.vllm.ai/en/latest/getting_started/installation/cpu/) with 12 or 26 GiB available RAM respectively. The CPU wheel requires glibc 2.39+ and a supported CPU (AVX2 on x86-64). |
| `ollama` | `qwen2.5-1.5b-instruct`, `qwen2.5-3b-instruct` | Q4_K_M GGUF with an [import template](https://docs.ollama.com/import). Runs on CPU or uses GPU acceleration supported by the installed Ollama build. The host memory budgets are 4 and 6 GiB. |

Asterism reuses Ollama on PATH or installs Ollama 0.40.25. For vLLM it manages separate CPU and CUDA environments using uv, Python 3.12 and vLLM 0.35.0. It checks SHA-256 for the CPU wheel and the Ollama and uv archives. Linux needs curl, tar and sha256sum, plus zstd for Ollama. For vLLM on x86-64 CPU, install a C/C++ toolchain such as GCC and G++ in Linux or WSL. Triton compiles kernels at first use, which can delay the first response. On Windows, Ollama uses the native ZIP, PowerShell, curl.exe and tar.exe. On Windows, vLLM requires an existing default WSL2 distribution. GPU acceleration requires NVIDIA access inside WSL. Runtime files live under `$XDG_DATA_HOME/asterism/runtimes` (default `~/.local/share/asterism/runtimes`) or `%LOCALAPPDATA%\asterism\runtimes` for native Windows. Allow 6 GiB for Ollama or vLLM CPU setup, or 16 GiB for vLLM CUDA, including temporary files. Actual dependency sizes vary. Asterism manages only the processes it launches. It leaves other servers running.

The checks use available host memory, CUDA memory on the first visible device, space for missing files, and a margin for the operating system. Windows ARM64 accounts for shared physical memory. Asterism checks again after releasing the prior model. The budgets assume the default 32K context. Driver compatibility, WSL limits, larger contexts and other workloads can affect actual memory use and startup.

Estimated tok/s describes warm, single-stream generation. Asterism takes the slower of compute and weight reads, assuming 25% of measured arithmetic throughput and 55% of measured bandwidth. The internal model adds SSD time for estimated expert misses and transfer time for GPU offload. Cache locality, prompt length, speculative decoding and runtime kernels can change actual speed substantially. An unavailable measurement is reported as such. For a measured generation rate on the built-in engine, use `asterism bench`.

For an independently managed endpoint, pass `--model-url http://HOST:PORT/v1` with the selected engine and model. The endpoint must already serve that ID. A bare `--model-url` retains generic OpenAI compatibility and defaults to model name `asterism`. Hardware checks and installation apply to locally managed models. Asterism has no hardware inventory for a separate host.

CLI flags override the saved pair for one invocation. With only `--engine`, the first model for that engine is selected. With only `--model`, the built-in engine is used. Both `serve` and `run` manage their local runtime automatically. The optional `backend` command is for manual operation with an existing installation.

```sh
asterism models
asterism models --engine ollama
asterism download --engine ollama --model qwen2.5-3b-instruct
asterism run --engine ollama --model qwen2.5-3b-instruct -p "Hello"
asterism serve --engine vllm --model qwen2.5-7b-instruct
asterism serve --engine asterism-inferenz --model qwen3.8-flash-next
```

[models.json](models.json) is compiled into the binary. Entries pin a Hugging Face revision, file names and byte counts, memory budgets and active parameter counts. Rebuild after edits. Downloads resume from `.part` files and check size before renaming. External files live under `models/ENGINE/ID/` under the install root (beside the executable in a portable build). Internal weights keep their original location under `models/`. To use a [local conversion](#get-the-model-and-convert-it), pass `-m PATH`. The loader checks the architecture, Asterism metadata and tensor layout. A standard GGUF with a renamed extension will fail. The CLI generation benchmark, conversion, logit dumps, vision and engine diagnostics are specific to the built-in engine.

## Building and using

On x64, AVX-VNNI accelerates supported kernels when the CPU has it (`ASTERISM_VNNI=0` turns it off).

### Windows 10 and 11

Use a 64-bit LLVM-MinGW toolchain with Clang 21, OpenMP and winpthreads, libpng and libjpeg-turbo 3, CMake 3.21 or later, and MinGW Make. Put the toolchain's `bin` directory on `PATH` for both the build and the runtime DLLs. The web UI also needs `wasm-ld` (LLVM's lld) on `PATH`. The assistant's tools that run programs are not available on Windows yet. To build CUDA support, install the NVIDIA CUDA Toolkit and its supported Visual Studio x64 C++ build tools before configuring. CMake detects `nvcc` and the host compiler.

```powershell
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_C_COMPILER=clang
cmake --build build --parallel
ctest --test-dir build --output-on-failure
.\build\asterism.exe serve
```

For **Windows 11 ARM64 / RTX Spark N1X**, use native MSYS2 CLANGARM64 packages, the ARM64 Visual Studio C++ tools and the [Windows ARM64 CUDA Toolkit](https://docs.nvidia.com/rtx-spark/rtx-spark-porting-guide/latest/porting/build.html) (the release build targets CUDA 13.4.2). Run the build in an ARM64 developer environment. CMake detects ARM64, uses SIMDe for NEON kernels and compiles the CUDA module for [SM 12.1](https://developer.nvidia.com/cuda/gpus). CMake fetches pinned SIMDe 0.8.2 if necessary. Set `-DSIMDE_INCLUDE_DIR=PATH` to an offline directory containing `simde/x86`. Keep the executable, CUDA DLL and other DLLs on the same architecture. Run `ctest --test-dir build -R cuda_parity --output-on-failure` on the target machine and check that the test runs without a skip.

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
- Routed Q4L experts run both projections and the intermediate activation on the GPU when their weights are resident. The CPU computes the remaining experts while the GPU works. At startup, the cache leaves 512 MiB of free VRAM after the other inference allocations for hardware probes. Warm-start scores seed the VRAM cache, and repeated routes can displace colder entries. With free VRAM slots, prompt processing also admits experts by frequency within each layer. Its per-layer transfer budget leaves room for the generated continuation. When the warm set exceeds the RAM budget, the engine uses both tiers to retain more distinct experts. A prompt batch assigning 12 or more tokens to the same expert uses the existing CPU GEMM for that expert.
- The shared Q8G expert and the four-stream hyper-connection mixers can also run on the GPU for short batches. The runtime checks the output head against the CPU and measures the full projection, including transfers. It separately times the exact F16 candidate rows when the two-stage head is active.

By default CUDA takes priority after the numerical checks pass. The CPU handles unsupported stages, cache misses and fallback when CUDA is unavailable or fails. On Windows ARM64 the GPU expert cache also accounts for the remaining system commit budget. Set `ASTERISM_CUDA=benchmark` to compare CPU and hybrid timings and retain the faster placement. The server exposes the selected placement and dispatch counts at `/v1/diag`.

Set `ASTERISM_CUDA=0` to force CPU inference (PowerShell: `$env:ASTERISM_CUDA="0"`). Clear it with `Remove-Item Env:ASTERISM_CUDA` to restore automatic selection. For a CPU-only executable configure CMake with `-DASTERISM_CUDA=OFF`. On Linux `make CUDA=0` skips building the optional module.

### Using the server

Open <http://127.0.0.1:8080> once the server prints `serving on http://127.0.0.1:8080`.

- **Built-in engine start-up** takes about a minute while the dense weights load, then the expert cache is warmed with the experts used in earlier sessions (on Linux, `~/.cache/asterism/`).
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
- **Settings** lets you select an engine and model, download weights, and connect Telegram.
- **Monitor** follows the active engine. vLLM shows request queues, cache use, token counts and average latency. Ollama reports the loaded model, memory and context window. Both include measurements for Asterism chat calls. The built-in engine shows live decode speed, expert-cache hit rate, MTP acceptance, layer timings and traces.

### Sampling and Explorer

**Settings → Sampling** saves defaults across models for temperature (0.5), Min P (0), Top P (0.95) and Top K (20). Temperature 0 chooses the most likely token. Min P sets a threshold relative to the most likely token. For example, with Min P 0.1 and a leading probability of 40%, tokens below 4% are dropped at that stage. Zero disables Min P or Top K. Managed Ollama models carry Min P and Top K in their Modelfile.

Open **Explorer**, choose a generation mode, enter a prompt and click **Inspect next token**. **Raw prefix** continues your text directly. With the built-in model, **Reasoning on** and **Reasoning off** format the prompt as a single user message using the model's chat template. Switch modes to compare their predictions for the same prompt. Each mode keeps its own history. **End reasoning** inserts the closing token and moves to the answer. **Undo** can reverse that step. The current vLLM and Ollama catalog models support raw exploration only.

Move the **Temperature** and **Min P** sliders or type exact values to update the same position. Changes apply to the exploration and carry forward to the next position. **Use settings** restores the saved defaults. **Undo** restores the previous position and its controls.

For the built-in engine and managed vLLM, the list includes every token that passes Min P after temperature scaling. At positive temperature, Min P 0 shows the entire vocabulary. Temperature 0 selects only the most likely token. Use **Next page** to browse groups of 64, or enter a one-based **Rank** and click **Go** to jump to its page.

| Column | Meaning |
|---|---|
| Model | Original probability across the full vocabulary |
| Adjusted | Probability after temperature and Min P, normalized over all matching tokens |
| Final | Sampling probability with Top K and Top P also applied |

Top K and Top P affect the draw. You can manually choose any matching token, including one with a zero final probability. **Next token** accepts the draw and **Auto** continues until paused, an end token or the 256-step limit.

Click **Preview** to see up to six more greedy tokens after a candidate without committing to it. Click a candidate row to force that token, even if sampling would exclude it. **Undo** or click a previous token to rewind and try another branch. The built-in engine and vLLM preserve token IDs. Ollama re-tokenizes the accumulated text, so token boundaries can change. Ollama requires log probability support and exposes at most 20 top alternatives. An indicator warns when there may be more matches. Adjusted probabilities are omitted for incomplete lists.

#### Reading the metrics

- **[Perplexity](https://huggingface.co/docs/transformers/perplexity)** scores the continuation you chose. It starts after the first token and equals `exp(-mean(logprob))` across accepted tokens, including overrides and any closing or stop token. The prompt supplies context and is excluded from the average. A lower value means this model found the path more predictable. Changing the sliders leaves the score of previous choices intact. Undo restores the score for the shorter path. Compare branches using the same model and tokenizer.
- **Context** counts the input tokens used to predict the next token, including chat formatting and previous choices. The remaining budget and number of tokens reused from cache appear when available. The reasoning and answer counts exclude the closing marker, which still occupies a context position.
- **Model entropy** measures uncertainty across the full vocabulary in bits. The chart tracks it across steps. **Draw entropy** includes temperature and all sampling filters. Try setting temperature to zero at the same position. Draw entropy falls to zero while model entropy stays the same. Neither measures factual accuracy.
- **Top 1 − Top 2** is the lead of the most likely token in percentage points. **Top 5 mass** adds the probabilities of the five most likely tokens. Both use the original model distribution. Ollama exposes a limited set of alternatives, so the explorer shows these values only when enough tokens are available and omits entropy.
- **Expert routing** shows how the built-in model processed the last input token. Each bar represents the share of router probability assigned to the ten selected experts in one layer. Click a bar to see their IDs and relative weights, normalized within that group. IDs are local to each layer. These weights describe routing decisions and do not measure each expert's contribution to the answer.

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
