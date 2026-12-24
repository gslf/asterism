// Build and query the vocabulary and merge hash tables.
#define _GNU_SOURCE
#include "internal.h"

uint64_t bpe_hbytes(const void *p, size_t n) {
    const unsigned char *s = p;
    uint64_t h = 1469598103934665603ull;
    for (size_t i = 0; i < n; i++) { h ^= s[i]; h *= 1099511628211ull; }
    return h ^ (h >> 29);
}

static uint64_t hpair(uint32_t a, uint32_t b) {
    uint64_t x = ((uint64_t)a << 32) | b;
    x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ull; x ^= x >> 33;
    return x;
}

void bpe_vtab_build(tokenizer *t) {
    uint32_t sz = 1;
    while (sz < (uint32_t)t->n_vocab * 2) sz <<= 1;
    t->vmask = sz - 1;
    t->vtab = asterism_malloc(sizeof(int32_t) * sz);
    for (uint32_t i = 0; i < sz; i++) t->vtab[i] = -1;
    for (int id = 0; id < t->n_vocab; id++) {
        if (!t->piece[id]) continue;
        uint32_t h = (uint32_t)bpe_hbytes(t->piece[id], t->plen[id]) & t->vmask;
        bool dup = false;
        while (t->vtab[h] >= 0) {
            int o = t->vtab[h];
            if (t->plen[o] == t->plen[id] && !memcmp(t->piece[o], t->piece[id], t->plen[id])) { dup = true; break; }
            h = (h + 1) & t->vmask;
        }
        if (!dup) t->vtab[h] = id;
    }
}

int bpe_vfind(const tokenizer *t, const char *s, size_t n) {
    uint32_t h = (uint32_t)bpe_hbytes(s, n) & t->vmask;
    while (t->vtab[h] >= 0) {
        int id = t->vtab[h];
        if (t->plen[id] == n && !memcmp(t->piece[id], s, n)) return id;
        h = (h + 1) & t->vmask;
    }
    return -1;
}

static void mtab_build(tokenizer *t) {
    uint32_t sz = 1;
    while (sz < (uint32_t)t->n_merges * 2 + 2) sz <<= 1;
    t->mmask = sz - 1;
    t->mtab = asterism_malloc(sizeof(merge_ent) * sz);
    for (uint32_t i = 0; i < sz; i++) t->mtab[i].a = -1;
    for (int r = 0; r < t->n_merges; r++) {
        uint32_t h = (uint32_t)hpair((uint32_t)t->m_a[r], (uint32_t)t->m_b[r]) & t->mmask;
        bool dup = false;
        while (t->mtab[h].a >= 0) {
            if (t->mtab[h].a == t->m_a[r] && t->mtab[h].b == t->m_b[r]) { dup = true; break; }
            h = (h + 1) & t->mmask;
        }
        if (!dup) t->mtab[h] = (merge_ent){t->m_a[r], t->m_b[r], r, t->m_res[r]};
    }
}

const merge_ent *bpe_mfind(const tokenizer *t, int32_t a, int32_t b) {
    uint32_t h = (uint32_t)hpair((uint32_t)a, (uint32_t)b) & t->mmask;
    while (t->mtab[h].a >= 0) {
        if (t->mtab[h].a == a && t->mtab[h].b == b) return &t->mtab[h];
        h = (h + 1) & t->mmask;
    }
    return NULL;
}

void bpe_finish_init(tokenizer *t) {
    bpe_vtab_build(t);
    mtab_build(t);
    for (int b = 0; b < 256; b++) {
        char c = (char)b;
        t->byte_tok[b] = bpe_vfind(t, &c, 1);
    }
    t->special = asterism_calloc((size_t)t->n_vocab, 1);
    for (int i = 0; i < t->n_added; i++)
        if (t->added_id[i] >= 0 && t->added_id[i] < t->n_vocab) t->special[t->added_id[i]] = t->added_special[i];
    t->cmask = (1u << 16) - 1;
    t->cache = asterism_calloc(t->cmask + 1, sizeof(cache_ent));
}
