// Warm the cache and report utilization.
#define _GNU_SOURCE
#include "internal.h"

const ec_stats *ec_get_stats(const ec_cache *c) {
    ec_stats *st = (ec_stats *)&c->st;
    uint64_t res = 0;
    for (uint32_t i = 0; i < c->n_slots; i++) res += c->slots[i].state == S_READY;
    st->resident = res;
    return st;
}

void ec_reset_stats(ec_cache *c) {
    uint64_t *lh = c->st.layer_hits, *lm = c->st.layer_misses;
    memset(lh, 0, sizeof(uint64_t) * c->n_layer);
    memset(lm, 0, sizeof(uint64_t) * c->n_layer);
    uint64_t slots = c->st.slots;
    memset(&c->st, 0, sizeof(c->st));
    c->st.layer_hits = lh;
    c->st.layer_misses = lm;
    c->st.slots = slots;
}

const void *ec_peek_full(ec_cache *c, int key) {
    int slot = c->slot_of[key];
    return slot >= 0 && c->slots[slot].state == S_READY && c->slots[slot].level == EC_FULL
        ? c->arena + (size_t)slot*c->blob : NULL;
}

void ec_device_hit(ec_cache *c, int key) { cache_crf_touch(c, key, 1.0f); }

void ec_usage_counts(const ec_cache *c, uint64_t *out) {
    memcpy(out, c->use_count, sizeof(uint64_t) * (size_t)c->n_layer * c->n_expert);
}

int ec_preload(ec_cache *c, const int32_t *pairs, int n_pairs) {
    int loaded = 0;
    for (int i = 0; i < n_pairs; i++) {
        int32_t key = pairs[2 * i] * c->n_expert + pairs[2 * i + 1];
        if (c->slot_of[key] >= 0) continue;
        if (!c->n_free) break;  // preload never evicts
        int32_t slot = cache_start_load(c, key, false, EC_FULL);
        c->slots[slot].prefetched = 0;
        c->crf[key] = 1.0f + (float)(n_pairs - i) / (float)n_pairs;
        c->crf_tick[key] = c->tick;
        loaded++;
        if ((loaded & 63) == 0) ec_poll(c);
    }
    while (c->inflight > 0 || cache_fifo_len(&c->pq[0]) || cache_fifo_len(&c->pq[1])) {
        cache_pump(c);
        if (c->inflight) cache_reap_one(c, true);
    }
    if (c->warm_observer) for (int i = 0; i < n_pairs; i++) {
        int key = pairs[2*i] * c->n_expert + pairs[2*i+1], slot = c->slot_of[key];
        if (slot >= 0 && c->slots[slot].level == EC_FULL)
            c->warm_observer(c->warm_context, key, c->arena + (size_t)slot*c->blob);
    }
    return loaded;
}

uint64_t ec_slot_count(const ec_cache *c) { return c->n_slots; }

double ec_probe_bandwidth(ec_cache *c, int n) {
    if (c->inflight || cache_fifo_len(&c->pq[0]) || cache_fifo_len(&c->pq[1])) return 0;
    if ((uint32_t)n > c->n_free) n = (int)c->n_free;
    if (n <= 0) return 0;
    const uint64_t nk = (uint64_t)c->n_layer * c->n_expert;
    double t0 = asterism_now();
    int submitted = 0, done = 0;
    uint64_t r = 0x9E3779B97F4A7C15ull;
    while (done < n) {
        while (submitted < n && submitted - done < c->qd) {
            uint64_t key = cache_xs(&r) % nk;
            cache_queue_read(c, c->free_list[c->n_free - 1 - submitted], c->off[key], 0, (unsigned)c->blob);
            submitted++;
        }
#ifndef _WIN32
        if (io_uring_submit(&c->ring) < 0) asterism_die("SSD probe submission failed");
#endif
        int32_t slot;
        int bytes;
        if (cache_next_completion(c, true, &slot, &bytes)) {
            if (bytes != (int)c->blob) asterism_die("short SSD probe read");
            done++;
        }
    }
    return (double)n * c->blob / (asterism_now() - t0) / 1e9;
}

