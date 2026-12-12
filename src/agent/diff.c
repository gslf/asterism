// Line diffs with Myers' algorithm: the shortest list of lines to remove and add that turns a into b. Equal lines
// at both ends are taken off first; past MAX_D edits the texts count as all different.
#define _GNU_SOURCE
#include "diff.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_D 2000           // edits looked for, at most (memory grows with their square)
#define CONTEXT 3            // equal lines around each change
#define OUT_MAX (256 << 10)  // bytes of diff text, at most

typedef struct { const char *p; size_t n; uint64_t h; } line;

static line *split(const char *s, size_t n, int *count) {
    int cap = 64, k = 0;
    line *v = malloc(sizeof(line) * (size_t)cap);
    for (size_t i = 0; i < n;) {
        const char *nl = memchr(s + i, '\n', n - i);
        const size_t len = nl ? (size_t)(nl - (s + i)) : n - i;
        if (k == cap) v = realloc(v, sizeof(line) * (size_t)(cap *= 2));
        uint64_t h = 14695981039346656037ULL;
        for (size_t j = 0; j < len; j++) h = (h ^ (unsigned char)s[i + j]) * 1099511628211ULL;
        v[k++] = (line){s + i, len, h};
        i += len + 1;
    }
    *count = k;
    return v;
}

static bool same(const line *a, const line *b) { return a->h == b->h && a->n == b->n && !memcmp(a->p, b->p, a->n); }

typedef enum { EQ, DEL, ADD } op_kind;
typedef struct { op_kind k; int a, b; } op;   // a: line of a (EQ, DEL), b: line of b (EQ, ADD)

// the edit script between a[0..n) and b[0..m), in order; false when it needs more than MAX_D edits
static bool myers(const line *a, int n, const line *b, int m, op **ops, int *nops) {
    const int max = n + m, off = max + 1;
    int *v = calloc((size_t)(2 * max + 3), sizeof(int));
    int **trace = calloc(MAX_D + 1, sizeof(int *));
    int found = -1;
    for (int d = 0; d <= max && d <= MAX_D && found < 0; d++) {
        for (int k = -d; k <= d; k += 2) {
            int x = k == -d || (k != d && v[off + k - 1] < v[off + k + 1]) ? v[off + k + 1] : v[off + k - 1] + 1;
            int y = x - k;
            while (x < n && y < m && same(&a[x], &b[y])) x++, y++;
            v[off + k] = x;
            if (x >= n && y >= m) found = d;
        }
        trace[d] = malloc(sizeof(int) * (size_t)(2 * d + 1));   // V for k in -d..d
        memcpy(trace[d], v + off - d, sizeof(int) * (size_t)(2 * d + 1));
    }
    bool ok = found >= 0;
    if (ok) {
        op *out = malloc(sizeof(op) * (size_t)(n + m + 1));
        int k_out = 0, x = n, y = m;
        for (int d = found; d > 0; d--) {
            const int *pv = trace[d - 1] + (d - 1);   // pv[k] for k in -(d-1)..(d-1)
            const int k = x - y;
            const int pk = k == -d || (k != d && pv[k - 1] < pv[k + 1]) ? k + 1 : k - 1;
            const int px = pv[pk], py = px - pk;
            while (x > px && y > py) { x--, y--; out[k_out++] = (op){EQ, x, y}; }
            if (pk == k + 1) { y--; out[k_out++] = (op){ADD, x, y}; }
            else { x--; out[k_out++] = (op){DEL, x, y}; }
        }
        while (x > 0 && y > 0) { x--, y--; out[k_out++] = (op){EQ, x, y}; }
        for (int i = 0; i < k_out / 2; i++) { op t = out[i]; out[i] = out[k_out - 1 - i]; out[k_out - 1 - i] = t; }
        *ops = out;
        *nops = k_out;
    }
    for (int d = 0; d <= MAX_D; d++) free(trace[d]);
    free(trace);
    free(v);
    return ok;
}

typedef struct { char *p; size_t n, cap; bool cut; } text;

