// Allocate the expert cache and manage platform-specific resources.
#define _GNU_SOURCE
#include "cache/internal.h"

ec_cache *ec_open(const ec_config *cfg, char *err, int errlen) {
    if (cfg->blob_bytes % 4096 || cfg->coarse_bytes % 4096) { snprintf(err, errlen, "expert blob sizes must be 4 KiB aligned"); return NULL; }
    ec_cache *c = asterism_calloc(1, sizeof(*c));
    c->warm_observer = cfg->warm_observer;
    c->warm_context = cfg->warm_context;
    c->device_cached = cfg->device_cached;
    c->n_layer = cfg->n_layer;
    c->n_expert = cfg->n_expert;
    c->blob = cfg->blob_bytes;
    c->coarse = cfg->coarse_bytes;
    size_t nk = (size_t)cfg->n_layer * cfg->n_expert;
    c->off = asterism_malloc(nk * sizeof(uint64_t));
    memcpy(c->off, cfg->offset, nk * sizeof(uint64_t));
    for (size_t i = 0; i < nk; i++)
        if (c->off[i] % 4096) { snprintf(err, errlen, "expert offset not 4 KiB aligned"); free(c->off); free(c); return NULL; }
#ifdef _WIN32
    DWORD flags = FILE_FLAG_OVERLAPPED | FILE_FLAG_NO_BUFFERING;
    c->file = CreateFileA(cfg->path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                          OPEN_EXISTING, flags, NULL);
    if (c->file == INVALID_HANDLE_VALUE)
        c->file = CreateFileA(cfg->path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                              OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (c->file == INVALID_HANDLE_VALUE) {
        snprintf(err, errlen, "open %s: Windows error %lu", cfg->path, GetLastError());
        ec_close(c); return NULL;
    }
#else
    c->fd = open(cfg->path, O_RDONLY | O_DIRECT);
    if (c->fd < 0) {
        c->fd = open(cfg->path, O_RDONLY);
        if (c->fd < 0) { snprintf(err, errlen, "open %s: %s", cfg->path, strerror(errno)); free(c->off); free(c); return NULL; }
        LOGI("expert cache: O_DIRECT unavailable, using buffered reads");
    }
#endif
    uint64_t want = cfg->all_resident ? (uint64_t)nk * c->blob : cfg->cache_bytes;
    uint64_t slots = want / c->blob;
    if (slots > nk) slots = nk;
    if (slots < (uint64_t)cfg->n_expert) {
        snprintf(err, errlen, "cache needs at least %.2f GiB", cfg->n_expert * c->blob / 1073741824.0);
        ec_close(c);
        return NULL;
    }
    c->n_slots = (uint32_t)slots;
    c->arena_bytes = slots * c->blob;
    c->arena = asterism_mmap_anon(c->arena_bytes, true);
    c->slots = asterism_calloc(slots, sizeof(ec_slot));
    c->free_list = asterism_malloc(sizeof(int32_t) * slots);
    for (uint32_t i = 0; i < slots; i++) {
        c->slots[i].key = -1;
        c->free_list[i] = (int32_t)(slots - 1 - i);
    }
    c->n_free = (uint32_t)slots;
    c->slot_of = asterism_malloc(sizeof(int32_t) * nk);
    for (size_t i = 0; i < nk; i++) c->slot_of[i] = -1;
    c->crf = asterism_calloc(nk, sizeof(float));
    c->crf_tick = asterism_calloc(nk, sizeof(uint32_t));
    c->use_count = asterism_calloc(nk, sizeof(uint64_t));
    c->lambda = cfg->decay >= 0 ? cfg->decay : 0.002f;
    c->qd = cfg->queue_depth > 0 ? cfg->queue_depth : 64;
    c->rng = 0x2545F4914F6CDD1Dull;
    cache_fifo_init(&c->pq[0], (int)slots + 2);
    cache_fifo_init(&c->pq[1], (int)slots + 2);
    c->st.layer_hits = asterism_calloc(cfg->n_layer, sizeof(uint64_t));
    c->st.layer_misses = asterism_calloc(cfg->n_layer, sizeof(uint64_t));
    c->st.slots = slots;

#ifdef _WIN32
    c->port = CreateIoCompletionPort(c->file, NULL, 0, 1);
    if (!c->port) {
        snprintf(err, errlen, "creating expert completion port failed (%lu)", GetLastError());
        ec_close(c); return NULL;
    }
    c->requests = asterism_calloc(slots, sizeof(OVERLAPPED));
    LOGI("expert cache: %u slots, %.2f GiB, overlapped SSD reads", c->n_slots, c->arena_bytes / 1073741824.0);
#else
    struct io_uring_params p;
    memset(&p, 0, sizeof(p));
    if (cfg->sqpoll_cpu >= 0) {
        p.flags = IORING_SETUP_SQPOLL | IORING_SETUP_SQ_AFF;
        p.sq_thread_cpu = (unsigned)cfg->sqpoll_cpu;
        p.sq_thread_idle = 50;
    }
    int r = io_uring_queue_init_params((unsigned)c->qd, &c->ring, &p);
    if (r < 0 && cfg->sqpoll_cpu >= 0) {
        memset(&p, 0, sizeof(p));
        r = io_uring_queue_init_params((unsigned)c->qd, &c->ring, &p);
    }
    if (r < 0) { snprintf(err, errlen, "io_uring init: %s", strerror(-r)); ec_close(c); return NULL; }
    c->ring_ok = true;
    c->fixed_file = io_uring_register_files(&c->ring, &c->fd, 1) == 0;
    // fixed buffers need RLIMIT_MEMLOCK; plain reads are used otherwise
    uint64_t per = (1ull << 30) / c->blob * c->blob;
    if (per == 0) per = c->blob;
    uint32_t nb = (uint32_t)((c->arena_bytes + per - 1) / per);
    struct iovec *iov = asterism_malloc(sizeof(struct iovec) * nb);
    for (uint32_t i = 0; i < nb; i++) {
        iov[i].iov_base = c->arena + (uint64_t)i * per;
        uint64_t rem = c->arena_bytes - (uint64_t)i * per;
        iov[i].iov_len = rem < per ? rem : per;
    }
    c->fixed_bufs = io_uring_register_buffers(&c->ring, iov, nb) == 0;
    free(iov);
    LOGI("expert cache: %u slots x %.2f MiB = %.2f GiB (%s%s%s)", c->n_slots, c->blob / 1048576.0,
         c->arena_bytes / 1073741824.0, cfg->sqpoll_cpu >= 0 && (p.flags & IORING_SETUP_SQPOLL) ? "sqpoll, " : "",
         c->fixed_bufs ? "fixed buffers" : "plain buffers", c->coarse ? ", two-level planar experts" : "");
#endif
    return c;
}

void ec_close(ec_cache *c) {
    if (!c) return;
#ifdef _WIN32
    while (c->inflight > 0) {
        DWORD bytes;
        ULONG_PTR key;
        OVERLAPPED *ov;
        GetQueuedCompletionStatus(c->port, &bytes, &key, &ov, INFINITE);
        if (!ov) asterism_die("failed to drain expert reads");
        c->inflight--;
    }
    if (c->file && c->file != INVALID_HANDLE_VALUE) CloseHandle(c->file);
    if (c->port) CloseHandle(c->port);
    free(c->requests);
#else
    if (c->ring_ok) {
        while (c->inflight > 0) {
            struct io_uring_cqe *cqe;
            if (io_uring_wait_cqe(&c->ring, &cqe) < 0) break;
            io_uring_cqe_seen(&c->ring, cqe);
            c->inflight--;
        }
        io_uring_queue_exit(&c->ring);
    }
    if (c->fd >= 0) close(c->fd);
#endif
    asterism_munmap(c->arena, c->arena_bytes);
    free(c->slots); free(c->free_list); free(c->slot_of); free(c->crf); free(c->crf_tick);
    free(c->use_count); free(c->off); free(c->pq[0].v); free(c->pq[1].v);
    free(c->st.layer_hits); free(c->st.layer_misses);
    free(c);
}

void ec_tick(ec_cache *c, int tokens) { c->tick += (uint32_t)tokens; }
uint64_t ec_read_bytes(const ec_cache *c) { return c->st.bytes_read; }
