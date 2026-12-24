// Sample tokens, verify speculative drafts and roll back rejected steps.
#define _GNU_SOURCE
#include "internal.h"

static bool is_stop(const gen_opts *g, int tok) {
    for (int i = 0; i < g->n_stop; i++) if (g->stop_ids[i] == tok) return true;
    return false;
}

int eng_fixed_drafts(const asterism_engine *e) {
    if (!use_mtp(e)) return 0;
    return e->opt.spec_k < 1 ? 1 : e->opt.spec_k > Q_SPEC_MAX ? Q_SPEC_MAX : e->opt.spec_k;
}

// Greedy sampler_dist has already applied penalties and selected the best ID.
static float draft_margin(float *scores, int best) {
    const float top = scores[best];
    scores[best] = -INFINITY;
    const float next = scores[argmax_f32(scores, Q_VOCAB)];
    scores[best] = top;
    return top - next;
}

typedef struct { int n; int idx[64]; float prob[64]; float *dense; } dist;  // a sampling distribution, dense view

// Speculative sampling (Leviathan et al.): the drafted token d ~ q is accepted with probability min(1, p(d)/q(d));
// on rejection the token is drawn from normalize(max(0, p - q)). The output follows p exactly.
static bool spec_accept(sampler *smp, const float *p_dense, const int *pidx, int pn, const float *q_dense, int d, int *out) {
    const float pd = p_dense[d], qd = q_dense[d];
    if (qd > 0 && sampler_rand_f(smp) * qd < pd) return true;
    double tot = 0;
    for (int i = 0; i < pn; i++) { const float r = p_dense[pidx[i]] - q_dense[pidx[i]]; if (r > 0) tot += r; }
    if (tot <= 0) { *out = pidx[0]; return false; }
    double u = sampler_rand_f(smp) * tot, acc = 0;
    *out = pidx[pn - 1];
    for (int i = 0; i < pn; i++) {
        const float r = p_dense[pidx[i]] - q_dense[pidx[i]];
        if (r <= 0) continue;
        acc += r;
        if (u < acc) { *out = pidx[i]; break; }
    }
    return false;
}

