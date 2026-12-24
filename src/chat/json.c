// Append text and serialize JSON fragments for chat templates.
#include "internal.h"

void chat_sb_put(sbuf *s, const char *p, size_t n) {
    if (n > SIZE_MAX / 4) asterism_die("chat: string too long");
    if (s->n + n + 1 > s->cap) {
        size_t nc = s->cap ? s->cap * 2 : 1024;
        while (nc < s->n + n + 1) nc *= 2;
        s->b = realloc(s->b, nc);
        s->cap = nc;
    }
    memcpy(s->b + s->n, p, n);
    s->n += n;
    s->b[s->n] = 0;
}
void chat_sb_puts(sbuf *s, const char *p) { chat_sb_put(s, p, strlen(p)); }

/* Python json.dumps(x, ensure_ascii=False) with default separators (", ", ": "): the `tojson` filter of
 * transformers' chat templates. */
void chat_py_json_str(sbuf *s, const char *str, size_t n) {
    chat_sb_puts(s, "\"");
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)str[i];
        char tmp[8];
        switch (c) {
        case '"': chat_sb_puts(s, "\\\""); break;
        case '\\': chat_sb_puts(s, "\\\\"); break;
        case '\n': chat_sb_puts(s, "\\n"); break;
        case '\r': chat_sb_puts(s, "\\r"); break;
        case '\t': chat_sb_puts(s, "\\t"); break;
        case '\b': chat_sb_puts(s, "\\b"); break;
        case '\f': chat_sb_puts(s, "\\f"); break;
        default:
            if (c < 0x20) { snprintf(tmp, sizeof(tmp), "\\u%04x", c); chat_sb_puts(s, tmp); }
            else chat_sb_put(s, (const char *)&str[i], 1);
        }
    }
    chat_sb_puts(s, "\"");
}

static void py_num(sbuf *s, double v) {
    char tmp[64];
    if (v == floor(v) && fabs(v) < 1e16) snprintf(tmp, sizeof(tmp), "%lld", (long long)v);
    else {
        for (int prec = 1; prec <= 17; prec++) {  // shortest round-trip form, like Python repr
            snprintf(tmp, sizeof(tmp), "%.*g", prec, v);
            if (strtod(tmp, NULL) == v) break;
        }
    }
    chat_sb_puts(s, tmp);
}

void chat_py_json(sbuf *s, const jval *v) {
    if (!v) { chat_sb_puts(s, "null"); return; }
    switch (v->type) {
    case JNULL: chat_sb_puts(s, "null"); break;
    case JBOOL: chat_sb_puts(s, v->b ? "true" : "false"); break;
    case JNUM: py_num(s, v->num); break;
    case JSTR: chat_py_json_str(s, v->str, v->len); break;
    case JARR:
        chat_sb_puts(s, "[");
        for (jval *c = v->child; c; c = c->next) { if (c != v->child) chat_sb_puts(s, ", "); chat_py_json(s, c); }
        chat_sb_puts(s, "]");
        break;
    case JOBJ:
        chat_sb_puts(s, "{");
        for (jval *c = v->child; c; c = c->next) {
            if (c != v->child) chat_sb_puts(s, ", ");
            chat_py_json_str(s, c->key, strlen(c->key));
            chat_sb_puts(s, ": ");
            chat_py_json(s, c);
        }
        chat_sb_puts(s, "}");
        break;
    }
}
