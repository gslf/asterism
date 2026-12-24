// Retain reusable prompt prefixes in memory.
#define _GNU_SOURCE
#include "internal.h"

// Prefix snapshots. Chat clients, agent harnesses above all, resend the same opening (instructions and tools in the
// system block) with every request while the rest of the prompt changes; requests of another shape may come in
// between. The recurrent state cannot be rewound to the end of that opening, so it is saved there with the attention
// entries before it, and restored by any later request that starts with the same tokens.
void eng_psnap_free(q_psnap *s) {
    if (!s->tok) return;
    eng_rec_free(&s->rec);
    free(s->tok); free(s->x); free(s->k); free(s->v); free(s->ik); free(s->bk);
    memset(s, 0, sizeof(*s));
}

// End of the opening: just after the first <|im_end|>, when it is long enough to be worth a snapshot.
int eng_psnap_boundary(const asterism_engine *e, const int32_t *prompt, int n_prompt) {
    if (!e->n_psnap) return 0;
    for (int i = 0; i < n_prompt && i < Q_PSNAP_LEN; i++)
        if (prompt[i] == Q_IM_END) return i + 1 >= Q_PSNAP_MIN ? i + 1 : 0;
    return 0;
}

// The longest snapshot that is a prefix of the prompt and leaves its last token to evaluate.
static q_psnap *eng_psnap_find(asterism_engine *e, const int32_t *prompt, int n_prompt) {
    q_psnap *best = NULL;
    for (int i = 0; i < e->n_psnap; i++) {
        q_psnap *s = &e->psnap[i];
        if (s->n > 0 && s->n < n_prompt && (!best || s->n > best->n) &&
            !memcmp(s->tok, prompt, sizeof(int32_t) * (size_t)s->n))
            best = s;
    }
    return best;
}

// copy attention entries [0, n) between the cache (rows of ctx) and a snapshot (rows of n)
static void psnap_kv(asterism_engine *e, q_psnap *s, bool save) {
    const size_t n = (size_t)s->n, ctx = (size_t)e->ctx, nb = n / Q_IDX_BLOCK, cb = ctx / Q_IDX_BLOCK;
    for (size_t a = 0; a < N_ATT; a++) {
        uint16_t *ck = e->st.k + a * ctx * Q_KV, *cv = e->st.v + a * ctx * Q_KV, *sk = s->k + a * n * Q_KV, *sv = s->v + a * n * Q_KV;
        float *cik = e->st.ik + a * ctx * Q_IDX_HD, *sik = s->ik + a * n * Q_IDX_HD;
        float *cbk = e->st.bk + a * cb * Q_IDX_HD, *sbk = s->bk + a * nb * Q_IDX_HD;
        memcpy(save ? sk : ck, save ? ck : sk, sizeof(uint16_t) * n * Q_KV);
        memcpy(save ? sv : cv, save ? cv : sv, sizeof(uint16_t) * n * Q_KV);
        memcpy(save ? sik : cik, save ? cik : sik, sizeof(float) * n * Q_IDX_HD);
        memcpy(save ? sbk : cbk, save ? cbk : sbk, sizeof(float) * nb * Q_IDX_HD);  // complete blocks only
    }
}

// Save the current state, at the end of the opening prompt[0, n_past), in a free or the least recently used slot.
void eng_psnap_save(asterism_engine *e, const int32_t *prompt) {
    const int n = e->n_past;
    if (use_mtp(e) && e->mtp_valid != n - 1) return;  // MTP cache incomplete: a restore would turn MTP off
    q_psnap *s = &e->psnap[0];
    for (int i = 0; i < e->n_psnap; i++) {
        q_psnap *c = &e->psnap[i];
        if (c->n == n && !memcmp(c->tok, prompt, sizeof(int32_t) * (size_t)n)) { s = c; goto touch; }
        if (c->used < s->used) s = c;  // empty slots have used == 0
    }
    eng_psnap_free(s);
    const size_t nn = (size_t)n;
    s->tok = asterism_malloc(sizeof(int32_t) * nn);
    eng_rec_alloc(&s->rec);
    s->x = asterism_malloc(sizeof(float) * Q_HCW);
    s->k = asterism_malloc(sizeof(uint16_t) * N_ATT * nn * Q_KV);
    s->v = asterism_malloc(sizeof(uint16_t) * N_ATT * nn * Q_KV);
    s->ik = asterism_malloc(sizeof(float) * N_ATT * nn * Q_IDX_HD);
    s->bk = asterism_malloc(sizeof(float) * N_ATT * (nn / Q_IDX_BLOCK + 1) * Q_IDX_HD);
    s->n = n;
    memcpy(s->tok, prompt, sizeof(int32_t) * nn);
    eng_rec_copy(&s->rec, &e->st);
    memcpy(s->x, e->x_last, sizeof(float) * Q_HCW);
    s->mtp_valid = e->mtp_valid;
    psnap_kv(e, s, true);
    eng_dsnap_write(e, s->tok, s->n, &s->rec, s->x, s->mtp_valid, s);
touch:
    s->used = ++e->psnap_clock;
}

