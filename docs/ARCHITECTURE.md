# Architecture

[README](../README.md)

Asterism keeps the web server and agent alive across engine changes. One managed child serves inference on loopback. A switch waits for installation and checks for active turns before replacing that child. A failed launch triggers a recovery attempt using the previous selection. The assistant uses an OpenAI client with the selected model ID for vLLM and Ollama. The rest of this page describes the built-in `asterism-inferenz` engine for Qwen3.8-Flash-Next. The model's shapes are constants in the code (`src/model.h`), checked against the model file at load. This lets the kernels, the memory layout and the scheduling be written for exactly this model, with nothing generic in between.

## Source map

| File | Role |
|---|---|
| `main.c` | engine selection and commands including `models`, `backend`, `serve`, `run`, `bench`, `download`, `convert`, `info`, `dump` |
| `runtime.c` | supervise child processes, check readiness and coordinate live swaps |
| `explore.c` | replay raw or chat prompts plus chosen tokens, report probabilities, entropy, context usage and built-in expert routing, and generate previews |
| `backend.c`, `backend.sh`, `ollama.ps1` | install and launch vLLM or Ollama under the current account |
| `hardware.c` | check memory and storage budgets, benchmark local resources and estimate generation speed |
| `catalog.c`, `fetch.c` | validate the embedded catalog and resume file downloads from Hugging Face |
| `convert.c`, `safetensors.c` | official weights → the ⁂ asterism model file |
| `quant.c`, `quant_vnni.c` | weight formats and the kernels that multiply them ([QUANTIZATION.md](QUANTIZATION.md)) |
| `model_fwd.c` | the forward pass: every block of the model |
| `vision.c` | pictures: decoding, resizing and the vision encoder ([below](#pictures)) |
| `expert_cache.c` | the experts in RAM and their reads from the SSD ([STREAMING.md](STREAMING.md)) |
| `engine.c` | loading, memory budget, sequence state, generation and speculative decoding ([SPECULATIVE.md](SPECULATIVE.md)) |
| `gpu.c`, `cuda_head.cu` | the optional CUDA module |
| `threadpool.c` | the thread pool |
| `diag.c` | counters and traces ([DIAGNOSTICS.md](DIAGNOSTICS.md)) |
| `tokenizer.c`, `chat.c` | text to tokens; the chat template and the parser of the model's output |
| `server.c`, `http.c` | the HTTP APIs and the web UI ([API.md](API.md)) |
| `gguf.c`, `json.c`, `sampler.c`, `util.c` | infrastructure |
| `agent/` | the assistant ([AGENT.md](AGENT.md)); `agent/tools/` holds its tools |
| `../web/ui/` | the web UI, written in C and compiled to WebAssembly |

## Memory tiers

The model is larger than the RAM, so each kind of data lives where its use pays for it.

| Tier | Data | Why there |
|---|---|---|
| RAM | dense weights | every token reads all of them |
| RAM | expert cache | the experts in use; as many as the memory budget allows |
| RAM | recurrent state (113 MB) and its copies | read and written at every token |
| RAM | attention caches | they grow with the context; memory is used only as it grows |
| SSD | the other experts | a token uses 10 of 512 per layer; one read brings a whole expert |
| SSD | n-gram table (48 GiB) | a token reads 16 small rows; the system keeps the frequent ones in memory |
| SSD | embeddings and exact LM-head rows | a few rows per token |

## One decode step

1. **Embedding.** The token's row is copied into the 4 residual streams.
2. **For each of the 48 layers:**
   1. *Layer 1 only:* the n-gram embedding, 16 hashed rows gated by the residual.
   2. *Hyper-connection in:* the 4 streams are mixed into the block's input.
   3. *Mixer block*, one of two kinds:
      - **Gated DeltaNet** (36 layers): a fixed-size memory updated at every token;
      - **QSA attention** (12 layers): attention over the 512 most relevant blocks of 4 tokens.
   4. *Hyper-connection out:* the block's output is added to each stream with its own weight.
   5. *MoE block:* the router picks 10 of 512 experts. Experts already in RAM run first, the others as they arrive from the SSD. The shared expert is always used.
3. **Head.** The 4 streams are folded into one, the LM head gives the scores and a token is sampled.
4. **Draft.** The MTP layer proposes one or more tokens for the main model to check together.

## One prefill chunk

A prompt is read in chunks of up to 512 tokens, with the same layers. Two things change:

- **Tokens are grouped by expert.** Each expert is read once per chunk and applied to all its tokens, so the SSD is asked once.
- **Weights are multiplied by many tokens at once**, with a kernel made for that ([QUANTIZATION.md](QUANTIZATION.md#prompts-use-a-different-kernel)).

## Sequence state

The attention caches hold one entry per position, so going back means dropping entries. The DeltaNet memory is a summary of everything read so far and cannot go back. Reading a prompt again is slow, so the engine keeps copies of the state at the points where a conversation is likely to continue:

- **checkpoints:** before the last prompt token of each request and at the start of its last message, for a conversation resent with a different ending;
- **prefix snapshots:** at the end of a long system block, for later requests with the same instructions and tools ([API.md](API.md#prefix-reuse));
- **states on disk:** so a restart or a second conversation does not read a prompt again ([API.md](API.md#states-on-disk));
- **reading ahead:** while idle after a reply, the engine reads that reply as the client will send it back ([API.md](API.md#reading-ahead-while-idle));
- **speculative snapshots:** each verified position keeps its own DeltaNet buffer. A rejection swaps the recurrent buffers back to the last accepted position.

## Pictures

A picture becomes one token per 32 × 32 pixels, at most 640. A larger picture is scaled down to 1024 × 640, keeping its shape.

- **Each token carries a hash of the picture.** A prompt with the same picture then matches the saved states, and the picture is not read again.
- **The encoder runs only when a picture's tokens are first read**, because it is the slow part.
- **The encoder's weights stay at 16 bits**: smaller formats change what it sees.

## Threading

- **Work is handed out in small chunks.** The CPU has fast and slow cores; each takes a new chunk when it is done, so fast cores do more and none is waited for.
- **One dispatch per input.** Matrices that read the same input run together, and the same dispatch prepares that input. Starting the threads once costs less than starting them for each matrix.
- **One worker per physical core, pinned.** The second thread of a core adds nothing to this work. The low-power cores are left to the server and to disk I/O.
- **Idle workers wait without spinning**, so on a laptop the turbo budget goes to the cores doing work.
