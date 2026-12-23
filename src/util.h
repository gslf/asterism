// Shared helpers: logging, timing, allocation, half/bfloat conversions.
#ifndef ASTERISM_UTIL_H
#define ASTERISM_UTIL_H

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <stdlib.h>
#ifdef _WIN32
#include <malloc.h>
#define asterism_aligned_free _aligned_free
#else
#define asterism_aligned_free free
#endif

#ifndef ASTERISM_VERSION
#define ASTERISM_VERSION "2.3.0"
#endif

#define ASTERISM_MIN(a, b) ((a) < (b) ? (a) : (b))
#define ASTERISM_MAX(a, b) ((a) > (b) ? (a) : (b))
#define ASTERISM_ALIGN_UP(x, a) (((x) + (a) - 1) / (a) * (a))
#define ASTERISM_LIKELY(x) __builtin_expect(!!(x), 1)
#define ASTERISM_UNLIKELY(x) __builtin_expect(!!(x), 0)

static inline double asterism_now(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static inline uint64_t asterism_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

extern int asterism_log_level;  // 0 quiet, 1 info, 2 verbose, 3 debug
void asterism_log(int level, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
#define LOGI(...) asterism_log(1, __VA_ARGS__)
#define LOGV(...) asterism_log(2, __VA_ARGS__)
#define LOGD(...) asterism_log(3, __VA_ARGS__)
void asterism_die(const char *fmt, ...) __attribute__((format(printf, 1, 2), noreturn));

void *asterism_malloc(size_t n);
void *asterism_calloc(size_t n, size_t sz);
void *asterism_aligned(size_t align, size_t n);  // zeroed; release with asterism_aligned_free
void *asterism_mmap_anon(size_t n, bool huge);   // anonymous mapping (zeroed)
void asterism_munmap(void *p, size_t n);
char *asterism_read_file(const char *path, size_t *len);
char *asterism_strdup(const char *s);
const char *asterism_model_root(void);
const char *asterism_exe_dir(void);              // the folder of the program, "." when unknown
char *asterism_base64(const void *data, size_t n);           // malloc'ed, NUL terminated
void *asterism_unbase64(const char *s, size_t *n);           // malloc'ed; NULL when s is not base64
uint64_t asterism_mem_available(void);           // bytes
uint64_t asterism_mem_total(void);               // bytes
uint64_t asterism_rss(void);                     // resident set size, bytes

static inline float asterism_bf16_to_f32(uint16_t h) {
    union { uint32_t u; float f; } v = {.u = (uint32_t)h << 16};
    return v.f;
}
static inline uint16_t asterism_f32_to_bf16(float f) {
    union { uint32_t u; float f; } v = {.f = f};
    uint32_t r = v.u + 0x7FFF + ((v.u >> 16) & 1);
    return (uint16_t)(r >> 16);
}
float asterism_f16_to_f32(uint16_t h);
uint16_t asterism_f32_to_f16(float f);
// FP8 e4m3 (OCP, "fn": no inf, max 448)
float asterism_e4m3_to_f32(uint8_t x);

#endif
