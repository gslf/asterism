// Keep user instructions and observed tool results alongside the generated summary.
#define _GNU_SOURCE
#include "internal.h"

static size_t char_start(const char *s, size_t k) {
    while (k > 0 && ((unsigned char)s[k] & 0xC0) == 0x80) k--;
    return k;
}

// a user message, cut in the middle when it is long
static void user_text(text *t, const char *s) {
    const size_t n = strlen(s);
    if (n <= USER_TEXT_MAX) { ctx_add(t, s, n); return; }
    ctx_add(t, s, char_start(s, USER_TEXT_MAX * 3 / 4));
    ctx_adds(t, " […] ");
    const size_t tail = char_start(s, n - USER_TEXT_MAX / 4);
    ctx_add(t, s + tail, n - tail);
}

static bool said_by_user(const jval *m) {
    return !strcmp(ctx_role_of(m), "user") && !ctx_is_compact(m) && !json_bool(json_get(m, "note"), false);
}

static void ledger_users(text *t, const jval *msgs, int kept, int context) {
    int n = 0, k = 0;
    for (const jval *m = msgs->child; m && k < kept; m = m->next, k++) n += said_by_user(m);
    if (!n) return;
    // the first message, then the newest ones that fit
    const size_t budget = (size_t)context / 5;
    size_t size = 0;
    int from = n;   // the newest messages from this one on are listed
    const jval **arr = malloc(sizeof(*arr) * (size_t)n);
    int i = 0;
    k = 0;
    for (const jval *m = msgs->child; m && k < kept; m = m->next, k++)
        if (said_by_user(m)) arr[i++] = m;
    size = strlen(json_str(json_get(arr[0], "content"), ""));
    if (size > USER_TEXT_MAX) size = USER_TEXT_MAX;
    for (i = n - 1; i >= 1; i--) {
        size_t s = strlen(json_str(json_get(arr[i], "content"), ""));
        if (s > USER_TEXT_MAX) s = USER_TEXT_MAX;
        if (size + s > budget) break;
        size += s;
        from = i;
    }
    ctx_adds(t, "The user's messages, in order:\n");
    for (i = 0; i < n; i++) {
        if (i > 0 && i < from) {
            if (i == 1) ctx_addf(t, "(%d messages left out)\n", from - 1);
            continue;
        }
        ctx_addf(t, "%d. ", i + 1);
        user_text(t, json_str(json_get(arr[i], "content"), ""));
        ctx_adds(t, "\n");
    }
    ctx_adds(t, "\n");
    free(arr);
}

static bool changes_files(const char *name) {
    return !strcmp(name, "write_file") || !strcmp(name, "edit_file") || !strcmp(name, "move_path") ||
           !strcmp(name, "delete_path");
}

// the call with this id, in the replies before the result
static const jval *call_of(const jval *msgs, const jval *result) {
    const char *id = json_str(json_get(result, "tool_call_id"), "");
    const jval *found = NULL;
    for (const jval *m = msgs->child; m && m != result; m = m->next) {
        const jval *tc = json_get(m, "tool_calls");
        for (const jval *c = tc ? tc->child : NULL; c; c = c->next)
            if (!strcmp(json_str(json_get(c, "id"), ""), id)) found = c;
    }
    return found;
}

