// Normalize UTF-8 and find pre-token boundaries using Unicode properties.
#define _GNU_SOURCE
#include "internal.h"

#include "../unicode_tables.inc"

uint16_t bpe_uc_flags(uint32_t cp) {
    int lo = 0, hi = (int)(sizeof(uc_ranges) / sizeof(uc_ranges[0])) - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        if (cp < uc_ranges[mid].lo) hi = mid - 1;
        else if (cp > uc_ranges[mid].hi) lo = mid + 1;
        else return uc_ranges[mid].f;
    }
    return 0;
}

static uint8_t uc_ccc_of(uint32_t cp) {
    if (cp < 0x300) return 0;
    int lo = 0, hi = (int)(sizeof(uc_ccc) / sizeof(uc_ccc[0])) - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        if (cp < uc_ccc[mid].lo) hi = mid - 1;
        else if (cp > uc_ccc[mid].hi) lo = mid + 1;
        else return uc_ccc[mid].c;
    }
    return 0;
}

// decode one UTF-8 sequence; returns length (>=1). invalid bytes yield cp = 0x110000 + byte
int bpe_utf8_dec(const unsigned char *s, size_t n, uint32_t *cp) {
    unsigned char c = s[0];
    if (c < 0x80) { *cp = c; return 1; }
    int len = (c & 0xE0) == 0xC0 ? 2 : (c & 0xF0) == 0xE0 ? 3 : (c & 0xF8) == 0xF0 ? 4 : 0;
    if (len == 0 || (size_t)len > n) { *cp = 0x110000u + c; return 1; }
    uint32_t v = len == 2 ? (c & 0x1Fu) : len == 3 ? (c & 0x0Fu) : (c & 0x07u);
    for (int i = 1; i < len; i++) {
        if ((s[i] & 0xC0) != 0x80) { *cp = 0x110000u + c; return 1; }
        v = (v << 6) | (s[i] & 0x3Fu);
    }
    if ((len == 2 && v < 0x80) || (len == 3 && v < 0x800) || (len == 4 && (v < 0x10000 || v > 0x10FFFF)) ||
        (v >= 0xD800 && v <= 0xDFFF)) { *cp = 0x110000u + c; return 1; }
    *cp = v;
    return len;
}

