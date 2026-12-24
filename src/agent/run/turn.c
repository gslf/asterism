// Drive a turn until a reply, cancellation or error ends the loop.
#define _GNU_SOURCE
#include "internal.h"

// An incoming message interrupts the current reply and joins the next step.
// Stop stalled plans and repeated tool calls before they consume the turn budget.
void *turn_worker(void *arg) {
    run *r = arg;
    session_info s;
    project p;
    char *wd = NULL, *workdir = NULL, *files = NULL, *system = NULL, *context = NULL, *tools = tools_json(runner.local);
    bool stopped = true;   // the turn did not end well: stopped, failed, or cut short
    if (r->deadline) {
        r->timer_started = pthread_create(&r->timer, NULL, turn_timer, r) == 0;
        if (!r->timer_started) { turn_emit_error(r->sid, "cannot start the turn timer"); goto out; }
    }
    if (!store_session_get(r->sid, &s) || !store_project_get(s.project, &p)) { turn_emit_error(r->sid, "the session or its project is gone"); goto out; }
    wd = store_workdir(&s);
    char *fd = store_files_dir(r->sid);
    os_mkdirs(fd);
    workdir = os_abspath(wd, NULL);
    files = os_abspath(fd, NULL);
    free(fd);
    if (!os_is_dir(workdir)) {
        char *e = tool_printf("the work folder %s does not exist", workdir);
        turn_emit_error(r->sid, e);
        free(e);
        goto out;
    }
    system = prompt_system(runner.local ? tools : NULL);
    jval *first = store_messages(r->sid);
    context = run_context(&s, &p, workdir, files, first);
    json_free(first);
    const tool_ctx ctx = {.workdir = workdir, .files_dir = files, .session = r->sid, .project = s.project, .cancel = &r->cancel};
    const model_cb cb = {.on_text = turn_on_text, .on_call = turn_on_call, .on_progress = turn_on_progress, .ud = r, .cancel = &r->interrupt};
    size_t fixed = strlen(system) + strlen(context) + (runner.local ? 0 : strlen(tools));
    settings st;
    int step = 0, notes = 0, best_done = 0;
    for (; step < MAX_STEPS && !r->cancel; step++) {
        if (turn_take_queued(r)) {
            notes = best_done = r->failures = r->reversals = r->edits = r->inspections = r->nseen = 0;
            memset(r->edit, 0, sizeof(r->edit));
            r->check_failed = r->changed_since_failure = r->reminded = false;
            r->passed_checks = r->pending_checks = 0;
            r->unchecked = 0;
        }
        if (!r->remaining) { turn_emit_error(r->sid, "stopped: turn token budget exhausted"); break; }
        settings_get(&st);
        if (!store_session_get(r->sid, &s)) break;
        jval *msgs = store_messages(r->sid);
        if (prompt_full(msgs, fixed, st.context)) {
            turn_compact(r, system, context, tools, msgs, s.effort, st.context);
            json_free(msgs);
            if (r->cancel) break;
            if (!r->remaining) { turn_emit_error(r->sid, "stopped: turn token budget exhausted"); break; }
            msgs = store_messages(r->sid);
            free(context);
            context = run_context(&s, &p, workdir, files, msgs);
            fixed = strlen(system) + strlen(context) + (runner.local ? 0 : strlen(tools));
        }
        int at;
        const jval *plan = plan_latest(msgs, r->from, &at);
        char *note = plan ? plan_note(plan) : NULL;   // what to say if the model stops now
        int done = plan ? (int)plan->len - plan_left(plan, NULL) : 0;
        if (done > best_done) {   // resubmitting the same unfinished plan is not progress
            best_done = done;
            notes = 0;
        }
        char *left = note ? tool_printf("the plan was left unfinished: %d of %d steps not done", plan_left(plan, NULL),
                                        (int)plan->len) : NULL;
        turn_reset_live(r);
        model_reply rep;
        turn_generate(r, system, context, msgs, s.effort, tools, NULL, 8192, false, &cb, &rep);
        json_free(msgs);
        const bool cut = rep.err[0] && r->interrupt && !r->cancel;   // the user wrote: their message goes in now
        bool failed = (rep.err[0] && !cut) || !strcmp(rep.finish, "length");
        const bool calls = rep.tool_calls && !failed && !cut && !r->cancel;
        if (rep.content[0] || rep.reasoning[0] || calls) turn_save_reply(r, &rep, calls, cut);
        if (rep.err[0] && !cut && !r->cancel) turn_emit_error(r->sid, rep.err);
        else if (!strcmp(rep.finish, "length")) turn_emit_error(r->sid, r->remaining ?
            "the reply was cut: it reached the token limit" : "stopped: turn token budget exhausted");
        if (calls) {
            char err[64];
            jval *arr = json_parse(rep.tool_calls, strlen(rep.tool_calls), err, sizeof(err));
            int i = 0;
            for (const jval *c = arr ? arr->child : NULL; c; c = c->next, i++) {
                // every call gets a result, so the conversation stays well formed
                const char *skip = r->stall || r->looped ? "error: skipped after repeated calls"
                                 : r->cancel ? "error: stopped by the user"
                                 : turn_waiting(r) ? "error: not run: the user wrote a new message first" : NULL;
                if (skip) turn_tool_message(r->sid, json_str(json_get(c, "id"), ""), json_str(json_path(c, "function.name"), ""),
                                       skip, false, NULL, NULL);
                else turn_do_call(r, &ctx, c, i);
            }
            json_free(arr);
        }
        model_reply_free(&rep);
        if (r->stall) { turn_emit_error(r->sid, r->stall); free(note); free(left); break; }
        if (r->looped) {
            char e[96];
            snprintf(e, sizeof(e), "stopped: the same call gave the same result %d times", LOOP_STOP);
            turn_emit_error(r->sid, e);
            free(note);
            free(left);
            turn_try_end(r, true);
            break;
        }
        bool go_on = calls || cut || (!failed && !r->cancel && (turn_waiting(r) || turn_told(r)));
        // Never replay arbitrary commands automatically. Ask once for evidence after a failed
        // command and subsequent edits, even when the plan has already been marked done.
        const bool retest = r->pending_checks != 0;
        const bool verify = !note && !r->denied && (retest || r->changed_since_failure) && !r->reminded;
        if (!go_on && verify && !failed && !r->cancel) {
            note = strdup((r->pending_checks & CHECK_UI) ?
                          "[Note from the harness: verify the current UI with test_ui, using real controls and "
                          "checks, or state the blocker. Respect permissions and user limits.]" : retest ?
                          "[Note from the harness: the terminal test failed or is out of date. Rerun test_terminal "
                          "after fixing any failure, or state the blocker. Respect permissions and user limits.]" :
                          "[Note from the harness: files changed after a command failed. If it was a relevant check, "
                          "verify the fix now or state what is still unverified. Respect permissions and user limits.]");
            r->reminded = true;
            notes = 0;
        }
        if (!go_on && note && !failed && !r->cancel) {
            if (notes < MAX_NOTES) {
                pthread_mutex_lock(&runner.mu);
                turn_note_locked(r, verify ? ((r->pending_checks & CHECK_UI) ? "Checking the interface" : "Checking changes after a failed command") : NULL, note);
                pthread_mutex_unlock(&runner.mu);
                notes++;
                go_on = true;
            } else { turn_emit_error(r->sid, left); failed = true; }
        }
        free(note);
        free(left);
        if (!go_on && turn_try_end(r, failed || r->cancel)) {
            stopped = failed || r->cancel;
            break;
        }
    }
    if (step == MAX_STEPS) {
        char e[64];
        snprintf(e, sizeof(e), "stopped after %d model calls in one turn", MAX_STEPS);
        turn_emit_error(r->sid, e);
    }
    if (strcmp(p.id, CHAT_PROJECT)) {   // the project's diary: what this turn did
        jval *msgs = store_messages(r->sid);
        diary_turn(p.id, s.title, msgs, r->from);
        json_free(msgs);
    }
out:
    free(wd);
    free(workdir);
    free(files);
    free(system);
    free(context);
    free(tools);
    char sid[sizeof(r->sid)];
    memcpy(sid, r->sid, sizeof(sid));
    const int from = r->from;
    turn_finish(r);
    pthread_mutex_lock(&runner.mu);
    const bool down = runner.down;
    pthread_mutex_unlock(&runner.mu);
    if (!down) goal_turn_ended(sid, from, stopped);   // a long goal goes on with its next step
    return NULL;
}
