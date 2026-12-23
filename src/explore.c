// Next-token inspection. The client owns the branch. A request
// repeats the original prefix and appends the chosen IDs without re-tokenizing
// them, so forcing a low-probability token also changes the next forward pass.
#include "explore.h"
#include "catalog.h"
#include "chat.h"
#include "model.h"
#include "agent/hclient.h"
#include "agent/run.h"
#include "runtime.h"
#include "util.h"
#include <math.h>
#include <pthread.h>

enum { PAGE = 64, OLLAMA_LIMIT = 20, PREVIEW = 6, MAX_STEPS = 256, MAX_PROMPT = 8192 };

static bool valid(const jval *b) {
    const jval *prompt = json_get(b, "prompt"), *steps = json_get(b, "tokens");
    double offset = json_num(json_get(b, "offset"), json_get(b, "offset") ? -1 : 0);
    double seed = json_num(json_get(b, "seed"), json_get(b, "seed") ? -1 : 1);
    const jval *reasoning = json_get(b, "reasoning");
    return (!reasoning || reasoning->type == JBOOL) && offset >= 0 && offset <= 1000000 && offset == (int)offset &&
           seed >= 1 && seed <= 2147483648. && seed == (uint64_t)seed &&
           prompt && prompt->type == JSTR && prompt->len && prompt->len <= MAX_PROMPT &&
           strlen(prompt->str) == prompt->len && steps && steps->type == JARR && steps->len <= MAX_STEPS;
}

typedef struct {
    tokenizer *tok;
    tok_stream pending;
    int n;
    char text[8192];
} output;

static bool emit_piece(void *ud, int id) {
    output *out = ud;
    out->n += (int)tok_stream_push(out->tok, &out->pending, id, out->text + out->n, sizeof(out->text)-out->n-1);
    out->text[out->n] = 0;
    return true;
}

// The BPE vocabulary contains individual bytes. Do not emit invalid JSON text
// for an orphan continuation byte, even when it is a plausible alternative.
static void safe_text(char *s) {
    unsigned char *p = (unsigned char *)s;
    while (*p) {
        if (*p < 128) { ++p; continue; }
        int n = *p < 194 ? 0 : *p < 224 ? 2 : *p < 240 ? 3 : *p < 245 ? 4 : 0;
        for (int j = 1; j < n; j++) if ((p[j] & 192) != 128) n = 0;
        if ((*p == 224 && p[1] < 160) || (*p == 237 && p[1] >= 160) ||
            (*p == 240 && p[1] < 144) || (*p == 244 && p[1] >= 144)) n = 0;
        if (n) p += n;
        else *p++ = '?';
    }
}

static void candidate(jw *w, int id, const char *text, double logprob, double adjusted, double filtered, bool pick, bool stop) {
    jw_obj(w);
    jw_kint(w, "id", id);
    jw_kstr(w, "text", text);
    jw_knum(w, "prob", exp(logprob));
    jw_knum(w, "logprob", logprob);
    if (adjusted >= 0) jw_knum(w, "adjusted", adjusted);
    if (filtered >= 0) jw_knum(w, "filtered", filtered);
    jw_kbool(w, "pick", pick);
    jw_kbool(w, "stop", stop);
    jw_obj_end(w);
}

// One sorted distribution per process. The worker holds its engine mutex.
// The agent serializes vLLM cache access separately. Cache keys deliberately
// exclude sampling controls, the draw seed and the page offset.
typedef struct {
    char *key;
    int count, context;
    float *scores;
    int *rank, *ids;
    char **pieces;
    double norm, entropy, top5, gap;
    int capacity, cached;
    struct q_routing routes;
} distribution;

static char *cache_key(const jval *b, const char *url) {
    jw w;
    jw_init(&w);
    jw_arr(&w);
    jw_str(&w, url);
    if (json_get(b, "reasoning")) jw_val(&w, json_get(b, "reasoning"));
    jw_val(&w, json_get(b, "prompt"));
    jw_val(&w, json_get(b, "tokens"));
    jw_arr_end(&w);
    return w.buf;
}

