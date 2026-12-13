// C. Only the text embedding, first input mixer and raw projections of
// DeltaNet layer zero are independent of history. Never cache convolution,
// positional data, state updates or the output of the layer.
enum { SLOTS = 1024, AB = 2 * Q_DN_NV };
typedef struct {
    int key;
    float qkv[Q_DN_CONV], z[Q_DN_VAL], ab[AB], inj[Q_HC];
} entry;
static entry table[SLOTS];
static float compact[Q_SPEC_MAX + 1][Q_HCW];

void cache_reset(void) {
    for (int i = 0; i < SLOTS; i++)
        table[i].key = -1;
}

static void cached_input(asterism_engine *e, int n, const lin *const *W, float **Y, const int *ldy) {
    if (n > Q_SPEC_MAX + 1)
        asterism_die("unexpected verification batch");
    int misses[Q_SPEC_MAX + 1], count = 0;
    entry *hit[Q_SPEC_MAX + 1] = {0};
    bool decoding = g_diag.phase == PH_VERIFY || g_diag.phase == PH_DECODE;
    int32_t *ids = e->hist + e->n_past;
    for (int i = 0; i < n; i++) {
        int id = ids[i];
        if (id < 0 || q_is_image(id))
            asterism_die("text-only benchmark");
        entry *slot = &table[id % SLOTS];
        if (slot->key == id) {
            hit[i] = slot;
        } else {
            misses[count] = i;
            memcpy(compact[count++], e->X + i * Q_HCW, sizeof(compact[0]));
        }
    }
    if (decoding) {
        metrics.probes += n;
        metrics.hits += n - count;
        metrics.full_hits += count == 0;
    }

    // hc_in uses Y[0] as scratch. Restore hits after computing the misses,
    // but before a conflicting miss can evict an entry.
    static float qkv[Q_SPEC_MAX + 1][Q_DN_CONV], z[Q_SPEC_MAX + 1][Q_DN_VAL], ab[Q_SPEC_MAX + 1][AB],
        inj[Q_SPEC_MAX + 1][Q_HC];
    float *out[] = {qkv[0], z[0], ab[0]};
    if (count) {
        hc_in(e, &e->L[0].ahc, count, compact[0], e->xin, inj[0]);
        lin_mm_group(e, W, out, ldy, 3, e->xin, Q_H, count);
    }
    for (int i = 0; i < n; i++) {
        entry *slot = hit[i];
        if (!slot)
            continue;
        memcpy(Y[0] + i * ldy[0], slot->qkv, sizeof(slot->qkv));
        memcpy(Y[1] + i * ldy[1], slot->z, sizeof(slot->z));
        memcpy(Y[2] + i * ldy[2], slot->ab, sizeof(slot->ab));
        memcpy(e->inj + i * Q_HC, slot->inj, sizeof(slot->inj));
    }
    for (int j = 0; j < count; j++) {
        int i = misses[j], id = ids[i];
        entry *slot = &table[id % SLOTS];
        slot->key = id;
        memcpy(slot->qkv, qkv[j], sizeof(slot->qkv));
        memcpy(slot->z, z[j], sizeof(slot->z));
        memcpy(slot->ab, ab[j], sizeof(slot->ab));
        memcpy(slot->inj, inj[j], sizeof(slot->inj));
        memcpy(Y[0] + i * ldy[0], slot->qkv, sizeof(slot->qkv));
        memcpy(Y[1] + i * ldy[1], slot->z, sizeof(slot->z));
        memcpy(Y[2] + i * ldy[2], slot->ab, sizeof(slot->ab));
        memcpy(e->inj + i * Q_HC, slot->inj, sizeof(slot->inj));
    }
}
