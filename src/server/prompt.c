// Validate sampling options and tokenize chat prompts with optional images.
#define _GNU_SOURCE
#include "internal.h"

void srv_write_usage(jw *w, const gen_result *r) {
    jw_key(w, "usage");
    jw_obj(w);
    jw_kint(w, "prompt_tokens", r->prompt_tokens);
    jw_kint(w, "completion_tokens", r->gen_tokens);
    jw_kint(w, "total_tokens", r->prompt_tokens + r->gen_tokens);
    jw_key(w, "prompt_tokens_details");
    jw_obj(w);
    jw_kint(w, "cached_tokens", r->cached_tokens);
    jw_obj_end(w);
    jw_obj_end(w);
}

void srv_write_timings(jw *w, const gen_result *r) {
    jw_key(w, "timings");
    jw_obj(w);
    jw_kint(w, "prompt_n", r->prompt_tokens);
    jw_kint(w, "prompt_cached", r->cached_tokens);
    jw_knum(w, "prompt_ms", r->t_prefill * 1e3);
    int pn = r->prompt_tokens - r->cached_tokens;
    jw_knum(w, "prompt_per_second", r->t_prefill > 0 ? pn / r->t_prefill : 0);
    jw_kint(w, "predicted_n", r->gen_tokens);
    jw_knum(w, "predicted_ms", r->t_decode * 1e3);
    jw_knum(w, "predicted_per_second", r->t_decode > 0 ? r->gen_tokens / r->t_decode : 0);
    jw_knum(w, "ttft_ms", r->ttft * 1e3);
    jw_kint(w, "drafted", r->drafted);
    jw_kint(w, "accepted", r->accepted);
    jw_obj_end(w);
}

void srv_parse_sampling(const jval *req, gen_opts *go) {
    sampler_default(&go->sp);
    go->sp.temperature = (float)json_num(json_get(req, "temperature"), 1.0);
    go->sp.top_p = (float)json_num(json_get(req, "top_p"), 0.95);
    go->sp.top_k = (int)json_num(json_get(req, "top_k"), 20);  // defaults from the model's generation_config.json
    go->sp.min_p = (float)json_num(json_get(req, "min_p"), 0.0);
    go->sp.presence_penalty = (float)json_num(json_get(req, "presence_penalty"), 0);
    go->sp.frequency_penalty = (float)json_num(json_get(req, "frequency_penalty"), 0);
    go->sp.repeat_penalty = (float)json_num(json_get(req, "repeat_penalty"), 1.0);
    const jval *seed = json_get(req, "seed");
    go->sp.seed = seed ? (uint64_t)json_int(seed, 0) : (uint64_t)asterism_now_ns();
    // thinking at high effort can take tens of thousands of tokens before the answer
    int mt = (int)json_num(json_get(req, "max_completion_tokens"), json_num(json_get(req, "max_tokens"), 32768));
    go->max_tokens = mt > 0 ? mt : 32768;
    go->spec = json_bool(json_get(req, "speculative"), true);
}

/* ---------------- prompts with pictures ---------------- */

// the bytes of a picture part: a data: URL with base64 ({"image_url": {"url": ...}}, {"image_url": ...} or
// {"image": ...}); the engine fetches nothing from the network
static uint8_t *picture_bytes(const jval *part, size_t *n, char *err, size_t errlen) {
    const jval *u = json_get(part, "image_url");
    const char *url = u && u->type == JOBJ ? json_str(json_get(u, "url"), "") : u ? json_str(u, "") : json_str(json_get(part, "image"), "");
    const char *b64 = !strncmp(url, "data:", 5) ? strstr(url, ";base64,") : NULL;
    if (!b64) { snprintf(err, errlen, "pictures must come as data: URLs with base64 (the engine fetches nothing)"); return NULL; }
    uint8_t *d = asterism_unbase64(b64 + 8, n);
    if (!d) snprintf(err, errlen, "a picture's base64 is not valid");
    return d;
}

