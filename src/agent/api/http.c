// JSON request and response helpers shared by agent endpoints.
#define _GNU_SOURCE
#include "internal.h"

void api_reply(http_conn *c, int status, jw *w) {
    http_send_json(c, status, w->buf);
    jw_free(w);
}

void api_fail(http_conn *c, int status, const char *msg) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "error", msg);
    jw_obj_end(&w);
    api_reply(c, status, &w);
}

void api_ok(http_conn *c) { http_send_json(c, 200, "{\"ok\":true}"); }

static int hexval(char h) { return h >= '0' && h <= '9' ? h - '0' : (h | 32) >= 'a' && (h | 32) <= 'f' ? (h | 32) - 'a' + 10 : -1; }

void api_url_decode(char *s) {
    char *o = s;
    for (; *s; s++) {
        if (*s == '%' && hexval(s[1]) >= 0 && hexval(s[2]) >= 0) { *o++ = (char)(hexval(s[1]) * 16 + hexval(s[2])); s += 2; }
        else *o++ = *s == '+' ? ' ' : *s;
    }
    *o = 0;
}

bool api_query(const char *q, const char *key, char *out, size_t n) {
    size_t kl = strlen(key);
    for (const char *p = q; p && *p; p = strchr(p, '&') ? strchr(p, '&') + 1 : NULL) {
        if (strncmp(p, key, kl) || p[kl] != '=') continue;
        size_t vl = strcspn(p + kl + 1, "&");
        snprintf(out, n, "%.*s", (int)(vl < n ? vl : n - 1), p + kl + 1);
        api_url_decode(out);
        return true;
    }
    return false;
}

jval *api_body(http_req *r) {
    char err[64];
    jval *v = r->body_len ? json_parse(r->body, r->body_len, err, sizeof(err)) : NULL;
    if (v && v->type != JOBJ) { json_free(v); v = NULL; }
    if (!v) v = json_parse("{}", 2, err, sizeof(err));
    return v;
}

void api_set_str(char *dst, size_t n, const jval *b, const char *key) {
    const jval *v = json_get(b, key);
    if (v && v->type == JSTR) snprintf(dst, n, "%s", v->str);
}
