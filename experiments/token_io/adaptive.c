// A. Look for an exact suffix or a repeated template containing single digits.
// Return a deterministic draft. q is a point mass for each proposed position.
// Keep the MTP state aligned even when its output projection can be skipped.
#include "lab.h"
#include <string.h>

static int digit(tokenizer *t, int id) {
    size_t len;
    const char *s = tok_piece(t, id, &len);
    return len == 1 && s[0] >= '0' && s[0] <= '9' ? s[0] - '0' : -1;
}

int propose(asterism_engine *e, int pos, int prompt, int tok, int32_t *out, enum source *src) {
    int32_t *h = e->hist;
    h[pos] = tok;
    int best = 0, at = -1, shift = 0;
    for (int end = pos - 1; end >= 2 && end >= pos - 4096; end--) {
        if (h[end] != tok)
            continue;
        int n = 0, delta = 0;
        while (n <= end && n < 48) {
            int u = h[end - n], v = h[pos - n];
            if (tok_is_special(e->tok, u) || tok_is_special(e->tok, v))
                break;
            if (u != v) {
                int a = digit(e->tok, u), b = digit(e->tok, v);
                if (a < 0 || b < 0 || b - a != 1)
                    break;
                delta = b - a;
            }
            n++;
        }
        if (n > best && n >= (delta ? 6 : 3)) {
            best = n;
            at = end;
            shift = delta;
        }
    }
    if (at < 0)
        return 0;
    int cap = shift ? 7 : best >= 8 && at < prompt ? Q_SPEC_MAX : best >= 5 ? 7 : 3;
    int k = 0;
    for (; k < cap; k++) {
        int p = at + 1 + k;
        int id = p <= pos ? h[p] : out[p - pos - 1];
        if (tok_is_special(e->tok, id))
            break;
        if (shift) {
            int d = digit(e->tok, id);
            if (d == 9)
                break;
            if (d >= 0) {
                char next[2] = {'0' + d + shift, 0};
                id = tok_find(e->tok, next);
                if (id < 0)
                    break;
            }
        }
        out[k] = id;
    }
    if (k < 2)
        return 0;
    *src = shift ? TEMPLATE : COPY;
    return k;
}
