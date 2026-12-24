// Map GGUF files and validate their tensor and metadata ranges.
#define _GNU_SOURCE
#include "gguf/internal.h"

typedef struct {
    const uint8_t *p, *end;
    bool ok;
} rd;

static uint64_t rd_u64(rd *r) {
    if (r->end - r->p < 8) { r->ok = false; return 0; }
    uint64_t v; memcpy(&v, r->p, 8); r->p += 8; return v;
}
static uint32_t rd_u32(rd *r) {
    if (r->end - r->p < 4) { r->ok = false; return 0; }
    uint32_t v; memcpy(&v, r->p, 4); r->p += 4; return v;
}
static char *rd_str(rd *r) {
    uint64_t n = rd_u64(r);
    if (!r->ok || (uint64_t)(r->end - r->p) < n) { r->ok = false; return NULL; }
    char *s = malloc(n + 1);
    memcpy(s, r->p, n);
    s[n] = 0;
    r->p += n;
    return s;
}

static size_t scalar_size(uint32_t t) {
    switch (t) {
    case GGUF_T_U8: case GGUF_T_I8: case GGUF_T_BOOL: return 1;
    case GGUF_T_U16: case GGUF_T_I16: return 2;
    case GGUF_T_U32: case GGUF_T_I32: case GGUF_T_F32: return 4;
    case GGUF_T_U64: case GGUF_T_I64: case GGUF_T_F64: return 8;
    default: return 0;
    }
}

static bool skip_value(rd *r, uint32_t t) {
    if (t == GGUF_T_STR) {
        uint64_t n = rd_u64(r);
        if (!r->ok || (uint64_t)(r->end - r->p) < n) return r->ok = false;
        r->p += n;
        return true;
    }
    if (t == GGUF_T_ARR) {
        uint32_t at = rd_u32(r);
        uint64_t n = rd_u64(r);
        if (!r->ok) return false;
        if (at == GGUF_T_STR || at == GGUF_T_ARR) {
            for (uint64_t i = 0; i < n; i++) if (!skip_value(r, at)) return false;
            return true;
        }
        size_t es = scalar_size(at);
        if (!es || (uint64_t)(r->end - r->p) / es < n) return r->ok = false;
        r->p += es * n;
        return true;
    }
    size_t es = scalar_size(t);
    if (!es || (size_t)(r->end - r->p) < es) return r->ok = false;
    r->p += es;
    return true;
}

static int cmp_off(const void *a, const void *b) {
    const gguf_tensor *x = *(const gguf_tensor *const *)a, *y = *(const gguf_tensor *const *)b;
    return x->offset < y->offset ? -1 : x->offset > y->offset;
}

gguf_file *gguf_open(const char *path, char *err, size_t errlen) {
    int fd = open(path, O_RDONLY | ASTERISM_BINARY);
    if (fd < 0) { snprintf(err, errlen, "open %s: %s", path, strerror(errno)); return NULL; }
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 24) {
        snprintf(err, errlen, "short or unreadable GGUF header"); close(fd); return NULL;
    }
#ifdef _WIN32
    HANDLE mapping = CreateFileMappingW((HANDLE)_get_osfhandle(fd), NULL, PAGE_READONLY, 0, 0, NULL);
    uint8_t *map = mapping ? MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0) : NULL;
    if (mapping) CloseHandle(mapping);
    if (!map) { snprintf(err, errlen, "cannot map GGUF file"); close(fd); return NULL; }
#else
    uint8_t *map = mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, fd, 0);
    if (map == MAP_FAILED) { snprintf(err, errlen, "mmap: %s", strerror(errno)); close(fd); return NULL; }
    // Header and metadata are read sequentially once; weights are accessed with explicit policies later.
    madvise(map, st.st_size, MADV_RANDOM);