static void replace(distribution *d, char *key, int n, int context, float *scores, int *ids) {
    free(d->key);
    free(d->scores);
    free(d->rank);
    free(d->ids);
    if (d->pieces) for (int i = 0; i < d->count; i++) free(d->pieces[i]);
    free(d->pieces);
    *d = (distribution){.key = key, .count = n, .context = context, .scores = scores, .ids = ids};
    d->rank = asterism_malloc(n * sizeof(int));
    topk_f32(scores, n, n, d->rank);
    if (ids) d->pieces = asterism_calloc(n, sizeof(char *));
    else d->norm = logsumexp_f32(scores, n);
    d->cached = -1;
    // Keep diagnostics independent of the visible page and sampling filters.
    for (int i = 0; i < n; i++) {
        double lp = scores[d->rank[i]] - d->norm;
        if (!isfinite(lp)) continue;
        double p = exp(lp);
        d->entropy -= p * lp / log(2.);
        if (i < 5) d->top5 += p;
        if (i < 2) d->gap += i ? -p : p;
    }
}

// The list is cut only by temperature and Min P. Top K and Top P still
// constrain the draw. A manual selection can reach any rank in the list.
static int passing(const distribution *d, const settings *st, double *sum) {
    *sum = 1;
    if (st->temperature == 0) return 1;
    const double best = d->scores[d->rank[0]];
    int n = 1;
    while (n < d->count) {
        double weight = exp((d->scores[d->rank[n]] - best) / st->temperature);
        if (weight < st->min_p) break;
        *sum += weight;
        n++;
    }
    return n;
}

static bool stop_piece(const char *s);
static char *decode_vllm(int id, char *error);

static void page(distribution *d, const jval *b, const settings *st, jw *w,
                 const output *prefix, const int32_t *stop, char *error) {
    double sum;
    int total = passing(d, st, &sum);
    int offset = (int)json_int(json_get(b, "offset"), 0);
    offset = (ASTERISM_MIN(offset, total - 1) / PAGE) * PAGE;
    int end = ASTERISM_MIN(total, offset + PAGE);
    uint64_t seed = json_int(json_get(b, "seed"), (asterism_now_ns() & 0x7fffffff) + 1);
    int pool = st->top_k > 0 ? ASTERISM_MIN(st->top_k, d->count) : d->count;
    sampler sm = {.rng = seed, .idx = d->rank, .prob = asterism_malloc(pool * sizeof(float))};
    sm.p.temperature = st->temperature;
    sm.p.top_p = st->top_p;
    sm.p.min_p = st->min_p;
    int k = sampler_filter_sorted(&sm, d->scores, pool);
    double r = sampler_rand_f(&sm);
    int pick = 0;
    while (pick < k-1 && (r -= sm.prob[pick]) >= 0) pick++;
    double sampled_entropy = 0;
    for (int i = 0; i < k; i++)
        if (sm.prob[i] > 0) sampled_entropy -= sm.prob[i] * log2(sm.prob[i]);
    jw_kint(w, "context", d->context);
    if (d->capacity > 0) jw_kint(w, "context_limit", d->capacity);
    if (d->cached >= 0) jw_kint(w, "cached_tokens", d->cached);
    jw_knum(w, "entropy_bits", d->entropy);
    jw_knum(w, "sample_entropy_bits", sampled_entropy);
    jw_knum(w, "top5_mass", d->top5);
    jw_knum(w, "top_gap", d->gap);
    jw_kint(w, "total", total);
    jw_kint(w, "offset", offset);
    jw_kint(w, "page_size", PAGE);
    jw_kint(w, "seed", seed);
    jw_kint(w, "draw_count", k);
    jw_kint(w, "draw_rank", pick);
    jw_key(w, "candidates");
    jw_arr(w);
    for (int i = offset; i <= end; i++) {
        // Keep Next and Auto working when the draw is on another page.
        if (i == end) {
            jw_arr_end(w);
            if (pick >= offset && pick < end) break;
            jw_key(w, "draw");
        }
        int pos = i == end ? pick : i;
        int j = d->rank[pos], id = d->ids ? d->ids[j] : j;
        const char *text;
        bool eos;
        output piece;
        if (prefix) {
            piece = *prefix;
            emit_piece(&piece, id);
            safe_text(piece.text);
            text = piece.text;
            eos = id == stop[0] || id == stop[1];
        } else {
            if (!d->pieces[j]) d->pieces[j] = decode_vllm(id, error);
            if (!d->pieces[j]) break;
            text = d->pieces[j];
            eos = stop_piece(text) || id == 151645 || id == 151643;
        }
        double weight = pos ? exp(((double)d->scores[j] - d->scores[d->rank[0]]) / st->temperature) : 1;
        candidate(w, id, text, d->scores[j] - d->norm, weight / sum,
                  pos < k ? sm.prob[pos] : 0, pos == pick, eos);
    }
    free(sm.prob);
}