int engine_generate(asterism_engine *e, const int32_t *prompt, int n_prompt, const gen_opts *g, gen_cb cb, void *ud,
                    gen_result *res) {
    memset(res, 0, sizeof(*res));
    res->prompt_tokens = n_prompt;
    if (g->cancelled && g->cancelled(ud)) { res->finish_reason = "cancelled"; return -1; }
    if (n_prompt <= 0) { res->finish_reason = "stop"; return 0; }
    if (n_prompt >= e->ctx) { res->finish_reason = "length"; return -1; }
    g_diag.requests++;
    diag_request_start();
    eng_resume_prompt(e, prompt, n_prompt, res);
    const double t0 = asterism_now();
    e->state = "prefill";
    e->pf_opts = g;
    e->pf_ud = ud;
    e->pf_from = e->n_past;
    e->pf_total = n_prompt - e->n_past;
    diag_set_phase(PH_PREFILL);
    float *logits = asterism_malloc(sizeof(float) * (size_t)(Q_SPEC_MAX + 1) * Q_VOCAB);
    float *qlog = asterism_malloc(sizeof(float) * (size_t)Q_SPEC_MAX * Q_VOCAB);
    float *pd = asterism_calloc(Q_VOCAB, sizeof(float)), *qd = asterism_calloc((size_t)Q_SPEC_MAX * Q_VOCAB, sizeof(float));
    if (!eng_prefill_prompt(e, prompt, n_prompt, g->read_only)) goto cancelled;
    if (g->read_only) {
        res->t_prefill = asterism_now() - t0;
        res->finish_reason = "stop";
        free(logits);
        free(qlog);
        free(pd);
        free(qd);
        e->state = "idle";
        return 0;
    }
    // Keep the original draft distribution and RNG schedule for sampling, GPU and explicit depths.
    const bool adaptive = g->spec && use_mtp(e) && !e->opt.spec_k && g->sp.temperature <= 0 && q_cpu_screen(e);
    const int K = adaptive ? 2 : g->spec ? eng_fixed_drafts(e) : 0;
    if (adaptive) {
        e->draft_vocab = asterism_calloc(1, sizeof(*e->draft_vocab));
        q_draft_remember(e->draft_vocab, prompt, n_prompt);
    }
    int rows[Q_SPEC_MAX + 1] = {0, 1, 2, 3};
    e->inspect_routing = g->first_routing;
    eng_forward_tracked(e, prompt + n_prompt - 1, 1, rows, 1, logits);
    e->inspect_routing = NULL;
    g_diag.tokens_prefilled++;
    g_diag.phase_tokens[PH_PREFILL]++;
    res->t_prefill = asterism_now() - t0;
    g_diag.prefill_tps_last = res->t_prefill > 0 ? (n_prompt - res->cached_tokens) / res->t_prefill : 0;
    e->state = "decode";
    diag_set_phase(PH_DECODE);
    sampler smp;
    sampler_init(&smp, &g->sp, Q_VOCAB);
    const double td = asterism_now();
    g_diag.last_token_time = td;
    res->finish_reason = "length";
    int hf = e->n_past > 256 ? e->n_past - 256 : 0;
    uint64_t ts = diag_tsc();
    if (g->first_logits) memcpy(g->first_logits, logits, Q_VOCAB * sizeof(float));
    int tok = sampler_sample(&smp, logits, e->hist + hf, e->n_past - hf);
    diag_add(DG_SAMPLE, -1, ts, 0, 0);
    res->ttft = asterism_now() - t0;
    g_diag.ttft_last = res->ttft;
    int thinking = g->thinking_limit;
    int m = 1;  // rows of the last main forward in e->X: positions n_past - m .. n_past - 1, their MTP slots pending
    for (;;) {
        // Force only the delimiter, never truncate a tool call. Drafts must not straddle this boundary.
        if (thinking && res->gen_tokens >= thinking) {
            // Match the chat template's newline before </think>. A missing newline makes the
            // next tool result invalidate the entire reply, including large file writes.
            size_t len;
            const char *last = tok_piece(e->tok, e->hist[e->n_past - 1], &len);
            bool newline = len && last[len - 1] == '\n';
            tok = res->gen_tokens == thinking && !newline && g->thinking_nl >= 0 ? g->thinking_nl : g->thinking_end;
        }
        if (tok == g->thinking_end) thinking = 0;
        if (is_stop(g, tok)) { res->finish_reason = "stop"; break; }
        res->gen_tokens++;
        diag_token_emitted();
        if (!cb(ud, tok)) { res->finish_reason = "stop"; break; }
        if (res->gen_tokens >= g->max_tokens) { res->finish_reason = "length"; break; }
        const int P = e->n_past;
        if (P + 1 >= e->ctx) { res->finish_reason = "length"; break; }
        int k = K;
        if (thinking && res->gen_tokens >= thinking) k = 0;
        else if (thinking && k > thinking - res->gen_tokens) k = thinking - res->gen_tokens;
        if (k > g->max_tokens - res->gen_tokens) k = g->max_tokens - res->gen_tokens;
        if (P + k + 1 >= e->ctx) k = 0;
        if (use_mtp(e) && e->mtp_valid != P - m) k = 0;
        double placement_start = eng_placement_begin(e, k);
        int32_t vt[Q_SPEC_MAX + 1];
        vt[0] = tok;
        // MTP slots P - m .. P - 1 now have their next tokens (the last one is tok); the last row drafts d0,
        // chained MTP steps on the MTP's own residual draft d1, d2
        if (use_mtp(e) && e->mtp_valid == P - m) {
            int32_t nxt[Q_SPEC_MAX + 1];
            for (int i = 0; i < m - 1; i++) nxt[i] = e->hist[P - m + 1 + i];
            nxt[m - 1] = tok;
            const int lr = m - 1, r0 = 0;
            q_mtp_forward(e, e->X, Q_HCW, nxt, m, P - m, &lr, k > 0, qlog);
            e->mtp_valid = P;
            for (int i = 0; i < k; i++) {
                if (i > 0) q_mtp_forward(e, e->X2 + (size_t)(i == 1 ? m - 1 : 0) * Q_HCW,
                                         Q_HCW, &vt[i], 1, P - 1 + i, &r0, 1, qlog + (size_t)i * Q_VOCAB);
                memcpy(e->hist + P, vt, sizeof(int32_t) * (size_t)(i + 1));  // penalties see the drafted prefix
                const int hn = P + i + 1 > 256 ? 256 : P + i + 1;
                const int *ix;
                const float *pr;
                const int c = sampler_dist(&smp, qlog + (size_t)i * Q_VOCAB, e->hist + P + i + 1 - hn, hn, &ix, &pr);
                float *q = qd + (size_t)i * Q_VOCAB;
                for (int j = 0; j < c; j++) q[ix[j]] = pr[j];
                const double r = sampler_rand_f(&smp);
                double acc = 0;
                int d = ix[c - 1];
                for (int j = 0; j < c; j++) { acc += pr[j]; if (r < acc) { d = ix[j]; break; } }
                vt[i + 1] = d;
                if (adaptive && i == 0 && k > 1 && draft_margin(qlog, d) < 1.8f) k = 1;
            }
        } else {
            if (use_mtp(e) && e->mtp_valid >= 0) {
                LOGI("MTP cache out of step (%d filled, %d expected): speculative decoding off", e->mtp_valid, P - m);
                e->mtp_valid = -1;
            }
            k = 0;
        }
        // verify [tok, drafts] in one main pass; the recurrent state is snapshotted after each draft position
        diag_set_phase(k ? PH_VERIFY : PH_DECODE);
        e->snap_n = k;
        q_forward(e, vt, k + 1, rows, k + 1, logits);
        eng_placement_end(e, k, placement_start);
        e->snap_n = 0;
        g_diag.phase_tokens[k ? PH_VERIFY : PH_DECODE] += (uint64_t)(k + 1);
        // acceptance, position by position; `next` is the token after the accepted ones
        int a = 0, next = -1;
        for (;; a++) {
            const int hn = P + a + 1 > 256 ? 256 : P + a + 1;
            const int *ix;
            const float *pr;
            ts = diag_tsc();
            const int c = sampler_dist(&smp, logits + (size_t)a * Q_VOCAB, e->hist + P + a + 1 - hn, hn, &ix, &pr);
            if (a == k) {                       // nothing (left) to check: sample from the target distribution
                const double r = sampler_rand_f(&smp);
                double acc = 0;
                next = ix[c - 1];
                for (int j = 0; j < c; j++) { acc += pr[j]; if (r < acc) { next = ix[j]; break; } }
                diag_add(DG_SAMPLE, -1, ts, 0, 0);
                break;
            }
            for (int j = 0; j < c; j++) pd[ix[j]] = pr[j];
            const bool ok = spec_accept(&smp, pd, ix, c, qd + (size_t)a * Q_VOCAB, vt[a + 1], &next);
            for (int j = 0; j < c; j++) pd[ix[j]] = 0;
            diag_add(DG_VERIFY_EXTRA, -1, ts, 0, 0);
            if (!ok) break;
        }
        for (int i = 0; i < k; i++) memset(qd + (size_t)i * Q_VOCAB, 0, sizeof(float) * Q_VOCAB);
        if (k) {
            g_diag.tokens_drafted += (uint64_t)k;
            g_diag.tokens_accepted += (uint64_t)a;
            g_diag.verify_steps++;
            res->drafted += k;
            res->accepted += a;
        }
        // emit the accepted drafts; `keep` = index of the last token of vt the state must end with
        int keep_i = a;
        bool stop = false;
        for (int i = 1; i <= a; i++) {
            if (vt[i] == g->thinking_end) thinking = 0;
            if (is_stop(g, vt[i])) { res->finish_reason = "stop"; keep_i = i - 1; stop = true; break; }
            res->gen_tokens++;
            diag_token_emitted();
            if (!cb(ud, vt[i])) { res->finish_reason = "stop"; keep_i = i; stop = true; break; }
            if (res->gen_tokens >= g->max_tokens) { res->finish_reason = "length"; keep_i = i; stop = true; break; }
        }
        if (keep_i < k) {                       // rewind the recurrent state to just after vt[keep_i]
            q_rewind_rec(&e->st, &e->snap[keep_i]);
            e->n_past = P + keep_i + 1;
            memcpy(e->x_last, e->X + (size_t)keep_i * Q_HCW, sizeof(float) * Q_HCW);
        }
        m = keep_i + 1;
        if (stop) break;
        tok = next;
    }
    // leave the MTP cache one slot behind the main one (the next request fills the rest)
    if (use_mtp(e) && e->mtp_valid >= 0 && m > 1 && e->mtp_valid == e->n_past - m) {
        int32_t nxt[Q_SPEC_MAX + 1];
        for (int i = 0; i < m - 1; i++) nxt[i] = e->hist[e->n_past - m + 1 + i];
        q_mtp_forward(e, e->X, Q_HCW, nxt, m - 1, e->n_past - m, NULL, 0, NULL);
        e->mtp_valid = e->n_past - 1;
    }
    res->t_decode = asterism_now() - td;
    g_diag.decode_tps_last = res->t_decode > 0 ? res->gen_tokens / res->t_decode : 0;
    diag_set_phase(PH_DECODE);
    free(e->draft_vocab);
    e->draft_vocab = NULL;
    sampler_free(&smp);
    free(logits);
    free(qlog);
    free(pd);
    free(qd);
    e->state = "idle";
    return 0;

cancelled:
    // Only completed batches are in the cache. Never label one as the requested checkpoint.
    e->pf_opts = NULL;
    e->tail_at = -1;
    e->state = "idle";
    res->finish_reason = "cancelled";
    free(logits);
    free(qlog);
    free(pd);
    free(qd);
    return -1;
}