// Resume at the end of a snapshot. The attention entries are copied back unless the cache still holds them (`keep`:
// tokens the cache shares with the prompt).
static void eng_psnap_restore(asterism_engine *e, q_psnap *s, int keep) {
    eng_rec_copy(&e->st, &s->rec);
    memcpy(e->x_last, s->x, sizeof(float) * Q_HCW);
    if (keep < s->n) {
        psnap_kv(e, s, false);
        memcpy(e->hist, s->tok, sizeof(int32_t) * (size_t)s->n);
    }
    e->n_past = s->n;
    e->mtp_valid = s->mtp_valid;
    e->ck_pos = e->cm_pos = -1;  // the checkpoints belong to the sequence just replaced
    s->used = ++e->psnap_clock;
    s->hits++;
}

// Continue a matched prefix or restore the deepest valid checkpoint before prefill.
void eng_resume_prompt(asterism_engine *e, const int32_t *prompt, int n_prompt, gen_result *res) {
    int keep = 0;
    while (keep < e->n_past && keep < n_prompt && e->hist[keep] == prompt[keep]) keep++;
    const bool cont = keep == e->n_past && keep < n_prompt;
    const bool ck_ok = e->ck_pos >= 0 && e->ck_pos <= keep && e->ck_pos < n_prompt;
    const bool cm_ok = e->cm_pos > 0 && e->cm_pos <= keep && e->cm_pos < n_prompt;
    int resume = cont ? e->n_past : 0;
    if (!cont && ck_ok) resume = e->ck_pos;
    if (!cont && cm_ok && e->cm_pos > resume) resume = e->cm_pos;
    // what did this client do with the last message of its previous prompt: resend it, or replace it?
    if (e->tail_at > 0 && e->tail_n > 0 && keep >= e->tail_at) {
        e->tail_replaced = !(n_prompt >= e->tail_at + e->tail_n &&
                             !memcmp(prompt + e->tail_at, e->tail_tok, sizeof(int32_t) * (size_t)e->tail_n));
        e->tail_known = true;
    }
    if (e->ahead_from >= 0) {            // the engine read ahead while idle: was it right?
        if (cont) { e->ahead_hits++; e->ahead_used += (uint64_t)(e->ahead_to - e->ahead_from); res->realigned = e->ahead_to - e->ahead_from; }
        e->ahead_from = -1;
    }
    res->seq = ++e->seq;
    q_psnap *ps = eng_psnap_find(e, prompt, n_prompt);
    // leaving a conversation for another one: keep where it stood, then look on disk for the new one's state
    if (e->cm_pos > 0 && keep < e->cm_pos) eng_dsnap_save_mark(e);
    // an earlier message edited, or a branch: the start of a user message the cache still holds
    const q_rmark *rm = cont ? NULL : eng_rmark_find(e, prompt, keep, ps && ps->n > resume ? ps->n : resume);
    const int beyond = rm ? rm->n : ps && ps->n > resume ? ps->n : resume;
    q_psnap *ds = cont && e->n_past > 0 ? NULL : eng_dsnap_find(e, prompt, n_prompt, beyond);
    if (ds) {
        eng_psnap_restore(e, ds, keep);
        eng_psnap_free(ds);
        free(ds);
    } else if (rm && eng_rmark_restore(e, prompt, rm)) {
    } else if (ps && ps->n > resume) eng_psnap_restore(e, ps, keep);
    else if (!cont) {
        if (resume > 0 && resume == e->cm_pos && cm_ok) eng_mark_restore(e);
        else if (ck_ok) eng_checkpoint_restore(e);
        else q_state_reset(e);
    }
    if (use_mtp(e) && e->n_past > 0 && e->mtp_valid != e->n_past - 1) q_state_reset(e);  // regain the MTP cache
    res->cached_tokens = e->n_past;
}
