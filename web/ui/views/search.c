// Search: every session's messages that hold all the words typed (GET /api/search). A result opens its session at
// that message.
#include <stdio.h>
#include <string.h>

#include "views.h"

static char lower(char c) { return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c; }

// the length of a word of the query that starts at s, 0 when none (ASCII case ignored)
static size_t word_at(const char *s, const char *q) {
    for (const char *w = q; *w;) {
        while (*w == ' ') w++;
        size_t n = strcspn(w, " ");
        size_t i = 0;
        while (i < n && s[i] && lower(s[i]) == lower(w[i])) i++;
        if (n && i == n) return n;
        w += n;
    }
    return 0;
}

// text with the query's words marked
static void marked(buf *b, const char *text, const char *q) {
    const char *from = text;
    for (const char *p = text; *p;) {
        const size_t n = word_at(p, q);
        if (!n) { p++; continue; }
        buf_escn(b, from, (size_t)(p - from));
        buf_s(b, "<mark>");
        buf_escn(b, p, n);
        buf_s(b, "</mark>");
        p += n;
        from = p;
    }
    buf_esc(b, from);
}

void view_found(buf *b) {
    if (!S.query[0]) return;
    if (!S.found) { buf_s(b, "<div class=\"cnote\"><span class=\"spin\"></span></div>"); return; }
    if (!S.found->len) { buf_s(b, "<div class=\"none\">No results</div>"); return; }
    for (const jval *h = S.found->child; h; h = h->next) {
        const int n = (int)json_int(json_get(h, "n"), -1);
        const char *title = json_str(json_get(h, "title"), ""), *text = json_str(json_get(h, "text"), "");
        const jval *p = project_get(json_str(json_get(h, "project"), ""));
        buf_s(b, "<div class=\"hit\" data-a=\"hit\" data-v=\"");
        buf_esc(b, json_str(json_get(h, "session"), ""));
        buf_f(b, ":%d\"><div class=\"htitle\">", n);
        marked(b, *title ? title : "New session", S.query);
        if (p) {
            buf_s(b, " <span>· ");
            buf_esc(b, json_str(json_get(p, "name"), ""));
            buf_s(b, "</span>");
        }
        buf_s(b, "</div>");
        if (*text) {
            buf_f(b, "<div class=\"htext\"><span class=\"who\">%s</span>",
                  !strcmp(json_str(json_get(h, "role"), ""), "user") ? "You" : "⁂");
            marked(b, text, S.query);
            buf_s(b, "</div>");
        }
        buf_s(b, "</div>");
    }
}

void view_search(buf *b) {
    buf_s(b, "<div class=\"search\"><input id=\"find\" class=\"find\" type=\"search\" autocomplete=\"off\" "
             "placeholder=\"Search all sessions\" data-focus value=\"");
    buf_esc(b, S.query);
    buf_s(b, "\"><div id=\"found\">");
    view_found(b);
    buf_s(b, "</div></div>");
}
