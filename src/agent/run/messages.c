// Start a turn or queue input while another reply is streaming.
#define _GNU_SOURCE
#include "internal.h"

// A message of the user as saved: the text, where its attached files are (for the model) and the time.
// steer: written while a turn was running.
char *turn_user_message(const char *sid, const char *text, const char *const *files, int nfiles, bool steer) {
    buf content = {0};
    turn_put(&content, text, strlen(text));
    if (nfiles) {   // point the model at the attachments; it reads them with its tools
        char *dir = store_files_dir(sid);
        char *head = tool_printf("%s[Attached, in %s:", *text ? "\n\n" : "", dir);
        turn_put(&content, head, strlen(head));
        free(head);
        for (int i = 0; i < nfiles; i++) {
            char path[4200], line[512];
            snprintf(path, sizeof(path), "%s/%s", dir, files[i]);
            long long sz = os_size(path);
            snprintf(line, sizeof(line), "%s %s (%lld bytes)", i ? "," : "", files[i], sz < 0 ? 0 : sz);
            turn_put(&content, line, strlen(line));
        }
        turn_put(&content, "]", 1);
        free(dir);
    }
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "user");
    jw_kstr(&w, "content", content.p);
    jw_kint(&w, "t", (int64_t)(os_time()));
    if (nfiles) {
        jw_key(&w, "files");
        jw_arr(&w);
        for (int i = 0; i < nfiles; i++) jw_str(&w, files[i]);
        jw_arr_end(&w);
        char *dir = store_files_dir(sid);
        bool any = false;
        for (int i = 0; i < nfiles; i++) {   // the attached pictures, for the model to see
            char *path = tool_printf("%s/%s", dir, files[i]);
            if (tool_picture_kind(path)) {
                if (!any) { jw_key(&w, "pictures"); jw_arr(&w); }
                any = true;
                jw_str(&w, path);
            }
            free(path);
        }
        if (any) jw_arr_end(&w);
        free(dir);
    }
    if (steer) jw_kbool(&w, "steer", true);
    jw_obj_end(&w);
    free(content.p);
    return w.buf;
}

// "/skill NAME": the user asks to keep what was done in this session as a skill
static const char *expand(const char *text, char *out, size_t n) {
    if (strncmp(text, "/skill", 6) || (text[6] && text[6] != ' ')) return text;
    const char *name = text + 6;
    while (*name == ' ') name++;
    snprintf(out, n,
             "Make a skill from what was done in this session, so it can be done again: call the skill tool with action "
             "create, the name %s, a one-line description of when to use it, and the steps as instructions, with the "
             "commands and files that worked and the mistakes to avoid.",
             *name ? name : "of your choice (short, lowercase words joined by -)");
    return out;
}

// A turn for the session, starting with msg, which is saved now (runner.mu held).
run *turn_new_run(const char *sid, const char *msg) {
    runner.activity = os_time();
    run *r = calloc(1, sizeof(run));
    snprintf(r->sid, sizeof(r->sid), "%s", sid);
    r->started = os_time();
    r->remaining = r->token_limit = turn_limit_env("ASTERISM_TURN_TOKENS", 32768);
    int seconds = turn_limit_env("ASTERISM_TURN_SECONDS", 0);
    if (seconds) r->deadline = r->started + seconds;
    r->next = runner.runs;
    runner.runs = r;
    r->from = turn_save_locked(sid, msg, NULL);
    return r;
}

bool turn_launch(run *r, char *err, size_t errlen) {
    runner.cancel_draft = 1;
    night_interrupt();
    turn_emit_busy(r->sid, true);
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 4 << 20);
    const bool ok = pthread_create(&t, &at, turn_worker, r) == 0;
    pthread_attr_destroy(&at);
    if (!ok) {
        turn_finish(r);
        snprintf(err, errlen, "cannot start a thread");
    }
    return ok;
}

// The session was given something to do: it goes first in the list, and a new one is named by the first words.
void turn_touch_session(session_info *s, const char *text) {
    if (!strcmp(s->title, "New session") && *text) {
        size_t n = strcspn(text, "\n");
        if (n > 60) n = 60;
        while (n < strlen(text) && n > 0 && ((unsigned char)text[n] & 0xC0) == 0x80) n--;   // a whole character
        snprintf(s->title, sizeof(s->title), "%.*s%s", (int)n, text, strlen(text) > n ? "…" : "");
    }
    store_session_put(s);
    ev_changed("sessions");
}

