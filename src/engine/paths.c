// Select per-model cache paths and load tokenizer metadata.
#define _GNU_SOURCE
#include "internal.h"

// Per-model warm-start file: scores of one model must never seed another one.
void eng_cache_mkdir(const char *path) {
#ifdef _WIN32
    _mkdir(path);
#else
    mkdir(path, 0755);
#endif
}

bool eng_cache_directory(char *out, size_t cap) {
#ifdef _WIN32
    const char *home = getenv("LOCALAPPDATA");
    if (!home) return false;
    snprintf(out, cap, "%s/asterism", home);
#else
    const char *home = getenv("HOME");
    if (!home) return false;
    snprintf(out, cap, "%s/.cache", home);
    eng_cache_mkdir(out);
    snprintf(out, cap, "%s/.cache/asterism", home);
#endif
    eng_cache_mkdir(out);
    return true;
}

const char *eng_model_basename(const char *path) {
    const char *base = strrchr(path, '/');
#ifdef _WIN32
    const char *back = strrchr(path, '\\');
    if (back && (!base || back > base)) base = back;
#endif
    return base ? base + 1 : path;
}

const char *eng_hotlist_path(const char *opt, const char *model, uint64_t size) {
    static char hot[1024];
    if (!opt || !*opt || !strcmp(opt, "off")) return NULL;
    if (strcmp(opt, "auto")) return opt;
    char dir[600];
    if (!eng_cache_directory(dir, sizeof(dir))) return NULL;
    snprintf(hot, sizeof(hot), "%s/%s.%llu.scores", dir, eng_model_basename(model), (unsigned long long)size);
    return hot;
}

int eng_build_tokenizer(asterism_engine *e) {
    gguf_file *g = e->g;
    const gguf_kv *pb = gguf_find_kv(g, "tokenizer.piece_bytes"), *pl = gguf_find_kv(g, "tokenizer.piece_len");
    const gguf_kv *ma = gguf_find_kv(g, "tokenizer.merge_a"), *mb = gguf_find_kv(g, "tokenizer.merge_b"),
                  *mr = gguf_find_kv(g, "tokenizer.merge_res");
    const gguf_kv *ai = gguf_find_kv(g, "tokenizer.added_ids"), *as = gguf_find_kv(g, "tokenizer.added_str"),
                  *asp = gguf_find_kv(g, "tokenizer.added_special");
    if (!pb || !pl || !ma || !mb || !mr || !ai || !as || !asp) return -1;
    int nv = (int)pl->arr_n;
    const int32_t *lens = (const int32_t *)pl->data;
    const char **pieces = asterism_calloc((size_t)nv, sizeof(char *));
    uint32_t *plen = asterism_calloc((size_t)nv, sizeof(uint32_t));
    const char *blob = (const char *)pb->data;
    uint64_t off = 0;
    for (int i = 0; i < nv; i++) {
        if (lens[i] < 0) continue;
        pieces[i] = blob + off;
        plen[i] = (uint32_t)lens[i];
        off += (uint64_t)lens[i];
    }
    int na = (int)ai->arr_n;
    const char **astr = asterism_calloc((size_t)na + 1, sizeof(char *));
    char **owned = asterism_calloc((size_t)na + 1, sizeof(char *));
    const uint8_t *p = as->data;
    for (int i = 0; i < na; i++) {
        const char *s;
        uint64_t n = gguf_arr_next_str(&p, &s);
        owned[i] = asterism_malloc(n + 1);
        memcpy(owned[i], s, n);
        owned[i][n] = 0;
        astr[i] = owned[i];
    }
    e->tok = tok_create(nv, pieces, plen, (int)ma->arr_n, (const int32_t *)ma->data, (const int32_t *)mb->data,
                        (const int32_t *)mr->data, na, (const int32_t *)ai->data, astr, (const uint8_t *)asp->data);
    tok_set_split(e->tok, (int)gguf_get_int(g, "tokenizer.split", TOK_SPLIT_QWEN));
    for (int i = 0; i < na; i++) free(owned[i]);
    free(owned);
    free(astr);
    free(pieces);
    free(plen);
    return 0;
}
