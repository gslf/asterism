// The plan of a task. The model makes it with the plan tool and keeps it current; each call gives the whole list.
// The page shows it, and the turn does not end while a step is left (run.c). A saved plan is the "plan" member of
// the tool message that answers the call (run.c adds it), so readers need not check the call again.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tools.h"

#define PLAN_MAX 20
#define STEP_MAX 300

static const char *const STATUS[] = {"pending", "in_progress", "completed"};

char *plan_json(const jval *args, char *err, size_t errlen) {
    const jval *steps = json_get(args, "steps");
    jval *parsed = NULL;
    if (steps && steps->type == JSTR) {   // models sometimes send the list as a string
        char e[64];
        steps = parsed = json_parse(steps->str, strlen(steps->str), e, sizeof(e));
    }
    char *out = NULL;
    err[0] = 0;
    if (!steps || steps->type != JARR || !steps->len) snprintf(err, errlen, "steps must be a list of {step, status}");
    else if (steps->len > PLAN_MAX) snprintf(err, errlen, "a plan has at most %d steps", PLAN_MAX);
    else {
        jw w;
        jw_init(&w);
        jw_arr(&w);
        int i = 1, active = 0;
        for (const jval *s = steps->child; s && !err[0]; s = s->next, i++) {
            const char *text = s->type == JSTR ? s->str : json_str(json_get(s, "step"), "");
            const char *st = json_str(json_get(s, "status"), "pending");
            int k = 0;
            while (k < 3 && strcmp(st, STATUS[k])) k++;
            if (!*text) snprintf(err, errlen, "step %d has no text", i);
            else if (strlen(text) > STEP_MAX) snprintf(err, errlen, "step %d is too long: a step is a few words", i);
            else if (k == 3) snprintf(err, errlen, "step %d: the status is pending, in_progress or completed", i);
            else {
                // Keep completed work even when the model tries to start two steps at once.
                if (k == 1 && ++active > 1) k = 0;
                jw_obj(&w);
                jw_kstr(&w, "step", text);
                jw_kstr(&w, "status", STATUS[k]);
                jw_obj_end(&w);
            }
        }
        jw_arr_end(&w);
        if (err[0]) jw_free(&w);
        else out = w.buf;
    }
    json_free(parsed);
    return out;
}

static bool completed(const jval *s) { return !strcmp(json_str(json_get(s, "status"), ""), "completed"); }

int plan_left(const jval *plan, const char **next) {
    int left = 0;
    const jval *first = NULL;
    for (const jval *s = plan ? plan->child : NULL; s; s = s->next) {
        if (completed(s)) continue;
        left++;
        if (!first || (!strcmp(json_str(json_get(s, "status"), ""), "in_progress") &&
                       strcmp(json_str(json_get(first, "status"), ""), "in_progress")))
            first = s;
    }
    if (next) *next = first ? json_str(json_get(first, "step"), "") : NULL;
    return left;
}

char *tool_plan(const tool_ctx *c, const jval *a, bool *ok) {
    char err[96];
    char *text = plan_json(a, err, sizeof(err));
    if (!text) return tool_printf("error: %s", err);
    jval *plan = json_parse(text, strlen(text), err, sizeof(err));
    const char *next;
    const int left = plan_left(plan, &next), n = (int)plan->len;
    char *out = left ? tool_printf("Plan saved: %d of %d steps done. Now: %s", n - left, n, next)
                     : tool_printf("Plan saved: all %d steps are done.", n);
    json_free(plan);
    free(text);
    *ok = true;
    return out;
}

const jval *plan_latest(const jval *msgs, int from, int *at) {
    const jval *plan = NULL;
    int k = 0;
    *at = -1;
    for (const jval *m = msgs ? msgs->child : NULL; m; m = m->next, k++) {
        const jval *p = json_get(m, "plan");
        if (k >= from && p && p->type == JARR && !strcmp(json_str(json_get(m, "role"), ""), "tool")) { plan = p; *at = k; }
    }
    return plan;
}

char *plan_note(const jval *plan) {
    if (!plan_left(plan, NULL)) return NULL;
    char *steps = strdup("");
    int i = 1;
    for (const jval *s = plan->child; s; s = s->next, i++) {
        if (completed(s)) continue;
        char *more = tool_printf("%s%s%d. %s", steps, *steps ? "; " : "", i, json_str(json_get(s, "step"), ""));
        free(steps);
        steps = more;
    }
    char *note = tool_printf("[Note from the harness: the plan is not finished. Steps left: %s. Do them now, and mark "
                             "each one completed with the plan tool when it is done. Reconcile stale steps with actual results: "
                             "do not redo finished work. If the user asked for something "
                             "else, change the plan to match.]", steps);
    free(steps);
    return note;
}

char *plan_summary(const jval *args) {
    char err[96];
    char *text = plan_json(args, err, sizeof(err));
    if (!text) return strdup("plan");
    jval *plan = json_parse(text, strlen(text), err, sizeof(err));
    const char *next;
    const int left = plan_left(plan, &next), n = (int)plan->len;
    char *out = left ? tool_printf("plan: %d/%d · %.200s", n - left, n, next) : tool_printf("plan: %d/%d done", n, n);
    json_free(plan);
    free(text);
    return out;
}
