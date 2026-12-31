// Import vocabulary and merges from Hugging Face JSON.
#define _GNU_SOURCE
#include "internal.h"

// GPT-2 bytes_to_unicode inverse: unicode code point -> byte
static int bl_inv[512];
static void bl_init(void) {
    static bool done = false;
    if (done) return;
    for (int i = 0; i < 512; i++) bl_inv[i] = -1;
    int n = 0;
    for (int b = 0; b < 256; b++) {
        bool direct = (b >= 33 && b <= 126) || (b >= 161 && b <= 172) || (b >= 174 && b <= 255);
        if (direct) bl_inv[b] = b;
        else bl_inv[256 + n++] = b;
    }
    done = true;
}

// byte-level encoded string -> raw bytes. returns length or -1 if not byte-level.
static int bl_decode(const char *s, size_t n, char *out) {
    size_t o = 0;
    for (size_t i = 0; i < n;) {
        uint32_t cp;
        i += (size_t)bpe_utf8_dec((const unsigned char *)s + i, n - i, &cp);
        if (cp >= 512 || bl_inv[cp] < 0) return -1;
        out[o++] = (char)bl_inv[cp];
    }
    return (int)o;
}

tokenizer *tok_load_hf_json(const char *path, char *err, size_t errlen) {
    bl_init();
    size_t len;
    char *txt = asterism_read_file(path, &len);
    if (!txt) { snprintf(err, errlen, "cannot read %s", path); return NULL; }
    jval *root = json_parse(txt, len, err, errlen);
    free(txt);
    if (!root) return NULL;
    jval *model = json_get(root, "model");
    jval *vocab = json_get(model, "vocab");
    jval *merges = json_get(model, "merges");
    jval *added = json_get(root, "added_tokens");
    // pre-tokenizer flavour from the split regex (Qwen isolates single digits and joins letters with marks)
    int split = TOK_SPLIT_O200K;
    {
        jval *pre = json_get(root, "pre_tokenizer");
        jval *list = pre ? json_get(pre, "pretokenizers") : NULL;
        for (jval *x = list ? list->child : (pre ? pre : NULL); x; x = list ? x->next : NULL) {
            const char *rx = json_str(json_path(x, "pattern.Regex"), "");
            if (strstr(rx, "[\\p{L}\\p{M}]+|\\p{N}|")) split = TOK_SPLIT_QWEN;
            if (!list) break;
        }
    }
    if (!vocab || !merges) { snprintf(err, errlen, "tokenizer.json: missing model.vocab/merges"); json_free(root); return NULL; }
    tokenizer *t = asterism_calloc(1, sizeof(*t));
    int maxid = 0;
    for (jval *v = vocab->child; v; v = v->next) if ((int)v->num > maxid) maxid = (int)v->num;
    for (jval *a = added ? added->child : NULL; a; a = a->next) {
        int id = (int)json_int(json_get(a, "id"), 0);
        if (id > maxid) maxid = id;
    }
    t->n_vocab = maxid + 1;
    t->piece = asterism_calloc((size_t)t->n_vocab, sizeof(char *));
    t->plen = asterism_calloc((size_t)t->n_vocab, sizeof(uint32_t));
    char *buf = asterism_malloc(4096);
    for (jval *v = vocab->child; v; v = v->next) {
        int id = (int)v->num;
        size_t kl = strlen(v->key);
        if (kl * 1 + 1 > 4096) continue;
        int bl = bl_decode(v->key, kl, buf);
        if (bl < 0) { // not byte-level: store verbatim
            memcpy(buf, v->key, kl);
            bl = (int)kl;
        }
        t->piece[id] = asterism_malloc((size_t)bl + 1);
        memcpy(t->piece[id], buf, (size_t)bl);
        t->piece[id][bl] = 0;
        t->plen[id] = (uint32_t)bl;
    }
    // added tokens
    t->split = split;
    t->n_added = added ? (int)added->len : 0;
    t->added_id = asterism_calloc((size_t)t->n_added + 1, sizeof(int32_t));
    t->added_str = asterism_calloc((size_t)t->n_added + 1, sizeof(char *));
    t->added_len = asterism_calloc((size_t)t->n_added + 1, sizeof(uint32_t));
    t->added_special = asterism_calloc((size_t)t->n_added + 1, 1);
    int ai = 0;
    for (jval *a = added ? added->child : NULL; a; a = a->next, ai++) {
        int id = (int)json_int(json_get(a, "id"), 0);
        const char *content = json_str(json_get(a, "content"), "");
        t->added_id[ai] = id;
        t->added_str[ai] = asterism_strdup(content);
        t->added_len[ai] = (uint32_t)strlen(content);
        t->added_special[ai] = json_bool(json_get(a, "special"), false);
        if (!t->piece[id]) {
            t->piece[id] = asterism_strdup(content);
            t->plen[id] = (uint32_t)strlen(content);
        }
    }
    // merges: "a b" strings or ["a","b"] pairs
    t->n_merges = 0;
    t->m_a = asterism_malloc(sizeof(int32_t) * merges->len);
    t->m_b = asterism_malloc(sizeof(int32_t) * merges->len);
    t->m_res = asterism_malloc(sizeof(int32_t) * merges->len);
    char *b2 = asterism_malloc(4096);
    // temporary piece lookup for merge resolution
    bpe_vtab_build(t);
    for (jval *m = merges->child; m; m = m->next) {
        const char *sa, *sb;
        size_t la, lb;
        char tmp[2048];
        if (m->type == JSTR) {
            const char *sp = strchr(m->str + 1, ' ');  // first char may itself be a space-like symbol
            if (!sp) continue;
            la = (size_t)(sp - m->str);
            if (la >= sizeof(tmp)) continue;
            memcpy(tmp, m->str, la);
            tmp[la] = 0;
            sa = tmp;
            sb = sp + 1;
            lb = strlen(sb);
        } else if (m->type == JARR && m->len == 2) {
            sa = json_str(json_at(m, 0), "");
            sb = json_str(json_at(m, 1), "");
            la = strlen(sa);
            lb = strlen(sb);
        } else continue;
        int na = bl_decode(sa, la, buf), nb = bl_decode(sb, lb, b2);
        if (na < 0 || nb < 0 || na + nb >= 4096) continue;
        int ia = bpe_vfind(t, buf, (size_t)na), ib = bpe_vfind(t, b2, (size_t)nb);
        memcpy(buf + na, b2, (size_t)nb);
        int ir = bpe_vfind(t, buf, (size_t)(na + nb));
        if (ia < 0 || ib < 0 || ir < 0) continue;
        t->m_a[t->n_merges] = ia;
        t->m_b[t->n_merges] = ib;
        t->m_res[t->n_merges] = ir;
        t->n_merges++;
    }
    free(t->vtab);
    t->vtab = NULL;
    free(buf);
    free(b2);
    json_free(root);
    bpe_finish_init(t);
    return t;
}

