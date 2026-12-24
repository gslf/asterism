// Validate, execute and record tool calls, detecting repeated results.
#define _GNU_SOURCE
#include "internal.h"

// plan: the plan a plan call saved, or NULL
void turn_tool_message(const char *sid, const char *call_id, const char *name, const char *result, bool ok,
                         const char *plan, const char *picture) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "tool");
    jw_kstr(&w, "tool_call_id", call_id);
    jw_kstr(&w, "name", name);
    jw_kstr(&w, "content", result);
    jw_kbool(&w, "ok", ok);
    if (plan) { jw_key(&w, "plan"); jw_raw(&w, plan); }
    if (picture) { jw_key(&w, "pictures"); jw_arr(&w); jw_str(&w, picture); jw_arr_end(&w); }
    jw_kint(&w, "t", (int64_t)(os_time()));
    jw_obj_end(&w);
    turn_save_message(sid, w.buf, NULL);
    jw_free(&w);
}

static uint64_t fnv(uint64_t h, const char *s) {
    for (; *s; s++) h = (h ^ (unsigned char)*s) * 1099511628211ULL;
    return (h ^ 0xff) * 1099511628211ULL;
}

// How many times this call has given this result in the turn, this one included.
static int repeats(run *r, const char *name, const char *args, const char *result) {
    const uint64_t h = fnv(fnv(fnv(14695981039346656037ULL, name), args), result);
    for (int i = 0; i < r->nseen; i++)
        if (r->seen[i] == h) return ++r->seen_n[i];
    if (r->nseen == MAX_SEEN) return 1;
    r->seen[r->nseen] = h;
    r->seen_n[r->nseen++] = 1;
    return 1;
}

// Catch changing arguments that an exact repeat counter misses. A single undo is normal;
// repeated oscillation on the same edits, even with reads in between, is not.
static const char *observe(run *r, const tool_ctx *ctx, const char *name, const jval *a, bool ok, bool inspected) {
    const bool ui = !strcmp(name, "test_ui");
    const char *kind = arg_str(a, "kind", "web");
    unsigned check = !strcmp(name, "test_terminal") ? CHECK_CONSOLE : !ui || inspected ? 0 :
                     !strcmp(kind, "web") ? CHECK_WEB : !strcmp(kind, "gui") ? CHECK_GUI :
                     !strcmp(kind, "tui") ? CHECK_TUI : 0;
    const bool command = check || (!strcmp(name, "run_command") && !arg_bool(a, "background", false));
    const bool after_write = r->unchecked > 0;
    const bool inspection = command && !check && judge_reads_only(ctx, arg_str(a, "command", ""));
    const bool write = !strcmp(name, "edit_file") || !strcmp(name, "write_file");
    if (command) {
        r->commands++;
        if (!inspection) r->unchecked = 0;
        if (check) {
            if (ok) { r->passed_checks |= check; r->pending_checks &= ~check; }
            else r->pending_checks |= check;
        }
        if (!ok) { r->check_failed = true; r->command_errors++; }
        else if (!inspection) r->check_failed = r->changed_since_failure = false;
        r->edits = 0;
    }
    if (!ok) {
        if (++r->failures >= 6) r->stall = "stopped after six consecutive failed calls";
        if (r->failures == 3) return "Several calls failed. Check the actual error, change approach or report the blocker.";
        if (ui) return "Use the failing step and last screen. Fix the issue or incorrect assertion, then rerun test_ui.";
        if (command && (r->pending_checks & CHECK_WEB)) return "Use test_ui on the HTML file directly, without a browser script.";
        if (command) return "If this was a check, address its failure and rerun it before unrelated changes.";
        return NULL;
    }
    r->failures = 0;
    if (inspected) return "Inspection only. Test the requested behavior with inputs and assertions next.";
    if (check && r->pending_checks) return "Other checks remain failed or stale. Verify them before concluding.";
    if (ui) return "Only the listed checks passed. If they cover the request, conclude now.";
    if (check) return "The terminal assertions passed. If they cover the request, mark finished plan steps now "
                         "and give the user the run commands and results. Do not add optional features.";
    if (command && !inspection) {
        if (r->pending_checks & CHECK_UI)
            return "Verify the current build with test_ui and actual controls.";
        if (r->pending_checks & CHECK_CONSOLE)
            return "Rerun test_terminal on the current build to verify the change.";
        if (!after_write || !os_exists("/usr/bin/python3")) return NULL;
        return "Build or command succeeded. Check behavior with test_ui for web/GUI/TUI or test_terminal for "
               "console peers when available, then conclude.";
    }
    if (!write && strcmp(name, "read_file")) return NULL;
    char *path = tool_path(ctx, arg_str(a, "path", ""));
    uint64_t file = fnv(14695981039346656037ULL, path);
    free(path);
    if (!write) {
        if (file != r->last_read) r->inspections = 0;
        r->last_read = file;
        if (++r->inspections == 4) return "You have inspected this file several times. Use a focused check or act on what you found.";
        return NULL;
    }
    r->inspections = 0;
    r->writes++;
    r->pending_checks |= r->passed_checks;
    r->passed_checks = 0;
    r->unchecked++;
    bool recheck = r->check_failed && !r->changed_since_failure;
    if (recheck) r->changed_since_failure = true;
    if (file != r->last_path) r->edits = 0;
    r->last_path = file;
    r->edits++;
    if (!strcmp(name, "edit_file")) {
        const char *old = arg_str(a, "old_text", ""), *new_text = arg_str(a, "new_text", "");
        const uint64_t undo = fnv(fnv(file, new_text), old);
        bool reversed = false;
        for (int j = 0; j < 16; j++) if (r->edit[j] == undo) reversed = true;
        r->edit[r->next_edit++ % 16] = fnv(fnv(file, old), new_text);
        if (reversed) {
            if (++r->reversals >= 3) r->stall = "stopped: repeated edits reversed earlier changes";
            return "This undoes an earlier edit. Run a focused verification now. Avoid another speculative change.";
        }
    }
    const char *ext = strrchr(arg_str(a, "path", ""), '.');
    if (ext && (!strcasecmp(ext, ".html") || !strcasecmp(ext, ".htm")) && test_ui_available("web"))
        r->pending_checks |= CHECK_WEB;
    if (r->pending_checks & CHECK_UI)
        return "Run test_ui directly when ready. Use real inputs and check the resulting state. No scratch scripts.";
    if (r->commands && r->unchecked == 1 && os_exists("/usr/bin/python3"))
        return "Rebuild compiled programs before retesting. Use test_ui for web/GUI/TUI or test_terminal for "
               "console peers if available. Rerun failed checks.";
    if (r->edits == 5 || r->unchecked == 4 || recheck) {
        return "Verify the requested behavior now. Rerun any failing check before further refinements.";
    }
    return NULL;
}

