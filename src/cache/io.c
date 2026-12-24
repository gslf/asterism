// Submit expert reads and track completions.
#define _GNU_SOURCE
#include "internal.h"

void cache_fifo_init(fifo *f, int cap) { f->v = asterism_malloc(sizeof(int32_t) * cap); f->cap = cap; f->head = f->tail = 0; }
int cache_fifo_len(const fifo *f) { return (f->tail - f->head + f->cap) % f->cap; }
void cache_fifo_push(fifo *f, int32_t x) {
    if (cache_fifo_len(f) == f->cap - 1) return;
    f->v[f->tail] = x;
    f->tail = (f->tail + 1) % f->cap;
}
static int32_t fifo_pop(fifo *f) {
    int32_t x = f->v[f->head];
    f->head = (f->head + 1) % f->cap;
    return x;
}

static int lat_bucket(double s) {
    double us = s * 1e6;
    int b = 0;
    while (us >= 1.0 && b < 15) { us *= 0.5; b++; }
    return b;
}

// byte range of the read that takes a slot from `level` to `want`
static void read_range(const ec_cache *c, const ec_slot *s, uint64_t *off, uint64_t *len) {
    if (s->level == EC_COARSE && s->want == EC_FULL) { *off = c->coarse; *len = c->blob - c->coarse; }
    else if (s->want == EC_COARSE && c->coarse) { *off = 0; *len = c->coarse; }
    else { *off = 0; *len = c->blob; }
}

static void complete(ec_cache *c, int32_t slot, int bytes) {
    ec_slot *s = &c->slots[slot];
    uint64_t off, len;
    read_range(c, s, &off, &len);
    if (bytes != (int)len) {
#ifdef _WIN32
        asterism_die("short expert read (key %d, got %d of %llu)", s->key, bytes, (unsigned long long)len);
#else
        // short read / error: retry synchronously so correctness never depends on io_uring
        uint8_t *dst = c->arena + (uint64_t)slot * c->blob + off;
        ssize_t got = pread(c->fd, dst, len, (off_t)(c->off[s->key] + off));
        if (got != (ssize_t)len) asterism_die("expert read failed (key %d): %s", s->key, strerror(errno));
#endif
    }
    double lat = asterism_now() - s->t_submit;
    c->st.read_lat_sum_s += lat;
    c->st.lat_hist[lat_bucket(lat)]++;
    s->level = s->want;
    s->state = S_READY;
    c->inflight--;
}

void cache_queue_read(ec_cache *c, int32_t slot, uint64_t offset, uint64_t part, unsigned len) {
    uint8_t *dst = c->arena + (uint64_t)slot * c->blob + part;
#ifdef _WIN32
    OVERLAPPED *ov = &c->requests[slot];
    *ov = (OVERLAPPED){.Offset = (DWORD)offset, .OffsetHigh = (DWORD)(offset >> 32)};
    if (!ReadFile(c->file, dst, len, NULL, ov) && GetLastError() != ERROR_IO_PENDING)
        asterism_die("expert read submission failed (%lu)", GetLastError());
#else
    struct io_uring_sqe *sqe = io_uring_get_sqe(&c->ring);
    int fd = c->fixed_file ? 0 : c->fd;
    if (c->fixed_bufs) {
        uint64_t per = (1ull << 30) / c->blob * c->blob;
        if (!per) per = c->blob;
        io_uring_prep_read_fixed(sqe, fd, dst, len, offset, (int)(((uint64_t)slot * c->blob) / per));
    } else io_uring_prep_read(sqe, fd, dst, len, offset);
    if (c->fixed_file) sqe->flags |= IOSQE_FIXED_FILE;
    io_uring_sqe_set_data64(sqe, (uint64_t)slot);
#endif
}

static void submit_slot(ec_cache *c, int32_t slot) {
    ec_slot *s = &c->slots[slot];
    uint64_t off, len;
    read_range(c, s, &off, &len);
    cache_queue_read(c, slot, c->off[s->key] + off, off, (unsigned)len);
    s->t_submit = asterism_now();
    s->queued = 0;
    c->inflight++;
    c->st.reads++;
    c->st.bytes_read += len;
    if (len != c->blob) { if (s->level == EC_COARSE) c->st.upgrades++; else c->st.coarse_reads++; }
}

void cache_pump(ec_cache *c) {
    int n = 0;
    while (c->inflight < c->qd) {
        int32_t slot;
        if (cache_fifo_len(&c->pq[PQ_DEMAND])) slot = fifo_pop(&c->pq[PQ_DEMAND]);
        else if (cache_fifo_len(&c->pq[PQ_PREFETCH])) slot = fifo_pop(&c->pq[PQ_PREFETCH]);
        else break;
        if (c->slots[slot].state != S_LOADING || !c->slots[slot].queued) continue;  // already submitted
        submit_slot(c, slot);
        n++;
    }
#ifndef _WIN32
    if (n && io_uring_submit(&c->ring) < 0) asterism_die("expert read submission failed");
#else
    (void)n;
#endif
}

bool cache_next_completion(ec_cache *c, bool block, int32_t *slot, int *bytes) {
#ifdef _WIN32
    OVERLAPPED *ov = NULL;
    DWORD got = 0;
    ULONG_PTR key;
    BOOL ok = GetQueuedCompletionStatus(c->port, &got, &key, &ov, block ? INFINITE : 0);
    if (!ov) {
        if (!ok && GetLastError() == WAIT_TIMEOUT) return false;
        asterism_die("expert completion port failed (%lu)", GetLastError());
    }
    *slot = (int32_t)(ov - c->requests);
    *bytes = ok ? (int)got : -1;
#else
    struct io_uring_cqe *cqe;
    int r;
    do {
        r = block ? io_uring_wait_cqe(&c->ring, &cqe) : io_uring_peek_cqe(&c->ring, &cqe);
    } while (r == -EINTR);
    if (r == -EAGAIN) return false;
    if (r < 0) asterism_die("expert read completion: %s", strerror(-r));
    *slot = (int32_t)io_uring_cqe_get_data64(cqe);
    *bytes = cqe->res;
    io_uring_cqe_seen(&c->ring, cqe);
#endif
    return true;
}

bool cache_reap_one(ec_cache *c, bool block) {
    int32_t slot;
    int bytes;
    if (!cache_next_completion(c, block, &slot, &bytes)) return false;
    complete(c, slot, bytes);
    return true;
}

void ec_poll(ec_cache *c) {
    while (c->inflight && cache_reap_one(c, false)) {}
    cache_pump(c);
}
