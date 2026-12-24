// Serialize metadata and align tensor data in a new GGUF file.
#define _GNU_SOURCE
#include "internal.h"

static void mput(gguf_writer *w, const void *p, size_t n) {
    if (w->meta_len + n > w->meta_cap) {
        size_t nc = w->meta_cap ? w->meta_cap * 2 : 4096;
        while (nc < w->meta_len + n) nc *= 2;
        w->meta = realloc(w->meta, nc);
        w->meta_cap = nc;
    }
    memcpy(w->meta + w->meta_len, p, n);
    w->meta_len += n;
}
static void mput_u32(gguf_writer *w, uint32_t v) { mput(w, &v, 4); }
static void mput_u64(gguf_writer *w, uint64_t v) { mput(w, &v, 8); }
static void mput_str(gguf_writer *w, const char *s) { uint64_t n = strlen(s); mput_u64(w, n); mput(w, s, n); }
static void mkey(gguf_writer *w, const char *k, uint32_t t) { mput_str(w, k); mput_u32(w, t); w->n_kv++; }

gguf_writer *gguf_writer_new(const char *path, uint64_t alignment) {
    gguf_writer *w = calloc(1, sizeof(*w));
    w->fp = fopen(path, "wb");
    if (!w->fp) { free(w); return NULL; }
    w->alignment = alignment ? alignment : 32;
    w->path = strdup(path);
    gguf_w_u32(w, "general.alignment", (uint32_t)w->alignment);
    return w;
}

void gguf_w_u32(gguf_writer *w, const char *k, uint32_t v) { mkey(w, k, GGUF_T_U32); mput_u32(w, v); }
void gguf_w_i32(gguf_writer *w, const char *k, int32_t v) { mkey(w, k, GGUF_T_I32); mput(w, &v, 4); }
void gguf_w_u64(gguf_writer *w, const char *k, uint64_t v) { mkey(w, k, GGUF_T_U64); mput_u64(w, v); }
void gguf_w_f32(gguf_writer *w, const char *k, float v) { mkey(w, k, GGUF_T_F32); mput(w, &v, 4); }
void gguf_w_bool(gguf_writer *w, const char *k, bool v) { mkey(w, k, GGUF_T_BOOL); uint8_t b = v; mput(w, &b, 1); }
void gguf_w_str(gguf_writer *w, const char *k, const char *v) { mkey(w, k, GGUF_T_STR); mput_str(w, v); }
void gguf_w_arr_str(gguf_writer *w, const char *k, const char *const *v, uint64_t n) {
    mkey(w, k, GGUF_T_ARR); mput_u32(w, GGUF_T_STR); mput_u64(w, n);
    for (uint64_t i = 0; i < n; i++) mput_str(w, v[i] ? v[i] : "");
}
void gguf_w_arr_i32(gguf_writer *w, const char *k, const int32_t *v, uint64_t n) {
    mkey(w, k, GGUF_T_ARR); mput_u32(w, GGUF_T_I32); mput_u64(w, n); mput(w, v, n * 4);
}
void gguf_w_arr_f32(gguf_writer *w, const char *k, const float *v, uint64_t n) {
    mkey(w, k, GGUF_T_ARR); mput_u32(w, GGUF_T_F32); mput_u64(w, n); mput(w, v, n * 4);
}
void gguf_w_arr_i64(gguf_writer *w, const char *k, const int64_t *v, uint64_t n) {
    mkey(w, k, GGUF_T_ARR); mput_u32(w, GGUF_T_I64); mput_u64(w, n); mput(w, v, n * 8);
}
void gguf_w_arr_u8(gguf_writer *w, const char *k, const uint8_t *v, uint64_t n) {
    mkey(w, k, GGUF_T_ARR); mput_u32(w, GGUF_T_U8); mput_u64(w, n); mput(w, v, n);
}

void gguf_w_tensor(gguf_writer *w, const char *name, uint32_t type, uint32_t n_dims, const uint64_t *ne, uint64_t nbytes) {
    if (w->n_t == w->cap_t) {
        w->cap_t = w->cap_t ? w->cap_t * 2 : 256;
        w->t = realloc(w->t, w->cap_t * sizeof(*w->t));
    }
    gguf_wtensor *t = &w->t[w->n_t++];
    memset(t, 0, sizeof(*t));
    t->name = strdup(name);
    t->type = type;
    t->n_dims = n_dims;
    for (uint32_t d = 0; d < n_dims; d++) t->ne[d] = ne[d];
    t->nbytes = nbytes;
}