static void put(text *t, const char *s, size_t n) {
    if (t->cut) return;
    if (t->n + n + 64 > OUT_MAX) {
        const char *more = "… (the diff goes on)\n";
        memcpy(t->p + t->n, more, strlen(more) + 1);
        t->n += strlen(more);
        t->cut = true;
        return;
    }
    if (t->n + n + 1 > t->cap) {
        while (t->n + n + 1 > t->cap) t->cap = t->cap ? t->cap * 2 : 4096;
        t->p = realloc(t->p, t->cap + 64);
    }
    memcpy(t->p + t->n, s, n);
    t->n += n;
    t->p[t->n] = 0;
}

static void put_line(text *t, char mark, const line *l) {
    put(t, &mark, 1);
    put(t, l->p, l->n);
    put(t, "\n", 1);
}

// The unified diff of ops over a and b (lines shifted by `skip` equal lines taken off the start).
static char *unified(const op *ops, int nops, const line *a, const line *b, int skip) {
    text t = {0};
    t.p = calloc(1, 64);
    t.cap = 0;
    for (int i = 0; i < nops;) {
        while (i < nops && ops[i].k == EQ) i++;
        if (i == nops) break;
        int start = i - CONTEXT < 0 ? 0 : i - CONTEXT, end = i;   // the hunk: [start, end)
        for (;;) {   // through the changes, and equal runs short enough to join the next change
            while (end < nops && ops[end].k != EQ) end++;
            int eq = end;
            while (eq < nops && ops[eq].k == EQ) eq++;
            if (eq < nops && eq - end <= 2 * CONTEXT) end = eq;
            else { end = end + CONTEXT < nops ? end + CONTEXT : nops; break; }
        }
        int a0 = -1, b0 = -1, na = 0, nb = 0;
        for (int j = start; j < end; j++) {
            if (ops[j].k != ADD) { if (a0 < 0) a0 = ops[j].a; na++; }
            if (ops[j].k != DEL) { if (b0 < 0) b0 = ops[j].b; nb++; }
        }
        if (a0 < 0) a0 = ops[start].a - 1;   // nothing of a in the hunk: the line before it
        if (b0 < 0) b0 = ops[start].b - 1;
        char head[96];
        const int hn = snprintf(head, sizeof(head), "@@ -%d,%d +%d,%d @@\n", a0 + skip + 1, na, b0 + skip + 1, nb);
        put(&t, head, (size_t)hn);
        for (int j = start; j < end; j++)
            put_line(&t, ops[j].k == EQ ? ' ' : ops[j].k == DEL ? '-' : '+', ops[j].k == ADD ? &b[ops[j].b] : &a[ops[j].a]);
        i = end;
    }
    return t.p;
}

void diff_lines(const char *a, size_t na, const char *b, size_t nb, int *removed, int *added, char **out) {
    int n, m;
    line *la = split(a, na, &n), *lb = split(b, nb, &m);
    int head = 0;
    while (head < n && head < m && same(&la[head], &lb[head])) head++;
    int tail = 0;
    while (tail < n - head && tail < m - head && same(&la[n - 1 - tail], &lb[m - 1 - tail])) tail++;
    // compare the middle, with up to CONTEXT equal lines on each side for the diff's context
    const int ch = head < CONTEXT ? head : CONTEXT, ct = tail < CONTEXT ? tail : CONTEXT;
    const line *ma = la + head - ch, *mb = lb + head - ch;
    const int mn = n - head - tail + ch + ct, mm = m - head - tail + ch + ct;
    op *ops = NULL;
    int nops = 0;
    if (!myers(ma, mn, mb, mm, &ops, &nops)) {   // all of a out, all of b in
        ops = malloc(sizeof(op) * (size_t)(mn + mm + 1));
        for (int i = 0; i < mn; i++) ops[nops++] = (op){DEL, i, 0};
        for (int i = 0; i < mm; i++) ops[nops++] = (op){ADD, mn, i};
    }
    int r = 0, ad = 0;
    for (int i = 0; i < nops; i++) r += ops[i].k == DEL, ad += ops[i].k == ADD;
    *removed = r;
    *added = ad;
    if (out) *out = unified(ops, nops, ma, mb, head - ch);
    free(ops);
    free(la);
    free(lb);
}

bool diff_binary(const char *s, size_t n) { return memchr(s, 0, n < 8192 ? n : 8192) != NULL; }
