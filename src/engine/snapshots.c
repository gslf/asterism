// Persist and verify model-specific prompt snapshots.
#define _GNU_SOURCE
#include "internal.h"

// Reading a prompt is the slow part of a request, and a state is only as good as the engine's memory of it: a
// restart, or a second conversation, loses it and the prompt is read again. So states are also kept as files:
//   - every prompt opening saved in RAM (the system block with the tools);
//   - the conversation the engine is about to leave for another one, or holds when it stops, at the start of its
//     last message. A harness that sends a growing conversation with a short changing message at the end then
//     resumes exactly there.
// A request that cannot continue from RAM takes the longest file that is a prefix of its prompt. Files are found by
// the hash of their tokens and checked token by token when loaded; they belong to one model file.
#define DSNAP_MAGIC 0x3150414e53545341ull  // "ASTSNAP1"

typedef struct {
    uint64_t magic, model_size, s_floats, conv_floats, ple_floats;
    uint32_t n, n_att, kv, idx_hd, idx_block, hcw;
    int32_t mtp_valid;
} dsnap_head;

uint64_t eng_tok_hash(uint64_t h, const int32_t *t, int from, int to) {
    for (int i = from; i < to; i++) { h ^= (uint32_t)t[i]; h *= 1099511628211ull; h ^= h >> 29; }
    return h;
}

static void dsnap_path(const asterism_engine *e, const q_dsnap *d, char *out, size_t cap) {
    snprintf(out, cap, "%s/%016llx-%d.snap", e->state_dir, (unsigned long long)d->hash, d->n);
}

static void dsnap_head_fill(const asterism_engine *e, dsnap_head *h, int n, int mtp_valid) {
    memset(h, 0, sizeof(*h));
    h->magic = DSNAP_MAGIC; h->model_size = e->g->size;
    h->s_floats = S_FLOATS; h->conv_floats = CONV_FLOATS; h->ple_floats = PLE_FLOATS;
    h->n = (uint32_t)n; h->n_att = N_ATT; h->kv = Q_KV; h->idx_hd = Q_IDX_HD; h->idx_block = Q_IDX_BLOCK; h->hcw = Q_HCW;
    h->mtp_valid = mtp_valid;
}

void eng_dsnap_init(asterism_engine *e) {
    const char *opt = e->opt.state_dir;
    e->state_dir[0] = 0;
    if (!opt || !*opt || !strcmp(opt, "off") || e->opt.state_space_gb <= 0) return;
    if (!strcmp(opt, "auto")) {
        char dir[600];
        if (!eng_cache_directory(dir, sizeof(dir))) return;
        const char *base = eng_model_basename(e->opt.model_path);
        snprintf(e->state_dir, sizeof(e->state_dir), "%s/state", dir);
        eng_cache_mkdir(e->state_dir);
        snprintf(e->state_dir, sizeof(e->state_dir), "%s/state/%.200s.%llu", dir, base, (unsigned long long)e->g->size);
    } else snprintf(e->state_dir, sizeof(e->state_dir), "%s", opt);
    eng_cache_mkdir(e->state_dir);
    DIR *d = opendir(e->state_dir);
    if (!d) { LOGI("states on disk: cannot open %s, off", e->state_dir); e->state_dir[0] = 0; return; }
    for (struct dirent *de; (de = readdir(d)) && e->n_dsnap < Q_DSNAP_MAX;) {
        unsigned long long h;
        int n, used = 0;
        const size_t len = strlen(de->d_name);
        if (len > 5 && !strcmp(de->d_name + len - 5, ".mark")) {   // resume points of an earlier run
            char old[1200];
            snprintf(old, sizeof(old), "%s/%s", e->state_dir, de->d_name);
            unlink(old);
            continue;
        }
        if (sscanf(de->d_name, "%16llx-%d.snap%n", &h, &n, &used) != 2 || de->d_name[used] || n <= 0) continue;
        q_dsnap *s = &e->dsnap[e->n_dsnap];
        s->hash = h; s->n = n;
        char path[1024];
        dsnap_path(e, s, path, sizeof(path));
        struct stat st;
        if (stat(path, &st) != 0) continue;
        s->bytes = (uint64_t)st.st_size; s->used = (int64_t)st.st_mtime;
        e->n_dsnap++;
    }
    closedir(d);
    LOGI("states on disk: %d in %s", e->n_dsnap, e->state_dir);
}

