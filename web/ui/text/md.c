// A small Markdown renderer for the model's replies. Blocks: fenced code, headings, bullet and numbered lists,
// quotes, tables, rules and paragraphs (a single newline is a line break). Inline: `code`, **bold**, *italic* and
// _italic_, [links](https://...) and bare http(s) links. Every piece of text goes through buf_escn, so no input can
// add markup of its own; links are only http and https. Unclosed syntax (a reply still streaming) renders as text,
// and an unclosed code fence runs to the end.
#include "md.h"

#include <ctype.h>
#include <string.h>

/* ---------------- inline ---------------- */

static size_t find(const char *s, size_t from, size_t n, const char *what) {
    size_t wl = strlen(what);
    for (size_t i = from; i + wl <= n; i++)
        if (!memcmp(s + i, what, wl)) return i;
    return (size_t)-1;
}

static bool is_url_start(const char *s, size_t n) {
    return (n > 8 && !strncmp(s, "https://", 8)) || (n > 7 && !strncmp(s, "http://", 7));
}

static void link(buf *b, const char *url, size_t ul, const char *text, size_t tl, bool inline_text);
static void inl(buf *b, const char *s, size_t n);

// *x* or _x_: the closing mark follows a non-space; _ only between non-words, so snake_case stays as it is
static size_t emphasis_end(const char *s, size_t i, size_t n) {
    char m = s[i];
    if (i + 1 >= n || s[i + 1] == ' ' || s[i + 1] == m) return (size_t)-1;
    if (m == '_' && i > 0 && isalnum((unsigned char)s[i - 1])) return (size_t)-1;
    for (size_t j = i + 2; j < n; j++)
        if (s[j] == m && s[j - 1] != ' ' && (m == '*' || j + 1 == n || !isalnum((unsigned char)s[j + 1]))) return j;
    return (size_t)-1;
}

static void inl(buf *b, const char *s, size_t n) {
    size_t i = 0, from = 0;   // s[from..i) is plain text not yet written
#define FLUSH() (buf_escn(b, s + from, i - from))
    while (i < n) {
        char c = s[i];
        size_t j;
        if (c == '`' && (j = find(s, i + 1, n, "`")) != (size_t)-1) {
            FLUSH();
            buf_s(b, "<code>");
            buf_escn(b, s + i + 1, j - i - 1);
            buf_s(b, "</code>");
            i = from = j + 1;
        } else if (c == '*' && i + 1 < n && s[i + 1] == '*' && (j = find(s, i + 2, n, "**")) != (size_t)-1 && j > i + 2) {
            FLUSH();
            buf_s(b, "<strong>");
            inl(b, s + i + 2, j - i - 2);
            buf_s(b, "</strong>");
            i = from = j + 2;
        } else if ((c == '*' || c == '_') && (j = emphasis_end(s, i, n)) != (size_t)-1) {
            FLUSH();
            buf_s(b, "<em>");
            inl(b, s + i + 1, j - i - 1);
            buf_s(b, "</em>");
            i = from = j + 1;
        } else if (c == '[' && (j = find(s, i + 1, n, "](")) != (size_t)-1 && is_url_start(s + j + 2, n - j - 2)) {
            size_t k = j + 2;
            while (k < n && s[k] != ')' && s[k] != ' ') k++;
            if (k < n && s[k] == ')') {
                FLUSH();
                link(b, s + j + 2, k - j - 2, s + i + 1, j - i - 1, true);
                i = from = k + 1;
            } else i++;
        } else if (c == 'h' && (i == 0 || !isalnum((unsigned char)s[i - 1])) && is_url_start(s + i, n - i)) {
            size_t k = i;
            while (k < n && !isspace((unsigned char)s[k]) && s[k] != '<' && s[k] != '>' && s[k] != '"' && s[k] != ')') k++;
            while (k > i && strchr(".,;:!?'", s[k - 1])) k--;   // the sentence's punctuation is not part of the link
            FLUSH();
            link(b, s + i, k - i, s + i, k - i, false);
            i = from = k;
        } else i++;
    }
    FLUSH();
#undef FLUSH
}

static void link(buf *b, const char *url, size_t ul, const char *text, size_t tl, bool inline_text) {
    buf_s(b, "<a href=\"");
    buf_escn(b, url, ul);
    buf_s(b, "\" target=\"_blank\" rel=\"noopener noreferrer\">");
    if (inline_text) inl(b, text, tl);
    else buf_escn(b, text, tl);
    buf_s(b, "</a>");
}

void md_inline(buf *b, const char *s, size_t n) { inl(b, s, n); }

/* ---------------- blocks ---------------- */

typedef enum { B_NONE, B_P, B_UL, B_OL, B_QUOTE } block;

static const char *CLOSE[] = {"", "</p>", "</li></ul>", "</li></ol>", "</blockquote>"};

typedef struct {
    const char *s;   // the line, without its newline
    size_t n;
} line;

static line next_line(const char **p) {
    line l = {*p, strcspn(*p, "\n")};
    *p += l.n + (l.s[l.n] == '\n');
    return l;
}

static size_t indent(line l) {
    size_t i = 0;
    while (i < l.n && l.s[i] == ' ') i++;
    return i;
}

