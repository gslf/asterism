# HTTP API

[README](../README.md)

`asterism serve` listens on `http://127.0.0.1:8080` by default (`--host`, `--port`). It serves:
- the web UI at `/`;
- an OpenAI-compatible API under `/v1`, and an Anthropic-style `/v1/messages`;
- diagnostics;
- the assistant's API under `/api` ([AGENT.md](AGENT.md)).

Use `Authorization: Bearer KEY` or `x-api-key: KEY` on generation endpoints when authentication is enabled. The model list remains public.

## API dashboard

Open **API** on the local machine to see the current base URL, model readiness, active requests, errors and recent requests. A blank port shares the web port. Enter a different port and press **Apply** to move `GET /v1/models`, `POST /v1/chat/completions` and `POST /v1/completions` to an API-only listener on `127.0.0.1`. Existing requests finish on their original connection. The web interface, diagnostics and other endpoints stay on the original port. Disabling the OpenAI API disables these three routes. It leaves the assistant and the separate Anthropic endpoint available.

In **API keys**, enter an optional name for a client and select **Generate key**. Copy the secret before closing the dialog. Asterism stores the name, the last 12 characters as the ID and a SHA-256 digest. **Revoke** invalidates one key for new requests. Keys persist across restarts and port changes.

Completions accept anonymous requests until you generate the first key or start with `--api-key KEY`. Revoking the last generated key keeps authentication enabled. Generate a replacement to restore client access. A command-line key works alongside generated keys and can be changed by restarting with a different value. These keys are separate from the remote access key for the assistant.

The in-memory log holds the latest 100 completed requests. It records method, route, port, time, duration, HTTP status, streaming mode and token counts when supplied by the engine. A client disconnect may be recorded as 499. Missing counts appear as a dash. Prompts, responses, query strings, headers and keys are excluded. Clearing the log or switching logging off discards the entries. Aggregate request and error counters reset at server restart.

Local `GET /api/openai` returns the status, log and `keys` (name and ID only). The `keyed` flag indicates whether authentication is required. Send JSON to `POST /api/openai` for the following operations.

| Body | Action |
| --- | --- |
| `{"enabled":true,"logging":true,"port":9000}` | Move the three OpenAI routes to loopback port 9000. |
| `{"enabled":true,"logging":false,"port":0}` | Share the web port and stop retaining request history. |
| `{"clear":true}` | Clear history and keep current settings. |
| `{"create_key":"Laptop"}` | Generate a key. Only this response includes `secret`. Use an empty name for an unnamed key. |
| `{"revoke_key":"0123456789ab"}` | Revoke the generated key with this ID. |

Settings are saved in `openai.json` in the agent data folder. If binding fails during a change, the current listener stays active. If the saved dedicated port is unavailable during startup, the dashboard reports the failure and the three routes remain offline until you apply a valid configuration.

## Desktop updates

Local `GET /api/state` responses include `updates` with `launcher`, `managed`, `latest` and `available`. Optional `previous` and `failed` identify the rollback version and the last failed startup. These actions accept only local requests with `Content-Type: application/json`.

| POST path | JSON body | Result |
| --- | --- | --- |
| `/api/updates/check` | @tick${}` | Fetch the latest stable version and return `updates`. |
| `/api/updates/apply` | @tick${"version":"X.Y.Z"}` | Stage exactly the newer version returned by the check, then restart. |
| `/api/updates/rollback` | @tick${"version":"X.Y.Z"}` | Restart with the saved previous version. |
| `/api/updates/stop` | @tick${}` | Shut down the desktop server. |

Restart and stop return the old `pid` before shutdown. On restart, poll `GET /health` for `app` equal to `asterism` and a different `pid`, then verify `version`. A failed update, stale selection or busy server returns HTTP 409 before shutdown. Applying and restoring versions require the installed launcher.

## Engine selection

`GET /api/state` returns the active `inference_engine`, `model_id`, the hardware-filtered `catalog` grouped by engine and the saved pair under `settings`. From the server computer, send the following JSON to `POST /api/settings` to activate a pair immediately and save it on success or `POST /api/download` to fetch its files in the background.

```json
{"inference_engine":"ollama","model_id":"qwen2.5-3b-instruct"}
```

These local-only operations return HTTP 200 with `{"ok":true}` when accepted. Send the pair separately from other settings. Unknown pairs return 400, incompatible pairs or competing jobs return 409. During engine replacement, inference routes can return 503. Poll `GET /api/state` or listen for `changed` events with `what=settings`. The legacy `downloading` flag covers all management jobs. Check `download_status` for the stage or error, then check the active pair. A download leaves it unchanged.