static bool pad_to(FILE *fp, uint64_t pos, uint64_t align) {
    static const uint8_t zeros[4096];
    uint64_t target = (pos + align - 1) / align * align;
    while (pos < target) {
        uint64_t n = target - pos;
        if (n > sizeof(zeros)) n = sizeof(zeros);
        if (fwrite(zeros, 1, n, fp) != n) return false;
        pos += n;
    }
    return true;
}

bool gguf_w_header(gguf_writer *w) {
    uint64_t off = 0;
    for (uint64_t i = 0; i < w->n_t; i++) {
        w->t[i].offset = off;
        off += (w->t[i].nbytes + w->alignment - 1) / w->alignment * w->alignment;
    }
    uint32_t magic = GGUF_MAGIC, ver = 3;
    fwrite(&magic, 4, 1, w->fp);
    fwrite(&ver, 4, 1, w->fp);
    fwrite(&w->n_t, 8, 1, w->fp);
    fwrite(&w->n_kv, 8, 1, w->fp);
    fwrite(w->meta, 1, w->meta_len, w->fp);
    uint64_t pos = 24 + w->meta_len;
    for (uint64_t i = 0; i < w->n_t; i++) {
        gguf_wtensor *t = &w->t[i];
        uint64_t n = strlen(t->name);
        fwrite(&n, 8, 1, w->fp);
        fwrite(t->name, 1, n, w->fp);
        fwrite(&t->n_dims, 4, 1, w->fp);
        fwrite(t->ne, 8, t->n_dims, w->fp);
        fwrite(&t->type, 4, 1, w->fp);
        fwrite(&t->offset, 8, 1, w->fp);
        pos += 8 + n + 4 + 8ull * t->n_dims + 4 + 8;
    }
    if (!pad_to(w->fp, pos, w->alignment)) return false;
    w->data_start = (pos + w->alignment - 1) / w->alignment * w->alignment;
    return !ferror(w->fp);
}

bool gguf_w_data(gguf_writer *w, const void *data, uint64_t nbytes) {
    if (w->next_tensor >= w->n_t) return false;
    if (fwrite(data, 1, nbytes, w->fp) != nbytes) return false;
    w->written += nbytes;
    return true;
}

bool gguf_w_tensor_done(gguf_writer *w) {
    gguf_wtensor *t = &w->t[w->next_tensor];
    uint64_t expect_end = t->offset + t->nbytes;
    if (w->written != expect_end) {
        fprintf(stderr, "gguf writer: tensor %s wrote %llu bytes, declared %llu\n", t->name,
                (unsigned long long)(w->written - t->offset), (unsigned long long)t->nbytes);
        return false;
    }
    if (!pad_to(w->fp, w->written, w->alignment)) return false;
    w->written = (w->written + w->alignment - 1) / w->alignment * w->alignment;
    w->next_tensor++;
    return true;
}

bool gguf_writer_close(gguf_writer *w) {
    bool ok = w->next_tensor == w->n_t && !ferror(w->fp);
    if (fclose(w->fp) != 0) ok = false;
    for (uint64_t i = 0; i < w->n_t; i++) free(w->t[i].name);
    free(w->t);
    free(w->meta);
    free(w->path);
    free(w);
    return ok;
}

const char *gguf_type_name(uint32_t t) {
    static const char *names[] = {"F32", "F16", "Q4_0", "Q4_1", "?", "?", "Q5_0", "Q5_1", "Q8_0", "Q8_1",
                                  "Q2_K", "Q3_K", "Q4_K", "Q5_K", "Q6_K", "Q8_K", "IQ2_XXS", "IQ2_XS",
                                  "IQ3_XXS", "IQ1_S", "IQ4_NL", "IQ3_S", "IQ2_S", "IQ4_XS", "I8", "I16",
                                  "I32", "I64", "F64", "IQ1_M", "BF16"};
    if (t < sizeof(names) / sizeof(names[0])) return names[t];
    return "asterism";
}