#endif

    gguf_file *g = calloc(1, sizeof(*g));
    g->fd = fd; g->map = map; g->size = st.st_size; g->path = strdup(path);
    rd r = {.p = map, .end = map + st.st_size, .ok = true};
    if (rd_u32(&r) != GGUF_MAGIC) { snprintf(err, errlen, "not a GGUF file"); goto fail; }
    g->version = rd_u32(&r);
    if (g->version < 2 || g->version > 3) { snprintf(err, errlen, "unsupported GGUF version %u", g->version); goto fail; }
    g->n_tensors = rd_u64(&r);
    g->n_kv = rd_u64(&r);
    if (!r.ok || g->n_kv > (1u << 24) || g->n_tensors > (1u << 24)) { snprintf(err, errlen, "bad header"); goto fail; }
    g->kv = calloc(g->n_kv ? g->n_kv : 1, sizeof(gguf_kv));
    g->alignment = 32;
    for (uint64_t i = 0; i < g->n_kv; i++) {
        gguf_kv *kv = &g->kv[i];
        kv->key = rd_str(&r);
        kv->type = rd_u32(&r);
        if (!r.ok) { snprintf(err, errlen, "truncated metadata"); goto fail; }
        kv->data = r.p;
        if (kv->type == GGUF_T_STR) {
            kv->s = rd_str(&r);
        } else if (kv->type == GGUF_T_ARR) {
            const uint8_t *start = r.p;
            kv->arr_type = rd_u32(&r);
            kv->arr_n = rd_u64(&r);
            kv->data = r.p;
            r.p = start;
            if (!skip_value(&r, GGUF_T_ARR)) { snprintf(err, errlen, "bad array %s", kv->key); goto fail; }
        } else {
            size_t es = scalar_size(kv->type);
            if (!es) { snprintf(err, errlen, "bad kv type"); goto fail; }
            uint64_t u = 0;
            memcpy(&u, r.p, es);
            switch (kv->type) {
            case GGUF_T_I8: kv->v.i = (int8_t)u; break;
            case GGUF_T_I16: kv->v.i = (int16_t)u; break;
            case GGUF_T_I32: kv->v.i = (int32_t)u; break;
            case GGUF_T_I64: kv->v.i = (int64_t)u; break;
            case GGUF_T_F32: { float f; memcpy(&f, r.p, 4); kv->v.f = f; break; }
            case GGUF_T_F64: { double f; memcpy(&f, r.p, 8); kv->v.f = f; break; }
            case GGUF_T_BOOL: kv->v.b = u != 0; break;
            default: kv->v.u = u; break;
            }
            r.p += es;
        }
        if (!r.ok) { snprintf(err, errlen, "truncated metadata"); goto fail; }
        if (!strcmp(kv->key, "general.alignment")) g->alignment = kv->v.u ? kv->v.u : 32;
    }
    g->tensors = calloc(g->n_tensors ? g->n_tensors : 1, sizeof(gguf_tensor));
    for (uint64_t i = 0; i < g->n_tensors; i++) {
        gguf_tensor *t = &g->tensors[i];
        t->name = rd_str(&r);
        t->n_dims = rd_u32(&r);
        if (t->n_dims > 4) { snprintf(err, errlen, "tensor %s has %u dims", t->name, t->n_dims); goto fail; }
        for (int d = 0; d < 4; d++) t->ne[d] = 1;
        for (uint32_t d = 0; d < t->n_dims; d++) t->ne[d] = rd_u64(&r);
        t->type = rd_u32(&r);
        t->offset = rd_u64(&r);
        if (!r.ok) { snprintf(err, errlen, "truncated tensor info"); goto fail; }
    }
    uint64_t hdr = (uint64_t)(r.p - map);
    g->data_offset = (hdr + g->alignment - 1) / g->alignment * g->alignment;
    // derive byte sizes from offsets
    gguf_tensor **ord = malloc(sizeof(gguf_tensor *) * (g->n_tensors + 1));
    for (uint64_t i = 0; i < g->n_tensors; i++) ord[i] = &g->tensors[i];
    qsort(ord, g->n_tensors, sizeof(*ord), cmp_off);
    for (uint64_t i = 0; i < g->n_tensors; i++) {
        uint64_t end = i + 1 < g->n_tensors ? ord[i + 1]->offset : g->size - g->data_offset;
        ord[i]->nbytes = end - ord[i]->offset;
        ord[i]->data = map + g->data_offset + ord[i]->offset;
        if (g->data_offset + ord[i]->offset > g->size) { free(ord); snprintf(err, errlen, "tensor beyond EOF"); goto fail; }
    }
    free(ord);
    return g;
fail:
    gguf_close(g);
    return NULL;
}

void gguf_close(gguf_file *g) {
    if (!g) return;
    for (uint64_t i = 0; i < g->n_kv && g->kv; i++) { free(g->kv[i].key); free(g->kv[i].s); }
    for (uint64_t i = 0; i < g->n_tensors && g->tensors; i++) free(g->tensors[i].name);
    free(g->kv);
    free(g->tensors);
#ifdef _WIN32
    if (g->map) UnmapViewOfFile(g->map);
#else
    if (g->map) munmap(g->map, g->size);
#endif
    if (g->fd >= 0) close(g->fd);
    free(g->path);
    free(g);
}

const gguf_kv *gguf_find_kv(const gguf_file *g, const char *key) {
    for (uint64_t i = 0; i < g->n_kv; i++)
        if (g->kv[i].key && !strcmp(g->kv[i].key, key)) return &g->kv[i];
    return NULL;
}

const gguf_tensor *gguf_find_tensor(const gguf_file *g, const char *name) {
    for (uint64_t i = 0; i < g->n_tensors; i++)
        if (!strcmp(g->tensors[i].name, name)) return &g->tensors[i];
    return NULL;
}

int64_t gguf_get_int(const gguf_file *g, const char *key, int64_t def) {
    const gguf_kv *kv = gguf_find_kv(g, key);
    if (!kv) return def;
    switch (kv->type) {
    case GGUF_T_I8: case GGUF_T_I16: case GGUF_T_I32: case GGUF_T_I64: return kv->v.i;
    case GGUF_T_U8: case GGUF_T_U16: case GGUF_T_U32: case GGUF_T_U64: return (int64_t)kv->v.u;
    case GGUF_T_BOOL: return kv->v.b;
    case GGUF_T_F32: case GGUF_T_F64: return (int64_t)kv->v.f;
    default: return def;
    }
}

double gguf_get_f(const gguf_file *g, const char *key, double def) {
    const gguf_kv *kv = gguf_find_kv(g, key);
    if (!kv) return def;
    if (kv->type == GGUF_T_F32 || kv->type == GGUF_T_F64) return kv->v.f;
    return (double)gguf_get_int(g, key, (int64_t)def);
}

const char *gguf_get_str(const gguf_file *g, const char *key, const char *def) {
    const gguf_kv *kv = gguf_find_kv(g, key);
    return kv && kv->type == GGUF_T_STR ? kv->s : def;
}

uint64_t gguf_arr_len(const gguf_kv *kv) { return kv && kv->type == GGUF_T_ARR ? kv->arr_n : 0; }

uint64_t gguf_arr_next_str(const uint8_t **pp, const char **s) {
    uint64_t n;
    memcpy(&n, *pp, 8);
    *s = (const char *)(*pp + 8);
    *pp += 8 + n;
    return n;
}
