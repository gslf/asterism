#include "server/internal.h"
srv g_srv;
void engine_diag_json(asterism_engine *e, jw *w) { (void)e; (void)w; }
char *diag_prometheus(void) { return NULL; }
bool http_sse_event(http_conn *c, const char *event, const char *data) { (void)c; (void)event; (void)data; return true; }
/* What an OpenAI client rebuilds from the stream: the pieces of each call, joined. */
static char name[64], args[512], id[64];
static int chunks;
bool http_sse_data(http_conn *c, const char *data) {
    (void)c;
    char err[128];
    jval *v = json_parse(data, strlen(data), err, sizeof(err));
    if (!v) exit(2);
    const jval *calls = json_get(json_get(json_at(json_get(v, "choices"), 0), "delta"), "tool_calls");
    for (const jval *call = calls ? calls->child : NULL; call; call = call->next) {
        if (json_int(json_get(call, "index"), -1) != 0) exit(3);
        strcat(id, json_str(json_get(call, "id"), ""));
        strcat(name, json_str(json_path(call, "function.name"), ""));
        strcat(args, json_str(json_path(call, "function.arguments"), ""));
        chunks++;
    }
    json_free(v);
    return true;
}
bool http_conn_alive(http_conn *c) { (void)c; return true; }
int main(void) {
    const char *pieces[] = {"<tool_call>\n<function=write>\n<parameter=path>\na.c\n</parameter>\n<parameter=content>\n",
                            "int main(void)\n{\n    return 0;", " /* caf\xC3\xA9 */\n}\n",
                            "</parameter>\n</function>\n</tool_call>"};
    uint32_t lens[4];
    for (int i = 0; i < 4; i++) lens[i] = (uint32_t)strlen(pieces[i]);
    tokenizer *t = tok_create(4, pieces, lens, 0, NULL, NULL, NULL, 0, NULL, NULL, NULL);
    char err[64];
    const char *schema = "[{\"type\":\"function\",\"function\":{\"name\":\"write\",\"parameters\":{\"type\":\"object\","
                         "\"properties\":{\"path\":{\"type\":\"string\"},\"content\":{\"type\":\"string\"}}}}}]";
    jval *tools = json_parse(schema, strlen(schema), err, sizeof(err));
    gen_ctx g = {0};
    g.tok = t; g.chat = true; g.stream = true;
    chat_parser_init(&g.cp, false, tools);
    for (int i = 0; i < 3; i++) srv_on_token(&g, i);
    int before_end = chunks;              /* the call was on the wire while it was written */
    size_t seen = strlen(args);
    srv_on_token(&g, 3);
    const char *dr, *dc; size_t nr, nc;
    char *done = chat_parser_finish(&g.cp, &dr, &nr, &dc, &nc);
    srv_stream_calls(&g, done);
    jval *final = json_parse(done, strlen(done), err, sizeof(err));
    const jval *call = json_at(final, 0);
    int same = !strcmp(name, json_str(json_path(call, "function.name"), "?")) &&
               !strcmp(args, json_str(json_path(call, "function.arguments"), "?")) &&
               !strcmp(id, json_str(json_get(call, "id"), "?"));
    printf("joined %s\n", same ? "same" : "different");
    printf("early %s\n", before_end >= 2 && seen > 30 ? "yes" : "no");
    printf("name %s\n", name);
    return 0;
}