// delete the least recently used files until the rest fits the budget; `keep` is never deleted
static void dsnap_trim(asterism_engine *e, const q_dsnap *keep) {
    const uint64_t budget = (uint64_t)(e->opt.state_space_gb * (double)(1ull << 30));
    for (;;) {
        uint64_t total = 0;
        int old = -1;
        for (int i = 0; i < e->n_dsnap; i++) {
            total += e->dsnap[i].bytes;
            if (&e->dsnap[i] != keep && (old < 0 || e->dsnap[i].used < e->dsnap[old].used)) old = i;
        }
        if ((total <= budget && e->n_dsnap < Q_DSNAP_MAX) || old < 0) return;
        char path[1024];
        dsnap_path(e, &e->dsnap[old], path, sizeof(path));
        unlink(path);
        const bool moved = keep == &e->dsnap[e->n_dsnap - 1];
        e->dsnap[old] = e->dsnap[--e->n_dsnap];
        if (moved) keep = &e->dsnap[old];
    }
}

bool eng_write_all(int fd, const void *p, size_t n) {
    const char *b = p;
    while (n) {
        const ssize_t w = write(fd, b, n > (1u << 30) ? (1u << 30) : n);
        if (w <= 0) return false;
        b += w; n -= (size_t)w;
    }
    return true;
}

bool eng_read_all(int fd, void *p, size_t n) {
    char *b = p;
    while (n) {
        const ssize_t r = read(fd, b, n > (1u << 30) ? (1u << 30) : n);
        if (r <= 0) return false;
        b += r; n -= (size_t)r;
    }
    return true;
}

// Write the state at position n of tokens tok: recurrent state rec, residual x, and the attention entries [0, n),
// which the live caches hold (kv == NULL) or a RAM snapshot does (its arrays, rows of n).
void eng_dsnap_write(asterism_engine *e, const int32_t *tok, int n, const q_state *rec, const float *x, int mtp_valid,
                        const q_psnap *kv) {
    if (!e->state_dir[0] || n < Q_PSNAP_MIN) return;
    const uint64_t hash = eng_tok_hash(TOK_HASH0, tok, 0, n);
    for (int i = 0; i < e->n_dsnap; i++)
        if (e->dsnap[i].hash == hash && e->dsnap[i].n == n) { e->dsnap[i].used = (int64_t)time(NULL); return; }
    if (e->n_dsnap == Q_DSNAP_MAX) dsnap_trim(e, NULL);
    if (e->n_dsnap == Q_DSNAP_MAX) return;
    const double t0 = asterism_now();
    q_dsnap d = {.hash = hash, .n = n};
    char path[1024], tmp[1040];
    dsnap_path(e, &d, path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | ASTERISM_BINARY, 0644);
    if (fd < 0) return;
    dsnap_head h;
    dsnap_head_fill(e, &h, n, mtp_valid);
    const size_t nn = (size_t)n, ctx = (size_t)e->ctx, nb = nn / Q_IDX_BLOCK, cb = ctx / Q_IDX_BLOCK;
    bool ok = eng_write_all(fd, &h, sizeof(h)) && eng_write_all(fd, tok, sizeof(int32_t) * nn) &&
              eng_write_all(fd, x, sizeof(float) * Q_HCW) && eng_write_all(fd, rec->S, S_FLOATS * 4) &&
              eng_write_all(fd, rec->conv, CONV_FLOATS * 4) && eng_write_all(fd, rec->ple_conv, PLE_FLOATS * 4);
    for (size_t a = 0; ok && a < N_ATT; a++) {
        const uint16_t *k = kv ? kv->k + a * nn * Q_KV : e->st.k + a * ctx * Q_KV;
        const uint16_t *v = kv ? kv->v + a * nn * Q_KV : e->st.v + a * ctx * Q_KV;
        const float *ik = kv ? kv->ik + a * nn * Q_IDX_HD : e->st.ik + a * ctx * Q_IDX_HD;
        const float *bk = kv ? kv->bk + a * nb * Q_IDX_HD : e->st.bk + a * cb * Q_IDX_HD;
        ok = eng_write_all(fd, k, sizeof(uint16_t) * nn * Q_KV) && eng_write_all(fd, v, sizeof(uint16_t) * nn * Q_KV) &&
             eng_write_all(fd, ik, sizeof(float) * nn * Q_IDX_HD) && eng_write_all(fd, bk, sizeof(float) * nb * Q_IDX_HD);
    }
    struct stat st;
    ok = ok && fstat(fd, &st) == 0;
    close(fd);
    if (!ok || rename(tmp, path) != 0) { unlink(tmp); return; }
    d.bytes = (uint64_t)st.st_size; d.used = (int64_t)time(NULL);
    e->dsnap[e->n_dsnap++] = d;
    e->dsnap_saved++;
    LOGI("state saved: %d tokens, %.0f MB, %.1f s", n, (double)d.bytes / 1e6, asterism_now() - t0);
    dsnap_trim(e, &e->dsnap[e->n_dsnap - 1]);
}

