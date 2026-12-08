// The few C library functions the UI uses, for wasm32 without a C library (they live in libc.c).
#ifndef UI_STDLIB_H
#define UI_STDLIB_H

#include <stddef.h>

void *malloc(size_t n);
void *calloc(size_t n, size_t size);
void *realloc(void *p, size_t n);
void free(void *p);
double strtod(const char *s, char **end);
long strtol(const char *s, char **end, int base);
long long strtoll(const char *s, char **end, int base);
unsigned long long strtoull(const char *s, char **end, int base);
int atoi(const char *s);
static inline int abs(int x) { return x < 0 ? -x : x; }

#endif