static void routing(jw *w, const struct q_routing *r) {
    if (!r->layers) return;
    jw_kint(w, "experts_per_layer", Q_N_EXPERT);
    jw_key(w, "routing");
    jw_arr(w);
    for (int l = 0; l < r->layers; l++) {
        double mass = 0;
        for (int i = 0; i < Q_TOPK; i++) mass += r->weights[l][i];
        jw_obj(w);
        jw_knum(w, "mass", mass);
        jw_key(w, "ids");
        jw_arr(w);
        for (int i = 0; i < Q_TOPK; i++) jw_int(w, r->ids[l][i]);
        jw_arr_end(w);
        jw_key(w, "weights");
        jw_arr(w);
        for (int i = 0; i < Q_TOPK; i++) jw_num(w, mass > 0 ? r->weights[l][i] / mass : 0);
        jw_arr_end(w);
        jw_obj_end(w);
    }
    jw_arr_end(w);
}

// Use the same single-user chat template as /v1/chat/completions. A raw
// prefix stays byte-for-byte unchanged when the reasoning field is absent.
static int encode_prompt(tokenizer *tok, const jval *b, int32_t *ids, int cap) {
    const jval *prompt = json_get(b, "prompt"), *reasoning = json_get(b, "reasoning");
    if (!reasoning) return tok_encode(tok, prompt->str, prompt->len, true, ids, cap);
    jval role = {.key = "role", .type = JSTR, .str = "user", .len = 4};
    jval content = {.key = "content", .type = JSTR, .str = prompt->str, .len = prompt->len};
    role.next = &content;
    jval user = {.type = JOBJ, .child = &role, .len = 2};
    jval messages = {.type = JARR, .child = &user, .len = 1};
    char *text = chat_render(&messages, NULL, reasoning->b ? "medium" : "off", true);
    int n = tok_encode(tok, text, strlen(text), true, ids, cap);
    free(text);
    return n;
}

