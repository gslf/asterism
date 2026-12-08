// A small C library for the UI on wasm32: memory, strings, number parsing and printf. Only what the UI and
// src/json.c use. The native test build links the system C library instead of this file.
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

/* ---------------- memory and strings ---------------- */

void *memcpy(void *d, const void *s, size_t n) {
    unsigned char *o = d;
    const unsigned char *i = s;
    while (n--) *o++ = *i++;
    return d;
}

void *memmove(void *d, const void *s, size_t n) {
    unsigned char *o = d;
    const unsigned char *i = s;
    if (o < i) while (n--) *o++ = *i++;
    else while (n--) o[n] = i[n];
    return d;
}

void *memset(void *d, int c, size_t n) {
    unsigned char *o = d;
    while (n--) *o++ = (unsigned char)c;
    return d;
}

int memcmp(const void *a, const void *b, size_t n) {
    const unsigned char *x = a, *y = b;
    for (; n; n--, x++, y++) if (*x != *y) return *x - *y;
    return 0;
}

void *memchr(const void *s, int c, size_t n) {
    for (const unsigned char *p = s; n; n--, p++) if (*p == (unsigned char)c) return (void *)p;
    return NULL;
}

size_t strlen(const char *s) {
    const char *p = s;
    while (*p) p++;
    return (size_t)(p - s);
}

size_t strnlen(const char *s, size_t max) {
    size_t n = 0;
    while (n < max && s[n]) n++;
    return n;
}

int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) a++, b++;
    return (unsigned char)*a - (unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n) {
    for (; n; n--, a++, b++) {
        if (*a != *b) return (unsigned char)*a - (unsigned char)*b;
        if (!*a) return 0;
    }
    return 0;
}

char *strchr(const char *s, int c) {
    for (;; s++) {
        if (*s == (char)c) return (char *)s;
        if (!*s) return NULL;
    }
}

char *strrchr(const char *s, int c) {
    const char *last = NULL;
    for (;; s++) {
        if (*s == (char)c) last = s;
        if (!*s) return (char *)last;
    }
}

char *strstr(const char *h, const char *n) {
    size_t nl = strlen(n);
    for (; *h; h++) if (!strncmp(h, n, nl)) return (char *)h;
    return nl ? NULL : (char *)h;
}

size_t strspn(const char *s, const char *accept) {
    size_t n = 0;
    while (s[n] && strchr(accept, s[n])) n++;
    return n;
}

size_t strcspn(const char *s, const char *reject) {
    size_t n = 0;
    while (s[n] && !strchr(reject, s[n])) n++;
    return n;
}

char *strndup(const char *s, size_t n) {
    n = strnlen(s, n);
    char *d = malloc(n + 1);
    memcpy(d, s, n);
    d[n] = 0;
    return d;
}

char *strdup(const char *s) { return strndup(s, (size_t)-1); }

/* ---------------- numbers from text ---------------- */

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

/* ---------------- printf ---------------- */

typedef struct {
    char *buf;
    size_t cap, len;
} out;

static void put(out *o, char c) {
    if (o->len + 1 < o->cap) o->buf[o->len] = c;
    o->len++;
}

static void pad(out *o, char c, int n) { while (n-- > 0) put(o, c); }

static int utoa(char *o, unsigned long long v, unsigned base, bool upper) {
    const char *dig = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    char t[24];
    int n = 0;
    do t[n++] = dig[v % base]; while (v /= base);
    for (int i = 0; i < n; i++) o[i] = t[n - 1 - i];
    return n;
}

// v >= 0 and < 1e18, with prec digits after the point (at most 17)
static int fixed(char *o, double v, int prec) {
    if (prec > 17) prec = 17;
    double scale = 1;
    for (int i = 0; i < prec; i++) scale *= 10;
    unsigned long long whole = (unsigned long long)v;
    unsigned long long f = (unsigned long long)((v - (double)whole) * scale + 0.5);
    if ((double)f >= scale) { whole++; f -= (unsigned long long)scale; }
    int n = utoa(o, whole, 10, false);
    if (prec) {
        char d[24];
        int dn = utoa(d, f, 10, false);
        o[n++] = '.';
        for (int i = dn; i < prec; i++) o[n++] = '0';
        memcpy(o + n, d, (size_t)dn);
        n += dn;
    }
    return n;
}

// v >= 0 as m.mmm e±xx
static int expo(char *o, double v, int prec, bool upper) {
    int e = 0;
    if (v != 0) {
        while (v >= 10) { v /= 10; e++; }
        while (v < 1) { v *= 10; e--; }
    }
    int n = fixed(o, v, prec);
    if (o[0] == '1' && o[1] == '0') { v /= 10; e++; n = fixed(o, v, prec); }   // 9.99 rounded up to 10.0
    o[n++] = upper ? 'E' : 'e';
    o[n++] = e < 0 ? '-' : '+';
    if (e < 0) e = -e;
    if (e < 10) o[n++] = '0';
    return n + utoa(o + n, (unsigned)e, 10, false);
}