static void ledger_work(text *t, const jval *msgs) {
    char *paths[FILES_MAX];
    const char *verbs[FILES_MAX];
    int npaths = 0, more = 0, commands = 0, failed = 0;
    char *last_cmds[3] = {0};
    for (const jval *m = msgs->child; m; m = m->next) {
        if (strcmp(ctx_role_of(m), "tool")) continue;
        const char *name = json_str(json_get(m, "name"), "");
        const bool ok = json_bool(json_get(m, "ok"), false);
        const bool terminal = !strcmp(name, "test_terminal") || !strcmp(name, "test_ui");
        const bool cmd = terminal || !strcmp(name, "run_command");
        if (!cmd && !(ok && changes_files(name))) continue;
        const jval *c = call_of(msgs, m);
        const char *raw = json_str(json_path(c, "function.arguments"), "{}");
        jval *a = json_parse(raw, strlen(raw), NULL, 0);
        if (cmd) {
            commands++;
            failed += !ok;
            const char *line = terminal ? raw : json_str(json_get(a, "command"), "");
            size_t ln = strcspn(line, "\n");
            if (ln > 100) ln = char_start(line, 100);
            free(last_cmds[0]);
            memmove(last_cmds, last_cmds + 1, sizeof(char *) * 2);
            last_cmds[2] = tool_printf("%s`%.*s%s` (%s)", terminal ? (!strcmp(name, "test_ui") ? "test_ui " : "test_terminal ") : "", (int)ln, line, line[ln] ? "…" : "",
                                       ok ? "ok" : "failed");
        } else {
            const char *verb = !strcmp(name, "write_file") ? "written" : !strcmp(name, "edit_file") ? "edited"
                             : !strcmp(name, "delete_path") ? "deleted" : "moved";
            char *path = !strcmp(name, "move_path") ? tool_printf("%s → %s", json_str(json_get(a, "from"), ""),
                                                                  json_str(json_get(a, "to"), ""))
                                                    : strdup(json_str(json_get(a, "path"), ""));
            int i = 0;
            while (i < npaths && strcmp(paths[i], path)) i++;
            if (i < npaths) { verbs[i] = verb; free(path); }
            else if (npaths < FILES_MAX) { paths[npaths] = path; verbs[npaths++] = verb; }
            else { more++; free(path); }
        }
        json_free(a);
    }
    if (npaths) {
        ctx_adds(t, "Files changed: ");
        for (int i = 0; i < npaths; i++) ctx_addf(t, "%s%s (%s)", i ? ", " : "", paths[i], verbs[i]);
        if (more) ctx_addf(t, " and %d more", more);
        ctx_adds(t, ".\n");
    }
    if (commands) {
        ctx_addf(t, "Commands run: %d, %d failed. The latest:", commands, failed);
        for (int i = 0; i < 3; i++)
            if (last_cmds[i]) ctx_addf(t, " %s", last_cmds[i]);
        ctx_adds(t, ".\n");
    }
    for (int i = 0; i < npaths; i++) free(paths[i]);
    for (int i = 0; i < 3; i++) free(last_cmds[i]);
    int at;
    const jval *plan = plan_latest(msgs, 0, &at);
    if (plan && plan_left(plan, NULL)) {
        ctx_adds(t, "Plan:");
        int i = 1;
        for (const jval *s = plan->child; s; s = s->next, i++)
            ctx_addf(t, " %d. [%s] %s;", i, json_str(json_get(s, "status"), ""), json_str(json_get(s, "step"), ""));
        t->p[t->n - 1] = '.';
        ctx_adds(t, "\n");
    }
}

char *prompt_ledger(const char *session, const jval *msgs, int kept, const char *summary, int context) {
    text t = {0};
    ctx_adds(&t, "[Summary of this session up to here, written when the context filled up. It replaces the messages "
             "before it.]\n\n");
    const jval *goal = NULL;   // the step of a long goal this turn works on (goal.c)
    for (const jval *m = msgs->child; m; m = m->next)
        if (json_bool(json_get(m, "goal"), false)) goal = m;
    if (goal) {
        ctx_adds(&t, json_str(json_get(goal, "content"), ""));
        ctx_adds(&t, "\n\n");
    }
    ledger_users(&t, msgs, kept, context);
    ledger_work(&t, msgs);
    char *notes = session ? memory_notes(session) : NULL;
    if (notes) {   // the notes the model kept with the memory tool
        ctx_adds(&t, "Your notes:\n");
        ctx_adds(&t, notes);
        ctx_adds(&t, "\n");
        free(notes);
    }
    if (summary && *summary) {
        if (t.n < 2 || t.p[t.n - 2] != '\n') ctx_adds(&t, "\n");
        ctx_adds(&t, summary);
    }
    while (t.n && (t.p[t.n - 1] == '\n' || t.p[t.n - 1] == ' ')) t.p[--t.n] = 0;
    return t.p;
}