const char *explore_local(asterism_engine *e, const jval *b, jw *w) {
    if (!valid(b)) return "Invalid prompt or token history.";
    settings st = {.temperature = .5, .top_p = .95, .top_k = 20};
    if (!sampling_update(&st, b)) return "Invalid sampling parameters.";
    tokenizer *tok = engine_tokenizer(e);
    enum { INPUT = MAX_PROMPT + 128 };  // room for the chat template
    int32_t ids[INPUT + MAX_STEPS];
    int n = encode_prompt(tok, b, ids, INPUT);
    if (n < 1 || n > INPUT) return "Invalid prompt length.";
    const int prompt_count = n;
    const jval *reasoning = json_get(b, "reasoning");
    bool thinking = json_bool(reasoning, false);
    int close_id = thinking ? tok_find(tok, "</think>") : -1;
    int thought = 0, answer = 0;
    const int vocab = engine_vocab();
    output out = {.tok = tok};
    for (const jval *t = json_get(b, "tokens")->child; t; t = t->next) {
        if (t->type != JNUM || !(t->num >= 0 && t->num < vocab && t->num == (int)t->num)) return "Invalid token ID.";
        ids[n++] = (int)t->num;
        if (thinking && (int)t->num == close_id) thinking = false;
        else if (thinking) thought++;
        else answer++;
        emit_piece(&out, (int)t->num);
        out.n = 0;
    }
    out.text[0] = 0;
    output prefix = out;
    bool preview = json_bool(json_get(b, "preview"), false);
    int32_t stop[] = {engine_eos(e), engine_eot(e)};
    static distribution cached;
    char *key = preview ? NULL : cache_key(b, "");
    if (preview || !cached.key || strcmp(key, cached.key)) {
        gen_opts opt = {.max_tokens = preview ? PREVIEW : 1, .stop_ids = stop, .n_stop = 2};
        sampler_default(&opt.sp);
        opt.sp.temperature = 0;
        struct q_routing routes = {0};
        if (!preview) {
            opt.first_logits = asterism_malloc(sizeof(float) * vocab);
            opt.first_routing = &routes;
        }
        gen_result res;
        if (engine_generate(e, ids, n, &opt, emit_piece, &out, &res)) {
            free(key);
            free(opt.first_logits);
            return "Context full. Shorten the prompt or rewind.";
        }
        if (!preview) {
            replace(&cached, key, vocab, n, opt.first_logits, NULL);
            int past;
            engine_history(e, &past, &cached.capacity);
            cached.cached = res.cached_tokens;
            cached.routes = routes;
        }
    } else free(key);
    jw_obj(w);
    if (preview) {
        safe_text(out.text);
        jw_kstr(w, "preview", out.text);
    } else {
        jw_kint(w, "prompt_tokens", prompt_count);
        jw_kstr(w, "phase", !reasoning ? "raw" : thinking ? "reasoning" : "answer");
        if (reasoning) {
            jw_kint(w, "reasoning_tokens", thought);
            jw_kint(w, "answer_tokens", answer);
            if (thinking && close_id >= 0 && close_id < vocab) {
                jw_key(w, "end_reasoning");
                candidate(w, close_id, "</think>", cached.scores[close_id] - cached.norm, -1, -1, false, false);
            }
        }
        routing(w, &cached.routes);
        page(&cached, b, &st, w, &prefix, stop, NULL);
    }
    jw_obj_end(w);
    return NULL;
}

// External engines provide log probabilities through their own APIs. Never
// normalize the visible subset to 100%, or infer the missing probabilities.
static jval *post(const char *path, jw *body, char *error) {
    const char *base = run_model_url();
    char url[1200], auth[300] = "";
    int len = (int)strlen(base);
    if (len >= 3 && !strcmp(base + len - 3, "/v1")) len -= 3;
    snprintf(url, sizeof(url), "%.*s%s", len, base, path);
    if (*run_model_key()) snprintf(auth, sizeof(auth), "Authorization: Bearer %s\r\n", run_model_key());
    hc_result res;
    char *data = hc_fetch("POST", url, auth, body->buf, &res);
    jw_free(body);
    char err[128];
    jval *v = data ? json_parse(data, strlen(data), err, sizeof(err)) : NULL;
    if (!v || res.status != 200 || json_get(v, "error")) {
        snprintf(error, 512, "%.500s", json_str(json_path(v, "error.message"),
                 json_str(json_get(v, "error"), *res.err ? res.err : "The model did not return token probabilities.")));
        json_free(v);
        v = NULL;
    }
    free(data);
    return v;
}

static void model_request(jw *w) {
    jw_init(w);
    jw_obj(w);
    jw_kstr(w, "model", run_model_id());
}

