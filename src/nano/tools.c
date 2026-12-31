#include "../chat/internal.h"

// Publish a call only when the model has emitted a complete JSON object.
char *chat_parser_calls_so_far(chat_parser *p) {
    if (!p->tool_raw) return NULL;
    sbuf out = {0};
    int i = 0;
    for (const char *s = p->tool_raw; s && !strncmp(s, TOOLCALL_BEGIN, strlen(TOOLCALL_BEGIN));) {
        s += strlen(TOOLCALL_BEGIN);
        const char *args = strstr(s,"[ARGS]");
        if (!args || args == s) break;
        const char *v = args + strlen("[ARGS]"), *next = strstr(v, TOOLCALL_BEGIN);
        size_t len = next ? (size_t)(next-v) : strlen(v);
        char err[128];
        jval *a = json_parse(v,len,err,sizeof(err));
        bool ok = a && a->type == JOBJ;
        json_free(a);
        if (!ok) break;
        char buf[192];
        snprintf(buf,sizeof(buf),"%s{\"index\":%d,\"id\":\"call_%d_%08x\",\"type\":\"function\",\"function\":{\"name\":",
                 i ? "," : "[", i, i, p->call_seed);
        chat_sb_puts(&out,buf);
        chat_py_json_str(&out,s,args-s);
        chat_sb_puts(&out,",\"arguments\":");
        chat_py_json_str(&out,v,len);
        chat_sb_puts(&out,"}}");
        ++i;
        s = next;
    }
    if (i) chat_sb_puts(&out,"]");
    return out.b;
}
char *chat_parser_finish(chat_parser *p, const char **dr, size_t *nr, const char **dc, size_t *nc) {
    size_t r0, c0;
    chat_advance(p, true, &r0, nr, &c0, nc);
    *dr = p->reasoning ? p->reasoning + r0 : "";
    *dc = p->content ? p->content + c0 : "";
    return chat_parser_calls_so_far(p);
}
