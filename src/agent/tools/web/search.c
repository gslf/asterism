// Rate-limit and cache search results from SearXNG or Wikipedia.
#define _GNU_SOURCE
#include "internal.h"

#define SEARCH_GAP 2.0            // seconds between two searches
#define SEARCH_CACHE (24 * 3600)  // seconds a search is answered from the cache
#define SEARCH_RESULTS 8

static void url_encode(char *out, size_t n, const char *s) {
    size_t k = 0;
    for (; *s && k + 4 < n; s++) {
        const unsigned char ch = (unsigned char)*s;
        if (isalnum(ch) || strchr("-_.~", ch)) out[k++] = (char)ch;
        else if (ch == ' ') out[k++] = '+';
        else k += (size_t)snprintf(out + k, n - k, "%%%02X", ch);
    }
    out[k] = 0;
}

static pthread_mutex_t g_search_mu = PTHREAD_MUTEX_INITIALIZER;
static double g_last_search;

// wait for our turn: false when the user stopped meanwhile
static bool search_turn(const tool_ctx *c) {
    pthread_mutex_lock(&g_search_mu);
    while (os_time() < g_last_search + SEARCH_GAP && !(c->cancel && *c->cancel)) os_sleep_ms(100);
    g_last_search = os_time();
    pthread_mutex_unlock(&g_search_mu);
    return !(c->cancel && *c->cancel);
}

static unsigned long long fnv(const char *s) {
    unsigned long long h = 1469598103934665603ull;
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211ull;
    return h;
}

// The results of a search as text, or NULL and *err. SearXNG answers in JSON with results[{title, url, content}];
// Wikipedia with query.search[{title, snippet}].
static char *search_results(const tool_ctx *c, const char *query, const char *server, char **err) {
    char q[1200], url[2048];
    url_encode(q, sizeof(q), query);
    if (*server) snprintf(url, sizeof(url), "%s%ssearch?q=%s&format=json", server, server[strlen(server) - 1] == '/' ? "" : "/", q);
    else snprintf(url, sizeof(url), "https://en.wikipedia.org/w/api.php?action=query&list=search&format=json&srlimit=%d&srsearch=%s",
                  SEARCH_RESULTS, q);
    char *type;
    size_t len;
    char *body = web_download(url, c, &type, &len, err);
    if (!body) return NULL;
    free(type);
    jval *v = json_parse(body, len, NULL, 0);
    free(body);
    if (!v) { *err = tool_printf("error: the search server did not answer in JSON"); return NULL; }
    char *out = strdup("");
    int k = 0;
    const jval *list = *server ? json_get(v, "results") : json_path(v, "query.search");
    for (const jval *r = list ? list->child : NULL; r && k < SEARCH_RESULTS; r = r->next, k++) {
        const char *title = json_str(json_get(r, "title"), "");
        char link[1500];
        char *snippet;
        if (*server) {
            snprintf(link, sizeof(link), "%s", json_str(json_get(r, "url"), ""));
            snippet = html_to_text(json_str(json_get(r, "content"), ""));
        } else {
            char t[400];
            snprintf(t, sizeof(t), "%s", title);
            for (char *p = t; *p; p++) if (*p == ' ') *p = '_';
            char et[1400];
            url_encode(et, sizeof(et), t);
            snprintf(link, sizeof(link), "https://en.wikipedia.org/wiki/%s", et);
            snippet = html_to_text(json_str(json_get(r, "snippet"), ""));
        }
        for (char *p = snippet; *p; p++) if (*p == '\n') *p = ' ';
        char *more = tool_printf("%s%d. %s\n   %s\n   %.300s\n", out, k + 1, title, link, snippet);
        free(snippet);
        free(out);
        out = more;
    }
    json_free(v);
    if (!k) { free(out); out = strdup("No results.\n"); }
    return out;
}

char *web_search(const tool_ctx *c, const char *query, bool *ok) {
    if (!*query) return tool_printf("error: query is missing");
    settings st;
    settings_get(&st);
    char *dir = tool_printf("%s/cache/search", store_root()), *key = tool_printf("%s\n%s", st.search_url, query);
    char *path = tool_printf("%s/%016llx.txt", dir, fnv(key));
    free(key);
    char *text = os_time() - os_mtime(path) < SEARCH_CACHE ? os_read_file(path, NULL) : NULL;
    char *err = NULL;
    if (!text && search_turn(c)) {
        text = search_results(c, query, st.search_url, &err);
        if (text) {
            os_mkdirs(dir);
            os_write_file(path, text, strlen(text));
        }
    }
    free(dir);
    free(path);
    if (!text) return err ? err : tool_printf("error: stopped by the user");
    char *what = tool_printf("Search results for \"%.200s\"%s", query, st.search_url[0] ? "" : " in Wikipedia");
    char *res = web_page_result(what, text, ok);
    free(what);
    free(text);
    return res;
}
