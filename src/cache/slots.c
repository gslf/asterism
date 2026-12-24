// Acquire, pin and evict cache slots for routed experts.
#define _GNU_SOURCE
#include "internal.h"

uint64_t cache_xs(uint64_t *s) { *s ^= *s << 13; *s ^= *s >> 7; *s ^= *s << 17; return *s; }

float cache_crf_now(const ec_cache *c, int32_t key) {
    uint32_t dt = c->tick - c->crf_tick[key];
    if (dt == 0 || c->lambda == 0) return c->crf[key];
    return c->crf[key] * exp2f(-c->lambda * (float)dt);
}

void cache_crf_touch(ec_cache *c, int32_t key, float w) {
    c->crf[key] = cache_crf_now(c, key) + (w > 0 ? w : 0.05f);
    c->crf_tick[key] = c->tick;
    c->use_count[key]++;
}

// Sample a few slots and evict the one with the lowest decayed score.
static int32_t pick_victim(ec_cache *c) {
    int32_t best = -1;
    float best_score = INFINITY;
    const int samples = 24;
    int valid = 0;
    for (int tries = 0; tries < samples * 8 && valid < samples; tries++) {
        int32_t s = (int32_t)(cache_xs(&c->rng) % c->n_slots);
        ec_slot *sl = &c->slots[s];
        if (sl->state != S_READY || sl->pins > 0) continue;
        valid++;
        if (c->device_cached && c->device_cached(c->warm_context, sl->key)) return s;
        float sc = cache_crf_now(c, sl->key);
        if (sl->prefetched) sc *= 0.5f;   // never-used prefetches are cheap to drop
        if (sc < best_score) { best_score = sc; best = s; }
    }
    if (best < 0) {
        for (uint32_t s = 0; s < c->n_slots; s++) {
            ec_slot *sl = &c->slots[s];
            if (sl->state != S_READY || sl->pins > 0) continue;
            float sc = cache_crf_now(c, sl->key);
            if (sc < best_score) { best_score = sc; best = (int32_t)s; }
        }
    }
    return best;
}

static int32_t alloc_slot(ec_cache *c, bool demand) {
    if (c->n_free) return c->free_list[--c->n_free];
    for (int attempt = 0; attempt < 1000000; attempt++) {
        int32_t v = pick_victim(c);
        if (v >= 0) {
            ec_slot *s = &c->slots[v];
            if (s->prefetched) c->st.prefetch_wasted++;
            c->slot_of[s->key] = -1;
            memset(s, 0, sizeof(*s));
            s->key = -1;
            c->st.evictions++;
            return v;
        }
        if (!demand) return -1;
        if (c->inflight == 0) asterism_die("expert cache too small: all slots pinned");
        cache_reap_one(c, true);
    }
    return -1;
}

int32_t cache_start_load(ec_cache *c, int32_t key, bool demand, int level) {
    int32_t slot = alloc_slot(c, demand);
    if (slot < 0) return -1;
    ec_slot *s = &c->slots[slot];
    memset(s, 0, sizeof(*s));
    s->key = key;
    s->state = S_LOADING;
    s->want = (uint8_t)(c->coarse ? level : EC_FULL);
    s->prefetched = !demand;
    s->queued = 1;
    c->slot_of[key] = slot;
    cache_fifo_push(&c->pq[demand ? PQ_DEMAND : PQ_PREFETCH], slot);
    return slot;
}

// Bring a resident coarse slot to full level (reads only the fine planes).
static void start_upgrade(ec_cache *c, int32_t slot, bool demand) {
    ec_slot *s = &c->slots[slot];
    if (s->state != S_READY || s->level >= EC_FULL || !c->coarse) return;
    s->state = S_LOADING;
    s->want = EC_FULL;
    s->queued = 1;
    cache_fifo_push(&c->pq[demand ? PQ_DEMAND : PQ_PREFETCH], slot);
}