static int utf8_enc(uint32_t cp, char *o) {
    if (cp >= 0x110000u) { o[0] = (char)(cp - 0x110000u); return 1; }
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) { o[0] = (char)(0xC0 | (cp >> 6)); o[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
    if (cp < 0x10000) {
        o[0] = (char)(0xE0 | (cp >> 12)); o[1] = (char)(0x80 | ((cp >> 6) & 0x3F)); o[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | (cp >> 18)); o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); o[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

enum { SBase = 0xAC00, LBase = 0x1100, VBase = 0x1161, TBase = 0x11A7, LCount = 19, VCount = 21, TCount = 28,
       NCount = VCount * TCount, SCount = LCount * NCount };

static int find_decomp(uint32_t cp) {
    int lo = 0, hi = (int)(sizeof(uc_decomp) / sizeof(uc_decomp[0])) - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        if (cp < uc_decomp[mid].cp) hi = mid - 1;
        else if (cp > uc_decomp[mid].cp) lo = mid + 1;
        else return mid;
    }
    return -1;
}

static uint32_t compose_pair(uint32_t a, uint32_t b) {
    if (a >= LBase && a < LBase + LCount && b >= VBase && b < VBase + VCount)
        return SBase + ((a - LBase) * VCount + (b - VBase)) * TCount;
    if (a >= SBase && a < SBase + SCount && (a - SBase) % TCount == 0 && b > TBase && b < TBase + TCount)
        return a + (b - TBase);
    int lo = 0, hi = (int)(sizeof(uc_comp) / sizeof(uc_comp[0])) - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        if (a < uc_comp[mid].a || (a == uc_comp[mid].a && b < uc_comp[mid].b)) hi = mid - 1;
        else if (a > uc_comp[mid].a || (a == uc_comp[mid].a && b > uc_comp[mid].b)) lo = mid + 1;
        else return uc_comp[mid].c;
    }
    return 0;
}

size_t asterism_nfc(const char *in, size_t len, char **out) {
    bool ascii = true;
    for (size_t i = 0; i < len; i++) if ((unsigned char)in[i] >= 0x80) { ascii = false; break; }
    if (ascii) {
        *out = asterism_malloc(len + 1);
        memcpy(*out, in, len);
        (*out)[len] = 0;
        return len;
    }
    // decompose
    uint32_t *d = asterism_malloc(sizeof(uint32_t) * (len * 4 + 4));
    size_t nd = 0;
    for (size_t i = 0; i < len;) {
        uint32_t cp;
        i += (size_t)bpe_utf8_dec((const unsigned char *)in + i, len - i, &cp);
        if (cp >= SBase && cp < SBase + SCount) {
            uint32_t s = cp - SBase;
            d[nd++] = LBase + s / NCount;
            d[nd++] = VBase + (s % NCount) / TCount;
            if (s % TCount) d[nd++] = TBase + s % TCount;
            continue;
        }
        int k = cp < 0xC0 ? -1 : find_decomp(cp);
        if (k >= 0) for (int j = 0; j < uc_decomp[k].len; j++) d[nd++] = uc_dpool[uc_decomp[k].off + j];
        else d[nd++] = cp;
    }
    // canonical ordering (insertion sort inside runs of non-starters)
    for (size_t i = 1; i < nd; i++) {
        uint8_t c = uc_ccc_of(d[i]);
        if (!c) continue;
        size_t j = i;
        while (j > 0 && uc_ccc_of(d[j - 1]) > c) { uint32_t t = d[j]; d[j] = d[j - 1]; d[j - 1] = t; j--; }
    }
    // compose (canonical composition algorithm, UAX #15)
    size_t w = 0, starter = (size_t)-1;
    int last_cc = 0;
    for (size_t i = 0; i < nd; i++) {
        uint32_t c = d[i];
        int cc = uc_ccc_of(c);
        if (starter != (size_t)-1) {
            bool adjacent = w == starter + 1;
            bool blocked = !adjacent && (last_cc == 0 || last_cc >= cc);
            if (!blocked) {
                uint32_t comp = compose_pair(d[starter], c);
                if (comp) { d[starter] = comp; continue; }
            }
        }
        if (cc == 0) starter = w;
        d[w++] = c;
        last_cc = cc;
    }
    char *o = asterism_malloc(w * 4 + 1);
    size_t ol = 0;
    for (size_t i = 0; i < w; i++) ol += (size_t)utf8_enc(d[i], o + ol);
    o[ol] = 0;
    free(d);
    *out = o;
    return ol;
}

#define IS_A(f) ((f) & (UC_LU | UC_LT | UC_LM | UC_LO | UC_M))
#define IS_B(f) ((f) & (UC_LL | UC_LM | UC_LO | UC_M))
#define IS_WS(f) ((f) & UC_WS)

static inline bool is_nl(uint32_t c) { return c == '\r' || c == '\n'; }
static inline bool p1(const ucp *u) { return !is_nl(u->cp) && !(u->f & (UC_L | UC_N)); }
static inline bool c4(const ucp *u) { return !(u->f & (UC_WS | UC_L | UC_N)); }

static int contraction(const ucp *u, int n, int e) {
    if (e >= n || u[e].cp != '\'') return e;
    if (e + 1 >= n) return e;
    uint32_t c1 = u[e + 1].cp | 0x20;
    if (c1 == 's' || c1 == 't' || c1 == 'm' || c1 == 'd') return e + 2;
    if (e + 2 < n) {
        uint32_t c2 = u[e + 2].cp | 0x20;
        if ((c1 == 'r' && c2 == 'e') || (c1 == 'v' && c2 == 'e') || (c1 == 'l' && c2 == 'l')) return e + 3;
    }
    return e;
}

// Qwen (Qwen3.x / Qwen3.8) split:
//   (?i:'s|'t|'re|'ve|'m|'ll|'d)|[^\r\n\p{L}\p{N}]?[\p{L}\p{M}]+|\p{N}| ?[^\s\p{L}\p{M}\p{N}]+[\r\n]*
//   |\s*[\r\n]+|\s+(?!\S)|\s+
// Alternatives are tried in order (leftmost-first), so a contraction wins over a longer letter run.
#define IS_LM(f) ((f) & (UC_L | UC_M))
static inline bool q4(const ucp *u) { return !(u->f & (UC_WS | UC_L | UC_M | UC_N)); }
static inline uint32_t lower_ascii(uint32_t c) { return c >= 'A' && c <= 'Z' ? c | 0x20 : c; }

int bpe_match_at_qwen(const ucp *u, int n, int i) {
    if (u[i].cp == '\'' && i + 1 < n) {
        const uint32_t c1 = lower_ascii(u[i + 1].cp);
        if (c1 == 's' || c1 == 't' || c1 == 'm' || c1 == 'd') return i + 2;
        if (i + 2 < n) {
            const uint32_t c2 = lower_ascii(u[i + 2].cp);
            if ((c1 == 'r' && c2 == 'e') || (c1 == 'v' && c2 == 'e') || (c1 == 'l' && c2 == 'l')) return i + 3;
        }
    }
    {
        int j = i;
        if (!is_nl(u[j].cp) && !(u[j].f & (UC_L | UC_N)) && j + 1 < n && IS_LM(u[j + 1].f)) j++;
        if (IS_LM(u[j].f)) {
            int e = j;
            while (e < n && IS_LM(u[e].f)) e++;
            return e;
        }
    }
    if (u[i].f & UC_N) return i + 1;
    {
        int j = i;
        if (u[j].cp == ' ' && j + 1 < n && q4(&u[j + 1])) j++;
        if (q4(&u[j])) {
            int e = j;
            while (e < n && q4(&u[e])) e++;
            while (e < n && is_nl(u[e].cp)) e++;
            return e;
        }
    }
    if (IS_WS(u[i].f)) {
        int e = i;
        while (e < n && IS_WS(u[e].f)) e++;
        for (int k = e - 1; k >= i; k--) if (is_nl(u[k].cp)) return k + 1;  // \s*[\r\n]+
        if (e == n) return e;                                              // \s+(?!\S)
        if (e - i >= 2) return e - 1;
        return e;                                                          // \s+
    }
    return i + 1;
}

int bpe_match_at(const ucp *u, int n, int i) {
    // alternatives 1 and 2 (letters with optional leading symbol)
    for (int alt = 1; alt <= 2; alt++) {
        for (int pre = 1; pre >= 0; pre--) {
            int j = i;
            if (pre) { if (j < n && p1(&u[j])) j++; else continue; }
            if (alt == 1) {
                int ae = j;
                while (ae < n && IS_A(u[ae].f)) ae++;
                for (int k = ae; k >= j; k--) {
                    if (k < n && IS_B(u[k].f)) {
                        int e = k;
                        while (e < n && IS_B(u[e].f)) e++;
                        return contraction(u, n, e);
                    }
                }
            } else {
                if (j < n && IS_A(u[j].f)) {
                    int e = j;
                    while (e < n && IS_A(u[e].f)) e++;
                    while (e < n && IS_B(u[e].f)) e++;
                    return contraction(u, n, e);
                }
            }
        }
    }
    // \p{N}{1,3}
    if (u[i].f & UC_N) {
        int e = i;
        while (e < n && e < i + 3 && (u[e].f & UC_N)) e++;
        return e;
    }
    // ' ?[^\s\p{L}\p{N}]+[\r\n/]*'
    for (int sp = 1; sp >= 0; sp--) {
        int j = i;
        if (sp) { if (u[j].cp == ' ') j++; else continue; }
        if (j < n && c4(&u[j])) {
            int e = j;
            while (e < n && c4(&u[e])) e++;
            while (e < n && (is_nl(u[e].cp) || u[e].cp == '/')) e++;
            return e;
        }
    }
    if (IS_WS(u[i].f)) {
        int e = i;
        while (e < n && IS_WS(u[e].f)) e++;
        // \s*[\r\n]+
        for (int k = e - 1; k >= i; k--) if (is_nl(u[k].cp)) return k + 1;
        // \s+(?!\S)
        if (e == n) return e;
        if (e - i >= 2) return e - 1;
        // \s+
        return e;
    }
    return i + 1;
}
