#ifndef ASTERISM_INTERNAL_CACHE_H
#define ASTERISM_INTERNAL_CACHE_H

#include "../expert_cache.h"

#include <errno.h>
#include <fcntl.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <liburing.h>
#endif
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../util.h"

enum { S_EMPTY = 0, S_LOADING = 1, S_READY = 2 };
enum { PQ_DEMAND = 0, PQ_PREFETCH = 1 };

typedef struct {
    int32_t key;          // layer * n_expert + expert, -1 when empty
    uint8_t state;
    uint8_t level;        // level currently valid in the slot (0, COARSE, FULL)
    uint8_t want;         // level the in-flight read will reach
    uint8_t prefetched;   // loaded by a prefetch and not yet used
    uint8_t miss_counted; // demand miss already accounted by ec_request
    uint8_t queued;       // waiting in a submission queue
    int16_t pins;
    double t_submit;
} ec_slot;

typedef struct {
    int32_t *v;
    int head, tail, cap;
} fifo;

struct ec_cache {
#ifdef _WIN32
    HANDLE file, port;
    OVERLAPPED *requests; // one stable address per destination slot, including bandwidth probes
#else
    int fd;
    struct io_uring ring;
    bool ring_ok, fixed_bufs, fixed_file;
#endif
    int n_layer, n_expert;
    uint64_t blob, coarse;
    uint64_t *off;
    uint8_t *arena;
    uint64_t arena_bytes;
    uint32_t n_slots;
    int32_t *slot_of;     // [L*E] slot index or -1
    ec_slot *slots;
    int32_t *free_list;
    uint32_t n_free;
    // LRFU state (kept for every key, also when not resident = frequency memory)
    float *crf;
    uint32_t *crf_tick;
    float lambda;
    uint32_t tick;
    uint64_t *use_count;
    // io
    int qd, inflight;
    fifo pq[2];
    uint64_t rng;
    ec_stats st;
    void (*warm_observer)(void *, int, const void *);
    bool (*device_cached)(void *context, int key);
    void *warm_context;
};

// io.c
void cache_fifo_init(fifo *f, int cap);
int cache_fifo_len(const fifo *f);
void cache_fifo_push(fifo *f, int32_t x);
void cache_queue_read(ec_cache *c, int32_t slot, uint64_t offset, uint64_t part, unsigned len);
void cache_pump(ec_cache *c);
bool cache_next_completion(ec_cache *c, bool block, int32_t *slot, int *bytes);
bool cache_reap_one(ec_cache *c, bool block);

// slots.c
uint64_t cache_xs(uint64_t *s);
float cache_crf_now(const ec_cache *c, int32_t key);
void cache_crf_touch(ec_cache *c, int32_t key, float w);
int32_t cache_start_load(ec_cache *c, int32_t key, bool demand, int level);

#endif