static int strip_zeros(char *o, int n) {
    if (!memchr(o, '.', (size_t)n)) return n;
    char *e = memchr(o, 'e', (size_t)n);
    int tail = e ? (int)(o + n - e) : 0, end = n - tail;
    while (o[end - 1] == '0') end--;
    if (o[end - 1] == '.') end--;
    if (tail) memmove(o + end, o + n - tail, (size_t)tail);
    return end + tail;
}

static int ftoa(char *o, double v, char conv, int prec) {
    if (isnan(v)) return (int)(memcpy(o, "nan", 3), 3);
    if (isinf(v)) return (int)(memcpy(o, "inf", 3), 3);
    if (prec < 0) prec = 6;
    char c = (char)(conv | 32);
    if (c == 'f') return v < 1e18 ? fixed(o, v, prec) : expo(o, v, prec, false);
    if (c == 'e') return expo(o, v, prec, conv == 'E');
    if (!prec) prec = 1;   // %g: the shorter of %f and %e, without trailing zeros
    if (v == 0) return (int)(o[0] = '0', 1);
    char t[64];
    t[expo(t, v, prec - 1, false)] = 0;   // its exponent, after rounding to prec digits
    int x = atoi(strchr(t, 'e') + 1);
    int n = x < -4 || x >= prec ? expo(o, v, prec - 1, conv == 'G') : fixed(o, v, prec - 1 - x);
    return strip_zeros(o, n);
}

int vsnprintf(char *buf, size_t cap, const char *f, va_list ap) {
    out o = {buf, cap, 0};
    for (; *f; f++) {
        if (*f != '%') { put(&o, *f); continue; }
        bool left = false, zero = false, plus = false, space = false;
        for (f++;; f++) {
            if (*f == '-') left = true;
            else if (*f == '0') zero = true;
            else if (*f == '+') plus = true;
            else if (*f == ' ') space = true;
            else if (*f != '#') break;
        }
        int width = 0, prec = -1;
        if (*f == '*') { width = va_arg(ap, int); f++; if (width < 0) { left = true; width = -width; } }
        else while (isdigit(*f)) width = width * 10 + (*f++ - '0');
        if (*f == '.') {
            prec = 0;
            if (*++f == '*') { prec = va_arg(ap, int); f++; }
            else while (isdigit(*f)) prec = prec * 10 + (*f++ - '0');
        }
        int size = 0;   // 0 int, 1 long, 2 long long, 3 size_t
        for (;; f++) {
            if (*f == 'l') size++;
            else if (*f == 'j') size = 2;
            else if (*f == 'z') size = 3;
            else if (*f == 't') size = 1;
            else if (*f != 'h') break;
        }
        char tmp[80];
        const char *s = tmp;
        int n = 0, zeros = 0;
        char sign = 0;
        bool num = true;
        switch (*f) {
        case 'd': case 'i': {
            long long v = size == 2 ? va_arg(ap, long long) : size == 1 ? va_arg(ap, long) : size == 3 ? (long long)va_arg(ap, size_t) : va_arg(ap, int);
            unsigned long long u = v < 0 ? 0ull - (unsigned long long)v : (unsigned long long)v;
            sign = v < 0 ? '-' : plus ? '+' : space ? ' ' : 0;
            n = utoa(tmp, u, 10, false);
            break;
        }
        case 'u': case 'x': case 'X': case 'o': {
            unsigned long long v = size == 2 ? va_arg(ap, unsigned long long) : size == 1 ? va_arg(ap, unsigned long)
                                 : size == 3 ? va_arg(ap, size_t) : va_arg(ap, unsigned);
            n = utoa(tmp, v, *f == 'o' ? 8 : *f == 'u' ? 10 : 16, *f == 'X');
            break;
        }
        case 'p': n = utoa(tmp, (uintptr_t)va_arg(ap, void *), 16, false); break;
        case 'c': tmp[0] = (char)va_arg(ap, int); n = 1; num = false; break;
        case 's':
            s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            n = (int)strnlen(s, prec >= 0 ? (size_t)prec : (size_t)-1);
            num = false;
            break;
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': {
            double v = va_arg(ap, double);
            sign = signbit(v) ? '-' : plus ? '+' : space ? ' ' : 0;
            n = ftoa(tmp, v < 0 ? -v : v, *f, prec);
            prec = -1;
            break;
        }
        case '%': tmp[0] = '%'; n = 1; num = false; break;
        default: put(&o, '%'); if (*f) put(&o, *f); else f--; continue;
        }
        if (num && prec >= 0) { zeros = prec > n ? prec - n : 0; zero = false; }
        int total = n + zeros + (sign != 0);
        if (!left && !(zero && num)) pad(&o, ' ', width - total);
        if (sign) put(&o, sign);
        if (!left && zero && num) pad(&o, '0', width - total);
        pad(&o, '0', zeros);
        for (int i = 0; i < n; i++) put(&o, s[i]);
        if (left) pad(&o, ' ', width - total);
    }
    if (cap) buf[o.len < cap ? o.len : cap - 1] = 0;
    return (int)o.len;
}

int snprintf(char *buf, size_t cap, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
    return n;
}