bool ec_prefetch(ec_cache *c, int layer, int expert, float weight, int level) {
    int32_t key = layer * c->n_expert + expert;
    (void)weight;
    int32_t slot = c->slot_of[key];
    if (slot >= 0) {
        ec_slot *s = &c->slots[slot];
        if (s->state == S_READY && s->level >= level) return true;
        if (s->state == S_READY && level == EC_FULL) { start_upgrade(c, slot, false); cache_pump(c); }
        return false;
    }
    if (cache_start_load(c, key, false, level) >= 0) c->st.prefetch_issued++;
    cache_pump(c);
    return false;
}

int ec_resident_level(const ec_cache *c, int layer, int expert) {
    int32_t slot = c->slot_of[layer * c->n_expert + expert];
    if (slot < 0) return 0;
    const ec_slot *s = &c->slots[slot];
    // a slot being upgraded keeps its coarse data valid
    if (s->state == S_READY || (s->state == S_LOADING && s->level == EC_COARSE)) return s->level;
    return 0;
}

const uint8_t *ec_try_acquire(ec_cache *c, int layer, int expert, float weight, int min_level, int *level_out) {
    int32_t key = layer * c->n_expert + expert;
    int32_t slot = c->slot_of[key];
    if (slot < 0) return NULL;
    ec_slot *s = &c->slots[slot];
    int lvl = s->state == S_READY ? s->level : (s->state == S_LOADING && s->level == EC_COARSE ? EC_COARSE : 0);
    if (lvl < min_level || lvl == 0) return NULL;
    if (s->miss_counted) s->miss_counted = 0;          // arrived after a counted miss: not a new hit
    else {
        c->st.lookups++;
        c->st.hits++;
        c->st.layer_hits[layer]++;
        cache_crf_touch(c, key, weight);
    }
    if (s->prefetched) { c->st.prefetch_useful++; s->prefetched = 0; }
    s->pins++;
    if (level_out) *level_out = lvl;
    return c->arena + (uint64_t)slot * c->blob;
}

void ec_request(ec_cache *c, int layer, int expert, float weight, int level) {
    int32_t key = layer * c->n_expert + expert;
    int32_t slot = c->slot_of[key];
    if (!c->coarse) level = EC_FULL;
    if (slot >= 0 && c->slots[slot].state == S_READY && c->slots[slot].level >= level) return;
    c->st.lookups++;
    c->st.misses++;
    c->st.layer_misses[layer]++;
    cache_crf_touch(c, key, weight);
    if (slot >= 0) {
        ec_slot *s = &c->slots[slot];
        if (s->prefetched) { c->st.prefetch_late++; s->prefetched = 0; }
        if (s->state == S_READY) start_upgrade(c, slot, true);
        else if (s->queued) cache_fifo_push(&c->pq[PQ_DEMAND], slot);  // promote a queued prefetch
        else if (s->want < level) { /* in flight at coarse: upgraded after it lands */ }
    } else {
        slot = cache_start_load(c, key, true, level);
    }
    if (slot >= 0) c->slots[slot].miss_counted = 1;
    cache_pump(c);
}

const uint8_t *ec_acquire(ec_cache *c, int layer, int expert, float weight, int level, int *level_out) {
    int32_t key = layer * c->n_expert + expert;
    if (!c->coarse) level = EC_FULL;
    const uint8_t *p = ec_try_acquire(c, layer, expert, weight, level, level_out);
    if (p) return p;
    ec_request(c, layer, expert, weight, level);
    double t0 = asterism_now();
    for (;;) {
        int32_t slot = c->slot_of[key];
        ec_slot *s = &c->slots[slot];
        if (s->state == S_READY && s->level < level) start_upgrade(c, slot, true);
        if (s->state == S_READY && s->level >= level) break;
        cache_pump(c);
        cache_reap_one(c, true);
    }
    c->st.stall_s += asterism_now() - t0;
    return ec_try_acquire(c, layer, expert, weight, level, level_out);
}

bool ec_wait_any(ec_cache *c) {
    cache_pump(c);
    if (c->inflight == 0) return false;
    double t0 = asterism_now();
    cache_reap_one(c, true);
    c->st.stall_s += asterism_now() - t0;
    ec_poll(c);
    return true;
}

void ec_release(ec_cache *c, int layer, int expert) {
    int32_t slot = c->slot_of[layer * c->n_expert + expert];
    if (slot >= 0 && c->slots[slot].pins > 0) c->slots[slot].pins--;
}