static bool stop_piece(const char *s) {
    return !strcmp(s, "<|im_end|>") || !strcmp(s, "<|endoftext|>");
}

static char *decode_vllm(int id, char *error) {
    jw w;
    model_request(&w);
    jw_key(&w, "tokens"); jw_arr(&w); jw_int(&w, id); jw_arr_end(&w);
    jw_obj_end(&w);
    jval *decoded = post("/detokenize", &w, error);
    if (!decoded) return NULL;
    char *text = asterism_strdup(json_str(json_get(decoded, "prompt"), ""));
    json_free(decoded);
    return text;
}

static void vllm_fetch(distribution *d, const jval *b, jw *result, char *error) {
    jw w;
    model_request(&w);
    jw_kstr(&w, "prompt", json_str(json_get(b, "prompt"), ""));
    jw_kbool(&w, "add_special_tokens", false);
    jw_obj_end(&w);
    jval *encoded = post("/tokenize", &w, error);
    if (!encoded) return;
    const jval *ids = json_get(encoded, "tokens");
    if (!ids || ids->type != JARR || !ids->len) {
        strcpy(error, "vLLM could not tokenize this prompt.");
        json_free(encoded);
        return;
    }
    bool preview = json_bool(json_get(b, "preview"), false);
    model_request(&w);
    jw_key(&w, "prompt");
    jw_arr(&w);
    for (const jval *t = ids->child; t; t = t->next) jw_val(&w, t);
    int capacity = (int)json_int(json_get(encoded, "max_model_len"), 0);
    int limit = capacity > 0 ? capacity : 32768;
    for (const jval *t = json_get(b, "tokens")->child; t; t = t->next) {
        if (t->type != JNUM || !(t->num >= 0 && t->num < 152064 && t->num == (int)t->num)) {
            strcpy(error, "Invalid Qwen token ID.");
            jw_free(&w);
            json_free(encoded);
            return;
        }
        jw_val(&w, t);
    }
    int n = (int)(ids->len + json_get(b, "tokens")->len);
    json_free(encoded);
    jw_arr_end(&w);
    if (n >= limit) { jw_free(&w); strcpy(error, "Context full."); return; }
    jw_kint(&w, "max_tokens", preview ? ASTERISM_MIN(PREVIEW, limit - n) : 1);
    jw_knum(&w, "temperature", 0);
    if (!preview) {
        jw_kint(&w, "logprobs", -1);
        jw_kbool(&w, "return_tokens_as_token_ids", true);
        jw_kbool(&w, "skip_special_tokens", false);
    }
    jw_obj_end(&w);
    jval *v = post("/v1/completions", &w, error);
    if (!v) return;
    const jval *choice = json_at(json_get(v, "choices"), 0);
    const jval *top = json_at(json_path(choice, "logprobs.top_logprobs"), 0);
    if (preview) jw_kstr(result, "preview", json_str(json_get(choice, "text"), ""));
    else if (!top || top->type != JOBJ || !top->child) {
        if (!strcmp(json_str(json_get(choice, "finish_reason"), ""), "stop")) jw_kbool(result, "done", true);
        else strcpy(error, "vLLM did not return the next-token distribution.");
    } else {
        int *map = asterism_malloc(top->len * sizeof(int));
        float *scores = asterism_malloc(top->len * sizeof(float));
        int count = 0;
        for (const jval *x = top->child; x; x = x->next) {
            int id;
            if (sscanf(x->key, "token_id:%d", &id) != 1 || x->type != JNUM) {
                strcpy(error, "This vLLM server does not expose token IDs.");
                break;
            }
            // vLLM pads Qwen's vocabulary to a multiple of the shard size.
            if (x->num <= -9999) continue;
            map[count] = id;
            scores[count++] = x->num;
        }
        if (!count && !*error) strcpy(error, "No valid vLLM token scores.");
        if (*error) { free(map); free(scores); }
        else {
            replace(d, cache_key(b, run_model_url()), count, n, scores, map);
            d->capacity = capacity;
            d->cached = (int)json_int(json_path(v, "usage.prompt_tokens_details.cached_tokens"), -1);
        }
    }
    json_free(v);
}