#ifdef ASTERISM_NANO
#include "../gguf.h"

// Tekken exports a GPT-2 byte alphabet and a contiguous prefix of reserved IDs.
tokenizer *nano_tokenizer(gguf_file *g) {
    const gguf_kv *pieces = gguf_find_kv(g,"tokenizer.ggml.tokens");
    const gguf_kv *pairs = gguf_find_kv(g,"tokenizer.ggml.merges");
    if (!pieces || !pairs || pieces->arr_type != GGUF_T_STR || pairs->arr_type != GGUF_T_STR ||
        pieces->arr_n != 262144 || pairs->arr_n != 532391) asterism_die("unexpected Nano tokenizer");
    bl_init();
    tokenizer *t = asterism_calloc(1,sizeof(*t));
    t->n_vocab = pieces->arr_n;
    t->piece = asterism_calloc(t->n_vocab,sizeof(char *));
    t->plen = asterism_calloc(t->n_vocab,sizeof(uint32_t));
    t->added_id = asterism_calloc(1000,sizeof(int32_t));
    t->added_str = asterism_calloc(1000,sizeof(char *));
    t->added_len = asterism_calloc(1000,sizeof(uint32_t));
    t->added_special = asterism_calloc(1000,1);
    const uint8_t *p = pieces->data;
    for (int i = 0; i < t->n_vocab; ++i) {
        const char *s;
        size_t n = gguf_arr_next_str(&p,&s);
        if (n > 4096) asterism_die("oversized Nano token");
        char *buf = t->piece[i] = asterism_calloc(n+1,1);
        if (i < 1000) {
            memcpy(buf,s,n);
            t->plen[i] = n;
            if (strncmp(buf,"<SPECIAL_",9)) {
                int k = t->n_added++;
                t->added_id[k] = i;
                t->added_str[k] = asterism_strdup(buf);
                t->added_len[k] = n;
                t->added_special[k] = true;
            }
        } else {
            int len = bl_decode(s,n,buf);
            if (len <= 0) asterism_die("bad Tekken byte mapping at %d",i);
            t->plen[i] = len;
        }
    }
    t->m_a = asterism_malloc(pairs->arr_n*sizeof(int32_t));
    t->m_b = asterism_malloc(pairs->arr_n*sizeof(int32_t));
    t->m_res = asterism_malloc(pairs->arr_n*sizeof(int32_t));
    // Exclude special tokens from ordinary merge lookup.
    char *reserved[1000];
    memcpy(reserved,t->piece,sizeof(reserved));
    memset(t->piece,0,sizeof(reserved));
    bpe_vtab_build(t);
    p = pairs->data;
    for (int i = 0; i < (int)pairs->arr_n; i++) {
        const char *s;
        size_t n = gguf_arr_next_str(&p,&s);
        const char *sep = memchr(s,' ',n);
        if (!sep || n > 4096) asterism_die("invalid Tekken merge");
        char buf[4096];
        int a = bl_decode(s,sep-s,buf);
        if (a < 0) asterism_die("invalid Tekken left piece");
        int b = bl_decode(sep+1,s+n-sep-1,buf+a);
        if (b < 0) asterism_die("invalid Tekken right piece");
        int left = bpe_vfind(t,buf,a), right = bpe_vfind(t,buf+a,b), result = bpe_vfind(t,buf,a+b);
        if (left < 0 || right < 0 || result < 0) asterism_die("missing Tekken merge at %d",i);
        t->m_a[i] = left; t->m_b[i] = right; t->m_res[i] = result;
        t->n_merges++;
    }
    free(t->vtab);
    bpe_finish_init(t);
    memcpy(t->piece,reserved,sizeof(reserved));
    for (uint32_t j = 0; j <= t->mmask; j++)
        if (t->mtab[j].a != -1) t->mtab[j].rank = t->mtab[j].res;
    return t;
}
#endif
