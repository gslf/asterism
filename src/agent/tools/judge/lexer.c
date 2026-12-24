// Tokenize the supported shell subset and reject ambiguous syntax.
#define _GNU_SOURCE
#include "internal.h"

void judge_toks_free(toks *t) {
    for (int i = 0; i < t->n; i++) free(t->t[i].s);
    t->n = 0;
}

static bool add(toks *t, tkind k, char *s, bool glob) {
    if (t->n == MAX_TOKS) { free(s); return false; }
    t->t[t->n++] = (tok){k, s, glob};
    return true;
}

// A $ the shell leaves as it is: at the end of a word or a regular expression, as in grep 'x$' or "E42($|[^0-9])".
static bool plain_dollar(char next) { return !next || strchr(" \t\n)|/];&\"", next); }

// One word from *pp: quotes removed. False on what is not plain text: $ expansions, backquotes, parentheses.
static bool word(const char **pp, char **out, bool *glob) {
    const char *p = *pp;
    size_t cap = strlen(p) + 1, n = 0;
    char *w = malloc(cap);
    *glob = false;
    while (*p && !strchr(" \t\n;&|<>()", *p)) {
        if (*p == '\'') {
            const char *e = strchr(p + 1, '\'');
            if (!e) goto bad;
            memcpy(w + n, p + 1, (size_t)(e - p - 1));
            n += (size_t)(e - p - 1);
            p = e + 1;
        } else if (*p == '"') {
            for (p++; *p && *p != '"'; p++) {
                if ((*p == '$' && !plain_dollar(p[1])) || *p == '`') goto bad;
                if (*p == '\\' && p[1] && strchr("\"\\$`\n", p[1])) p++;
                w[n++] = *p;
            }
            if (*p != '"') goto bad;
            p++;
        } else if (*p == '\\') {
            if (!p[1]) goto bad;
            w[n++] = p[1];
            p += 2;
        } else if ((*p == '$' && !plain_dollar(p[1])) || *p == '`') goto bad;
        else {
            if (strchr("*?[{", *p)) *glob = true;
            w[n++] = *p++;
        }
    }
    w[n] = 0;
    *pp = p;
    *out = w;
    return true;
bad:
    free(w);
    return false;
}

bool judge_lex(const char *s, toks *t) {
    const char *p = s;
    t->n = 0;
    while (*p) {
        if (*p == ' ' || *p == '\t') { p++; continue; }
        if (*p == '#') { while (*p && *p != '\n') p++; continue; }
        if (*p == '\n' || *p == ';') { p++; if (!add(t, T_SEP, NULL, false)) return false; continue; }
        if ((p[0] == '&' && p[1] == '&') || (p[0] == '|' && p[1] == '|') || (p[0] == '|' && p[1] == '&')) {
            p += 2;
            if (!add(t, T_SEP, NULL, false)) return false;
            continue;
        }
        if (*p == '|') { p++; if (!add(t, T_SEP, NULL, false)) return false; continue; }
        // redirections: [N]> [N]>> [N]>| &> &>> [N]>&M [N]<
        const char *q = p;
        while (*q >= '0' && *q <= '9') q++;
        const bool amp = *p == '&' && q == p && p[1] == '>';
        if (amp) q = p + 1;
        if (*q == '>' || *q == '<') {
            const bool out = *q == '>';
            q++;
            if (!out && (*q == '<' || *q == '>' || *q == '&')) return false;   // here-documents, <>, <&
            if (out && (*q == '>' || *q == '|')) q++;
            if (out && *q == '&' && !amp) {   // >&M: to another descriptor
                q++;
                if (*q < '0' || *q > '9') return false;
                while (*q >= '0' && *q <= '9') q++;
                p = q;
                continue;
            }
            while (*q == ' ' || *q == '\t') q++;
            char *w = NULL;
            bool g;
            if (!word(&q, &w, &g)) return false;
            if (!*w) { free(w); return false; }
            p = q;
            if (!add(t, out ? T_OUT : T_IN, w, g)) return false;
            continue;
        }
        if (*p == '&' || *p == '(' || *p == ')' || *p == '<' || *p == '>') return false;   // jobs, subshells
        char *w;
        bool g;
        if (!word(&p, &w, &g)) return false;
        if (!add(t, T_WORD, w, g)) return false;
    }
    return true;
}