bool run_send(const char *sid, const char *text, const char *const *files, int nfiles, bool *queued, char *err,
              size_t errlen) {
    char expanded[600];
    if (text) text = expand(text, expanded, sizeof(expanded));
    session_info s;
    if (queued) *queued = false;
    if (text && !nfiles && !strncmp(text, "/goal", 5) && (!text[5] || text[5] == ' ' || text[5] == '\n')) {
        if (!store_session_get(sid, &s)) { snprintf(err, errlen, "there is no session %s", sid ? sid : ""); return false; }
        const char *g = text + 5 + strspn(text + 5, " \n");
        if (!goal_command(sid, g, err, errlen)) return false;
        if (strcmp(g, "pause") && strcmp(g, "resume") && strcmp(g, "drop")) turn_touch_session(&s, g);
        return true;
    }
    if (!text || (!*text && !nfiles)) { snprintf(err, errlen, "the message is empty"); return false; }
    pthread_mutex_lock(&runner.mu);
    if (!store_session_get(sid, &s)) {
        pthread_mutex_unlock(&runner.mu);
        snprintf(err, errlen, "the session was deleted");
        return false;
    }
    if (runner.down || runner.switching || !*runner.url) {
        pthread_mutex_unlock(&runner.mu);
        snprintf(err, errlen, "the inference engine is unavailable");
        return false;
    }
    run *r = turn_find(sid);
    if (r) {   // the turn is running: the message waits for its next step
        const char *no = r->cancel ? "the session is stopping: send it again in a moment"
                       : r->nqueued == MAX_QUEUED ? "too many messages are waiting: let the model read them" : NULL;
        if (no) {
            pthread_mutex_unlock(&runner.mu);
            snprintf(err, errlen, "%s", no);
            return false;
        }
        r->queued[r->nqueued++] = turn_user_message(sid, text, files, nfiles, true);
        r->interrupt = 1;
        runner.activity = os_time();
        turn_emit_queued(r);
        pthread_cond_broadcast(&runner.cv);   // an approval waiting for the user ends
        pthread_mutex_unlock(&runner.mu);
        if (queued) *queued = true;
        return true;
    }
    char *msg = turn_user_message(sid, text, files, nfiles, false);
    r = turn_new_run(sid, msg);
    pthread_mutex_unlock(&runner.mu);
    free(msg);
    turn_touch_session(&s, text);
    return turn_launch(r, err, errlen);
}

// A message from the harness about something that happened (a background command ended): role user, "event": true,
// its "title" for the screen.
static char *event_message(const char *title, const char *text, bool steer) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "role", "user");
    jw_kstr(&w, "content", text);
    jw_kbool(&w, "event", true);
    jw_kstr(&w, "title", title);
    jw_kint(&w, "t", (int64_t)(os_time()));
    if (steer) jw_kbool(&w, "steer", true);
    jw_obj_end(&w);
    return w.buf;
}

bool run_start(const char *sid, char *(*make)(const char *sid, int at, void *ud), void *ud, char *err, size_t errlen) {
    pthread_mutex_lock(&runner.mu);
    session_info session;
    if (runner.down || runner.switching || !*runner.url || turn_find(sid) || !store_session_get(sid, &session)) {
        pthread_mutex_unlock(&runner.mu);
        snprintf(err, errlen, "%s", runner.down ? "the server is stopping" : "the session is busy");
        return false;
    }
    jval *msgs = store_messages(sid);
    char *msg = make(sid, (int)msgs->len, ud);
    json_free(msgs);
    run *r = turn_new_run(sid, msg);
    pthread_mutex_unlock(&runner.mu);
    free(msg);
    return turn_launch(r, err, errlen);
}

bool run_tell(const char *sid, const char *title, const char *text) {
    session_info s;
    pthread_mutex_lock(&runner.mu);
    if (runner.down || runner.switching || !*runner.url || !store_session_get(sid, &s)) {
        pthread_mutex_unlock(&runner.mu);
        return false;
    }
    run *r = turn_find(sid);
    if (r) {   // at the turn's next step; it does not cut the model's reply, nor answer what waits for the user
        const bool room = r->nevents < MAX_QUEUED;
        if (room) r->events[r->nevents++] = event_message(title, text, true);
        pthread_mutex_unlock(&runner.mu);
        return room;
    }
    char *msg = event_message(title, text, false);
    r = turn_new_run(sid, msg);
    pthread_mutex_unlock(&runner.mu);
    free(msg);
    char err[64];
    return turn_launch(r, err, sizeof(err));
}
