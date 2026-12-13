# Diagnostics

[README](../README.md)

The diagnostics are always on: they cost little, and a slow answer can be explained without running it again. They are shown by:

- the web **Monitor** page;
- `GET /v1/diag` (JSON) and `GET /metrics` (Prometheus);
- a trace for [Perfetto](https://ui.perfetto.dev);
- `asterism bench`.

## What is measured

### Per stage and phase

Each stage of the model counts its time, the bytes read from RAM, the bytes read from the SSD and the operations done. The counters are separate for each **phase**: reading the prompt, generating, checking drafts and drafting. Generating is limited by memory and reading a prompt by computation, so mixing them would hide both.

| Field | Meaning |
|---|---|
| `ms_per_token` | time per token of that phase |
| `gbs` | bytes read from RAM per second |
| `roofline` | `gbs` as a share of the fastest the RAM can go, measured at start |
| `gflops` | operations per second |
| `ssd_gb` | expert bytes that came from the SSD |

The `roofline` tells what limits a stage. Near 100%, memory is the limit and only reading fewer bytes helps. Well below, the computation is the limit.

### Per layer

The time each layer spends in attention, in the experts, waiting for the SSD and in the rest. It also shows how many of a layer's experts the next token uses again: the upper limit of what a cache can do.

### Expert cache and SSD

| Metric | Description |
|---|---|
| hit rate | experts found in RAM, since start and recently, per layer |
| resident / slots | experts in RAM and the room there is |
| reads, bytes read | reads from the SSD |
| read latency | average and distribution |
| stall | seconds the computation waited for the SSD |
| prefetch | reads made in advance: issued, used, late, wasted |
| evictions | experts thrown out |

### Router lookahead

- **Precision:** the share of experts read in advance that were then used.
- **Recall:** the share of experts used that had been read in advance.

### LM head, drafts, threads and memory

- The error of the rough scores of the two-stage head and the number of tokens scored exactly.
- Tokens drafted and accepted.
- Busy time per thread, the memory in use and the size of each part of the engine.

### CPU and CUDA

`decode_backend` says `calibrating`, `cpu` or `hybrid`: with a GPU the engine times both ways and keeps the faster.

| Field | Meaning |
|---|---|
| `cuda_attention_calls` | attention projections done on the GPU |
| `cuda_expert_routes`, `cpu_expert_routes` | experts run on each side, counted per token |
| `cuda_shared_routes` | uses of the shared expert on the GPU |
| `cuda_resident_experts` | experts now in VRAM |

## Perfetto trace

```sh
curl -X POST 'http://127.0.0.1:8080/v1/diag/trace?tokens=16'
# ... generate ...
curl -o trace.json http://127.0.0.1:8080/v1/diag/trace
```

Open it in <https://ui.perfetto.dev>. It shows every stage of every layer for the next 16 tokens, so a wait for a missing expert stands out as a gap.

## Routing trace

`--route-trace FILE` writes the experts chosen for every token and layer.
