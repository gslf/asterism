// Search all sessions and navigate to a matching message.
#include "internal.h"

static void on_found(int status, jval **body, intptr_t n) {
    if ((int)n != S.query_n) return;   // an older query
    if (status != 200) toast_add(net_error(status, *body), NULL, true);
    json_free(S.found);
    S.found = status == 200 && *body && (*body)->type == JARR ? *body : json_parse("[]", 2, NULL, 0);
    if (S.found == *body) *body = NULL;
    S.dirty |= R_FOUND;
}

void search_run(const char *query) {
    snprintf(S.query, sizeof(S.query), "%s", query);
    json_free(S.found);
    S.found = NULL;
    S.query_n++;
    S.dirty |= R_FOUND;
    if (!S.query[0]) return;
    buf u = {0};
    buf_s(&u, "/api/search?q=");
    buf_url(&u, S.query);
    net_req("GET", buf_str(&u), NULL, on_found, S.query_n);
    buf_free(&u);
}

void open_at(const char *id, int message) {
    S.reveal = message;
    open_session(id);
}
