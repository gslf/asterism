// Read token probabilities from the selected external backend.
#include "internal.h"

// External engines provide log probabilities through their own APIs. Never
// normalize the visible subset to 100%, or infer the missing probabilities.
jval *lab_post(const char *path, jw *body, char *error) {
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

bool lab_stop_piece(const char *s) {
    return !strcmp(s, "<|im_end|>") || !strcmp(s, "<|endoftext|>");
}

char *lab_decode_vllm(int id, char *error) {
    jw w;
    model_request(&w);
    jw_key(&w, "tokens"); jw_arr(&w); jw_int(&w, id); jw_arr_end(&w);
    jw_obj_end(&w);
    jval *decoded = lab_post("/detokenize", &w, error);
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
    jval *encoded = lab_post("/tokenize", &w, error);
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
    jval *v = lab_post("/v1/completions", &w, error);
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
            lab_replace(d, lab_cache_key(b, run_model_url()), count, n, scores, map);
            d->capacity = capacity;
            d->cached = (int)json_int(json_path(v, "usage.prompt_tokens_details.cached_tokens"), -1);
        }
    }
    json_free(v);
}

void lab_vllm_step(const jval *b, const settings *st, jw *result, char *error) {
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static distribution cached;
    jw_obj(result);
    if (json_bool(json_get(b, "preview"), false)) vllm_fetch(NULL, b, result, error);
    else {
        char *key = lab_cache_key(b, run_model_url());
        pthread_mutex_lock(&mu);
        if (!cached.key || strcmp(cached.key, key)) vllm_fetch(&cached, b, result, error);
        if (!*error && cached.key && !strcmp(cached.key, key)) lab_page(&cached, b, st, result, NULL, NULL, error);
        pthread_mutex_unlock(&mu);
        free(key);
    }
    jw_obj_end(result);
}

void lab_ollama_step(const jval *b, const settings *st, jw *result, char *error) {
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
    jval *v = lab_post("/api/generate", &w, error);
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
            int total = lab_passing(&d, st, &sum);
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
                lab_candidate(result, -1, pieces[j], scores[j], partial ? -1 : weight / sum,
                          -1, !strcmp(pieces[j], picked), lab_stop_piece(pieces[j]));
            }
            jw_arr_end(result);
        }
    }
    jw_obj_end(result);
    json_free(v);
}