static void vllm_step(const jval *b, const settings *st, jw *result, char *error) {
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static distribution cached;
    jw_obj(result);
    if (json_bool(json_get(b, "preview"), false)) vllm_fetch(NULL, b, result, error);
    else {
        char *key = cache_key(b, run_model_url());
        pthread_mutex_lock(&mu);
        if (!cached.key || strcmp(cached.key, key)) vllm_fetch(&cached, b, result, error);
        if (!*error && cached.key && !strcmp(cached.key, key)) page(&cached, b, st, result, NULL, NULL, error);
        pthread_mutex_unlock(&mu);
        free(key);
    }
    jw_obj_end(result);
}

static void ollama_step(const jval *b, const settings *st, jw *result, char *error) {
    char text[32769];
    size_t n = snprintf(text, sizeof(text), "%s", json_str(json_get(b, "prompt"), ""));
    for (const jval *t = json_get(b, "tokens")->child; t; t = t->next) {
        if (t->type != JSTR || t->len >= sizeof(text) - n) { strcpy(error, "Invalid Ollama history."); return; }
        memcpy(text + n, t->str, t->len);
        n += t->len;
    }
    text[n] = 0;
    bool preview = json_bool(json_get(b, "preview"), false);
    jw w;
    model_request(&w);
    jw_kstr(&w, "prompt", text);
    jw_kbool(&w, "stream", false);
    jw_kbool(&w, "raw", true);
    jw_kbool(&w, "truncate", false);
    jw_kint(&w, "keep_alive", -1);
    if (!preview) {
        jw_kbool(&w, "logprobs", true);
        jw_kint(&w, "top_logprobs", OLLAMA_LIMIT);
    }
    jw_key(&w, "options");
    jw_obj(&w);
    jw_kint(&w, "num_predict", preview ? PREVIEW : 1);
    if (preview) jw_knum(&w, "temperature", 0);
    else sampling_fields(&w, st, NULL, NULL);
    jw_obj_end(&w);
    jw_obj_end(&w);
    jval *v = post("/api/generate", &w, error);
    if (!v) return;
    const jval *entry = json_at(json_get(v, "logprobs"), 0);
    const jval *top = json_get(entry, "top_logprobs");
    const char *picked = json_str(json_get(entry, "token"), "");
    jw_obj(result);
    if (preview) jw_kstr(result, "preview", json_str(json_get(v, "response"), ""));
    else if (!top || top->type != JARR || !top->child) {
        if (!strcmp(json_str(json_get(v, "done_reason"), ""), "stop") && !*json_str(json_get(v, "response"), ""))
            jw_kbool(result, "done", true);
        else strcpy(error, "Ollama did not return logprobs. Check its version.");
    } else {
        float scores[OLLAMA_LIMIT + 1];
        const char *pieces[OLLAMA_LIMIT + 1];
        int order[OLLAMA_LIMIT + 1], count = 0;
        bool seen = false;
        for (const jval *x = top->child; x && count < OLLAMA_LIMIT; x = x->next) {
            const jval *lp = json_get(x, "logprob");
            if (!lp || lp->type != JNUM) { strcpy(error, "Missing token probability."); break; }
            pieces[count] = json_str(json_get(x, "token"), "");
            seen |= !strcmp(pieces[count], picked);
            scores[count++] = lp->num;
        }
        const jval *lp = json_get(entry, "logprob");
        if (!seen && lp && lp->type == JNUM) {
            pieces[count] = picked;
            scores[count++] = lp->num;
        }
        if (count && !*error) {
            topk_f32(scores, count, count, order);
            distribution d = {.scores = scores, .rank = order, .count = count};
            double sum;
            int total = passing(&d, st, &sum);
            bool partial = total >= OLLAMA_LIMIT;
            int used = (int)json_int(json_get(v, "prompt_eval_count"), 0);
            if (used > 0) jw_kint(result, "context", used);
            if (count >= 2) jw_knum(result, "top_gap", exp(scores[order[0]]) - exp(scores[order[1]]));
            if (count >= 5) {
                double mass = 0;
                for (int i = 0; i < 5; i++) mass += exp(scores[order[i]]);
                jw_knum(result, "top5_mass", mass);
            }
            jw_kbool(result, "partial", partial);
            jw_kint(result, "total", total);
            jw_key(result, "candidates");
            jw_arr(result);
            for (int i = 0; i < total; i++) {
                int j = order[i];
                double weight = i ? exp(((double)scores[j] - scores[order[0]]) / st->temperature) : 1;
                candidate(result, -1, pieces[j], scores[j], partial ? -1 : weight / sum,
                          -1, !strcmp(pieces[j], picked), stop_piece(pieces[j]));
            }
            jw_arr_end(result);
        }
    }
    jw_obj_end(result);
    json_free(v);
}