// A chat request as the engine reads it: the template's text as tokens, each picture's placeholder replaced by the
// picture's run of tokens. The pictures stay held until engine_images_done(ids). NULL with err: a bad request.
int32_t *srv_chat_tokens(const jval *msgs, const jval *tools, const char *effort, bool gen, int *n_out, char *err,
                            size_t errlen) {
    char *prompt = chat_render(msgs, tools, effort, gen);
    tokenizer *tok = engine_tokenizer(g_srv.eng);
    const size_t plen = strlen(prompt);
    int32_t *ids = asterism_malloc(sizeof(int32_t) * (plen + 16));
    int n = tok_encode(tok, prompt, plen, true, ids, (int)plen + 16);
    free(prompt);
    const int pad = tok_find(tok, "<|image_pad|>");
    int np = 0;
    for (int i = 0; i < n; i++) np += ids[i] == pad;
    *n_out = n;
    if (!np) return ids;
    // the picture parts, in the order the template writes them
    const jval *parts[256];
    int nparts = 0;
    for (const jval *m = msgs->child; m; m = m->next) {
        const jval *c = json_get(m, "content");
        for (const jval *p = c && c->type == JARR ? c->child : NULL; p; p = p->next)
            if (chat_is_image(p) && nparts < 256) parts[nparts++] = p;
    }
    if (nparts != np) {
        snprintf(err, errlen, nparts > 255 ? "too many pictures" : "the text holds picture placeholders of its own");
        free(ids);
        return NULL;
    }
    enum { RUN = 64 * 64 };
    int32_t *runs = asterism_malloc(sizeof(int32_t) * RUN * (size_t)np);
    int len[256], total = n - np;
    for (int k = 0; k < np; k++) {
        size_t bn;
        uint8_t *b = picture_bytes(parts[k], &bn, err, errlen);
        len[k] = b ? engine_image(g_srv.eng, b, bn, runs + (size_t)k * RUN, RUN, err, errlen) : -1;
        free(b);
        if (len[k] < 0) {
            for (int j = 0; j < k; j++) engine_images_done(g_srv.eng, runs + (size_t)j * RUN, len[j]);
            free(runs);
            free(ids);
            return NULL;
        }
        total += len[k];
    }
    int32_t *out = asterism_malloc(sizeof(int32_t) * (size_t)total);
    int o = 0, k = 0;
    for (int i = 0; i < n; i++) {
        if (ids[i] != pad) { out[o++] = ids[i]; continue; }
        memcpy(out + o, runs + (size_t)k * RUN, sizeof(int32_t) * (size_t)len[k]);
        o += len[k++];
    }
    free(runs);
    free(ids);
    *n_out = total;
    return out;
}

int32_t *srv_reply_ids(gen_ctx *g, const char *tool_calls, bool keeps_reasoning, int *n) {
    jw w;
    jw_init(&w);
    jw_arr(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "assistant");
    jw_key(&w, "content");
    jw_strn(&w, g->cp.content ? g->cp.content : "", g->cp.content_len);
    if (keeps_reasoning && g->cp.reasoning_len) { jw_key(&w, "reasoning_content"); jw_strn(&w, g->cp.reasoning, g->cp.reasoning_len); }
    if (tool_calls) { jw_key(&w, "tool_calls"); jw_raw(&w, tool_calls); }
    jw_obj_end(&w);
    jw_arr_end(&w);
    char perr[64];
    jval *one = json_parse(w.buf, strlen(w.buf), perr, sizeof(perr));
    jw_free(&w);
    char *text = one ? chat_render(one, NULL, "none", false) : NULL;
    json_free(one);
    if (!text || !*text) { free(text); return NULL; }
    size_t len = strlen(text);
    int32_t *ids = asterism_malloc((len + 16) * sizeof(*ids));
    *n = tok_encode(g->tok, text, len, true, ids, (int)len + 15);
    free(text);
    return ids;
}
