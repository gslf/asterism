// Merge adjacent pieces in rank order and encode the resulting tokens.
#define _GNU_SOURCE
#include "internal.h"

typedef struct { int32_t rank; int32_t pos; int32_t a, b; } heap_ent;

static void heap_push(heap_ent *h, int *n, heap_ent e) {
    int i = (*n)++;
    h[i] = e;
    while (i > 0) {
        int p = (i - 1) / 2;
        if (h[p].rank < h[i].rank || (h[p].rank == h[i].rank && h[p].pos <= h[i].pos)) break;
        heap_ent t = h[p]; h[p] = h[i]; h[i] = t;
        i = p;
    }
}

static heap_ent heap_pop(heap_ent *h, int *n) {
    heap_ent top = h[0];
    h[0] = h[--(*n)];
    int i = 0;
    for (;;) {
        int l = 2 * i + 1, r = l + 1, m = i;
        if (l < *n && (h[l].rank < h[m].rank || (h[l].rank == h[m].rank && h[l].pos < h[m].pos))) m = l;
        if (r < *n && (h[r].rank < h[m].rank || (h[r].rank == h[m].rank && h[r].pos < h[m].pos))) m = r;
        if (m == i) break;
        heap_ent t = h[m]; h[m] = h[i]; h[i] = t;
        i = m;
    }
    return top;
}

static int bpe_word(tokenizer *t, const char *s, int n, int32_t *out) {
    if (n == 1) { out[0] = t->byte_tok[(unsigned char)s[0]]; return 1; }
    int32_t *id = asterism_malloc(sizeof(int32_t) * n), *prev = asterism_malloc(sizeof(int32_t) * n), *next = asterism_malloc(sizeof(int32_t) * n);
    heap_ent *heap = asterism_malloc(sizeof(heap_ent) * (size_t)(n * 2 + 2));
    int hn = 0;
    for (int i = 0; i < n; i++) {
        id[i] = t->byte_tok[(unsigned char)s[i]];
        prev[i] = i - 1;
        next[i] = i + 1 < n ? i + 1 : -1;
    }
    for (int i = 0; i + 1 < n; i++) {
        const merge_ent *m = bpe_mfind(t, id[i], id[i + 1]);
        if (m) heap_push(heap, &hn, (heap_ent){m->rank, i, id[i], id[i + 1]});
    }
    while (hn) {
        heap_ent e = heap_pop(heap, &hn);
        int i = e.pos;
        if (id[i] != e.a || next[i] < 0 || id[next[i]] != e.b) continue;  // stale
        int j = next[i];
        const merge_ent *m = bpe_mfind(t, e.a, e.b);
        id[i] = m->res;
        id[j] = -1;
        next[i] = next[j];
        if (next[j] >= 0) prev[next[j]] = i;
        if (prev[i] >= 0) {
            const merge_ent *pm = bpe_mfind(t, id[prev[i]], id[i]);
            if (pm) heap_push(heap, &hn, (heap_ent){pm->rank, prev[i], id[prev[i]], id[i]});
        }
        if (next[i] >= 0) {
            const merge_ent *nm = bpe_mfind(t, id[i], id[next[i]]);
            if (nm) heap_push(heap, &hn, (heap_ent){nm->rank, i, id[i], id[next[i]]});
        }
    }
    int k = 0;
    for (int i = 0; i >= 0; i = next[i]) out[k++] = id[i];
    free(id); free(prev); free(next); free(heap);
    return k;
}

#ifdef ASTERISM_NANO
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>

