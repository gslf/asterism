// Public runtime API of the ⁂ asterism engine (one model: Qwen3.8-Flash-Next).
#ifndef ASTERISM_ENGINE_H
#define ASTERISM_ENGINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "json.h"
#include "sampler.h"
#include "tokenizer.h"

typedef struct {
    const char *model_path;     // converted .gguf
    int threads;                // compute threads (0 = auto: P + E cores)
    int ctx;                    // max context tokens
    uint64_t cache_bytes;       // expert cache budget (0 = auto)
    double ram_reserve_gb;      // RAM left to the OS when sizing the cache automatically (0 = max(10 GB, 30%))
    int sqpoll_cpu;             // io_uring SQPOLL cpu: -2 auto (LP-E core), -1 off
    float cache_decay;          // LRFU decay per token (half-life 1/decay tokens)
    bool mlock;
    bool spec;                  // MTP speculative decoding (when the model has the MTP layer)
    int spec_k;                 // 0 = automatic, 1..3 = fixed draft count
    bool exact_head;            // ignore the screening head: full exact LM head in RAM (validation)
    int lookahead;              // decode: prefetch the experts the next layer's router predicts (0 = off)
    int prefix_cache;           // saved prompt openings (system block with the tools) reused across requests (0 = off)
    bool read_ahead;            // after a reply, read it back as the client will send it, while idle (engine_realign)
    const char *state_dir;      // sequence states kept on disk: directory, "auto" (~/.cache/asterism/state) or "off"
    double state_space_gb;      // disk space those states may take; the least recently used are deleted
    const char *hotlist;        // expert warm-start scores file: path, "auto" or "off"
    const char *route_trace;    // write routing trace for offline cache simulation (optional)
    void (*weight_progress)(uint64_t loaded, uint64_t total); // resident weights only
    int verbose;
} asterism_opts;

void asterism_opts_default(asterism_opts *o);

typedef struct asterism_engine asterism_engine;

asterism_engine *engine_open(const asterism_opts *o, char *err, size_t errlen);
void engine_close(asterism_engine *e);
tokenizer *engine_tokenizer(asterism_engine *e);
const char *engine_model_name(asterism_engine *e);
const char *engine_chat_template(asterism_engine *e);
// The evaluated token sequence. Borrowed until the next engine operation.
const int32_t *engine_history(const asterism_engine *e, int *n, int *capacity);
int engine_eos(asterism_engine *e);      // <|im_end|>: end of an assistant turn
int engine_eot(asterism_engine *e);      // <|endoftext|>

typedef struct {
    sampler_params sp;
    struct q_routing *first_routing;  // optional, same position as first_logits
    float *first_logits;  // optional caller-owned [engine_vocab()] buffer before sampling
    int max_tokens;
    int thinking_limit, thinking_end, thinking_nl;  // initial reasoning budget and delimiter tokens (0: no cap)
    const int32_t *stop_ids;
    int n_stop;
    bool spec;           // allow speculative decoding for this request
    // only read the prompt, up to its last token, and generate nothing: the next request that starts the same way
    // resumes there (a message read while it is being typed)
    bool read_only;
    bool background;     // short prefill batches so idle work can yield promptly
    bool (*cancelled)(void *ud);
    // while the prompt is read: tokens read so far of those to read, after each chunk (NULL: not told)
    void (*on_prefill)(void *ud, int done, int total);
} gen_opts;

typedef struct {
    int prompt_tokens, cached_tokens, gen_tokens;
    double t_prefill, t_decode, ttft;
    int drafted, accepted;
    const char *finish_reason;   // "stop", "length", "abort"
    uint64_t seq;                // this request's number (engine_realign)
    int realigned;               // prompt tokens already read ahead of this request, while the engine was idle
} gen_result;

// Called for every generated token. Return false to stop generation.
typedef bool (*gen_cb)(void *ud, int token);

// Generate a continuation of `prompt`. The engine keeps the state of the previous call and reuses the longest
// common token prefix it can (chat clients resend the whole history): the attention cache is positional, and the
// recurrent DeltaNet state is checkpointed before the last prompt token of every request. The state at the end of a
// long opening (the system block, up to its <|im_end|>) is also saved, so a later request that starts the same way
// resumes there even after other requests (opts.prefix_cache). The state at the start of each user message is kept
// too, for a while: a request that edits an earlier message, or branches before it, resumes there.
int engine_generate(asterism_engine *e, const int32_t *prompt, int n_prompt, const gen_opts *g, gen_cb cb, void *ud,
                    gen_result *res);

// Reading ahead while idle. After a reply the engine knows most of what the client sends next: the conversation it
// just read, with the reply added as an assistant message. `reply` is that message as the chat template renders it,
// ending with the token that opens the next message. The engine goes back to the start of the prompt's last message
// and reads on from there, up to that last token: the last message again when the client keeps it, or straight to
// the reply when the client replaces it every round (a status message). Which of the two a client does is learned
// from its previous request. The next request then marks the start of its last message where the reading stopped.
// When the state already holds what comes back (the last message kept, the reply as it was generated), only the
// tokens after it are read.
// A wrong guess costs the time spent here, and the next request reads the last message again.
// `seq` is the request the reply belongs to; nothing happens if another request ran since.
void engine_realign(asterism_engine *e, uint64_t seq, const int32_t *reply, int n_reply);

// Keep the state the engine holds now on disk, as a saved opening: a later request that starts the same way resumes
// there (the agent's night work reads each project's opening ahead).
void engine_save_state(asterism_engine *e);

// Pictures (PNG or JPEG). engine_image writes the run of image tokens that stands for a picture in a prompt (at most
// cap ids) and holds the picture until engine_images_done is called with the prompt; its embeddings are computed when
// the prompt is first read. Returns the run's length, or -1 with err.
bool engine_has_vision(asterism_engine *e);
int engine_image(asterism_engine *e, const uint8_t *data, size_t n, int32_t *ids, int cap, char *err, size_t errlen);
void engine_images_done(asterism_engine *e, const int32_t *ids, int n);

// Evaluate tokens from an empty context and return logits for the last `last` positions (0 = all) as a
// malloc'ed [last][vocab] array. With `stepwise`, those positions go through the decode path one at a time.
float *engine_eval_logits_ex(asterism_engine *e, const int32_t *tokens, int n, int last, bool stepwise);
float *engine_eval_logits(asterism_engine *e, const int32_t *tokens, int n);
// validation of the speculative rewind (see engine.c); same output as engine_eval_logits_ex(..., last, false)
float *engine_eval_snapshots(asterism_engine *e, const int32_t *tokens, int n, int last);
int engine_vocab(void);

// Diagnostics snapshot (JSON object written into w): state, diag, cache, memory, config.
void engine_diag_json(asterism_engine *e, jw *w);
const char *engine_state(asterism_engine *e);   // "idle", "prefill", "decode", "loading"

#endif