// the paths a file tool is about to change, as they are, so the turn can be undone
static void save_for_undo(run *r, const tool_ctx *ctx, const char *name, const jval *a) {
    if (strcmp(name, "write_file") && strcmp(name, "edit_file") && strcmp(name, "move_path") && strcmp(name, "delete_path"))
        return;
    const char *const keys[] = {"path", "from", "to"};
    for (int k = 0; k < 3; k++) {
        const char *p = json_str(json_get(a, keys[k]), NULL);
        if (!p || !*p) continue;
        char *abs = tool_path(ctx, p);
        if (!tool_secret(abs)) undo_save(r->sid, r->from, abs);
        free(abs);
    }
}

void turn_do_call(run *r, const tool_ctx *ctx, const jval *call, int i) {
    const char *id = json_str(json_get(call, "id"), ""), *name = json_str(json_path(call, "function.name"), "");
    const char *args = json_str(json_path(call, "function.arguments"), "{}");
    char err[96];
    jval *a = json_parse(args, strlen(args), err, sizeof(err));
    const tool *t = tool_find(name);
    char *result = NULL, *plan = NULL, *picture = NULL;
    bool ok = false, inspected = false;
    if (!t) result = tool_printf("error: there is no tool called %s", name);
    else if (!a || a->type != JOBJ) result = tool_printf("error: the arguments are not a JSON object (%s)", err);
    else if (!strcmp(name, "ask_user")) {
        result = turn_question(r, i, a);
        ok = !r->cancel;
    } else {
        session_info s;
        if (!store_session_get(r->sid, &s)) snprintf(s.mode, sizeof(s.mode), "manual");   // the mode may change mid-turn
        const tool_risk risk = tool_risk_of(t, ctx, a);
        // after a denial, nothing that writes runs unasked in this turn: the model must not reach the same end another way
        const bool needs = (tool_needs_ok(s.mode, risk) || (r->denied && risk >= RISK_WRITE && strcmp(s.mode, "full"))) &&
                           !allow_has(s.project, name, a, risk);
        // File tools see the host, while sandboxed commands see a private /tmp.
        // Warn once before prompting for an external write. A deliberate retry
        // still needs the ordinary approval and never gains access implicitly.
        const bool tmp = needs && risk == RISK_EXEC && !r->denied && !r->tmp_warned && !strcmp(s.mode, "auto") &&
                         !strcmp(name, "write_file") && !strncmp(arg_str(a, "path", ""), "/tmp/", 5) && sandbox_ready();
        const int answer = needs && !tmp ? turn_ask(r, i, name, a, risk) : 1;
        if (answer == 2 && allow_add(s.project, name, a, risk)) ev_changed("projects");
        if (!answer) r->denied = true;
        if (r->cancel) result = tool_printf("error: stopped by the user");
        else if (tmp) {
            r->tmp_warned = true;
            result = tool_printf("Not written: the host /tmp is invisible to sandboxed commands. "
                                 "Use test_ui for web/GUI/TUI or test_terminal for console checks, or keep scratch files in the work folder. "
                                 "If a host file is actually required, repeat the call to request permission.");
        } else if (answer < 0) result = tool_printf("error: not run: the user wrote a message instead of answering");
        else if (!answer) result = tool_printf("error: the user did not allow this call");
        else {
            turn_call_state(r, i, "running");
            save_for_undo(r, ctx, name, a);
            tool_ctx c = *ctx;
            c.picture = &picture;
            c.inspection = &inspected;
            result = tool_run(name, args, &c, &ok);
            if (ok && !strcmp(name, "plan")) plan = plan_json(a, err, sizeof(err));
        }
    }
    if (result) {
        const char *hint = observe(r, ctx, name, a, ok, inspected);
        if (plan) {
            jval *steps = json_parse(plan, strlen(plan), NULL, 0);
            r->pending_steps = plan_left(steps, NULL);
            r->since_plan = 0;
            if (!r->pending_steps && r->passed_checks && !r->pending_checks && !r->check_failed)
                hint = "Plan complete and interactive check passed. Give your final answer now.";
            json_free(steps);
        } else if (r->pending_steps && ++r->since_plan >= 5 && !hint) {
            r->since_plan = 0;
            hint = "Reconcile the plan with the files and results now. Mark completed work, then test the core behavior.";
        }
        const int n = repeats(r, name, args, result);
        if (n == LOOP_WARN) {
            char *more = tool_printf("%s\n[Note from the harness: this call gave this same result %d times in this turn. "
                                     "Do not repeat it: try another way, or stop and tell the user what blocks you.]",
                                     result, n);
            free(result);
            result = more;
        } else if (n >= LOOP_STOP) r->looped = true;
        else if (hint) {
            char *more = tool_printf("%s\n[Note from the harness: %s]", result, hint);
            free(result);
            result = more;
        }
    }
    // Put budget pressure at the growing end of the prompt. Updating the system text
    // on every step would evict the entire cached prefix.
    double seconds = r->deadline ? r->deadline - os_time() : 0;
    double fraction = (double)r->remaining / r->token_limit;
    if (r->deadline && seconds / (r->deadline - r->started) < fraction)
        fraction = seconds / (r->deadline - r->started);
    int level = fraction <= 0.2 ? 2 : fraction <= 0.5 ? 1 : 0;
    if (result && level > r->warning_level && r->remaining && (!r->deadline || seconds > 0)) {
        char time_left[64] = "";
        if (r->deadline) snprintf(time_left, sizeof(time_left), " and %.0f seconds", seconds);
        char *more = tool_printf("%s\n[Note from the harness: at most %d more generated tokens%s. "
                                 "%s]", result, r->remaining, time_left, level == 1 ?
                                 "Finish the core deliverable and verify it before any extras." :
                                 "Conclude with the verified result and any remaining blockers. Avoid new scope.");
        free(result);
        result = more;
        r->warning_level = level;
    }
    json_free(a);
    turn_call_state(r, i, "done");
    turn_tool_message(r->sid, id, name, result ? result : "", ok, plan, picture);
    free(result);
    free(plan);
    free(picture);
}