// The conversation the engine holds, at the start of its last message. Called before the state is replaced.
void eng_dsnap_save_mark(asterism_engine *e) {
    if (!e->state_dir[0] || e->cm_pos < Q_PSNAP_MIN || e->cm_pos > e->n_past) return;
    int mv = e->mtp_valid;
    if (use_mtp(e)) {
        if (mv < e->cm_pos - 1) return;      // MTP cache incomplete: a restore would turn MTP off
        mv = e->cm_pos - 1;
    }
    eng_dsnap_write(e, e->hist, e->cm_pos, &e->cm, e->cm_x, mv, NULL);
}

// Load the longest saved state that is a prefix of the prompt, longer than `beyond` tokens and leaving the last
// token to evaluate. Returns a snapshot to restore and free, or NULL.
q_psnap *eng_dsnap_find(asterism_engine *e, const int32_t *prompt, int n_prompt, int beyond) {
    if (!e->n_dsnap) return NULL;
    for (;;) {
        // candidates from the longest down; hash the prompt once per candidate length (few files)
        int best = -1;
        for (int i = 0; i < e->n_dsnap; i++) {
            const q_dsnap *d = &e->dsnap[i];
            if (d->n <= beyond || d->n >= n_prompt || d->n > e->ctx) continue;
            if (best >= 0 && d->n <= e->dsnap[best].n) continue;
            if (eng_tok_hash(TOK_HASH0, prompt, 0, d->n) == d->hash) best = i;
        }
        if (best < 0) return NULL;
        q_dsnap *d = &e->dsnap[best];
        const double t0 = asterism_now();
        char path[1024];
        dsnap_path(e, d, path, sizeof(path));
        const int fd = open(path, O_RDONLY | ASTERISM_BINARY);
        dsnap_head h = {0}, want;
        dsnap_head_fill(e, &want, d->n, 0);
        q_psnap *s = NULL;
        bool ok = fd >= 0 && eng_read_all(fd, &h, sizeof(h));
        want.mtp_valid = h.mtp_valid;
        ok = ok && !memcmp(&h, &want, sizeof(h));
        if (ok && use_mtp(e) && h.mtp_valid != d->n - 1) ok = false;
        if (ok) {
            const size_t nn = (size_t)d->n, nb = nn / Q_IDX_BLOCK;
            s = asterism_calloc(1, sizeof(*s));
            s->n = d->n; s->mtp_valid = h.mtp_valid;
            s->tok = asterism_malloc(sizeof(int32_t) * nn);
            eng_rec_alloc(&s->rec);
            s->x = asterism_malloc(sizeof(float) * Q_HCW);
            s->k = asterism_malloc(sizeof(uint16_t) * N_ATT * nn * Q_KV);
            s->v = asterism_malloc(sizeof(uint16_t) * N_ATT * nn * Q_KV);
            s->ik = asterism_malloc(sizeof(float) * N_ATT * nn * Q_IDX_HD);
            s->bk = asterism_malloc(sizeof(float) * N_ATT * (nb + 1) * Q_IDX_HD);
            ok = eng_read_all(fd, s->tok, sizeof(int32_t) * nn) && !memcmp(s->tok, prompt, sizeof(int32_t) * nn) &&
                 eng_read_all(fd, s->x, sizeof(float) * Q_HCW) && eng_read_all(fd, s->rec.S, S_FLOATS * 4) &&
                 eng_read_all(fd, s->rec.conv, CONV_FLOATS * 4) && eng_read_all(fd, s->rec.ple_conv, PLE_FLOATS * 4);
            for (size_t a = 0; ok && a < N_ATT; a++)
                ok = eng_read_all(fd, s->k + a * nn * Q_KV, sizeof(uint16_t) * nn * Q_KV) &&
                     eng_read_all(fd, s->v + a * nn * Q_KV, sizeof(uint16_t) * nn * Q_KV) &&
                     eng_read_all(fd, s->ik + a * nn * Q_IDX_HD, sizeof(float) * nn * Q_IDX_HD) &&
                     eng_read_all(fd, s->bk + a * nb * Q_IDX_HD, sizeof(float) * nb * Q_IDX_HD);
        }
        if (fd >= 0) close(fd);
        if (ok) {
            d->used = (int64_t)time(NULL);
#ifdef _WIN32
            _utime(path, NULL);
#else
            utimensat(AT_FDCWD, path, NULL, 0);
#endif
            e->dsnap_loaded++;
            e->dsnap_tokens += (uint64_t)d->n;
            LOGI("state restored from disk: %d tokens, %.1f s", d->n, asterism_now() - t0);
            return s;
        }
        // unusable (another build, a damaged file, a hash collision): drop it and try the next
        if (s) { eng_psnap_free(s); free(s); }
        unlink(path);
        *d = e->dsnap[--e->n_dsnap];
    }
}