static int encode_chunk(tokenizer *t, const char *s, size_t len, int32_t *out, int cap, int count) {
    // Mistral Tekken v15 groups digits from the right and preserves raw Unicode.
    const char *pattern = "[^\\r\\n\\p{L}\\p{N}]?[\\p{Lu}\\p{Lt}\\p{Lm}\\p{Lo}\\p{M}]*[\\p{Ll}\\p{Lm}\\p{Lo}\\p{M}]+|[^\\r\\n\\p{L}\\p{N}]?[\\p{Lu}\\p{Lt}\\p{Lm}\\p{Lo}\\p{M}]+[\\p{Ll}\\p{Lm}\\p{Lo}\\p{M}]*|\\p{N}{1,3}(?=(?:\\p{N}{3})*(?!\\p{N}))|\\p{N}{1,2}| ?[^\\s\\p{L}\\p{N}]+[\\r\\n/]*|\\s*[\\r\\n]+|\\s+(?!\\S)|\\s+";
    int error;
    PCRE2_SIZE off;
    pcre2_code *rx = pcre2_compile((PCRE2_SPTR)pattern,PCRE2_ZERO_TERMINATED,PCRE2_UTF|PCRE2_UCP,&error,&off,NULL);
    if (!rx) asterism_die("Tekken expression error %d",error);
    pcre2_match_data *data = pcre2_match_data_create_from_pattern(rx,NULL);
    int32_t *tmp = asterism_malloc(sizeof(int32_t)*(len+1));
    for (size_t i = 0; i < len;) {
        int ok = pcre2_match(rx,(PCRE2_SPTR)s,len,i,PCRE2_ANCHORED | (i ? PCRE2_NO_UTF_CHECK : 0),data,NULL);
        size_t end = ok <= 0 ? len : pcre2_get_ovector_pointer(data)[1];
        int n = bpe_word(t,s+i,end-i,tmp);
        for (int k = 0; k < n; k++,count++) if (count < cap) out[count] = tmp[k];
        i = end;
    }
    free(tmp);
    pcre2_match_data_free(data);
    pcre2_code_free(rx);
    return count;
}
#else
static int encode_chunk(tokenizer *t, const char *s, size_t len, int32_t *out, int cap, int count) {
    // NFC normalize, split, BPE
    char *norm;
    size_t nl = asterism_nfc(s, len, &norm);
    ucp *u = asterism_malloc(sizeof(ucp) * (nl + 1));
    int n = 0;
    for (size_t i = 0; i < nl;) {
        uint32_t cp;
        int l = bpe_utf8_dec((const unsigned char *)norm + i, nl - i, &cp);
        u[n].cp = cp;
        u[n].f = cp >= 0x110000u ? 0 : bpe_uc_flags(cp);
        u[n].off = (uint32_t)i;
        n++;
        i += (size_t)l;
    }
    u[n].off = (uint32_t)nl;
    int32_t tmp_small[256];
    for (int i = 0; i < n;) {
        int e = t->split == TOK_SPLIT_QWEN ? bpe_match_at_qwen(u, n, i) : bpe_match_at(u, n, i);
        if (e <= i) e = i + 1;
        const char *ws = norm + u[i].off;
        int wl = (int)(u[e].off - u[i].off);
        // cache lookup
        uint32_t h = (uint32_t)bpe_hbytes(ws, (size_t)wl) & t->cmask;
        cache_ent *ce = &t->cache[h];
        if (ce->key && ce->klen == (uint32_t)wl && !memcmp(ce->key, ws, (size_t)wl)) {
            for (uint32_t k = 0; k < ce->nids; k++) { if (count < cap) out[count] = ce->ids[k]; count++; }
        } else {
            int32_t *ids = wl <= 256 ? tmp_small : asterism_malloc(sizeof(int32_t) * wl);
            int nt = bpe_word(t, ws, wl, ids);
            for (int k = 0; k < nt; k++) { if (count < cap) out[count] = ids[k]; count++; }
            if (wl <= 64) {
                free(ce->key); free(ce->ids);
                ce->key = asterism_malloc((size_t)wl);
                memcpy(ce->key, ws, (size_t)wl);
                ce->klen = (uint32_t)wl;
                ce->ids = asterism_malloc(sizeof(int32_t) * nt);
                memcpy(ce->ids, ids, sizeof(int32_t) * nt);
                ce->nids = (uint32_t)nt;
            }
            if (ids != tmp_small) free(ids);
        }
        i = e;
    }
    free(u);
    free(norm);
    return count;
}

#endif

int tok_encode(tokenizer *t, const char *text, size_t len, bool parse_special, int32_t *out, int cap) {
    int count = 0;
    size_t seg = 0;
    if (parse_special) {
        for (size_t i = 0; i < len;) {
            int best = -1;
            uint32_t bl = 0;
            for (int a = 0; a < t->n_added; a++) {
                uint32_t l = t->added_len[a];
                if (l > bl && l <= len - i && t->added_str[a][0] == text[i] && !memcmp(text + i, t->added_str[a], l)) {
                    best = a;
                    bl = l;
                }
            }
            if (best >= 0) {
                if (i > seg) count = encode_chunk(t, text + seg, i - seg, out, cap, count);
                if (count < cap) out[count] = t->added_id[best];
                count++;
                i += bl;
                seg = i;
            } else i++;
        }
    }
    if (seg < len) count = encode_chunk(t, text + seg, len - seg, out, cap, count);
    return count;
}
