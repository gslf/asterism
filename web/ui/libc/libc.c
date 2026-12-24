// Allocate WebAssembly memory using reusable size classes.
#include <ctype.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- memory ----------------
 * Blocks come in power-of-two sizes, from 32 bytes up. The first 16 bytes of a block hold its size class; a freed
 * block goes on the free list of its class and is handed out again for the next request of that class. New blocks
 * are cut from the top of the heap, which grows the wasm memory when it needs to. Simple, fast, and enough for a
 * page whose allocations are mostly short-lived strings. */

#define HEAD 16

extern unsigned char __heap_base;
static void *g_free[32];
static uintptr_t g_top;

static int size_class(size_t n) {
    int k = 5;
    while (k < 31 && ((size_t)1 << k) < n + HEAD) k++;
    return k;
}

void *malloc(size_t n) {
    if (n > ((size_t)1 << 30)) return NULL;
    int k = size_class(n);
    char *b = g_free[k];
    if (b) g_free[k] = *(void **)(b + HEAD);
    else {
        if (!g_top) g_top = ((uintptr_t)&__heap_base + 15) & ~(uintptr_t)15;
        uintptr_t end = g_top + ((uintptr_t)1 << k);
        uintptr_t have = __builtin_wasm_memory_size(0) * 65536;
        if (end > have && __builtin_wasm_memory_grow(0, (end - have + 65535) / 65536) == (size_t)-1) return NULL;
        b = (char *)g_top;
        g_top = end;
    }
    *(size_t *)b = (size_t)k;
    return b + HEAD;
}

void free(void *p) {
    if (!p) return;
    char *b = (char *)p - HEAD;
    size_t k = *(size_t *)b;
    *(void **)p = g_free[k];
    g_free[k] = b;
}

void *realloc(void *p, size_t n) {
    if (!p) return malloc(n);
    size_t room = ((size_t)1 << *(size_t *)((char *)p - HEAD)) - HEAD;
    if (n <= room) return p;
    void *q = malloc(n);
    if (q) memcpy(q, p, room);
    free(p);
    return q;
}

void *calloc(size_t n, size_t size) {
    if (size && n > ((size_t)1 << 30) / size) return NULL;
    void *p = malloc(n * size);
    if (p) memset(p, 0, n * size);
    return p;
}
