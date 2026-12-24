// Parse tool arguments and recover incremental tool calls.
#include "internal.h"

static const char *param_type(const jval *tools, const char *fn, size_t fnl, const char *param, size_t pl) {
    for (const jval *t = tools && tools->type == JARR ? tools->child : NULL; t; t = t->next) {
        const jval *f = json_get(t, "function") ? json_get(t, "function") : t;
        const char *name = json_str(json_get(f, "name"), "");
        if (strlen(name) != fnl || memcmp(name, fn, fnl)) continue;
        for (const jval *pr = json_path(f, "parameters.properties") ? json_path(f, "parameters.properties")->child : NULL; pr; pr = pr->next)
            if (strlen(pr->key) == pl && !memcmp(pr->key, param, pl)) return json_str(json_get(pr, "type"), NULL);
    }
    return NULL;
}

// Names the model wrote that are not declared. A call to an unknown function, or with an unknown parameter, can only
// fail, so a near miss is taken as the declared name it resembles: the same letters with another case or separator
// (fs.read for fs_read), or one that differs by one or two characters when no other declared name is as close.
// Anything further away is passed through unchanged and the client rejects it. The model's own text is not touched;
// the client sends the corrected call back with the conversation.
static char fold(char c) {
    if (c >= 'A' && c <= 'Z') return (char)(c - 'A' + 'a');
    return c == '.' || c == '-' || c == ' ' ? '_' : c;
}

static int name_distance(const char *a, size_t al, const char *b, size_t bl) {
    if (al > 63 || bl > 63) return 99;
    int prev[64], cur[64];
    for (size_t j = 0; j <= bl; j++) prev[j] = (int)j;
    for (size_t i = 1; i <= al; i++) {
        cur[0] = (int)i;
        for (size_t j = 1; j <= bl; j++) {
            const int sub = prev[j - 1] + (fold(a[i - 1]) != fold(b[j - 1]));
            const int del = prev[j] + 1, ins = cur[j - 1] + 1;
            cur[j] = sub < del ? (sub < ins ? sub : ins) : (del < ins ? del : ins);
        }
        memcpy(prev, cur, sizeof(int) * (bl + 1));
    }
    return prev[bl];
}

// `first` is a list of candidates, each named by its key (keyed) or by its "name" (a tools array). Returns the
// declared name to use for `name`, or NULL to keep it as written.
static const char *nearest_name(const jval *first, bool keyed, const char *name, size_t nl) {
    while (nl && (name[nl - 1] == ' ' || name[nl - 1] == '\n' || name[nl - 1] == '\r')) nl--;
    const char *best = NULL;
    int bd = 99, ties = 0;
    for (const jval *c = first; c; c = c->next) {
        const jval *f = keyed ? c : json_get(c, "function") ? json_get(c, "function") : c;
        const char *cand = keyed ? c->key : json_str(json_get(f, "name"), "");
        if (!cand || !*cand) continue;
        const int d = name_distance(name, nl, cand, strlen(cand));
        if (d == 0 && strlen(cand) == nl && !memcmp(cand, name, nl)) return NULL;  // declared as written
        if (d < bd) { bd = d; best = cand; ties = 1; }
        else if (d == bd) ties++;
    }
    const int allowed = nl >= 9 ? 2 : nl >= 4 ? 1 : 0;
    return best && ties == 1 && bd <= allowed ? best : NULL;
}

static const jval *tool_properties(const jval *tools, const char *fn, size_t fnl) {
    for (const jval *t = tools && tools->type == JARR ? tools->child : NULL; t; t = t->next) {
        const jval *f = json_get(t, "function") ? json_get(t, "function") : t;
        const char *name = json_str(json_get(f, "name"), "");
        if (strlen(name) == fnl && !memcmp(name, fn, fnl)) return json_path(f, "parameters.properties");
    }
    return NULL;
}

// A parameter value is raw text between "<parameter=x>\n" and "\n</parameter>". Strings stay strings; other
// declared types (or, without a schema, text that parses as JSON) are passed through as JSON values.
static void put_value(sbuf *out, const char *v, size_t n, const char *type) {
    if (n && v[0] == '\n') { v++; n--; }
    if (n && v[n - 1] == '\n') n--;
    if (type && !strcmp(type, "string")) { chat_py_json_str(out, v, n); return; }
    char err[32];
    jval *j = n ? json_parse(v, n, err, sizeof(err)) : NULL;
    if (j && (type || j->type != JSTR)) { chat_py_json(out, j); json_free(j); return; }
    json_free(j);
    chat_py_json_str(out, v, n);
}

