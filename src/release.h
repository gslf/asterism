#ifndef ASTERISM_RELEASE_H
#define ASTERISM_RELEASE_H
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define RESTART_RELEASE 42
#define VERSION_SIZE 32
#ifdef _WIN32
#define EXE_SUFFIX ".exe"
#else
#define EXE_SUFFIX ""
#endif

// Only numeric release identifiers may become directory names or arguments.
static inline int64_t release_number(const char *s) {
    int64_t result = 0;
    for (int i = 0; i < 3; i++) {
        size_t n = strspn(s, "0123456789");
        if (!n || n > 6 || (n > 1 && *s == '0')) return -1;
        int part = 0;
        while (n--) part = 10 * part + *s++ - '0';
        result = 1000000 * result + part;
        if (i < 2 && *s++ != '.') return -1;
    }
    return *s ? -1 : result;
}

static inline bool read_version(const char *file, char version[VERSION_SIZE]) {
    FILE *f = fopen(file, "rb");
    if (!f) return false;
    size_t n = fread(version, 1, VERSION_SIZE, f);
    bool ok = feof(f) && n < VERSION_SIZE;
    fclose(f);
    if (!ok || memchr(version, 0, n)) return false;
    while (n && (version[n-1] == '\r' || version[n-1] == '\n')) n--;
    version[n] = 0;
    return release_number(version) >= 0;
}
#endif
