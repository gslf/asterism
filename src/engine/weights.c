// Resolve tensor overrides and bind the dense layers.
#define _GNU_SOURCE
#include "internal.h"

// Dense tensors are copied into one anonymous arena so the page cache can be dropped and the OS never evicts
// weights that every token needs. Routed experts, the embedding table and the n-gram table stay in the file.
typedef struct { const gguf_tensor *t; size_t off; } dense_item;
typedef struct { asterism_engine *e; dense_item *items; int n; } dense_set;

static bool resident(const gguf_file *g, const gguf_tensor *t, bool exact_head) {
    if (t->type == ASTERISM_T_EXPERTS || !strcmp(t->name, "token_embd.weight") || !strcmp(t->name, "ngram.table")) return false;
    const bool screen = gguf_find_tensor(g, "output_screen.weight") != NULL;
    if (!strcmp(t->name, "output_screen.weight")) return !exact_head;
    if (!strcmp(t->name, "output.weight")) return exact_head || !screen;  // two-stage: exact rows read on demand
    return true;
}

static const uint8_t *dense(const dense_set *d, const char *fmt, int l, const gguf_tensor **tout) {
    char name[128];
    snprintf(name, sizeof(name), fmt, l);
    for (int k = 0; k < d->n; k++)
        if (!strcmp(d->items[k].t->name, name)) {
            if (tout) *tout = d->items[k].t;
            return d->e->dense_mem + d->items[k].off;
        }
    asterism_die("model: missing tensor %s", name);
}

static const float *dvec(const dense_set *d, const char *fmt, int l, uint64_t n) {
    const gguf_tensor *t;
    const float *p = (const float *)dense(d, fmt, l, &t);
    uint64_t ne = 1;
    for (uint32_t i = 0; i < t->n_dims; i++) ne *= t->ne[i];
    if (t->type != ASTERISM_T_F32 || ne != n) asterism_die("model: %s has an unexpected type or size", t->name);
    return p;
}

static void dlin(const dense_set *d, lin *m, const char *fmt, int l, int rows, int cols) {
    const gguf_tensor *t;
    const uint8_t *p = dense(d, fmt, l, &t);
    if (t->ne[0] != (uint64_t)cols || t->ne[1] != (uint64_t)rows || !q_bind_lin(m, (int)t->type, rows, cols, p))
        asterism_die("model: %s is not a %dx%d matrix", t->name, rows, cols);
    if (d->e->imx_path) m->imx = q_imx_register(d->e, t->name, cols);
}

static void bind_hc(const dense_set *d, hcw *w, const char *prefix, bool inject) {
    char f[64];
    snprintf(f, sizeof(f), "%s.norm", prefix);
    w->norm = dvec(d, f, 0, Q_HCW);
    snprintf(f, sizeof(f), "%s.down", prefix);
    dlin(d, &w->down, f, 0, Q_HC_RANK, Q_HCW);
    snprintf(f, sizeof(f), "%s.up", prefix);
    dlin(d, &w->up, f, 0, Q_HCW, Q_HC_RANK);
    w->inject = NULL;
    if (inject) {
        snprintf(f, sizeof(f), "%s.inject", prefix);
        w->inject = dvec(d, f, 0, (uint64_t)Q_HC * Q_HCW);
    }
}

