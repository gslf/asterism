// Laboratory only. Keep the warm set fixed between requests without reloading
// all 32 GiB.
static void finish_reads(ec_cache *c) {
  while (c->inflight || fifo_len(&c->pq[0]) || fifo_len(&c->pq[1])) {
    pump(c);
    if (c->inflight)
      reap_one(c, true);
  }
}
int reset_hotset(ec_cache *c) {
  static ec_slot *slots;
  static float *scores;
  static uint32_t *ticks, tick;
  static uint64_t *uses, rng;
  int count = 0;
  finish_reads(c);
  size_t n = (size_t)c->n_expert * c->n_layer;
  if (c->n_free)
    asterism_die("need full warm set");
  if (!slots) {
    slots = asterism_malloc(c->n_slots * sizeof(*slots));
    scores = asterism_malloc(n * sizeof(*scores));
    ticks = asterism_malloc(n * sizeof(*ticks));
    uses = asterism_malloc(n * sizeof(*uses));
    memcpy(slots, c->slots, c->n_slots * sizeof(*slots));
    memcpy(scores, c->crf, n * sizeof(*scores));
    memcpy(ticks, c->crf_tick, n * sizeof(*ticks));
    memcpy(uses, c->use_count, n * sizeof(*uses));
    tick = c->tick;
    rng = c->rng;
  }
  memset(c->slot_of, -1, n * sizeof(*c->slot_of));
  for (uint32_t i = 0; i < c->n_slots; i++) {
    ec_slot *s = c->slots + i;
    if (s->state != S_READY || s->level != EC_FULL || s->pins ||
        slots[i].key < 0)
      asterism_die("not ready");
    int key = slots[i].key;
    if (c->slot_of[key] != -1)
      asterism_die("duplicate expert");
    c->slot_of[key] = i;
    if (s->key == key)
      continue;
    *s = (ec_slot){.key = key,
                   .state = S_LOADING,
                   .level = 0,
                   .want = EC_FULL,
                   .queued = 1};
    fifo_push(&c->pq[PQ_DEMAND], i);
    count++;
  }
  finish_reads(c);
  for (uint32_t i = 0; i < c->n_slots; i++)
    if (c->slots[i].state != S_READY || c->slots[i].key != slots[i].key ||
        c->slots[i].level != EC_FULL)
      asterism_die("unexpected warm set");
  memcpy(c->slots, slots, c->n_slots * sizeof(*slots));
  memcpy(c->crf, scores, n * sizeof(*scores));
  memcpy(c->crf_tick, ticks, n * sizeof(*ticks));
  memcpy(c->use_count, uses, n * sizeof(*uses));
  c->tick = tick;
  c->rng = rng;
  ec_reset_stats(c);
  return count;
}