// The end of a string value that is still being written is held back: it may turn out to be the newline and the
// "</parameter>" that close it.
#define VALUE_HOLD 16

// The calls in tool_raw as an OpenAI tool_calls array. `partial` renders them while the model is still writing:
// only what can no longer change. For each call that is the same text the finished call starts with, so a client
// may be sent the difference as it grows. A call appears once its name is complete; a string value grows as it is
// written; a value of another type appears when it is closed, because its JSON form is not known before.
static char *render_calls(chat_parser *p, bool partial) {
    if (!p->tool_len) return NULL;
    // tool_raw: <tool_call>\n<function=NAME>\n<parameter=P>\nVALUE\n</parameter>\n</function>\n</tool_call> ...
    sbuf out = {0};
    chat_sb_puts(&out, "[");
    const char *s = p->tool_raw, *end = p->tool_raw + p->tool_len;
    int idx = 0;
    const char *fnp;
    while ((fnp = chat_memstr(s, (size_t)(end - s), "<function="))) {
        const char *name = fnp + strlen("<function=");
        const char *gt = chat_memstr(name, (size_t)(end - name), ">");
        if (!gt) break;
        size_t nl = (size_t)(gt - name);
        const char *fixed = nearest_name(p->tools && p->tools->type == JARR ? p->tools->child : NULL, false, name, nl);
        if (fixed) { name = fixed; nl = strlen(fixed); }
        const jval *props = tool_properties(p->tools, name, nl);
        const char *body = gt + 1;
        const char *fend = chat_memstr(body, (size_t)(end - body), "</function>");
        const bool open_call = partial && !fend;   // the model is still inside this call
        if (!fend) fend = end;
        sbuf args = {0};
        chat_sb_puts(&args, "{");
        bool first = true;
        const char *q = body;
        const char *pp;
        while ((pp = chat_memstr(q, (size_t)(fend - q), "<parameter="))) {
            const char *pn = pp + strlen("<parameter=");
            const char *pg = chat_memstr(pn, (size_t)(fend - pn), ">");
            if (!pg) break;
            const char *v = pg + 1;
            const char *ve = chat_memstr(v, (size_t)(fend - v), "</parameter>");
            const bool open_value = open_call && !ve;
            if (!ve) ve = fend;
            size_t pl = (size_t)(pg - pn);
            const char *pfixed = props ? nearest_name(props->child, true, pn, pl) : NULL;
            if (pfixed) { pn = pfixed; pl = strlen(pfixed); }
            const char *type = param_type(p->tools, name, nl, pn, pl);
            if (open_value && !(type && !strcmp(type, "string"))) break;
            if (!first) chat_sb_puts(&args, ", ");
            first = false;
            chat_py_json_str(&args, pn, pl);
            chat_sb_puts(&args, ": ");
            if (open_value) {
                size_t n = (size_t)(ve - v);
                if (n && v[0] == '\n') { v++; n--; }
                n = n > VALUE_HOLD ? n - VALUE_HOLD : 0;
                while (n && ((unsigned char)v[n] & 0xC0) == 0x80) n--;   // not inside a character
                chat_py_json_str(&args, v, n);
                args.b[--args.n] = 0;   // the string is not closed yet
                break;
            }
            put_value(&args, v, (size_t)(ve - v), type);
            q = ve < fend ? ve + strlen("</parameter>") : fend;
        }
        if (!open_call) chat_sb_puts(&args, "}");
        char head[160];
        snprintf(head, sizeof(head), "%s{\"index\": %d, \"id\": \"call_%d_%08x\", \"type\": \"function\", \"function\": {\"name\": ",
                 idx ? ", " : "", idx, idx, p->call_seed);
        chat_sb_puts(&out, head);
        chat_py_json_str(&out, name, nl);
        chat_sb_puts(&out, ", \"arguments\": ");
        chat_py_json_str(&out, args.b, args.n);
        chat_sb_puts(&out, "}}");
        free(args.b);
        idx++;
        if (open_call) break;
        s = fend < end ? fend + strlen("</function>") : end;
    }
    chat_sb_puts(&out, "]");
    if (idx == 0) { free(out.b); return NULL; }
    return out.b;
}

char *chat_parser_calls_so_far(chat_parser *p) { return render_calls(p, true); }

char *chat_parser_finish(chat_parser *p, const char **dr, size_t *nr, const char **dc, size_t *nc) {
    size_t r0, c0;
    chat_advance(p, true, &r0, nr, &c0, nc);
    *dr = p->reasoning ? p->reasoning + r0 : "";
    *dc = p->content ? p->content + c0 : "";
    return render_calls(p, false);
}
