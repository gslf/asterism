// Included by chat.c for the Nano worker only. The model emits its own [THINK].
bool chat_thinking_enabled(const char *effort) { return false; }

static const char *level(const char *s) {
    if (!s) return "high";
    if (!strcmp(s,"xhigh") || !strcmp(s,"max")) return "max";
    if (!strcmp(s,"low") || !strcmp(s,"off") || !strcmp(s,"minimal") || !strcmp(s,"none")) return "low";
    return "high";
}

static const char *role(const jval *m) {
    return m ? json_str(json_get(m,"role"),"") : "";
}

static void available_tools(sbuf *s, const jval *tools) {
    chat_sb_puts(s,"[AVAILABLE_TOOLS][");
    for (const jval *tool = tools->child; tool; tool = tool->next) {
        const jval *fn = json_get(tool,"function"), *params = json_get(fn,"parameters");
        const char *name = json_str(json_get(fn,"name"),"");
        const char *desc = json_str(json_get(fn,"description"),"");
        if (tool != tools->child) chat_sb_puts(s,", ");
        chat_sb_puts(s,"{\"type\": \"function\", \"function\": {\"name\": ");
        chat_py_json_str(s,name,strlen(name));
        chat_sb_puts(s,", \"description\": ");
        chat_py_json_str(s,desc,strlen(desc));
        chat_sb_puts(s,", \"parameters\": ");
        if (params && params->type == JOBJ) chat_py_json(s,params);
        else chat_sb_puts(s,"{}");
        chat_sb_puts(s,"}}");
    }
    chat_sb_puts(s,"][/AVAILABLE_TOOLS]");
}

static void tool_result(sbuf *s, const jval *m) {
    chat_sb_puts(s,"[TOOL_RESULTS]");
    render_content(s,json_get(m,"content"));
    chat_sb_puts(s,"[/TOOL_RESULTS]");
}

// Tekken serializes tool results without IDs. Restore the original call order
// when a client delivers parallel results in completion order.
static void ordered_results(sbuf *s, const jval *assistant, const jval *first, const jval *end) {
    int count = 0;
    for (const jval *m = first; m != end; m = m->next) ++count;
    bool *used = asterism_calloc(count,sizeof(bool));
    for (const jval *m = assistant; m && !strcmp(role(m),"assistant"); m = m->next) {
        const jval *calls = json_get(m,"tool_calls");
        for (const jval *c = calls ? calls->child : NULL; c; c = c->next) {
            const char *id = json_str(json_get(c,"id"),"");
            if (!*id) continue;
            int i = 0;
            for (const jval *r = first; r != end; r = r->next, ++i) {
                if (used[i] || strcmp(id,json_str(json_get(r,"tool_call_id"),""))) continue;
                tool_result(s,r);
                used[i] = true;
            }
        }
    }
    int i = 0;
    for (const jval *m = first; m != end; m = m->next, ++i)
        if (!used[i]) tool_result(s,m);
    free(used);
}

char *chat_render(const jval *messages, const jval *tools, const char *effort, bool add_generation_prompt) {
    sbuf s = {0};
    chat_sb_puts(&s,"<s>");
    bool settings = false, text = false;
    const jval *prev = NULL, *group = NULL, *calls_from = NULL;
    for (const jval *m = messages->child; m; prev = m, m = m->next) {
        const char *r = role(m);
        bool first = strcmp(r,role(prev)), last = strcmp(r,role(m->next));
        if (first) { group = m; text = false; }
        bool user = !strcmp(r,"user"), assistant = !strcmp(r,"assistant");
        bool system = !strcmp(r,"system") || !strcmp(r,"developer"), tool = !strcmp(r,"tool");
        if (user && !settings) {
            settings = true;
            if (tools && tools->len) available_tools(&s,tools);
            chat_sb_puts(&s,"[MODEL_SETTINGS]{\"reasoning_effort\": \"");
            chat_sb_puts(&s,level(effort));
            chat_sb_puts(&s,"\"}[/MODEL_SETTINGS]");
        }
        if (user && first) chat_sb_puts(&s,"[INST]");
        if (system) { chat_sb_puts(&s,"[SYSTEM_PROMPT]"); text = false; }
        if (tool) {
            if (last) {
                ordered_results(&s,calls_from,group,m->next);
                calls_from = NULL;
            }
            continue;
        }
        const char *reason = json_str(json_get(m,"reasoning_content"),"");
        if (assistant && *reason) {
            chat_sb_puts(&s,THINK_BEGIN);
            chat_sb_puts(&s,reason);
            chat_sb_puts(&s,THINK_END);
            text = false;
        }
        const jval *v = json_get(m,"content");
        if (v && v->len) {
            if (text) chat_sb_puts(&s,"\n\n");
            render_content(&s,v);
            text = true;
        }
        if (system) chat_sb_puts(&s,"[/SYSTEM_PROMPT]");
        if (user && last) chat_sb_puts(&s,"[/INST]");
        if (assistant && last) {
            calls_from = group;
            for (const jval *msg = group; msg != m->next; msg = msg->next) {
                const jval *calls = json_get(msg,"tool_calls");
                for (const jval *c = calls ? calls->child : NULL; c; c = c->next) {
                    const jval *fn = json_get(c,"function"), *a = json_get(fn,"arguments");
                    chat_sb_puts(&s,TOOLCALL_BEGIN);
                    chat_sb_puts(&s,json_str(json_get(fn,"name"),""));
                    chat_sb_puts(&s,"[ARGS]");
                    if (a && a->type == JOBJ) chat_py_json(&s,a);
                    else chat_sb_puts(&s,json_str(a,"{}"));
                }
            }
            if (!json_bool(json_get(m,"prefix"),false)) chat_sb_puts(&s,"</s>");
        }
    }
    return s.b;
}