void explore_request(http_conn *c, const jval *b) {
    if (json_get(b, "reasoning") && json_get(b, "reasoning")->type != JBOOL) {
        http_send_json(c, 400, "{\"error\":\"Use a boolean for reasoning or omit it for a raw prefix.\"}");
        return;
    }
    if (!valid(b)) { http_send_json(c, 400, "{\"error\":\"Enter a prompt of up to 8192 bytes and at most 256 tokens.\"}"); return; }
    if (!runtime_enter()) { http_send_json(c, 409, "{\"error\":\"Model is changing.\"}"); return; }
    settings st;
    settings_get(&st);
    if (!sampling_update(&st, b)) {
        runtime_leave();
        http_send_json(c, 400, "{\"error\":\"Invalid sampling parameters.\"}");
        return;
    }
    char error[512] = "";
    jw result;
    jw_init(&result);
    if (strcmp(json_str(json_get(b, "engine"), ""), run_engine()) ||
        strcmp(json_str(json_get(b, "model"), ""), run_model_id())) strcpy(error, "Model changed. Start a new exploration.");
    else if (json_get(b, "reasoning") && strcmp(run_engine(), INTERNAL_ENGINE))
        strcpy(error, "Reasoning controls require a model with a supported thinking template.");
    else if (!strcmp(run_engine(), INTERNAL_ENGINE)) {
        jw w;
        jw_init(&w);
        jw_obj(&w);
        jw_kstr(&w, "prompt", json_str(json_get(b, "prompt"), ""));
        if (json_get(b, "reasoning")) jw_kbool(&w, "reasoning", json_bool(json_get(b, "reasoning"), false));
        jw_key(&w, "tokens"); jw_val(&w, json_get(b, "tokens"));
        jw_kbool(&w, "preview", json_bool(json_get(b, "preview"), false));
        jw_kint(&w, "offset", json_int(json_get(b, "offset"), 0));
        if (json_get(b, "seed")) jw_kint(&w, "seed", json_int(json_get(b, "seed"), 1));
        sampling_fields(&w, &st, NULL, NULL);
        jw_obj_end(&w);
        jval *v = post("/v1/inspect", &w, error);
        if (v) jw_val(&result, v);
        json_free(v);
    } else if (!strcmp(run_engine(), "vllm")) vllm_step(b, &st, &result, error);
    else if (!strcmp(run_engine(), "ollama")) ollama_step(b, &st, &result, error);
    else strcpy(error, "Select a supported inference engine to explore tokens.");
    runtime_leave();
    if (*error) {
        jw_free(&result);
        jw_init(&result);
        jw_obj(&result); jw_kstr(&result, "error", error); jw_obj_end(&result);
    }
    http_send_json(c, *error ? 409 : 200, result.buf);
    jw_free(&result);
}