static bool blank(line l) { return indent(l) == l.n; }

// "- x", "* x", "+ x" → 1;  "12. x", "3) x" → 2;  the text starts at *at
static int list_item(line l, size_t *at) {
    size_t i = indent(l);
    if (i + 1 < l.n && strchr("-*+", l.s[i]) && l.s[i + 1] == ' ') { *at = i + 2; return 1; }
    size_t d = i;
    while (d < l.n && isdigit((unsigned char)l.s[d])) d++;
    if (d > i && d - i < 10 && d + 1 < l.n && (l.s[d] == '.' || l.s[d] == ')') && l.s[d + 1] == ' ') { *at = d + 2; return 2; }
    return 0;
}

static bool is_rule(line l) {
    size_t i = indent(l), k = 0;
    char m = i < l.n ? l.s[i] : 0;
    if (m != '-' && m != '*' && m != '_') return false;
    for (; i < l.n; i++) {
        if (l.s[i] == m) k++;
        else if (l.s[i] != ' ') return false;
    }
    return k >= 3;
}

static bool is_fence(line l) { size_t i = indent(l); return i < 4 && l.n - i >= 3 && !strncmp(l.s + i, "```", 3); }

static bool table_row(line l) { size_t i = indent(l); return i < l.n && l.s[i] == '|'; }

static bool table_rule(line l) {   // |---|:---:|
    if (!table_row(l)) return false;
    for (size_t i = indent(l); i < l.n; i++)
        if (!strchr("|-: ", l.s[i])) return false;
    return true;
}

static void table_cells(buf *b, line l, const char *tag) {
    size_t i = indent(l) + 1, n = l.n;
    while (n > i && (l.s[n - 1] == ' ' || l.s[n - 1] == '|')) n--;   // the closing pipe
    buf_s(b, "<tr>");
    while (i <= n) {
        size_t e = i;
        while (e < n && l.s[e] != '|') e++;
        size_t a = i, z = e;
        while (a < z && l.s[a] == ' ') a++;
        while (z > a && l.s[z - 1] == ' ') z--;
        buf_f(b, "<%s>", tag);
        inl(b, l.s + a, z - a);
        buf_f(b, "</%s>", tag);
        i = e + 1;
    }
    buf_s(b, "</tr>");
}

void md_render(buf *b, const char *src) {
    block open = B_NONE;
    const char *p = src ? src : "";
#define CLOSE_BLOCK() (buf_s(b, CLOSE[open]), open = B_NONE)
    while (*p) {
        line l = next_line(&p);
        size_t at;
        int item;
        if (is_fence(l)) {   // code until the closing fence, written as it is
            CLOSE_BLOCK();
            buf_s(b, "<pre><code>");
            while (*p) {
                line c = next_line(&p);
                if (is_fence(c)) break;
                buf_escn(b, c.s, c.n);
                buf_s(b, "\n");
            }
            buf_s(b, "</code></pre>");
        } else if (blank(l)) {
            CLOSE_BLOCK();
        } else if (l.s[indent(l)] == '#') {
            size_t i = indent(l), h = 0;
            while (i + h < l.n && l.s[i + h] == '#') h++;
            if (h > 6 || i + h >= l.n || l.s[i + h] != ' ') goto text;
            CLOSE_BLOCK();
            buf_f(b, "<h%zu>", h);
            inl(b, l.s + i + h + 1, l.n - i - h - 1);
            buf_f(b, "</h%zu>", h);
        } else if (is_rule(l)) {
            CLOSE_BLOCK();
            buf_s(b, "<hr>");
        } else if ((item = list_item(l, &at))) {
            block want = item == 1 ? B_UL : B_OL;
            if (open == want) buf_s(b, "</li><li>");
            else {
                CLOSE_BLOCK();
                buf_s(b, want == B_UL ? "<ul><li>" : "<ol><li>");
                open = want;
            }
            inl(b, l.s + at, l.n - at);
        } else if (table_row(l) && *p && table_rule((line){p, strcspn(p, "\n")})) {
            CLOSE_BLOCK();
            buf_s(b, "<div class=\"wide\"><table>");
            table_cells(b, l, "th");
            next_line(&p);   // the |---| line
            while (*p && table_row((line){p, strcspn(p, "\n")})) table_cells(b, next_line(&p), "td");
            buf_s(b, "</table></div>");
        } else if (l.s[indent(l)] == '>') {
            size_t i = indent(l) + 1;
            if (i < l.n && l.s[i] == ' ') i++;
            if (open == B_QUOTE) buf_s(b, "<br>");
            else { CLOSE_BLOCK(); buf_s(b, "<blockquote>"); open = B_QUOTE; }
            inl(b, l.s + i, l.n - i);
        } else {
        text:
            if (open == B_UL || open == B_OL || open == B_QUOTE || open == B_P) buf_s(b, "<br>");   // a line of the same block
            else { buf_s(b, "<p>"); open = B_P; }
            size_t i = indent(l);
            inl(b, l.s + i, l.n - i);
        }
    }
    CLOSE_BLOCK();
#undef CLOSE_BLOCK
}
