// Parse integers and floating-point values in the WebAssembly build.
#include <ctype.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

unsigned long long strtoull(const char *s, char **end, int base) {
    const char *p = s;
    while (isspace(*p)) p++;
    if (*p == '+') p++;
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] | 32) == 'x' && isxdigit(p[2])) { p += 2; base = 16; }
    if (!base) base = 10;
    unsigned long long v = 0;
    const char *start = p;
    for (;; p++) {
        int d = isdigit(*p) ? *p - '0' : isalpha(*p) ? (*p | 32) - 'a' + 10 : 99;
        if (d >= base) break;
        v = v * (unsigned)base + (unsigned)d;
    }
    if (end) *end = (char *)(p == start ? s : p);
    return v;
}

long long strtoll(const char *s, char **end, int base) {
    const char *p = s;
    while (isspace(*p)) p++;
    bool neg = *p == '-';
    if (neg) p++;
    char *e;
    unsigned long long v = strtoull(p, &e, base);
    if (end) *end = e == p ? (char *)s : e;
    return neg ? -(long long)v : (long long)v;
}

long strtol(const char *s, char **end, int base) { return (long)strtoll(s, end, base); }
int atoi(const char *s) { return (int)strtoll(s, NULL, 10); }

double strtod(const char *s, char **end) {
    const char *p = s;
    while (isspace(*p)) p++;
    bool neg = *p == '-';
    if (*p == '-' || *p == '+') p++;
    double v = 0;
    int digits = 0, ex = 0;
    for (; isdigit(*p); p++, digits++) v = v * 10 + (*p - '0');
    if (*p == '.')
        for (p++; isdigit(*p); p++, digits++, ex--) v = v * 10 + (*p - '0');
    if (!digits) {
        if (end) *end = (char *)s;
        return 0;
    }
    if ((*p | 32) == 'e') {
        const char *q = p + 1;
        bool eneg = *q == '-';
        if (*q == '-' || *q == '+') q++;
        if (isdigit(*q)) {
            int e = 0;
            for (; isdigit(*q); q++) if (e < 1000) e = e * 10 + (*q - '0');
            ex += eneg ? -e : e;
            p = q;
        }
    }
    double scale = 1, b = 10;   // 10^|ex| by squaring
    for (int e = ex < 0 ? -ex : ex; e; e >>= 1, b *= b) if (e & 1) scale *= b;
    v = ex < 0 ? v / scale : v * scale;
    if (end) *end = (char *)p;
    return neg ? -v : v;
}