// one decoder layer: "blk.N" or "mtp.blk"
static void bind_block(const dense_set *d, q_layer *L, const char *pfx, bool attn) {
    char f[64];
#define N(suffix) (snprintf(f, sizeof(f), "%s." suffix, pfx), f)
    bind_hc(d, &L->ahc, N("ahc"), true);
    bind_hc(d, &L->mhc, N("mhc"), true);
    if (attn) {
        dlin(d, &L->at_q, N("at.q"), 0, Q_QPROJ, Q_H);
        dlin(d, &L->at_kv, N("at.kv"), 0, 2 * Q_KV, Q_H);
        dlin(d, &L->at_idx, N("at.idx"), 0, Q_IDX_PROJ, Q_H);
        dlin(d, &L->at_o, N("at.o"), 0, Q_H, Q_NH * Q_HD);
        L->q_norm = dvec(d, N("at.q_norm"), 0, Q_HD);
        L->k_norm = dvec(d, N("at.k_norm"), 0, Q_HD);
        L->iq_norm = dvec(d, N("at.iq_norm"), 0, Q_IDX_HD);
        L->ik_norm = dvec(d, N("at.ik_norm"), 0, Q_IDX_HD);
    } else {
        dlin(d, &L->dn_qkv, N("dn.qkv"), 0, Q_DN_CONV, Q_H);
        dlin(d, &L->dn_z, N("dn.z"), 0, Q_DN_VAL, Q_H);
        dlin(d, &L->dn_out, N("dn.out"), 0, Q_H, Q_DN_VAL);
        L->dn_ab = dvec(d, N("dn.ab"), 0, 2ull * Q_DN_NV * Q_H);
        L->dn_conv = dvec(d, N("dn.conv"), 0, (uint64_t)Q_DN_CONV * Q_DN_KS);
        const float *A_log = dvec(d, N("dn.A_log"), 0, Q_DN_NV);
        for (int h = 0; h < Q_DN_NV; h++) L->dn_negA[h] = -expf(A_log[h]);
        L->dn_dt = dvec(d, N("dn.dt_bias"), 0, Q_DN_NV);
        L->dn_norm = dvec(d, N("dn.norm"), 0, Q_DN_DV);
    }
    dlin(d, &L->router, N("router"), 0, Q_N_EXPERT, Q_H);
    dlin(d, &L->sh_gu, N("sh.gate_up"), 0, 2 * Q_SHARED_FF, Q_H);
    dlin(d, &L->sh_down, N("sh.down"), 0, Q_H, Q_SHARED_FF);
    L->sh_gate = dvec(d, N("sh.gate"), 0, Q_H);
#undef N
}

// Recipe studies: ASTERISM_OVERRIDE="other.gguf:pattern1,pattern2" takes the dense tensors whose name contains a
// pattern from another conversion of the same model (e.g. exact DeltaNet projections into a 4-bit recipe).
static gguf_file *g_ovr;
static char g_ovr_pat[16][32];
static int g_n_ovr;

static const gguf_tensor *override_of(const gguf_tensor *t) {
    for (int k = 0; k < g_n_ovr; k++)
        if (strstr(t->name, g_ovr_pat[k])) {
            const gguf_tensor *o = gguf_find_tensor(g_ovr, t->name);
            if (!o) asterism_die("override: %s has no tensor %s", g_ovr->path, t->name);
            return o;
        }
    return NULL;
}

static void override_open(void) {
    const char *spec = getenv("ASTERISM_OVERRIDE");
    if (!spec || !*spec || g_ovr) return;
    char path[1024];
    const char *colon = strrchr(spec, ':');
    if (!colon) asterism_die("ASTERISM_OVERRIDE must be file.gguf:pattern[,pattern...]");
    snprintf(path, sizeof(path), "%.*s", (int)(colon - spec), spec);
    char err[256];
    g_ovr = gguf_open(path, err, sizeof(err));
    if (!g_ovr) asterism_die("override: %s", err);
    for (const char *p = colon + 1; *p && g_n_ovr < 16;) {
        const char *c = strchr(p, ',');
        const size_t l = c ? (size_t)(c - p) : strlen(p);
        snprintf(g_ovr_pat[g_n_ovr++], sizeof(g_ovr_pat[0]), "%.*s", (int)l, p);
        p += l + (c ? 1 : 0);
    }
    LOGI("override: dense tensors matching %d pattern(s) come from %s", g_n_ovr, path);
}

