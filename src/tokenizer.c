// Manage tokenizer lifetime, exports and streaming token decoding.
#define _GNU_SOURCE
#include "tokenizer/internal.h"

tokenizer *tok_create(int n_vocab, const char *const *pieces, const uint32_t *piece_len, int n_merges,
                      const int32_t *merge_a, const int32_t *merge_b, const int32_t *merge_res,
                      int n_added, const int32_t *added_ids, const char *const *added_str, const uint8_t *added_special) {
    tokenizer *t = asterism_calloc(1, sizeof(*t));
    t->n_vocab = n_vocab;
    t->piece = asterism_calloc((size_t)n_vocab, sizeof(char *));
    t->plen = asterism_calloc((size_t)n_vocab, sizeof(uint32_t));
    for (int i = 0; i < n_vocab; i++) {
        if (!pieces[i] || (piece_len[i] == 0 && !pieces[i][0])) continue;
        t->piece[i] = asterism_malloc(piece_len[i] + 1);
        memcpy(t->piece[i], pieces[i], piece_len[i]);
        t->piece[i][piece_len[i]] = 0;
        t->plen[i] = piece_len[i];
    }
    t->n_merges = n_merges;
    t->m_a = asterism_malloc(sizeof(int32_t) * (n_merges + 1));
    t->m_b = asterism_malloc(sizeof(int32_t) * (n_merges + 1));
    t->m_res = asterism_malloc(sizeof(int32_t) * (n_merges + 1));
    memcpy(t->m_a, merge_a, sizeof(int32_t) * n_merges);
    memcpy(t->m_b, merge_b, sizeof(int32_t) * n_merges);
    memcpy(t->m_res, merge_res, sizeof(int32_t) * n_merges);
    t->n_added = n_added;
    t->added_id = asterism_calloc((size_t)n_added + 1, sizeof(int32_t));
    t->added_str = asterism_calloc((size_t)n_added + 1, sizeof(char *));
    t->added_len = asterism_calloc((size_t)n_added + 1, sizeof(uint32_t));
    t->added_special = asterism_calloc((size_t)n_added + 1, 1);
    for (int i = 0; i < n_added; i++) {
        t->added_id[i] = added_ids[i];
        t->added_str[i] = asterism_strdup(added_str[i]);
        t->added_len[i] = (uint32_t)strlen(added_str[i]);
        t->added_special[i] = added_special[i];
    }
    bpe_finish_init(t);
    return t;
}

void tok_free(tokenizer *t) {
    if (!t) return;
    for (int i = 0; i < t->n_vocab; i++) free(t->piece[i]);
    for (int i = 0; i < t->n_added; i++) free(t->added_str[i]);
    for (uint32_t i = 0; i <= t->cmask; i++) { free(t->cache[i].key); free(t->cache[i].ids); }
    free(t->piece); free(t->plen); free(t->special); free(t->vtab); free(t->mtab);
    free(t->m_a); free(t->m_b); free(t->m_res);
    free(t->added_id); free(t->added_str); free(t->added_len); free(t->added_special);
    free(t->cache);
    free(t);
}

void tok_get_export(const tokenizer *t, tok_export *e) {
    e->n_vocab = t->n_vocab;
    e->pieces = (const char **)t->piece;
    e->piece_len = t->plen;
    e->n_merges = t->n_merges;
    e->merge_a = t->m_a;
    e->merge_b = t->m_b;
    e->merge_res = t->m_res;
    e->n_added = t->n_added;
    e->added_ids = t->added_id;
    e->added_str = (const char **)t->added_str;
    e->added_special = t->added_special;
}

int tok_vocab(const tokenizer *t) { return t->n_vocab; }
bool tok_is_special(const tokenizer *t, int id) { return id >= 0 && id < t->n_vocab && t->special[id]; }

const char *tok_piece(const tokenizer *t, int id, size_t *len) {
    if (id < 0 || id >= t->n_vocab || !t->piece[id]) { *len = 0; return ""; }
    *len = t->plen[id];
    return t->piece[id];
}

int tok_find(const tokenizer *t, const char *str) {
    for (int i = 0; i < t->n_added; i++) if (!strcmp(t->added_str[i], str)) return t->added_id[i];
    return bpe_vfind(t, str, strlen(str));
}

size_t tok_stream_push(const tokenizer *t, tok_stream *s, int id, char *out, size_t cap) {
    size_t pl;
    const char *p = tok_piece(t, id, &pl);
    size_t o = 0;
    for (size_t i = 0; i < pl; i++) {
        if (s->npend < (int)sizeof(s->pend)) s->pend[s->npend++] = p[i];
        // flush every complete sequence at the head of pend
        for (;;) {
            if (s->npend == 0) break;
            unsigned char c = (unsigned char)s->pend[0];
            int need = c < 0x80 ? 1 : (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 1;
            if (s->npend < need) break;
            for (int k = 0; k < need && o < cap; k++) out[o++] = s->pend[k];
            memmove(s->pend, s->pend + need, (size_t)(s->npend - need));
            s->npend -= need;
        }
    }
    if (o < cap) out[o] = 0;
    return o;
}

void tok_set_split(tokenizer *t, int split) { t->split = split; }
int tok_get_split(const tokenizer *t) { return t->split; }
