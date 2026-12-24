// Read a prompt in chunks and update the draft head alongside the main model.
#define _GNU_SOURCE
#include "internal.h"

// After a main forward of positions [p0, p0 + n) (rows in e->X): fill the MTP slots [p0 - 1, p0 + n - 1), whose
// next tokens are now known. x_prev is the final residual of position p0 - 1. The MTP cache stays one slot
// behind the main one: the last slot waits for the next token.
static void mtp_fill(asterism_engine *e, int p0, int n, const float *x_prev) {
    if (!use_mtp(e) || e->mtp_valid < 0) return;
    const int first = p0 > 0 ? p0 - 1 : 0, last = p0 + n - 1;  // slots [first, last)
    if (last <= first) return;
    if (e->mtp_valid != first) {               // a gap (state restored from elsewhere): MTP stays off until a reset
        LOGI("MTP cache has a gap (%d filled, %d needed): speculative decoding off until the next reset", e->mtp_valid, first);
        e->mtp_valid = -1;
        return;
    }
    float *X = e->Xm;
    int m = 0;
    if (p0 > 0) memcpy(X + (size_t)m++ * Q_HCW, x_prev, sizeof(float) * Q_HCW);
    memcpy(X + (size_t)m * Q_HCW, e->X, sizeof(float) * Q_HCW * (size_t)(n - 1));
    m += n - 1;
    q_mtp_forward(e, X, Q_HCW, e->hist + first + 1, m, first, NULL, 0, NULL);
    e->mtp_valid = last;
}

// one main forward of tokens at e->n_past with MTP bookkeeping
void eng_forward_tracked(asterism_engine *e, const int32_t *tok, int n, const int *rows, int nr, float *logits) {
    float xp[Q_HCW];
    const int p0 = e->n_past;
    if (use_mtp(e) && p0 > 0) memcpy(xp, e->x_last, sizeof(xp));
    q_forward(e, tok, n, rows, nr, logits);
    mtp_fill(e, p0, n, xp);
}

bool eng_prefill(asterism_engine *e, const int32_t *toks, int from, int to) {
    const gen_opts *opts = e->pf_opts;
    const int batch = opts && opts->background && Q_MAX_T > 64 ? 64 : Q_MAX_T;
    for (int i = from; i < to;) {
        if (opts && opts->cancelled && opts->cancelled(e->pf_ud)) return false;
        const int n = to - i < batch ? to - i : batch;
        eng_forward_tracked(e, toks + i, n, NULL, 0, NULL);
        g_diag.tokens_prefilled += (uint64_t)n;
        g_diag.phase_tokens[PH_PREFILL] += (uint64_t)n;
        i += n;
        if (e->pf_opts && e->pf_opts->on_prefill) e->pf_opts->on_prefill(e->pf_ud, e->n_past - e->pf_from, e->pf_total);
    }
    return !opts || !opts->cancelled || !opts->cancelled(e->pf_ud);
}

// Save the reusable opening and message boundaries. Leave the final token for decode.
bool eng_prefill_prompt(asterism_engine *e, const int32_t *prompt, int n_prompt, bool read_only) {
    const int opening = eng_psnap_boundary(e, prompt, n_prompt);
    if (opening > e->n_past && opening < n_prompt) {  // the opening ends inside the part to evaluate: save it there
        if (!eng_prefill(e, prompt, e->n_past, opening)) return false;
        eng_psnap_save(e, prompt);
    }
    // a prompt read ahead ends with the message being typed, with no reply opened after it
    const int last_msg = read_only ? eng_last_im_start(prompt, n_prompt) : eng_last_message_start(prompt, n_prompt);
    if (last_msg > 0 && last_msg >= e->n_past && last_msg < n_prompt) {
        if (!eng_prefill(e, prompt, e->n_past, last_msg)) return false;
        eng_mark_save(e);
        if (eng_user_turn(e, prompt, n_prompt, last_msg)) eng_rmark_save(e, prompt);
    }
    // remember the last message, to see what the next request does with it
    e->tail_at = -1;
    if (last_msg > 0 && last_msg == e->cm_pos) {
        int gs = n_prompt - 1;
        while (gs > last_msg && prompt[gs] != Q_IM_START) gs--;   // the reply's own <|im_start|>
        if (gs > last_msg) {
            free(e->tail_tok);
            e->tail_n = gs - last_msg;
            e->tail_tok = asterism_malloc(sizeof(int32_t) * (size_t)e->tail_n);
            memcpy(e->tail_tok, prompt + last_msg, sizeof(int32_t) * (size_t)e->tail_n);
            e->tail_at = last_msg;
        }
    }
    if (!eng_prefill(e, prompt, e->n_past, n_prompt - 1)) return false;
    e->pf_opts = NULL;
    eng_checkpoint_save(e);
    return true;
}
