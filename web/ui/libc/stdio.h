// Formatted output into memory, for wasm32 without a C library (in libc.c). There are no files or streams.
#ifndef UI_STDIO_H
#define UI_STDIO_H

#include <stdarg.h>
#include <stddef.h>

int snprintf(char *buf, size_t cap, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
int vsnprintf(char *buf, size_t cap, const char *fmt, va_list ap);

#endif
