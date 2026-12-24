// Allocate sequence state and checkpoint recurrent values before rewinding.
#define _GNU_SOURCE
#include "internal.h"

void eng_rec_alloc(q_state *q) {
    q->S = asterism_mmap_anon(S_FLOATS * 4, true);
    q->conv = asterism_mmap_anon(CONV_FLOATS * 4, false);
    q->ple_conv = asterism_mmap_anon(PLE_FLOATS * 4, false);
}

void eng_rec_free(q_state *q) {
    asterism_munmap(q->S, S_FLOATS * 4);
    asterism_munmap(q->conv, CONV_FLOATS * 4);
    asterism_munmap(q->ple_conv, PLE_FLOATS * 4);
}

void eng_rec_copy(q_state *dst, const q_state *src) {
    memcpy(dst->S, src->S, S_FLOATS * 4);
    memcpy(dst->conv, src->conv, CONV_FLOATS * 4);
    memcpy(dst->ple_conv, src->ple_conv, PLE_FLOATS * 4);
}

void eng_state_alloc(asterism_engine *e) {
    q_state *st = &e->st;
    const size_t ctx = (size_t)e->ctx;
    eng_rec_alloc(st);
    // pages are touched lazily: an unused context or MTP layer costs no memory
    st->k = asterism_mmap_anon((size_t)N_ATT * ctx * Q_KV * 2, true);
    st->v = asterism_mmap_anon((size_t)N_ATT * ctx * Q_KV * 2, true);
    st->ik = asterism_mmap_anon((size_t)N_ATT * ctx * Q_IDX_HD * 4, true);
    st->bk = asterism_mmap_anon((size_t)N_ATT * (ctx / Q_IDX_BLOCK) * Q_IDX_HD * 4, true);
    eng_rec_alloc(&e->ck);
    for (int i = 0; i < Q_SPEC_MAX; i++) eng_rec_alloc(&e->snap[i]);
    e->ck_x = asterism_aligned(64, sizeof(float) * Q_HCW);
    eng_rec_alloc(&e->cm);
    e->cm_x = asterism_aligned(64, sizeof(float) * Q_HCW);
    e->cm_pos = -1;
    e->x_last = asterism_aligned(64, sizeof(float) * Q_HCW);
    e->Xm = asterism_aligned(64, sizeof(float) * (size_t)Q_MAX_T * Q_HCW);
    e->ck_pos = -1;
    e->hist = asterism_malloc(sizeof(int32_t) * ctx);
    e->n_psnap = e->opt.prefix_cache < 0 ? 0 : e->opt.prefix_cache > Q_PSNAP_MAX ? Q_PSNAP_MAX : e->opt.prefix_cache;
    const size_t psnap_len = ctx < Q_PSNAP_LEN ? ctx : Q_PSNAP_LEN;
    e->state_bytes = (3 + Q_SPEC_MAX + (size_t)e->n_psnap) * (S_FLOATS + CONV_FLOATS + PLE_FLOATS) * 4 +
                     (size_t)N_ATT * (ctx + (size_t)e->n_psnap * psnap_len) * (2 * Q_KV * 2 + Q_IDX_HD * 4 + Q_IDX_HD);
}

void eng_state_free(asterism_engine *e) {
    q_state *st = &e->st;
    const size_t ctx = (size_t)e->ctx;
    eng_rec_free(st);
    asterism_munmap(st->k, (size_t)N_ATT * ctx * Q_KV * 2);
    asterism_munmap(st->v, (size_t)N_ATT * ctx * Q_KV * 2);
    asterism_munmap(st->ik, (size_t)N_ATT * ctx * Q_IDX_HD * 4);
    asterism_munmap(st->bk, (size_t)N_ATT * (ctx / Q_IDX_BLOCK) * Q_IDX_HD * 4);
    eng_rec_free(&e->ck);
    for (int i = 0; i < Q_SPEC_MAX; i++) eng_rec_free(&e->snap[i]);
    for (int i = 0; i < Q_PSNAP_MAX; i++) eng_psnap_free(&e->psnap[i]);
    asterism_aligned_free(e->ck_x);
    eng_rec_free(&e->cm);
    asterism_aligned_free(e->cm_x);
    asterism_aligned_free(e->x_last);
    asterism_aligned_free(e->Xm);
    free(e->hist);
    free(e->tail_tok);
}

// The attention caches are positional (entries below a position stay valid when the sequence is rewound there);
// the recurrent state is not, so it is saved before the last prompt token and restored to rewind.
void eng_checkpoint_save(asterism_engine *e) {
    eng_rec_copy(&e->ck, &e->st);
    memcpy(e->ck_x, e->x_last, sizeof(float) * Q_HCW);
    e->ck_pos = e->n_past;
}

// The same at the start of the prompt's last message. Agent harnesses rewrite a trailing status message every round
// while the rest only grows: the next round resumes here instead of at the opening.
int eng_last_message_start(const int32_t *prompt, int n_prompt) {
    for (int i = n_prompt - 1, seen = 0; i >= 0; i--)
        if (prompt[i] == Q_IM_START && seen++) return i;  // the last <|im_start|> opens the reply
    return -1;
}

int eng_last_im_start(const int32_t *prompt, int n_prompt) {
    for (int i = n_prompt - 1; i >= 0; i--)
        if (prompt[i] == Q_IM_START) return i;
    return -1;
}

void eng_mark_save(asterism_engine *e) {
    eng_rec_copy(&e->cm, &e->st);
    memcpy(e->cm_x, e->x_last, sizeof(float) * Q_HCW);
    e->cm_pos = e->n_past;
}

void eng_mark_restore(asterism_engine *e) {
    eng_rec_copy(&e->st, &e->cm);
    memcpy(e->x_last, e->cm_x, sizeof(float) * Q_HCW);
    e->n_past = e->cm_pos;
    if (e->mtp_valid > e->cm_pos - 1) e->mtp_valid = e->cm_pos > 0 ? e->cm_pos - 1 : 0;
}

void eng_checkpoint_restore(asterism_engine *e) {
    eng_rec_copy(&e->st, &e->ck);
    memcpy(e->x_last, e->ck_x, sizeof(float) * Q_HCW);
    e->n_past = e->ck_pos;
    // MTP slot p needs the token at p + 1: slots from ck_pos - 1 on are recomputed
    if (e->mtp_valid > e->ck_pos - 1) e->mtp_valid = e->ck_pos > 0 ? e->ck_pos - 1 : 0;
}
