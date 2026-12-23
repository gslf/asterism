# Diagnostics

[README](../README.md)

## External engines

Monitor samples the active engine once a second while open. Its JSON snapshot is available at `/v1/diag`. The same counters are exposed under the `asterism_` prefix at `/metrics`.

- vLLM supplies running and waiting requests, KV cache usage, prefix cache hits and token totals via its Prometheus endpoint. Mean time to first token and decode speed use cumulative histogram counts and sums since engine start. Decode speed is the reciprocal of mean inter-token latency. It excludes prompt processing.
- The vLLM throughput chart calculates the change in generated tokens over the actual time between samples. The dashboard also collects samples during chat while you are on a different page. Asterism counts requests immediately, including the time before vLLM starts reporting scheduler activity.
- The current call reports elapsed time, input and output tokens, first streamed content and decode speed. Asterism chat requests continuous usage from vLLM. API clients can request it through `"stream_options":{"include_usage":true,"continuous_usage_stats":true}` with `"stream":true`. When the provider omits token usage, the display labels received stream events separately. The current call follows the most recently active stream if several overlap. The chart and scheduler describe the whole selected model.
- Queue, prefill, decode and end-to-end latencies use separate histogram averages. The CPU and RAM display measures all processes on the Asterism host and can differ from resource usage on a remote inference server.
- Ollama supplies model residency via `/api/ps`. Memory, VRAM and context capacity appear when reported for the selected model. Sampling never loads an evicted model.
- The Asterism chat section counts active and successful agent calls since activation. The last call's throughput divides reported output tokens by total wall time including prompt processing. It excludes direct API calls and Explorer requests. If the engine omits usage, the chart leaves token counts and throughput out.

Run `make test-web` with Chromium and ChromeDriver on PATH to exercise the WebAssembly UI with a local streaming fixture, including the second chat turn and the API dashboard.

## Host GPUs

Monitor groups sensors by physical device on the Asterism host. Values cover all processes, including when a model runs on the CPU or on a remote server. Ollama's per-model VRAM figure remains in the model section. Each graph retains up to 90 samples. Missing measurements leave a gap and disappear from the cards. A measured zero stays visible.

- On Windows and Linux, NVIDIA sensors use the driver's [NVML device queries](https://docs.nvidia.com/deploy/nvml-api/latest/api/group__nvmlDeviceQueries.html). No CUDA toolkit is required for monitoring.
- Linux also reads DRM and device-specific hwmon files, including [AMDGPU hardware monitoring](https://docs.kernel.org/gpu/amdgpu/thermal.html). Intel GT0 can report clock frequency and the fraction of time outside RC6 deep sleep. **GPU awake** includes idle time and is distinct from **GPU utilization**.
- VRAM shows used and total device memory. GPU power is measured in watts. The optional energy figure in Wh is cumulative since the device counter reset and can include activity before Asterism started.

`GET /v1/diag` includes `host_gpus` when sensors are available. Each entry has an `id`, a `name` and the available fields among `utilization_fraction`, `vram_used_bytes`, `vram_total_bytes`, `temperature_celsius`, `power_watts`, `power_limit_watts`, `energy_joules`, `clock_mhz` and `awake_fraction`. Prometheus uses the same keys with the `asterism_gpu_` prefix and a device label, for example `asterism_gpu_power_watts{device="nvidia-0"}`.

## Built-in engine

The built-in engine records diagnostics continuously. They are available through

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

`decode_backend` reports `hybrid` when CUDA passes the hardware and numerical checks, or `cpu` for fallback. Setting `ASTERISM_CUDA=benchmark` enables timing comparisons and reports `calibrating` during measurement.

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
