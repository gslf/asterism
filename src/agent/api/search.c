// Search saved conversations and return bounded UTF-8 snippets.
#define _GNU_SOURCE
#include "internal.h"
#include "../os.h"
#include "../tools/tools.h"

#define FOUND_MAX 60       // results, at most
#define FOUND_PER 5        // results per session, at most

// where every word of the query is in text (ASCII case ignored): the first word's place, or -1
static long find_words(const char *text, char words[][64], int nw) {
    long first = -1;
    for (int i = 0; i < nw; i++) {
        const char *at = os_find_nocase(text, words[i]);
        if (!at) return -1;
        if (!i) first = at - text;
    }
    return first;
}

// a piece of text around position at, on one line, cut at character boundaries
static void snippet(jw *w, const char *text, long at) {
    const size_t n = strlen(text);
    size_t from = at > 50 ? (size_t)at - 50 : 0, to = (size_t)at + 110 < n ? (size_t)at + 110 : n;
    while (from > 0 && ((unsigned char)text[from] & 0xC0) == 0x80) from--;
    while (to < n && ((unsigned char)text[to] & 0xC0) == 0x80) to++;
    char *s = tool_printf("%s%.*s%s", from ? "…" : "", (int)(to - from), text + from, to < n ? "…" : "");
    for (char *p = s; *p; p++) if (*p == '\n' || *p == '\t' || *p == '\r') *p = ' ';
    jw_kstr(w, "text", s);
    free(s);
}

void api_search(http_req *r, http_conn *c) {
    char q[256] = "", words[8][64];
    api_query(r->query, "q", q, sizeof(q));
    int nw = 0;
    char *save;
    for (char *t = strtok_r(q, " \t", &save); t && nw < 8; t = strtok_r(NULL, " \t", &save))
        snprintf(words[nw++], sizeof(words[0]), "%s", t);
    jw w;
    jw_init(&w);
    jw_arr(&w);
    session_info *ss;
    const int n = nw ? store_sessions(NULL, &ss) : 0;
    int found = 0;
    for (int i = 0; i < n && found < FOUND_MAX; i++) {   // newest sessions first
        int here = 0;
        const long t = find_words(ss[i].title, words, nw);
        if (t >= 0) {
            jw_obj(&w);
            jw_kstr(&w, "session", ss[i].id);
            jw_kstr(&w, "title", ss[i].title);
            jw_kstr(&w, "project", ss[i].project);
            jw_kint(&w, "n", -1);
            jw_kstr(&w, "text", "");
            jw_obj_end(&w);
            here++, found++;
        }
        jval *msgs = store_messages(ss[i].id);
        int k = 0;
        for (const jval *m = msgs->child; m && here < FOUND_PER && found < FOUND_MAX; m = m->next, k++) {
            const char *role = json_str(json_get(m, "role"), "");
            if ((strcmp(role, "user") && strcmp(role, "assistant")) || json_bool(json_get(m, "note"), false) ||
                json_bool(json_get(m, "compact"), false))
                continue;
            const char *text = json_str(json_get(m, "content"), "");
            const long at = find_words(text, words, nw);
            if (at < 0) continue;
            jw_obj(&w);
            jw_kstr(&w, "session", ss[i].id);
            jw_kstr(&w, "title", ss[i].title);
            jw_kstr(&w, "project", ss[i].project);
            jw_kint(&w, "n", k);
            jw_kstr(&w, "role", role);
            snippet(&w, text, at);
            jw_obj_end(&w);
            here++, found++;
        }
        json_free(msgs);
    }
    if (nw) free(ss);
    jw_arr_end(&w);
    api_reply(c, 200, &w);
}