Each catalog entry includes `bytes` for the original files, `disk` for total model storage, `install` for additional setup space, and estimated `ram` and `vram`, all in bytes. Send `POST /api/benchmark` with `{}` from the server computer to update estimates. State then includes `benchmark.cpu` and `benchmark.gpu` in GFLOP/s plus `benchmark.ram`, `benchmark.vram` and `benchmark.disk` in GB/s. Each eligible model gets a `tok_s` estimate. Zero means unmeasured or unavailable. See [runtime setup and estimation assumptions](../README.md#choose-an-engine-and-model).

With vLLM or Ollama, `GET /v1/models` lists the selected ID and Asterism forwards `POST /v1/chat/completions` and `POST /v1/completions` with that ID, including streaming requests. Available parameters depend on the upstream runtime. Monitor snapshots and Prometheus metrics are available for both. The remaining generation endpoints, per-layer traces and tokenization require the built-in engine.

### Readiness

`GET /api/readiness` returns the monitored `engine` and `model`, an `activating` flag and independent `engine_state` and `model_state` values. States include `unloaded`, `installing`, `loading`, `initializing`, `ready` and `failed`. During a switch the monitored pair may differ from the route still handling requests. `GET /api/state` includes the latest snapshot under `readiness`.

The built-in worker reports `weights_percent` only while reading the resident weights. This excludes streamed experts and later initialization. After startup, readiness checks the inference endpoint directly. For Ollama it queries the loaded model list at `/api/ps`. For OpenAI-compatible servers it checks the requested ID in the upstream model list.

### Download progress

`GET /api/downloads` returns the same array as `downloads` in `GET /api/state`. Poll it while transferring to avoid reloading the full catalog. Each record contains `kind` (`model` or `runtime`), `engine`, `name` and, when available, `percent` from 0 to 100. A missing percentage indicates indeterminate progress. Model records also include `model`, `received` and `total` in bytes. Resumed downloads include previously written bytes. Percentages apply to each file or package. An empty array can also occur during verification, installation and startup. Use `download_status` for the overall operation.

## Sampling and Explorer

Send a separate `POST /api/settings` with any subset of the sampling defaults. Temperature accepts 0–2, Min P 0–1, Top P greater than 0 through 1, and Top K integers 0–1024. The web assistant uses these settings across models. Explicit request fields take precedence where supported.

```json
{"temperature":0.5,"min_p":0,"top_p":0.95,"top_k":20}
```

From the server computer, send `POST /api/explore` with the active pair and a prompt of 1–8192 UTF-8 bytes.

```json
{"engine":"vllm","model":"qwen2.5-1.5b-instruct","prompt":"The capital of Italy is","tokens":[],"preview":false,"temperature":1,"min_p":0.001,"offset":0}
```

Omit `reasoning` for raw completion on any engine. On the built-in engine, set it to `true` for a single user message with medium reasoning effort or `false` for the same chat template with reasoning disabled. Keep the same mode for every step, page and preview in a branch. Non-boolean values return HTTP 400. The current external engine integrations return HTTP 409 if the field is present.

Optional `temperature` and `min_p` override the saved values for this request. Resend the same prefix and choices to change the distribution without advancing or saving settings. For positive temperature T, the inclusion test is `exp((score - best_score) / T) >= min_p`. At zero temperature only the greedy candidate remains.

The built-in engine and managed vLLM return `total` matches, a zero-based `offset` rounded down to the containing page and `page_size` (64). The last page can be shorter. Send the returned `seed` on subsequent requests for the same position to keep the draw stable while paging. The sampled candidate has `pick: true`. If it falls outside the page, the response includes it separately in `draw`. The zero-based `draw_rank` identifies its position. The server caches the last sorted distribution, so adjusting controls and paging can reuse the scores. External vLLM servers need full log probability support with `--max-logprobs -1`.

Each member of `candidates` includes `id`, `text`, `prob` (model probability), `logprob` (its natural logarithm), `pick` and `stop`. Explorer computes continuation perplexity from the `logprob` values of the chosen tokens, including choices from `draw` or `end_reasoning`. The `adjusted` probability accounts for temperature and Min P across all matches. The built-in engine and vLLM also supply `filtered` for the final sampling probability and `draw_count` for the number of choices after all filters. A page may sum to less than one. Ollama can return up to 20 top alternatives. If `partial` is true, treat `total` as a lower bound and expect `adjusted` to be absent.

Stop on `done` or when accepting a stop token. Append a candidate ID to `tokens` and resend the same prefix to continue. Ollama uses text pieces instead of IDs. The client owns the branch and can truncate or replace choices up to 256 steps. Set `preview` to true to return a greedy continuation of up to six tokens in the `preview` string. Requests do not create chat turns.

### Inspection fields

Non-preview responses include the following fields when supported by the engine. Missing metrics indicate unavailable data.

| Field | Meaning |
|---|---|
| `context`, `context_limit`, `cached_tokens` | Input length including previous choices, context capacity and prefix tokens reused when the distribution was computed |
| `entropy_bits`, `sample_entropy_bits` | Shannon entropy in bits over the full model distribution and the final sampling distribution, respectively |
| `top_gap`, `top5_mass` | Difference between the two highest model probabilities and sum of the five highest, both as fractions |
| `phase`, `prompt_tokens` | Built-in mode (`raw`, `reasoning` or `answer`) and initial prompt length including any template tokens |
| `reasoning_tokens`, `answer_tokens` | Generated tokens in each chat phase, excluding the closing marker |
| `end_reasoning` | While reasoning, append `end_reasoning.id` to `tokens` to close the block even when the marker falls outside the sampling filters |
| `routing`, `experts_per_layer` | Built-in router data for the final input token and number of available experts per layer. Each layer reports selected expert `ids`, their combined probability `mass` and corresponding `weights` normalized within the selected group |

## `POST /v1/chat/completions`

The request is standard OpenAI chat. Supported fields:

| Field | Notes |
|---|---|
| `messages` | `system`, `developer`, `user`, `assistant` (with `reasoning_content` / `tool_calls`), `tool`. `user` and `tool` content can hold pictures ([below](#pictures)) |
| `tools` | OpenAI function tools, rendered into the model's tool prompt |
| `reasoning_effort` | Defaults to `high`. Flash Next accepts `none`, `low`, `medium` and `high`. [Qwen4 and NemoChonk](MOE.md#command-line) use model-specific levels. Also accepts `reasoning.effort`. Set the default with `asterism serve --effort E`. |
| `temperature`, `top_p`, `top_k`, `min_p` | defaults 1.0 / 0.95 / 20 / off, from the model's `generation_config.json` |
| `presence_penalty`, `frequency_penalty`, `repeat_penalty`, `seed` | |
| `max_tokens` / `max_completion_tokens` | default 32768 (thinking at high effort can be long) |
| `stop` | string or array |
| `stream`, `stream_options.include_usage` | Server-Sent Events |
| `speculative` | ⁂ asterism extension: `false` disables MTP speculative decoding for this request |

Each worker parses its own chat template into OpenAI fields. Flash Next uses the following tags.
- the `<think>…</think>` block becomes `reasoning_content`, streamed as `delta.reasoning_content`;
- the rest becomes `content`;
- `<tool_call><function=NAME><parameter=K>V</parameter>…</function></tool_call>` blocks become `tool_calls`. Each parameter is converted to the JSON type its schema declares.

The prompt is built by a C version of the model's chat template, so the engine needs no other runtime. Earlier assistant turns keep their reasoning.

Every response, streamed or not, ends with a `timings` object (an ⁂ asterism extension):

```json
"timings": {"prompt_n": 1203, "prompt_cached": 1180, "prompt_per_second": 41.2,
            "predicted_n": 256, "predicted_per_second": 6.9, "ttft_ms": 830,
            "drafted": 180, "accepted": 131}
```

### Prefix reuse

Reading a prompt is the slow part of a request, and chat clients resend the whole conversation every time. The engine keeps the state of the previous request, so when the new one extends it only the new tokens are read. `timings.prompt_cached` shows how many prompt tokens were reused.

The model's memory cannot go back token by token, so the engine keeps copies of it at the points where conversations usually change:
- **before the last prompt token** of every request;
- **at the start of the last message**, for a client that rewrites a status message at the end every round;
- **at the end of the system block**, when it is 512 tokens or more. Agent harnesses send the same instructions and tools every time with a different rest. `--prefix-cache N` keeps the last N such openings (default 2, 0 off; up to 12288 tokens each, about 35 KB per token plus 113 MB).

A request that differs anywhere else is read from the start.

`developer` messages are system instructions.

### States on disk

What is kept in RAM is lost at a restart or when another conversation takes the engine. So states are also saved as files (`--state-dir`, default `~/.cache/asterism/state`; `off` disables):
- every opening saved by the prefix cache;
- the conversation in progress, at the start of its last message, when a request for another conversation arrives and when the server stops.

A request that cannot continue from RAM takes the longest saved state that is a prefix of its prompt. A harness that sends a growing conversation with a short changing message at the end resumes exactly where it stopped, after a restart too. A state takes 113 MB plus about 35 KB per token. `--state-space GB` (default 16) bounds the total; the least recently used files are deleted. A state is used only with the model file that made it.

### Reading ahead while idle

After a reply the engine knows most of the next prompt: the same conversation, with the reply as an assistant message. While the client runs its tools or the user reads, the engine reads that message, so the next request starts further on. When the state already holds the reply as the client will send it back, only the few tokens after it are read. The engine learns from earlier requests whether the client resends its last message or replaces it (a status message), and whether it sends the reasoning back; it does nothing until it has seen one. A wrong guess costs the idle time and a second read of the last message. `--no-read-ahead` turns it off; `/v1/diag` reports `read_ahead` (runs, how many were used, tokens).

### Pictures

With the vision file beside Flash Next (`asterism convert --vision`, see the [conversion guide](QUANTIZATION.md#get-the-model-and-convert-it)), a message's content can be a list of parts with pictures among them:

```json
{"role": "user", "content": [{"type": "text", "text": "What is this?"},
                             {"type": "image_url", "image_url": {"url": "data:image/png;base64,iVBORw0..."}}]}
```

- PNG and JPEG only, and only as `data:` URLs: the engine fetches nothing.
- A picture is scaled to at most 1024×640 pixels (keeping its shape) and costs one token per 32×32 pixels, up to 640.
- Reading one takes about 10 seconds. The same picture in a later request is not read again.
- Without the vision file, a request with a picture fails with a 400.

## `POST /v1/messages`

The Anthropic Messages format, translated to a chat request: `system`, `messages` with `text`, `image` (base64), `tool_use` and `tool_result` blocks, `tools`, `max_tokens`, `stop_sequences`, `temperature`, `top_p`, `top_k`, `stream`. `thinking: {"type": "disabled"}` is effort `none`; a `budget_tokens` below 4096 picks `low`, below 16384 `medium`, else `high`. Replies have `thinking`, `text` and `tool_use` blocks, streamed as Anthropic events.

## `POST /v1/read_ahead`

The message being typed, as the chat request that will send it. The engine reads the conversation now, without the last few tokens of the message, so the reply starts at once; nothing is generated. A busy engine answers 409. `"save": true` also keeps the state on disk. The assistant calls it while the user types.

## Tools

The engine parses tool calls but never runs them: executing code, reading files or calling services is the job of the harness that uses the API. A harness sends its tools in `tools`, receives `tool_calls`, runs them, and sends the results back as `tool` messages.

A call to a function or with a parameter that was not declared can only fail. When the name the model wrote is a near miss of exactly one declared name (another case or separator, or one or two wrong characters), the declared name is returned instead. Anything further away is passed through as written.

## `POST /v1/completions`

Raw text completion: `prompt` is tokenized as-is, with special tokens recognized. No chat template is applied.

## `GET /v1/models`

Returns the active model ID and `"vision": true` when the built-in engine has loaded its vision encoder.

## Diagnostics

Use `diagnostics` in `GET /api/state` to decide whether to poll. The older `engine` flag identifies the built-in engine only. External snapshots contain `engine`, `model`, Asterism chat counters and the available runtime metrics. For vLLM and Ollama, `telemetry_available: 0` means the runtime metrics could not be read. Omitted values are unknown. See [measurements by engine](DIAGNOSTICS.md#external-engines).

| Endpoint | Content |
|---|---|
| `GET /v1/diag` | full JSON snapshot (see [DIAGNOSTICS.md](DIAGNOSTICS.md)) |
| `GET /metrics` | Prometheus text format |
| `POST /v1/diag/trace?tokens=N` | arm the Perfetto recorder for the next N tokens |
| `GET /v1/diag/trace` | download the last trace (`ui.perfetto.dev`) |
| `POST /tokenize` | `{"content": "..."}` → token ids |
| `GET /health` | liveness |

## Clients

Use the base URL shown on the **API** page. The default is `http://127.0.0.1:8080/v1`. Supply a valid bearer key if the dashboard shows that completions require one.

```sh
curl http://127.0.0.1:8080/v1/chat/completions -H 'Content-Type: application/json' \
  -d '{"messages":[{"role":"user","content":"Ciao!"}],"stream":true}'
```
