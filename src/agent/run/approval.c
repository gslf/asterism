// Pause tool execution for permission or an answer from the user.
#define _GNU_SOURCE
#include "internal.h"

// Return 1 to allow once, 2 to always allow, 0 to deny, or -1 on interruption.
int turn_ask(run *r, int i, const char *name, const jval *args, tool_risk risk) {
    char *summary = tool_summary(name, args), id[16];
    const char *risk_name = risk == RISK_EXEC ? "exec" : risk == RISK_WRITE ? "write" : "read";
    snprintf(id, sizeof(id), "k%llx", (unsigned long long)(os_time() * 1000) & 0xffffffffull);
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "approval");
    jw_kstr(&w, "session", r->sid);
    jw_kstr(&w, "id", id);
    jw_kint(&w, "i", i);
    jw_kstr(&w, "tool", name);
    jw_kstr(&w, "summary", summary);
    jw_kstr(&w, "risk", risk_name);
    jw_kbool(&w, "pending", true);
    jw_obj_end(&w);
    pthread_mutex_lock(&runner.mu);
    snprintf(r->approval, sizeof(r->approval), "%s", id);
    free(r->approval_summary);
    r->approval_summary = summary;
    snprintf(r->approval_tool, sizeof(r->approval_tool), "%s", name);
    r->approval_risk = risk_name;
    r->approval_call = i;
    r->answer = -1;
    turn_set_state(r, i, "waiting");
    turn_emit(r->sid, &w);
    while (r->answer < 0 && !r->cancel && !r->nqueued) {
        struct timespec dl;
        clock_gettime(CLOCK_REALTIME, &dl);
        dl.tv_sec += 1;
        pthread_cond_timedwait(&runner.cv, &runner.mu, &dl);
    }
    const int answer = r->cancel ? -1 : r->answer;
    const bool allowed = answer >= 1;
    r->approval[0] = 0;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "approval");
    jw_kstr(&w, "session", r->sid);
    jw_kstr(&w, "id", id);
    jw_kbool(&w, "pending", false);
    jw_kbool(&w, "allowed", allowed);
    jw_obj_end(&w);
    turn_emit(r->sid, &w);
    pthread_mutex_unlock(&runner.mu);
    return answer;
}

#define MAX_OPTIONS 6

// ask_user: show the question and wait for the answer, which is the call's result. A message the user writes
// instead answers it too: it goes in at the next step.
char *turn_question(run *r, int i, const jval *a) {
    const char *text = json_str(json_get(a, "question"), "");
    if (!*text) return tool_printf("error: the question is empty");
    jw o;
    jw_init(&o);
    jw_arr(&o);
    int n = 0;
    const jval *opts = json_get(a, "options");
    for (const jval *x = opts && opts->type == JARR ? opts->child : NULL; x && n < MAX_OPTIONS; x = x->next)
        if (x->type == JSTR && x->len) { jw_strn(&o, x->str, x->len < 200 ? x->len : 200); n++; }
    jw_arr_end(&o);
    char id[16];
    snprintf(id, sizeof(id), "q%llx", (unsigned long long)(os_time() * 1000) & 0xffffffffull);
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "question");
    jw_kstr(&w, "session", r->sid);
    jw_kstr(&w, "id", id);
    jw_kint(&w, "i", i);
    jw_kstr(&w, "text", text);
    jw_key(&w, "options");
    jw_raw(&w, o.buf);
    jw_kbool(&w, "pending", true);
    jw_obj_end(&w);
    pthread_mutex_lock(&runner.mu);
    snprintf(r->question, sizeof(r->question), "%s", id);
    r->question_text = strdup(text);
    r->question_options = o.buf;
    r->question_call = i;
    r->reply = NULL;
    turn_set_state(r, i, "waiting");
    turn_emit(r->sid, &w);
    while (!r->reply && !r->cancel && !r->nqueued) pthread_cond_wait(&runner.cv, &runner.mu);
    char *reply = r->reply;
    r->reply = NULL;
    r->question[0] = 0;
    free(r->question_text);
    free(r->question_options);
    r->question_text = r->question_options = NULL;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "type", "question");
    jw_kstr(&w, "session", r->sid);
    jw_kstr(&w, "id", id);
    jw_kbool(&w, "pending", false);
    if (reply) jw_kstr(&w, "answer", reply);
    jw_obj_end(&w);
    turn_emit(r->sid, &w);
    pthread_mutex_unlock(&runner.mu);
    char *out = r->cancel ? tool_printf("error: stopped by the user")
              : reply     ? tool_printf("The user answered: %s", reply)
                          : tool_printf("The user answered with a message: it follows.");
    free(reply);
    return out;
}
