// Filter, paginate and serialize candidate tokens.
#include "internal.h"

// An individual BPE token can be a continuation byte. JSON requires valid UTF-8.
void lab_safe_text(char *s) {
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

void lab_candidate(jw *w, int id, const char *text, double logprob, double adjusted, double filtered, bool pick, bool stop) {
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

char *lab_cache_key(const jval *b, const char *url) {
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

void lab_replace(distribution *d, char *key, int n, int context, float *scores, int *ids) {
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
int lab_passing(const distribution *d, const settings *st, double *sum) {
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

void lab_page(distribution *d, const jval *b, const settings *st, jw *w,
                 const output *prefix, const int32_t *stop, char *error) {
    double sum;
    int total = lab_passing(d, st, &sum);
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
            lab_emit_piece(&piece, id);
            lab_safe_text(piece.text);
            text = piece.text;
            eos = id == stop[0] || id == stop[1];
        } else {
            if (!d->pieces[j]) d->pieces[j] = lab_decode_vllm(id, error);
            if (!d->pieces[j]) break;
            text = d->pieces[j];
            eos = lab_stop_piece(text) || id == 151645 || id == 151643;
        }
        double weight = pos ? exp(((double)d->scores[j] - d->scores[d->rank[0]]) / st->temperature) : 1;
        lab_candidate(w, id, text, d->scores[j] - d->norm, weight / sum,
                  pos < k ? sm.prob[pos] : 0, pos == pick, eos);
    }
    free(sm.prob);
}
