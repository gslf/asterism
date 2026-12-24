#include "server/internal.h"
srv g_srv;
void engine_diag_json(asterism_engine *e, jw *w) { (void)e; (void)w; }
char *diag_prometheus(void) { return NULL; }
bool http_sse_event(http_conn *c, const char *event, const char *data) { (void)c; (void)event; (void)data; return true; }
static char wire[128];
static size_t wire_n;
bool http_sse_data(http_conn *c, const char *data) {
    (void)c;
    char err[128];
    jval *v = json_parse(data, strlen(data), err, sizeof(err));
    if (!v) exit(2);
    const jval *choice = json_at(json_get(v, "choices"), 0);
    const jval *t = json_get(choice, "text");
    if (!t) t = json_get(json_get(choice, "delta"), "content");
    if (t && t->type == JSTR) {
        if (wire_n + t->len >= sizeof(wire)) exit(3);
        memcpy(wire + wire_n, t->str, t->len);
        wire_n += t->len; wire[wire_n] = 0;
    }
    json_free(v);
    return true;
}
bool http_conn_alive(http_conn *c) { (void)c; return true; }
int main(void) {
    const char *pieces[] = {"hello ST", "OP tail", "uff", "x END STOP tail"};
    uint32_t lens[] = {8, 7, 3, 15};
    tokenizer *t = tok_create(4, pieces, lens, 0, NULL, NULL, NULL,
                              0, NULL, NULL, NULL);
    for (int test = 0; test < 3; test++) {
        gen_ctx g = {0};
        g.tok = t; g.chat = test > 0; g.stream = test < 2;
        g.n_stops = 1; g.stops[0] = "STOP";
        wire_n = 0; wire[0] = 0;
        chat_parser_init(&g.cp, false, NULL);
        srv_on_token(&g, 0); srv_on_token(&g, 1);
        printf("case%d [%s]\n", test, g.stream ? wire : g.cp.content);
        chat_parser_free(&g.cp); free(g.text);
    }
    for (int mode = 0; mode < 4; mode++) {
        for (int test = 0; test < 3; test++) {
            gen_ctx g = {0};
            g.tok = t; g.chat = mode / 2; g.stream = mode % 2;
            g.n_stops = 2; g.stops[0] = "STOP"; g.stops[1] = "END";
            wire_n = 0; wire[0] = 0;
            chat_parser_init(&g.cp, false, NULL);
            if (test == 2) srv_on_token(&g, 3);
            else {
                srv_on_token(&g, 0);
                if (test == 1) srv_on_token(&g, 2);
            }
            const char *dc; size_t nc;
            srv_content_delta(&g, true, &dc, &nc);
            if (g.stream && nc) srv_sse_chunk(&g, NULL, 0, dc, nc, NULL, NULL);
            const char *result = g.stream ? wire : g.chat ? g.cp.content : g.text;
            const char *want = test == 2 ? "x " : test == 1 ? "hello STuff" : "hello ST";
            if (strcmp(result, want)) return 4;
            chat_parser_free(&g.cp); free(g.text);
        }
    }
    tok_free(t);
    return 0;
}
