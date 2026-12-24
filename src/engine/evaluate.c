// Evaluate and realign token sequences without sampling.
#define _GNU_SOURCE
#include "internal.h"

float *engine_eval_logits_ex(asterism_engine *e, const int32_t *tokens, int n, int last, bool stepwise) {
    if (last <= 0 || last > n) last = n;
    if (n > e->ctx) asterism_die("eval: %d tokens exceed the context (%d)", n, e->ctx);
    const int from = n - last;
    float *out = asterism_malloc(sizeof(float) * (size_t)last * Q_VOCAB);
    q_state_reset(e);
    e->ck_pos = e->cm_pos = -1;
    e->mtp_valid = -1;  // evaluation does not maintain the MTP cache
    int rows[Q_MAX_T];
    for (int done = 0; done < n;) {
        const bool step = stepwise && done >= from;
        int k = step ? 1 : (n - done < Q_MAX_T ? n - done : Q_MAX_T);
        if (!step && done < from && done + k > from) k = from - done;  // stop the prefill at the first logits row
        diag_set_phase(step ? PH_DECODE : PH_PREFILL);
        int nr = 0;
        for (int i = 0; i < k; i++)
            if (done + i >= from) rows[nr++] = i;
        q_forward(e, tokens + done, k, rows, nr, nr ? out + (size_t)(done + rows[0] - from) * Q_VOCAB : NULL);
        g_diag.phase_tokens[step ? PH_DECODE : PH_PREFILL] += (uint64_t)k;
        if (step) diag_token_emitted();
        done += k;
    }
    return out;
}

// Validation of the speculative rewind: positions [n - last, n) are decoded in verify passes of three tokens
// (two real ones and a junk draft) with snapshots, then rewound as a rejected draft would be, alternately to
// after the first and after the second token. The logits must equal a plain evaluation's.
float *engine_eval_snapshots(asterism_engine *e, const int32_t *tokens, int n, int last) {
    if (last <= 0 || last > n) last = n;
    const int from = n - last;
    float *out = asterism_malloc(sizeof(float) * (size_t)last * Q_VOCAB);
    float *lg = asterism_malloc(sizeof(float) * 3 * Q_VOCAB);
    q_state_reset(e);
    e->ck_pos = e->cm_pos = -1;
    e->mtp_valid = -1;
    eng_prefill(e, tokens, 0, from);
    const int rows[3] = {0, 1, 2};
    for (int p = from, step = 0; p < n; step++) {
        const bool two = (step & 1) && p + 1 < n;  // keep two real tokens (snapshot 1) or one (snapshot 0)
        const int32_t vt[3] = {tokens[p], p + 1 < n ? tokens[p + 1] : 0, 1234};
        e->snap_n = 2;
        q_forward(e, vt, 3, rows, 3, lg);
        e->snap_n = 0;
        const int keep = two ? 1 : 0;
        for (int i = 0; i <= keep; i++) memcpy(out + (size_t)(p - from + i) * Q_VOCAB, lg + (size_t)i * Q_VOCAB, sizeof(float) * Q_VOCAB);
        q_rewind_rec(&e->st, &e->snap[keep]);
        e->n_past = p + keep + 1;
        memcpy(e->x_last, e->X + (size_t)keep * Q_HCW, sizeof(float) * Q_HCW);
        p += keep + 1;
    }
    free(lg);
    return out;
}

float *engine_eval_logits(asterism_engine *e, const int32_t *tokens, int n) { return engine_eval_logits_ex(e, tokens, n, 0, false); }

void engine_save_state(asterism_engine *e) {
    if (use_mtp(e) && e->mtp_valid != e->n_past - 1) return;   // a restore would turn MTP off
    eng_dsnap_write(e, e->hist, e->n_past, &e->st, e->x_last, e->mtp_valid, NULL);
}

void engine_realign(asterism_engine *e, uint64_t seq, const int32_t *reply, int n_reply) {
    if (!e->opt.read_ahead || seq != e->seq || !e->tail_known || e->tail_at <= 0 || e->tail_at != e->cm_pos || n_reply <= 0) return;
    if (use_mtp(e) && e->mtp_valid < e->cm_pos - 1) return;      // a restore would turn MTP off
    const int keep_tail = e->tail_replaced ? 0 : e->tail_n, n = keep_tail + n_reply, at = e->cm_pos;
    if (at + n >= e->ctx - 16) return;
    int32_t *seqv = asterism_malloc(sizeof(int32_t) * (size_t)(at + n));
    if (keep_tail) memcpy(seqv + at, e->tail_tok, sizeof(int32_t) * (size_t)keep_tail);
    memcpy(seqv + at + keep_tail, reply, sizeof(int32_t) * (size_t)n_reply);
    // The state may hold that already: the client keeps the last message and the reply reads back as it was
    // generated. Then only the rest (the end of the message) is read, from where the state stands.
    // up to the token that opens the next message, not that token: the next request marks the start of its
    // message there
    const int to = at + n - 1;
    int from = e->n_past;
    bool on_path = from <= to && (!use_mtp(e) || e->mtp_valid == from - 1);
    for (int i = at; on_path && i < from; i++) on_path = e->hist[i] == seqv[i];
    if (!on_path) {
        // The last prompt token is usually much closer than the last message boundary.
        if (e->ck_pos > at && e->ck_pos <= to &&
            !memcmp(e->hist + at, seqv + at, (size_t)(e->ck_pos - at) * sizeof(*seqv))) {
            eng_checkpoint_restore(e);
        } else {
            eng_mark_restore(e);
            e->ck_pos = -1;
        }
        from = e->n_past;
    }
    const double t0 = asterism_now();
    e->state = "prefill";
    diag_set_phase(PH_PREFILL);
    eng_prefill(e, seqv, from, to);
    e->state = "idle";
    free(seqv);
    e->ahead_from = from; e->ahead_to = to;
    e->ahead_runs++; e->ahead_tokens += (uint64_t)(to - from);
    LOGI("read ahead while idle: %d tokens in %.1f s%s", to - from, asterism_now() - t0,
         on_path ? " (the reply was in the state already)" : "");
}