void eng_load_dense(asterism_engine *e) {
    gguf_file *g = e->g;
    override_open();
    dense_set d = {e, asterism_malloc(sizeof(dense_item) * g->n_tensors), 0};
    size_t total = 0;
    for (uint64_t i = 0; i < g->n_tensors; i++) {
        const gguf_tensor *t = &g->tensors[i];
        if (!resident(g, t, e->opt.exact_head)) continue;
        const gguf_tensor *o = g_ovr ? override_of(t) : NULL;
        d.items[d.n].t = o ? o : t;
        d.items[d.n].off = total;
        total += ASTERISM_ALIGN_UP(d.items[d.n].t->nbytes, 64);
        d.n++;
    }
    e->dense_bytes = total;
    e->dense_mem = asterism_mmap_anon(total, true);
    int fd = open(g->path, O_RDONLY | ASTERISM_BINARY), ofd = g_ovr ? open(g_ovr->path, O_RDONLY | ASTERISM_BINARY) : -1;
    const double t0 = asterism_now();
    double report = 0;
    for (int i = 0; i < d.n; i++) {
        const gguf_tensor *t = d.items[i].t;
        const bool ov = g_ovr && t >= g_ovr->tensors && t < g_ovr->tensors + g_ovr->n_tensors;
        const gguf_file *src = ov ? g_ovr : g;
        const int sfd = ov ? ofd : fd;
        uint64_t foff = src->data_offset + t->offset, done = 0;
        while (done < t->nbytes) {
            size_t chunk = t->nbytes - done;
            if (e->opt.weight_progress) chunk = ASTERISM_MIN(chunk, 64u << 20);
            ssize_t r = asterism_pread(sfd, e->dense_mem + d.items[i].off + done, chunk, (off_t)(foff + done));
            if (r <= 0) asterism_die("model: read failed for %s", t->name);
            done += (uint64_t)r;
            if (e->opt.weight_progress && asterism_now() >= report) {
                e->opt.weight_progress(d.items[i].off + done, total);
                report = asterism_now() + .10;
            }
        }
#ifndef _WIN32
        posix_fadvise(sfd, (off_t)foff, (off_t)t->nbytes, POSIX_FADV_DONTNEED);
#endif
    }
    close(fd);
    if (ofd >= 0) close(ofd);
    if (e->opt.weight_progress) e->opt.weight_progress(total, total);
#ifdef _WIN32
    if (e->opt.mlock && !VirtualLock(e->dense_mem, total)) LOGI("VirtualLock of dense weights failed");
#else
    if (e->opt.mlock && mlock(e->dense_mem, total) != 0) LOGI("mlock of dense weights failed (RLIMIT_MEMLOCK); continuing");
#endif
    LOGI("dense weights: %.2f GiB loaded in %.1f s", total / 1073741824.0, asterism_now() - t0);

    bind_hc(&d, &e->mixer, "mixer", false);
    for (int l = 0; l < e->n_layer; l++) {
        char pfx[16];
        snprintf(pfx, sizeof(pfx), "blk.%d", l);
        bind_block(&d, &e->L[l], pfx, q_is_attn(l));
    }
    q_mtp *M = &e->mtp;
    M->present = gguf_find_tensor(g, "mtp.fc_emb") != NULL;
    if (M->present) {
        dlin(&d, &M->fc_emb, "mtp.fc_emb", 0, Q_H, Q_H);
        dlin(&d, &M->fc_hid, "mtp.fc_hid", 0, Q_H, Q_H);
        M->norm_emb = dvec(&d, "mtp.norm_emb", 0, Q_H);
        M->norm_hid = dvec(&d, "mtp.norm_hid", 0, Q_HCW);
        bind_hc(&d, &M->mixer, "mtp.mixer", false);
        bind_block(&d, &M->L, "mtp.blk", true);
        LOGI("MTP layer loaded: speculative decoding available");
    }
    if (gguf_find_tensor(g, "output_screen.weight") && !e->opt.exact_head) {
        // two-stage head: the screen in RAM, exact rows from the file (page cache) for the candidates only
        dlin(&d, &e->head_screen, "output_screen.weight", 0, Q_VOCAB, Q_H);
        const gguf_tensor *t = gguf_find_tensor(g, "output.weight");
        if (!t || t->ne[0] != Q_H || t->ne[1] != Q_VOCAB ||
            t->nbytes < asterism_mat_bytes(t->type, Q_VOCAB, Q_H))
            asterism_die("model: invalid exact output matrix");
        e->two_stage = true;
        e->head_fd = open(g->path, O_RDONLY | ASTERISM_BINARY);
        e->head_off = g->data_offset + t->offset;
        e->head.type = (int)t->type;
        e->head.rows = Q_VOCAB;
        e->head.cols = Q_H;
        // Each Qwen4 F16 row occupies exactly one 4 KiB page. Read it
        // directly from the random-access mapping without a syscall/copy.
        if (t->type == ASTERISM_T_F16 && Q_H * sizeof(uint16_t) == 4096 &&
            !getenv("ASTERISM_HEAD_PREAD")) e->head.h = (const uint16_t *)t->data;
        if (t->type != ASTERISM_T_F16) {
            if (asterism_pread(e->head_fd, &e->head_hdr, sizeof(e->head_hdr), (off_t)e->head_off) != (ssize_t)sizeof(e->head_hdr) ||
                !asterism_qmat_view(&e->head.q, &e->head_hdr) || e->head.q.rot_block)
                asterism_die("model: output.weight must be F16 or an unrotated quantized matrix");
        }
        e->head_sigma = 0.5;
        LOGI("two-stage LM head: %s screen in RAM, exact %s rows on demand", asterism_qtype_name(e->head_screen.type),
             asterism_qtype_name(e->head.type));
    } else {
        dlin(&d, &e->head, "output.weight", 0, Q_VOCAB, Q_H);
    }
    // per-layer n-gram embedding: projections in RAM, the 51 GB table mapped from the file
    const gguf_tensor *tab = gguf_find_tensor(g, "ngram.table");
    q_ple *P = &e->ple;
    P->present = tab && e->n_layer > Q_PLE_LAYER;
    if (P->present) {
        dlin(&d, &P->key, "ple.key", 0, Q_HCW, Q_H);
        dlin(&d, &P->value, "ple.value", 0, Q_H, Q_H);
        P->norm_key = dvec(&d, "ple.norm_key", 0, Q_HCW);
        P->norm_query = dvec(&d, "ple.norm_query", 0, Q_HCW);
        P->norm_conv = dvec(&d, "ple.norm_conv", 0, Q_HCW);
        P->conv = dvec(&d, "ple.conv", 0, (uint64_t)Q_HCW * Q_PLE_CONV_K);
        P->scale = dvec(&d, "ngram.scale", 0, 1)[0];
        P->table = tab->data;
        P->rows = tab->ne[1];
        q_ngram_params(P->mult, P->prime, P->offset);
        if (P->offset[Q_NG_HEADS - 1] + P->prime[Q_NG_HEADS - 1] > (int64_t)P->rows || tab->ne[0] != Q_NG_DIM)
            asterism_die("model: n-gram table has %llu rows, the hashing needs %lld", (unsigned long long)P->rows,
                    (long long)(P->offset[Q_NG_HEADS - 1] + P->prime[Q_NG_HEADS - 1]));
        // 16 random 160-byte rows per token: no readahead
#ifndef _WIN32
        const uintptr_t a = (uintptr_t)P->table & ~(uintptr_t)4095;
        madvise((void *)a, (size_t)((uintptr_t)P->table + tab->nbytes - a), MADV_RANDOM);
#endif
        LOGI("n-gram table: %.1f GiB mapped (%llu rows, scale %.3g)", tab->nbytes / 1073741824.0, (unsigned long long)P->rows, P->scale);
    } else if (e->n_layer > Q_PLE_LAYER) {
        asterism_die("model: the n-gram table is missing (converted with --no-ngram?)");
    }
    free(d.items);
}
