# Native CPU inference with Qwen4 and NemoChonk Nano

On Linux x86-64, open **Settings → Model → Inference**, select `asterism-inferenz` and a model, then choose **Activate** or **Download only**. Asterism lists models that fit the available memory and disk and have an installed worker. The first activation fetches the converted GGUF and its license from a pinned Hugging Face revision. No conversion tools or Hugging Face account are needed.

Keep `asterism`, `asterism-qwen4` and `asterism-nano` together. The server launches the selected native worker on loopback. Nano uses PCRE2 for tokenization. Both workers support text inference on CPU.

| Catalog ID | GGUF size | Distribution and license |
| --- | ---: | --- |
| `qwen4-35b-a3b` | 42.34 GB | [Qwen4 Q4L/Q8G](https://huggingface.co/gioeleslfierro/qwen4-35b-a3b-asterism) · [Apache 2.0](https://huggingface.co/gioeleslfierro/qwen4-35b-a3b-asterism/blob/main/LICENSE) |
| `nemochonk-nano-95b-a7b-preview` | 56.09 GB | [NemoChonk MXFP4/Q8](https://huggingface.co/gioeleslfierro/nemochonk-nano-95b-a7b-preview-asterism) · [Mistral 5 Ecosystem Open-Weight License](https://huggingface.co/gioeleslfierro/nemochonk-nano-95b-a7b-preview-asterism/blob/main/LICENSE.md) · 2026 - Mistral |

Asterism resumes partial downloads and verifies the SHA-256 of each new GGUF against the [catalog](../models.json). Existing files are checked by size. To verify a transferred GGUF, compare its SHA-256 with the model repository’s `SHA256SUMS`.

## Reuse local weights

Copy each pair into the destination’s `models/` directory, beside the launcher for an installed copy or beside the executable for a source build. Keep the filenames unchanged.

| Weights | License |
| --- | --- |
| `qwen4-35b-a3b-q4q8.asterism.gguf` | `qwen4-35b-a3b-q4q8.asterism.LICENSE` |
| `nemochonk-nano-95b-a7b-preview-mxfp4-q8.gguf` | `nemochonk-nano-95b-a7b-preview-mxfp4-q8.LICENSE.md` |

Both pairs occupy 98.43 GB. The files are portable. Running them on ARM64 or CUDA requires compatible workers. The packaged Qwen4 and Nano workers target Linux x86-64 CPUs.

## Command line

```sh
./asterism models
./asterism download -m qwen4-35b-a3b
./asterism download -m nemochonk-nano-95b-a7b-preview
./asterism bench -m qwen4-35b-a3b --effort off -n 64 -p 'Explain the water cycle.'
./asterism run -m nemochonk-nano-95b-a7b-preview --effort low -n 512 -p 'Spiega il ciclo dell’acqua.'
./asterism serve -m nemochonk-nano-95b-a7b-preview
```

Use `--effort` on the command line or `reasoning_effort` in the HTTP API. Both models default to `high`. Qwen4 accepts `off`, `low`, `high` and `xhigh`. Nano accepts `low`, `high` and `max`.

See [conversion, benchmarks and quality checks](../experiments/moe/README.md) for reproduction steps.
