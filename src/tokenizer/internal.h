#ifndef ASTERISM_INTERNAL_BPE_H
#define ASTERISM_INTERNAL_BPE_H

#include "../tokenizer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../json.h"
#include "../util.h"
typedef struct { int32_t a, b, rank, res; } merge_ent;

typedef struct {
    char *key;         // cached pre-token bytes
    uint32_t klen;
    int32_t *ids;
    uint32_t nids;
} cache_ent;

struct tokenizer {
    int n_vocab;
    int split;            // pre-tokenizer: TOK_SPLIT_O200K or TOK_SPLIT_QWEN
    char **piece;
    uint32_t *plen;
    bool *special;
    // piece lookup
    int32_t *vtab;
    uint32_t vmask;
    // merges
    merge_ent *mtab;
    uint32_t mmask;
    int n_merges;
    int32_t *m_a, *m_b, *m_res;
    // added tokens
    int n_added;
    int32_t *added_id;
    char **added_str;
    uint32_t *added_len;
    uint8_t *added_special;
    int32_t byte_tok[256];
    // encode cache
    cache_ent *cache;
    uint32_t cmask, ccount;
};
typedef struct { uint32_t cp; uint16_t f; uint32_t off; } ucp;

// unicode.c
uint16_t bpe_uc_flags(uint32_t cp);
int bpe_utf8_dec(const unsigned char *s, size_t n, uint32_t *cp);
int bpe_match_at_qwen(const ucp *u, int n, int i);
int bpe_match_at(const ucp *u, int n, int i);

// index.c
uint64_t bpe_hbytes(const void *p, size_t n);
void bpe_vtab_build(tokenizer *t);
int bpe_vfind(const tokenizer *t, const char *s, size_t n);
const merge_ent *bpe_mfind(const tokenizer *t, int32_t a, int32_t b);
void bpe_finish_init(tokenizer *t);

#endif
