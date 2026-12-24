// Measure memory bandwidth across the engine thread pool.
#define _GNU_SOURCE
#include "../diag.h"

#include "../simd.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../util.h"

#include "../threadpool.h"

typedef struct { const uint8_t *p; double sink[256]; } probe_ctx;

static void probe_task(void *ctx, int64_t b, int64_t e, int tid) {
    probe_ctx *pc = ctx;
    __m256i a0 = _mm256_setzero_si256(), a1 = a0, a2 = a0, a3 = a0;
    for (int64_t c = b; c < e; c++) {
        const uint8_t *p = pc->p + (size_t)c * (1u << 20);
        for (size_t i = 0; i < (1u << 20); i += 128) {
            a0 = _mm256_add_epi64(a0, _mm256_load_si256((const __m256i *)(p + i)));
            a1 = _mm256_add_epi64(a1, _mm256_load_si256((const __m256i *)(p + i + 32)));
            a2 = _mm256_add_epi64(a2, _mm256_load_si256((const __m256i *)(p + i + 64)));
            a3 = _mm256_add_epi64(a3, _mm256_load_si256((const __m256i *)(p + i + 96)));
        }
    }
    a0 = _mm256_add_epi64(_mm256_add_epi64(a0, a1), _mm256_add_epi64(a2, a3));
    pc->sink[tid & 255] += (double)_mm256_extract_epi64(a0, 0);
}

double diag_probe_ram(struct tp_pool *tp) {
    const int chunks = 768;  // 768 MiB working set, far beyond the LLC
    uint8_t *buf = asterism_mmap_anon((size_t)chunks << 20, true);
    memset(buf, 1, (size_t)chunks << 20);
    probe_ctx pc = {.p = buf};
    double best = 0;
    for (int rep = 0; rep < 4; rep++) {
        double t0 = asterism_now();
        tp_for(tp, chunks, 4, probe_task, &pc);
        double gbs = (double)chunks * (1u << 20) / (asterism_now() - t0) / 1e9;
        if (gbs > best) best = gbs;
    }
    asterism_munmap(buf, (size_t)chunks << 20);
    g_diag.peak_ram_gbs = best;
    return best;
}
