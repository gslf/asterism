# Qwen4 and NemoChonk Nano experiments

[Running the models](../../docs/MOE.md)

## Optional conversion from the original checkpoints

Run the following from the repository root to reproduce the conversions. The upstream revisions are pinned separately in [the source downloader](../../tools/moe_download.py). llama.cpp is used for conversion and comparison only.

Allow about 260 GB free for both builds from scratch, including sources and transient references. Keep models on an SSD. Use one conversion at a time. Use the repository's Linux build dependencies including PCRE2, CMake, patch, curl, a C++17 compiler and a Python environment with NumPy, PyTorch CPU, Transformers, safetensors, Jinja2 and the dependencies of [the pinned converter](https://github.com/ggml-org/llama.cpp/tree/9bee005774b5366bc7c2c1202785b70b9169ec28/requirements). The example assumes an activated environment. Replace the interface name with the wired NIC on the target machine. The explicit interface binding makes curl fail if that NIC is unavailable.

```sh
export INTERFACE=enp0s13f0u1u2
make -j6 all tests/test_tokenizer build/test_qwen4_chat
python tools/moe_download.py --interface "$INTERFACE" --workers 6
python experiments/moe/check_chat.py
python experiments/moe/cook.py q4
bash experiments/moe/build-nano.sh
uv pip install --target build/nemo-python 'mistral-common[image,sentencepiece]==1.13.1'
python experiments/moe/cook.py nc
./build/test_nano models/nemochonk-nano-95b-a7b-preview-mxfp4-q8.gguf
```

Use `--model q4` or `--model nc` to download just one. All shard sizes and hashes are checked against the pinned Hub revision. Rerunning the downloader resumes partial files and verifies completed ones. Dependencies installed separately through uv use the host's network configuration. Model licenses are in `models/q4/LICENSE` and `models/nc/LICENSE.md`. Keep the Nano attribution and license with its GGUF.

The optional second argument to `cook.py` selects `reference`, `candidate` or `evaluate`. The default performs all stages in sequence. References are temporary, with logits and calibration data retained under `models/moe-eval/`. Candidate files are installed by rename. Existing candidates are protected against replacement. Reproduce the reference stage when changing the input corpus, tokenizer, converter or inference arithmetic.

## CPU design

