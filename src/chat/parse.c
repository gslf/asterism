// Separate reasoning and visible text from tool calls.
#include "internal.h"

const char *chat_memstr(const char *h, size_t hn, const char *n) {
    size_t nn = strlen(n);
    if (nn > hn) return NULL;
    for (size_t i = 0; i + nn <= hn; i++) if (!memcmp(h + i, n, nn)) return h + i;
    return NULL;
}

static void buf_put(char **b, size_t *n, size_t *cap, const char *p, size_t k) {
    if (*n + k + 1 > *cap) {
        size_t nc = *cap ? *cap * 2 : 256;
        while (nc < *n + k + 1) nc *= 2;
        *b = realloc(*b, nc);
        *cap = nc;
    }
    memcpy(*b + *n, p, k);
    *n += k;
    (*b)[*n] = 0;
}

void chat_parser_init(chat_parser *p, bool thinking, const jval *tools) {
    memset(p, 0, sizeof(*p));
    p->phase = thinking ? CP_THINK : CP_CONTENT;
#ifdef ASTERISM_NANO
    p->phase = CP_START;
#endif
    p->tools = tools;
    p->call_seed = (unsigned)(asterism_now_ns() & 0xffffffff);
}

void chat_parser_free(chat_parser *p) {
    free(p->raw); free(p->reasoning); free(p->content); free(p->tool_raw);
    memset(p, 0, sizeof(*p));
}

// length of the longest suffix of s[0..n) that is a proper prefix of tag
static size_t partial_suffix(const char *s, size_t n, const char *tag) {
    size_t tl = strlen(tag);
    for (size_t k = tl - 1; k > 0; k--) if (k <= n && !memcmp(s + n - k, tag, k)) return k;
    return 0;
}

void chat_advance(chat_parser *p, bool final, size_t *r0, size_t *rn, size_t *c0, size_t *cn) {
    *r0 = p->reasoning_len; *c0 = p->content_len;
    for (;;) {
        const char *s = p->raw + p->scanned;
        size_t n = p->raw_len - p->scanned;
        if (n == 0) break;
        if (p->phase == CP_START) {
#ifdef ASTERISM_NANO
            if (n >= strlen(THINK_BEGIN) && !memcmp(s, THINK_BEGIN, strlen(THINK_BEGIN))) {
                p->phase = CP_THINK;
                p->scanned += strlen(THINK_BEGIN);
                continue;
            }
            if (!final && n < strlen(THINK_BEGIN) && !memcmp(s, THINK_BEGIN, n)) break;
#endif
            p->phase = CP_CONTENT;
        }
        if (p->phase == CP_THINK) {
            const char *e = chat_memstr(s, n, THINK_END);
            if (e) {
                size_t k = (size_t)(e - s);
                while (k && s[k - 1] == '\n') k--;  // the template writes "\n</think>"
                buf_put(&p->reasoning, &p->reasoning_len, &p->reasoning_cap, s, k);
                p->scanned += (size_t)(e - s) + strlen(THINK_END);
                p->phase = CP_CONTENT;
                p->skip_nl = true;
                continue;
            }
            // hold back a partial "</think>" and trailing newlines that may precede it
            size_t hold = final ? 0 : partial_suffix(s, n, THINK_END);
            size_t k = n - hold;
            if (!final) while (k && s[k - 1] == '\n') k--;
            buf_put(&p->reasoning, &p->reasoning_len, &p->reasoning_cap, s, k);
            p->scanned += k;
            break;
        }
        if (p->phase == CP_CONTENT) {
            if (p->skip_nl) {
                size_t k = 0;
                while (k < n && s[k] == '\n') k++;
                p->scanned += k;
                if (k == n) break;
                p->skip_nl = false;
                continue;
            }
            const char *e = chat_memstr(s, n, TOOLCALL_BEGIN);
            if (e) {
                size_t k = (size_t)(e - s);
                while (k && s[k - 1] == '\n') k--;  // "\n\n<tool_call>" after content
                buf_put(&p->content, &p->content_len, &p->content_cap, s, k);
                p->scanned += (size_t)(e - s);
                p->phase = CP_TOOL;
                continue;
            }
            size_t hold = final ? 0 : partial_suffix(s, n, TOOLCALL_BEGIN);
            size_t k = n - hold;
            if (!final) while (k && s[k - 1] == '\n') k--;  // could be the newlines before a tool call
            buf_put(&p->content, &p->content_len, &p->content_cap, s, k);
            p->scanned += k;
            break;
        }
        // CP_TOOL: keep everything (more tool calls may follow)
        buf_put(&p->tool_raw, &p->tool_len, &p->tool_cap, s, n);
        p->scanned += n;
        break;
    }
    *rn = p->reasoning_len - *r0;
    *cn = p->content_len - *c0;
}

void chat_parser_feed(chat_parser *p, const char *text, size_t n, const char **dr, size_t *nr, const char **dc, size_t *nc) {
    buf_put(&p->raw, &p->raw_len, &p->raw_cap, text, n);
    size_t r0, c0;
    chat_advance(p, false, &r0, nr, &c0, nc);
    *dr = p->reasoning ? p->reasoning + r0 : "";
    *dc = p->content ? p->content + c0 : "";
}
