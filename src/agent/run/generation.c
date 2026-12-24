// Build the model request and handle retries and interruptions.
#define _GNU_SOURCE
#include "internal.h"

static void stats_json(jw *w, const model_reply *rep) {
    jw_key(w, "stats");
    jw_obj(w);
    jw_kint(w, "prompt", rep->prompt_tokens);
    jw_kint(w, "cached", rep->cached_tokens);
    jw_kint(w, "generated", rep->gen_tokens);
    jw_knum(w, "tps", rep->gen_tps);
    jw_knum(w, "ttft", rep->ttft);
    jw_obj_end(w);
}

// cut: the user wrote, so the reply stopped where it was
void turn_save_reply(run *r, const model_reply *rep, bool with_calls, bool cut) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "assistant");
    jw_kstr(&w, "content", rep->content);
    if (rep->reasoning[0]) jw_kstr(&w, "reasoning_content", rep->reasoning);
    if (with_calls) { jw_key(&w, "tool_calls"); jw_raw(&w, rep->tool_calls); }
    jw_kint(&w, "t", (int64_t)(os_time()));
    stats_json(&w, rep);
    if (cut) jw_kbool(&w, "interrupted", true);
    else if (rep->err[0]) jw_kstr(&w, "error", rep->err);
    jw_obj_end(&w);
    turn_save_message(r->sid, w.buf, r);
    jw_free(&w);
}

static void no_call(void *ud, int i, const char *id, const char *name, const char *args) {
    (void)ud, (void)i, (void)id, (void)name, (void)args;
}

static bool blank(const char *s) {
    while (*s == ' ' || *s == '\n') s++;
    return !*s;
}

