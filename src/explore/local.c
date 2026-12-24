// Collect routing and token probabilities from the local engine.
#include "internal.h"

bool lab_emit_piece(void *ud, int id) {
    output *out = ud;
    out->n += (int)tok_stream_push(out->tok, &out->pending, id, out->text + out->n, sizeof(out->text)-out->n-1);
    out->text[out->n] = 0;
    return true;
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
    if (!lab_valid(b)) return "Invalid prompt or token history.";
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
        lab_emit_piece(&out, (int)t->num);
        out.n = 0;
    }
    out.text[0] = 0;
    output prefix = out;
    bool preview = json_bool(json_get(b, "preview"), false);
    int32_t stop[] = {engine_eos(e), engine_eot(e)};
    static distribution cached;
    char *key = preview ? NULL : lab_cache_key(b, "");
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
        if (engine_generate(e, ids, n, &opt, lab_emit_piece, &out, &res)) {
            free(key);
            free(opt.first_logits);
            return "Context full. Shorten the prompt or rewind.";
        }
        if (!preview) {
            lab_replace(&cached, key, vocab, n, opt.first_logits, NULL);
            int past;
            engine_history(e, &past, &cached.capacity);
            cached.cached = res.cached_tokens;
            cached.routes = routes;
        }
    } else free(key);
    jw_obj(w);
    if (preview) {
        lab_safe_text(out.text);
        jw_kstr(w, "preview", out.text);
    } else {
        jw_kint(w, "prompt_tokens", prompt_count);
        jw_kstr(w, "phase", !reasoning ? "raw" : thinking ? "reasoning" : "answer");
        if (reasoning) {
            jw_kint(w, "reasoning_tokens", thought);
            jw_kint(w, "answer_tokens", answer);
            if (thinking && close_id >= 0 && close_id < vocab) {
                jw_key(w, "end_reasoning");
                lab_candidate(w, close_id, "</think>", cached.scores[close_id] - cached.norm, -1, -1, false, false);
            }
        }
        routing(w, &cached.routes);
        lab_page(&cached, b, &st, w, &prefix, stop, NULL);
    }
    jw_obj_end(w);
    return NULL;
}
