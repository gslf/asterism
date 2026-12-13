// Cheap regression checks without model weights, an SSD or io_uring.
#include "lab.h"
#include "diag.h"
#include "util.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

diag_state g_diag;
counters metrics;
static int calls;
static char alphabet[128];
const char *tok_piece(const tokenizer *t, int id, size_t *len) {
    assert(id >= 0 && id < 128);
    *len = 1;
    alphabet[id] = id;
    return &alphabet[id];
}

bool tok_is_special(const tokenizer *t, int id) { return id == '#'; }
int tok_find(const tokenizer *t, const char *s) { return *s; }

static void draft(const char *text, int prompt, const char *expected, enum source want) {
    static asterism_engine e;
    int32_t ids[128], out[Q_SPEC_MAX];
    e.hist = ids;
    int pos = (int)strlen(text) - 1;
    for (int i = 0; i < pos; i++)
        ids[i] = text[i];
    enum source src = MTP;
    int n = propose(&e, pos, prompt, text[pos], out, &src);
    assert(n == (int)strlen(expected) && src == want);
    for (int i = 0; i < n; i++)
        assert(out[i] == expected[i]);
}

// Simulate the real alias between the first mixer's scratch and QKV output.
static void hc_in(asterism_engine *e, const hcw *w, int n, const float *X, float *xin, float *inj) {
    calls++;
    memset(e->big, 0, sizeof(float) * n * Q_HCW);
    for (int i = 0; i < n; i++) {
        xin[i * Q_H] = X[i * Q_HCW];
        inj[i * Q_HC] = xin[i * Q_H] + 3;
    }
}

static void lin_mm_group(asterism_engine *e, const lin *const *W, float *const *Y, const int *ldy, int nw,
                         const float *X, int ldx, int n) {
    for (int i = 0; i < n; i++)
        for (int j = 0; j < nw; j++)
            Y[j][i * ldy[j]] = X[i * ldx] + j;
}

#include "cache.inc"

static void pair(int a, int b, int expected_calls) {
    static asterism_engine e;
    static float X[2 * Q_HCW], xin[2 * Q_H], inj[2 * Q_HC];
    static float qkv[2 * Q_DN_CONV], z[2 * Q_DN_VAL], ab[2 * AB];
    int32_t ids[] = {a, b};
    float *out[] = {qkv, z, ab};
    int stride[] = {Q_DN_CONV, Q_DN_VAL, AB};
    e.hist = ids;
    e.X = X;
    e.xin = xin;
    e.inj = inj;
    e.big = qkv;
    X[0] = a;
    X[Q_HCW] = b;
    memset(qkv, 0, sizeof(qkv));
    calls = 0;
    cached_input(&e, 2, NULL, out, stride);
    assert(calls == expected_calls);
    for (int i = 0; i < 2; i++) {
        for (int j = 0; j < 3; j++)
            assert(out[j][i * stride[j]] == ids[i] + j);
        assert(inj[i * Q_HC] == ids[i] + 3);
    }
}

int main(void) {
    draft("abc", 0, "", MTP);
    draft("abc#abc", 4, "", MTP);
    draft("abcabc", 0, "abc", COPY);
    draft("abcdefghijklmnopqrstuvwx#abcdefgh", 25, "ijklmnopqrstuvwx", COPY);
    draft("a1bcde2xy#a2bcde", 0, "3xy", TEMPLATE);
    cache_reset();
    g_diag.phase = PH_VERIFY;
    pair(1, 2, 1);
    pair(1, 2, 0);
    pair(1, 1 + SLOTS, 1);
    pair(4, 1 + SLOTS, 1);
    pair(4, 4, 0);
    cache_reset();
    pair(4, 4, 1);
    puts("OK: suffix, template, special-token boundary, mixed cache hits, eviction, reset");
}