// The summary call came back as tool calls: after the request, its reply and a "no" to each call, as messages
// (JSON array), so that asking again reads only these few tokens more.
static jval *refused_calls(const char *ask, const model_reply *rep) {
    char err[64];
    jval *calls = json_parse(rep->tool_calls, strlen(rep->tool_calls), err, sizeof(err));
    jw w;
    jw_init(&w);
    jw_arr(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "user");
    jw_kstr(&w, "content", ask);
    jw_obj_end(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "assistant");
    jw_kstr(&w, "content", rep->content);
    if (rep->reasoning[0]) jw_kstr(&w, "reasoning_content", rep->reasoning);
    jw_key(&w, "tool_calls");
    jw_raw(&w, rep->tool_calls);
    jw_obj_end(&w);
    for (const jval *c = calls ? calls->child : NULL; c; c = c->next) {
        jw_obj(&w);
        jw_kstr(&w, "role", "tool");
        jw_kstr(&w, "tool_call_id", json_str(json_get(c, "id"), ""));
        jw_kstr(&w, "content", "error: no tools now. Write the summary as text, under the headings, now.");
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    json_free(calls);
    jval *v = json_parse(w.buf, strlen(w.buf), err, sizeof(err));
    jw_free(&w);
    return v;
}

// All generations, including compaction retries, spend the same turn budget.
void turn_generate(run *r, const char *system, const char *context, const jval *msgs, const char *effort,
                     const char *tools, const char *ask, int limit, bool summary, const model_cb *cb, model_reply *rep) {
    if (limit > r->remaining) limit = r->remaining;
    int thinking = summary ? 96 : !strcmp(effort, "low") ? 128 : !strcmp(effort, "medium") ? 384 : 1536;
    if (thinking > limit / 3) thinking = limit / 3;
    char *req = prompt_bounded(system, context, msgs, effort, tools, ask, limit, run_vision(), runner.local ? thinking : -1);
    pthread_mutex_lock(&runner.mu);
    runner.totals.running++;
    pthread_mutex_unlock(&runner.mu);
    double start = asterism_now();
    activity call;
    model_cb tracked = *cb;
    tracked.activity = &call;
    activity_begin(&call, false);
    int result = model_chat(runner.url, runner.key, req, &tracked, rep);
    activity_end(&call);
    double seconds = asterism_now() - start;
    free(req);
    pthread_mutex_lock(&runner.mu);
    runner.totals.running--;
    // Save reported counts before the turn budget estimates missing usage.
    if (!result) {
        runner.totals.completed++;
        runner.totals.input = rep->prompt_tokens;
        runner.totals.output = rep->gen_tokens;
        runner.totals.seconds = seconds;
    }
    if (r->timed_out) snprintf(rep->err, sizeof(rep->err), "stopped: turn time budget exhausted");
    pthread_mutex_unlock(&runner.mu);
    if (rep->gen_tokens <= 0) {   // usage is optional on external streaming APIs
        size_t bytes = strlen(rep->content) + strlen(rep->reasoning) + (rep->tool_calls ? strlen(rep->tool_calls) : 0);
        rep->gen_tokens = (int)(bytes / 3 + 1);
    }
    r->remaining = rep->gen_tokens < r->remaining ? r->remaining - rep->gen_tokens : 0;
}

// The session no longer fits the context. The model writes a summary at the end of the prompt the engine has
// already read, so it reads almost nothing new; the summary, with what the harness knows exactly, and the newest
// messages replace the rest. A message of the user does not stop it: it goes in after. A summary that comes as tool
// calls is asked for again; when the model writes none, the summary of the compaction before stands in for it.
void turn_compact(run *r, const char *system, const char *context, const char *tools, const jval *msgs,
                    const char *effort, int ctx) {
    char *ask = prompt_compact_ask(ctx);
    turn_reset_live(r);
    turn_emit_compacting(r, true);
    const model_cb cb = {.on_text = turn_on_text, .on_call = no_call, .on_progress = turn_on_progress, .ud = r, .cancel = &r->cancel};
    model_reply rep;
    turn_generate(r, system, context, msgs, effort, tools, ask, prompt_summary_tokens(ctx), true, &cb, &rep);
    if (!r->cancel && r->remaining && !rep.err[0] && blank(rep.content) && rep.tool_calls) {
        jval *more = refused_calls(ask, &rep), *all = (jval *)msgs;   // put after the messages for this request only
        jval **end = &all->child;
        while (*end) end = &(*end)->next;
        if (more) { *end = more->child; all->len += more->len; }
        const int first = rep.gen_tokens;
        const double seconds = rep.gen_tps > 0 ? first / rep.gen_tps : 0;
        model_reply_free(&rep);
        turn_reset_live(r);
        turn_generate(r, system, context, msgs, effort, tools, NULL, prompt_summary_tokens(ctx), true, &cb, &rep);
        if (more) { *end = NULL; all->len -= more->len; }
        json_free(more);
        if (seconds && rep.gen_tps > 0) rep.gen_tps = (first + rep.gen_tokens) / (seconds + rep.gen_tokens / rep.gen_tps);
        rep.gen_tokens += first;
    }
    free(ask);
    if (!r->cancel) {
        const int kept = prompt_tail(msgs, ctx);
        const char *summary = !rep.err[0] && !blank(rep.content) ? rep.content : prompt_last_summary(msgs);
        char *ledger = prompt_ledger(r->sid, msgs, kept, summary, ctx);
        jw w;
        jw_init(&w);
        jw_obj(&w);
        jw_kstr(&w, "role", "user");
        jw_kstr(&w, "content", ledger);
        jw_kbool(&w, "compact", true);
        jw_kint(&w, "kept", kept);
        if (*summary) jw_kstr(&w, "summary", summary);
        jw_kint(&w, "t", (int64_t)(os_time()));
        stats_json(&w, &rep);
        jw_obj_end(&w);
        turn_save_message(r->sid, w.buf, r);
        jw_free(&w);
        free(ledger);
    }
    turn_emit_compacting(r, false);
    model_reply_free(&rep);
}

// The session's context as the model saw it since the conversation's last compaction: it opens the prompt, so it
// stays the same while the conversation grows (a new diary entry or memory note would make the engine read the
// whole conversation again). It is made again after a compaction, which starts the prompt over anyway.
char *run_context(const session_info *s, const project *p, const char *workdir, const char *files, const jval *msgs) {
    int at = -1, k = 0;
    for (const jval *m = msgs->child; m; m = m->next, k++)
        if (json_bool(json_get(m, "compact"), false)) at = k;
    char head[24];
    const bool preview = runner.local && !tool_needs_ok(s->mode, RISK_READ);
    snprintf(head, sizeof(head), "%d %d\n", at, preview);
    char *path = store_context_file(s->id);
    char *saved = os_read_file(path, NULL), *c;
    if (saved && !strncmp(saved, head, strlen(head))) c = strdup(saved + strlen(head));
    else {
        c = prompt_context(s, p, workdir, files, preview);
        char *all = tool_printf("%s%s", head, c);
        os_write_file(path, all, strlen(all));
        free(all);
    }
    free(saved);
    free(path);
    return c;
}