* [Qwen4 FP8](https://huggingface.co/Qwen/Qwen4-35B-A3B-FP8) uses 40 layers, 30 DeltaNet and 10 QSA, width 2048, four residual streams, 8 of 256 routed experts, and an MTP layer. A separate native executable specializes the fixed-size activation buffers, convolution state and routing arrays. The Flash Next CUDA module is excluded from this worker. The 16 n-gram tables use the checkpoint's 10-million base and original FP8 values. They occupy about 19 GiB, with 16 random 128-byte rows per token. The engine maps them with random-access hints. Dense, shared, PLE and residual projections use Q8G, routers and embeddings F16, and routed experts calibrated Q4L. The engine can keep all routed weights in about 17 GiB.
* QSA computes the 128 key rows and omits 512 query rows until a 513th block of four tokens is complete. It retains raw and compressed keys for longer prompts and state restores. Each F16 output row fits one 4 KiB page. A Q4L screen identifies candidate rows, which the worker reads directly through the mapping. If all experts fit and memory permits, the loader queues sequential reads into the reclaimable page cache before expert loading. Set `ASTERISM_HEAD_COLD=1` to disable that hint. Compare against `ASTERISM_HEAD_PREAD=1` for the older I/O path and `--exact-head` for a full vocabulary projection.
* [MoE-CORE](https://arxiv.org/abs/2610.01950) studies layer-dependent cache and prefetch behavior. [SpecPrefetch](https://arxiv.org/abs/2607.24787) separates speculative transfers from actual routing. Qwen4 learns a hit fraction per destination layer and predicted rank on absent experts, including predictions it chose to skip. It initially admits only the first two ranks. After four observations per rank it suppresses speculative reads below 50%, halving counts every time they reach 64. Single-token predictions train the mask used by partial-cache decoding. Compare with `--lookahead 2` for unrestricted reads and `--lookahead 0` to disable prediction. Demand reads still follow exact top-8 decisions. The thresholds are heuristics. Routing changes and retraining as in [Edge0](https://arxiv.org/abs/2609.18063) would require a separate quality study.
* [NemoChonk Nano](https://huggingface.co/mistralai/NemoChonk-Nano-95B-A7B-Preview) describes 72 sublayers in its checkpoint. The converter groups 32 GDP and 8 attention stages with 28 MoE and 4 dense feed-forward stages into 40 blocks plus the MTP block. Each MoE uses 10 of 512 experts and a 768-wide shared latent space. The converter keeps routed MXFP4 codes and scales, F32 routers, F16 embeddings, latent projections, recurrent alpha/beta and indexer Q/K. Dense and output projections use Q8_0. Avoiding runtime repacking keeps the mapped weights reclaimable. On a 62 GiB system the full model is close to available memory. Page faults and other resident applications can dominate first-token latency.
* [DeltaProduct](https://arxiv.org/abs/2502.10297) describes ordered Householder products. The native GDP kernel holds a 64 by 128 state per head and applies decay once, followed by three ordered updates and one query. A four-bank ring retains all possible commit points for one real token and up to three drafts. Rejection changes the cursor. Only accepted tokens enter the history. The compressed attention indexer omits query projections while all keys fit within the top 2048. The implementation uses RMS epsilon 1e-5 for the trunk, 1e-6 for the indexer and L2 normalization. These constants matter for quality.
* [Integer-Exact Microscaling](https://arxiv.org/abs/2611.00486) analyzes block scale overhead. The x86 kernel unpacks each group of 32 original MXFP4 weights with one wide table lookup and uses integer dot products with per-block scaling. A single queue distributes Q, K, V, gate and recurrent projections and shares the Q8 activation. The shared FFN applies its clamped squared ReLU inside each output tile.
* [EcoSpec](https://arxiv.org/abs/2607.12696) studies the cost of the union of experts during speculation. Here the router still chooses ten experts per token. For each projection the CPU worker groups the selected token and expert pairs by expert ID. All tokens in that group consume the same weight tile. The draft uses the first 32768 vocabulary rows and recent token IDs in the last 256 positions. A miss can waste verification work but cannot directly select a token. The target samples once per position and accepts a draft only on an ID match. Native diagnostics count logical matrix bytes, expert bytes and avoided duplicate expert reads during decode, including drafts. Those counts exclude KV, recurrent state, biases, activation traffic and page faults.
* `ASTERISM_NANO_LAZY=1` skips the default attempt to prefault the mapping when the full file fits in available memory. All expert pages are file-backed and reclaimable. A cold start is sensitive to SSD speed. On this system the 52.24 GiB mapping fits with little headroom.

## Verification

```sh
make test
./build/gdp
dd if=models/nc/consolidated-00001-of-00004.safetensors of=build/experts.bin iflag=skip_bytes,count_bytes skip=4373216042 count=33423360
taskset -c 0 build/mxfp4 build/reference/libggml-cpu.so.1 build/experts.bin
build/llama-cpu/bin/llama-bench -m models/nemochonk-nano-95b-a7b-preview-mxfp4-q8.gguf -ngl 0 --repack 0 -t 10 -p 128 -n 32 -r 3
```

The two legacy llama.cpp kernel tests assert equality before reporting timings. They are separate from the native worker checks. GDP uses synthetic inputs with replay and multiple sequences. MXFP4 uses ten checkpoint expert pairs and synthetic activations. The CSV files in `experiments/moe/` capture individual kernel results on a Core Ultra 7 265U. These timings exclude the rest of the model.

The short bilingual regression in `experiments/four/quality.tsv` is separate from the Qwen4 calibration prompts. Qwen4 compares next-token distributions against Q8G experts and F16 dense weights. Nano compares with the upstream F16 conversion preserving native routed MXFP4. Perplexity, KL divergence and top-token agreement measure local conversion drift. They do not establish task accuracy, long-context performance or frontier-level quality.

## Qwen4 and historical llama.cpp measurements on the Core Ultra 7 265U

Qwen4 used 10 threads, a 4096-token context, greedy decoding, thinking off, no state or hotlist persistence, and fresh processes for each of three prompts (Italian explanation, Python, arithmetic). The [15 runs](qwen4.csv) generated 80 tokens each. Each prompt produced identical text across all five variants. Median decode rate was 16.61 tokens/s with a full F16 head and no speculation, 19.93 with the two-stage head alone, 25.45 with one draft token, and 30.46 with automatic MTP (range 25.85–30.88). Median prompt throughput under automatic MTP was 65.0 tokens/s. Median time to first token after loading was 0.66 s. Median wall time for the complete process including loading and generating 80 tokens was 7.55 s.

The [exact head](q4-exact.json) and [two-stage head](q4-screen.json) selected the same top token at all 768 positions. On 767 next-token predictions the Q8G/F16 reference scored 3.9864 perplexity, the exact-head Q4L conversion 4.0553 and the two-stage build 4.0607 (+1.86% versus reference, KL 0.05134 nats, top-1 agreement 92.05%). This is a small regression sample, with a different tokenization and scoring window from Nano.

With a [4 GiB cache](ssd.csv), single-token greedy decoding and three different prompts, the adaptive policy read 35.19 GB in aggregate versus 50.70 GB unrestricted and 33.49 GB without lookahead. Mean throughput was 15.14, 14.90 and 14.65 tokens/s respectively. All three modes returned identical text per prompt. The strongest result here is the reduction in bytes read versus unrestricted prefetch. Timing differences are small.

```sh
python experiments/moe/check_server.py qwen4-35b-a3b
python experiments/moe/bench_qwen.py
python experiments/moe/bench_ssd.py
python experiments/moe/check_server.py nemochonk-nano-95b-a7b-preview
python experiments/moe/bench_nano.py --threads 10
python experiments/moe/bench_nano.py --threads 10 --draft 1
python experiments/moe/bench_nano.py --threads 10 --draft 2
```

The following Nano results are from the patched llama.cpp baseline. Nano occupies 56.09 GB. The [five 256-token chunks](nano-quality.txt) scored 635 next-token positions in the second halves. Perplexity was 3.0871 for F16 and 3.0847 for the mixed conversion. The difference (−0.0024 ± 0.0093) is consistent with noise. KL divergence was 0.001808 nats and top-1 agreement was 98.27%.

The [thread sweep](nano-threads.csv) used three repetitions, random 128-token prefill and 32 generated tokens, with repacking and speculation disabled. Ten threads had the highest decode throughput (7.92 tokens/s), twelve the highest prefill throughput (23.98 tokens/s). In the [chat runs](nano-mtp.csv) the same three prompts as Qwen4 followed one warmup, with temperature zero and low reasoning. These rates include reasoning tokens. The 96-token cap ended these turns during reasoning. Different MTP depths sometimes changed the generated reasoning, even at temperature zero.

| Nano worker | Median decode tokens/s at 96 tokens |
| --- | ---: |
| 10 threads, MTP off | 7.44 |
| 10 threads, 2 draft tokens | 6.55 |
| 10 threads, 1 draft token | 8.89 |
| 10 physical P/E cores, 1 draft token | 9.14 |

The historical worker used one draft token and physical P/E cores. To reproduce the pinned row on this CPU, use `taskset -c 0,2,4-11 python experiments/moe/bench_nano.py --draft 1 --tag=-pinned`. Adapt the CPU IDs on other machines. The longer pinned 128-token run measured 9.13–10.03 tokens/s. This hardware has a single memory pool and no discrete GPU in use. No real-time speed guarantee is implied for other prompts or machines.

### Matched reasoning settings and answer checks

With the same three prompts and a 96-token cap at low reasoning, [Qwen4](qwen4-low.csv) reached 26.39–29.01 tokens/s, median **27.78**. [Nano under llama.cpp](nano-mtp.csv) reached 8.24–9.14 tokens/s, median **9.14**. These are decode-only rates using the models' respective tokenizers. Qwen4 started a new native process per prompt. Nano reused the warm server with prefix caching. For Qwen4 use `python experiments/moe/bench_qwen.py --auto-only --effort low --tokens 96`.

The [loopback integration check](check_server.py) asks for seven short answers, including arithmetic, Python aliasing and inclusion-exclusion. It requires a stop signal and compares the complete answer after stripping whitespace and Markdown emphasis. At low effort both workers scored 7/7. Qwen4 high returned seven correct results but added an unsolicited explanation to one, so only 6/7 met the output constraint. With thinking off Qwen4 scored 3/7. Use low effort as a starting point for interactive reasoning. This sample is too small to rank model quality on broader tasks.

## Native CPU comparison

The native Nano build uses Asterism's GGUF reader, thread pool, tokenizer infrastructure, sampler, HTTP server and a dedicated C forward pass. No llama.cpp library is linked into the executable. The comparison below used the same Core Ultra 7 265U, ten physical P/E cores unless indicated, batch size one request, a 4096-token context, greedy sampling, low reasoning and the [same three prompts](prompts.py). Nano and Ollama read the same 56,091,547,712-byte GGUF. Ollama ran a warmup, then three raw prompts with its automatic BOS. Asterism ran each prompt in a new process. Prompt lengths matched at 34, 33 and 46 tokens. These are decode-only rates, including reasoning tokens, capped at 96 tokens per prompt. They exclude loading and prefill. The CLI counts the first output token in the rate. Each runtime supplies its own timer.

| Model and runtime | Water cycle | Python | Arithmetic | Median tokens/s |
| --- | ---: | ---: | ---: | ---: |
| [Qwen4, Asterism](qwen4-low.csv) | 29.01 | 27.78 | 26.39 | 27.78 |
| [Nano, Ollama 0.40.26](ollama.csv) | 8.64 | 8.54 | 8.18 | 8.54 |
| [Nano, Asterism, one draft](nano-k1.csv) | 11.50 | 12.10 | 12.23 | 12.10 |
| [Nano, Asterism, adaptive, 10 threads](nano-native.csv) | 12.87 | 12.14 | 12.92 | 12.87 |

The [12-thread profile](nano-t12.csv) ran at **13.65, 13.18 and 13.60 tokens/s**. The [14-thread profile](nano-t14.csv) ran at 12.56, 12.89 and 13.77. Both profiles produced the same 96-token outputs as the ten-thread worker. Nano defaults to 12 on this 2P+8E+2LP configuration, including both SMT siblings and excluding the LP cores. Set `-t 10` to reproduce the ten-core comparison. The [longer runs](nano-256.csv) with 12 threads and a 256-token cap measured 11.86, 13.50 and 13.93 tokens/s. The last response stopped at 252 tokens. The 15 tokens/s target for Nano is still open.

Running `tools/hwprobe` without a file measured sequential DRAM reads of 59.3, 68.0 and 72.2 GB/s at 10, 12 and 14 threads. These microbenchmarks suggest a bandwidth constraint. Extra threads also introduce synchronization costs. In the [12-thread counters](nano-diag-t12.json) attention and routed expert work each accounted for roughly a third of decode time. A separate experiment with smaller projection tiles regressed to a 13.07 median and was reverted.

The fixed-depth measurement predates moving the shared FFN activation into the projection tiles. The change to adaptive depth and this kernel improvement were evaluated together. Generated text matched byte for byte between these two builds on all three prompts. The adaptive greedy path extends a chain when the leading draft logit exceeds the runner-up by at least 1.8 on the first step and 2.8 on the second. It drops a further proposal with a margin below 0.8. These are experimental throughput heuristics. Positive-temperature sampling uses one proposal unless a fixed depth is requested. The [decode counters](nano-diag.json) report 3.27–3.61 GB of logical matrix reads per emitted token. Grouping common expert IDs avoided 82.13 GB of duplicate reads over the 288 tokens. The draft timer overlaps its component timers.

### Quality

The [48 local bilingual questions](extended.tsv) cover arithmetic, logic, code, reading, facts and formatting. The loopback server tests use low effort, temperature zero, 768 tokens including reasoning, a stop signal, and case-insensitive exact answers after removing outer whitespace and emphasis. [Scoring by question](extended-results.csv) shows 46/48 for native Qwen4, 48/48 for the patched llama.cpp baseline on Nano and 46/48 for native Nano with both one draft and the final adaptive 12-thread configuration. The two native Nano runs produced identical final answers and completion token counts on all 48 questions. Both native workers missed the race question. Qwen4 also miscounted five-letter words. Nano reached the length limit on longest common subsequence. The sample is small and hand-written. A model's score on this set cannot establish broad quality parity.

On [635 holdout positions](nano-native-quality.json) the native Nano perplexity was 3.09859 versus 3.08711 for the F16 reference with original MXFP4 experts (+0.37%). Top-1 agreement was 98.27%. The mean KL estimate was 0.001694 nats with the reference evaluator's log-probability cutoff at −16. The stored reference clips the tail, so this estimate excludes that tail. Batch, single-step and forced rewind logits were bit-identical on the first 12 tokens. In a separate 32-token replay at temperature 0 and seeded 0.7, adaptive decoding and each fixed depth (1, 2, 3) matched the no-speculation token IDs after reusing a partially prefetched prompt. The tokenizer test checks multilingual text, combining marks, emoji, number grouping and control IDs against mistral-common 1.13.1.

The [long prompt test](long.csv) asks for one key in 310 records after a fresh server load. Nano answered correctly with 2820 prompt tokens and 26 generated tokens in 125.96 seconds. Qwen4 answered correctly with 4268 prompt tokens and 18 generated tokens in 42.72 seconds. These are HTTP request times with the model already loaded. The differing tokenizer lengths are expected. This one retrieval check exercises sparse attention beyond the short-answer suite and cannot establish general long-context accuracy.

### Competitor coverage

* Ollama imported Nano and rejected the custom Qwen4 tensor `output_screen.weight` during import. A comparison with a different Qwen4 conversion remains open.
* Upstream vLLM 0.36.0+cpu, PyTorch 2.14.0+cpu, 10 threads, eager execution, one sequence, 4096 tokens and 1 GiB CPU KV budget. On the official Nano checkpoint the configuration step reported `Mistral DSA requires MLA + MoE`. The [Mistral reference fork](https://github.com/mistral/Mistral5-NemoChonk-Preview) targets accelerator kernels and was not benchmarked here. The official Qwen4 FP8 checkpoint reached the pinned host embedding allocation, which required an accelerator. With Engram CPU offload disabled the process stopped at 29/33 shards under a 51 GiB memory cap with swap disabled for that process. The cap reserved resources for other applications. Neither attempt produced a speed result.

### Reproduce the native checks

Run one large process at a time. The vLLM probes require a CPU vLLM environment, and the Ollama script expects an unpacked Linux runtime with CPU libraries beside it. The script uses a temporary model store with a symlink to the pinned Nano GGUF and never pulls weights.

```sh
./build/test_nano models/nemochonk-nano-95b-a7b-preview-mxfp4-q8.gguf --decode
python experiments/moe/nano_eval.py --check-state
for threads in 10 12 14; do
  python experiments/moe/bench_qwen.py --model nemochonk-nano-95b-a7b-preview --auto-only --threads "$threads" --effort low --tokens 96
done
python experiments/moe/bench_qwen.py --model nemochonk-nano-95b-a7b-preview --auto-only --effort low --tokens 256
python experiments/moe/bench_qwen.py --model nemochonk-nano-95b-a7b-preview --spec-k 1 --effort low --tokens 96
taskset -c 0,2,4-11 python experiments/moe/bench_ollama.py
python experiments/moe/check_server.py nemochonk-nano-95b-a7b-preview --suite experiments/moe/extended.tsv --results models/moe-eval/nano.json
python experiments/moe/check_server.py qwen4-35b-a3b --suite experiments/moe/extended.tsv --results models/moe-eval/q4.json
python experiments/moe/scores.py models/moe-eval/q4.json models/moe-eval/nano.json
python experiments/moe/check_server.py nemochonk-nano-95b-a7b-preview --long
python experiments/moe/check_server.py qwen4-35b-a3b --long
export VLLM_CPU_OMP_THREADS_BIND=0,2,4-11 OMP_NUM_THREADS=10
systemd-run --user --scope -p MemoryMax=51G -p MemorySwapMax=0 python experiments/moe/probe_vllm.py nc
systemd-run --user --scope -p MemoryMax=51G -p MemorySwapMax=0 python experiments/moe/probe_vllm.py q4
systemd-run --user --scope -p MemoryMax=51G -p MemorySwapMax=0 python experiments/moe/probe_vllm.py q4 --no-uva
```