/* ---------------- warm start ---------------- */

typedef struct { uint32_t magic, n_layer, n_expert, tick; } score_hdr;

bool ec_save_scores(const ec_cache *c, const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    score_hdr h = {0x53545341u, (uint32_t)c->n_layer, (uint32_t)c->n_expert, c->tick};
    size_t nk = (size_t)c->n_layer * c->n_expert;
    float *sc = asterism_malloc(sizeof(float) * nk);
    for (size_t k = 0; k < nk; k++) sc[k] = cache_crf_now(c, (int32_t)k);
    bool ok = fwrite(&h, sizeof(h), 1, f) == 1 && fwrite(sc, sizeof(float), nk, f) == nk &&
              fwrite(c->use_count, sizeof(uint64_t), nk, f) == nk;
    free(sc);
    return fclose(f) == 0 && ok;
}

static const float *g_sort_scores;
static int cmp_score_desc(const void *a, const void *b) {
    float x = g_sort_scores[*(const int32_t *)a], y = g_sort_scores[*(const int32_t *)b];
    return x < y ? 1 : x > y ? -1 : 0;
}

int ec_load_and_preload(ec_cache *c, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    score_hdr h;
    size_t nk = (size_t)c->n_layer * c->n_expert;
    if (fread(&h, sizeof(h), 1, f) != 1 || h.magic != 0x53545341u || h.n_layer != (uint32_t)c->n_layer ||
        h.n_expert != (uint32_t)c->n_expert) { fclose(f); return 0; }
    float *sc = asterism_malloc(sizeof(float) * nk);
    bool ok = fread(sc, sizeof(float), nk, f) == nk && fread(c->use_count, sizeof(uint64_t), nk, f) == nk;
    fclose(f);
    if (!ok) { free(sc); return 0; }
    int32_t *order = asterism_malloc(sizeof(int32_t) * nk);
    for (size_t k = 0; k < nk; k++) order[k] = (int32_t)k;
    g_sort_scores = sc;
    qsort(order, nk, sizeof(int32_t), cmp_score_desc);
    int n = (int)(c->n_free < nk ? c->n_free : nk);
    int32_t *pairs = asterism_malloc(sizeof(int32_t) * 2 * (size_t)n);
    int np = 0;
    for (int i = 0; i < n; i++) {
        if (sc[order[i]] <= 0) break;
        pairs[2 * np] = order[i] / c->n_expert;
        pairs[2 * np + 1] = order[i] % c->n_expert;
        np++;
    }
    int loaded = ec_preload(c, pairs, np);
    // If the warm set exceeds RAM, use GPU duplicates to make room for the
    // next highest-scoring CPU experts. Keep the original scores for routing.
    if (c->device_cached && np == n && n < (int)nk) {
        int extra = 0;
        for (int i = np-1; i >= 0 && n+extra < (int)nk && sc[order[n+extra]] > 0; i--) {
            int key = order[i], slot = c->slot_of[key];
            if (slot < 0 || !c->device_cached(c->warm_context,key)) continue;
            ec_slot *s = &c->slots[slot];
            if (s->state != S_READY || s->pins) continue;
            memset(s,0,sizeof(*s)); s->key = -1;
            c->slot_of[key] = -1;
            c->free_list[c->n_free++] = slot;
            int next = order[n+extra];
            pairs[2*extra] = next / c->n_expert;
            pairs[2*extra+1] = next % c->n_expert;
            extra++;
        }
        loaded += ec_preload(c,pairs,extra);
    }
    for (size_t k = 0; k < nk; k++) { c->crf[k] = sc[k]; c->crf_tick[k] = c->tick; }
    free(pairs);
    free(order);
    free(sc);
    return loaded;
}
