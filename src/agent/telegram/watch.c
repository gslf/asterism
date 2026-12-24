// Mirror live turn events into a single Telegram status message.
#define _GNU_SOURCE
#include "internal.h"

typedef struct { char id[32], sid[32], summary[320]; long long msg; } ask_msg;

typedef struct {
    ask_msg asks[MAX_ASKS];
    long long status;          // the status message of the mirrored turn
    double started, edited;
    char lines[5][200];        // the last tool calls, for the status message
    int nlines;
    char shown[1600];          // what the status message says now
    int reading;               // percent of the prompt the engine has read, -1 when it is not reading
} mirror;

static void status_text(mirror *m, char *out, size_t n, bool done) {
    int s = (int)(os_time() - m->started);
    char doing[48] = "⏳ Working";
    if (done) snprintf(doing, sizeof(doing), "✓ Done");
    else if (m->reading >= 0) snprintf(doing, sizeof(doing), "⏳ Reading the prompt %d%%", m->reading);
    int k = snprintf(out, n, "%s · %dm %02ds", doing, s / 60, s % 60);
    for (int i = 0; i < m->nlines && k < (int)n; i++) k += snprintf(out + k, n - (size_t)k, "\n⚙ %s", m->lines[i]);
}

static void status_update(mirror *m, bool done) {
    char text[1600];
    status_text(m, text, sizeof(text), done);
    if (!m->status || !strcmp(text, m->shown)) return;
    tg_edit(m->status, text, NULL);
    snprintf(m->shown, sizeof(m->shown), "%s", text);
    m->edited = os_time();
}

static void on_event(mirror *m, const char *json) {
    char err[64];
    jval *e = json_parse(json, strlen(json), err, sizeof(err));
    const char *type = json_str(json_get(e, "type"), ""), *sid = json_str(json_get(e, "session"), "");
    pthread_mutex_lock(&bot.mu);
    const bool mirrored = *sid && !strcmp(sid, bot.mirror);
    pthread_mutex_unlock(&bot.mu);
    if (!strcmp(type, "question")) {
        const char *qid = json_str(json_get(e, "id"), "");
        session_info s;
        const bool away = store_session_get(sid, &s) && s.aster[0];
        if (json_bool(json_get(e, "pending"), false) && (mirrored || away)) {
            for (int i = 0; i < MAX_ASKS; i++) {
                if (m->asks[i].msg) continue;
                ask_msg *a = &m->asks[i];
                snprintf(a->id, sizeof(a->id), "%s", qid);
                snprintf(a->sid, sizeof(a->sid), "%s", sid);
                snprintf(a->summary, sizeof(a->summary), "%s", json_str(json_get(e, "text"), ""));
                jw kb;   // one button per option, one per row
                jw_init(&kb);
                jw_obj(&kb);
                jw_key(&kb, "inline_keyboard");
                jw_arr(&kb);
                int k = 0;
                for (const jval *o = json_get(e, "options") ? json_get(e, "options")->child : NULL; o; o = o->next, k++) {
                    char data[64];
                    snprintf(data, sizeof(data), "q:%s:%s:%d", sid, qid, k);
                    jw_arr(&kb);
                    jw_obj(&kb);
                    jw_kstr(&kb, "text", json_str(o, ""));
                    jw_kstr(&kb, "callback_data", data);
                    jw_obj_end(&kb);
                    jw_arr_end(&kb);
                }
                jw_arr_end(&kb);
                jw_obj_end(&kb);
                char *text = tool_printf("❓ %s\n%s", s.title, a->summary);
                a->msg = tg_send(text, k ? kb.buf : NULL);
                free(text);
                jw_free(&kb);
                break;
            }
        } else if (!json_bool(json_get(e, "pending"), true)) {
            for (int i = 0; i < MAX_ASKS; i++) {
                ask_msg *a = &m->asks[i];
                if (!a->msg || strcmp(a->id, qid) || strcmp(a->sid, sid)) continue;
                const char *answer = json_str(json_get(e, "answer"), NULL);
                char *text = tool_printf("❓ %s\n→ %s", a->summary, answer ? answer : "answered with a message");
                tg_edit(a->msg, text, NULL);
                free(text);
                a->msg = 0;
            }
        }
    } else if (!strcmp(type, "approval")) {
        const char *aid = json_str(json_get(e, "id"), "");
        session_info s;
        const bool away = store_session_get(sid, &s) && s.aster[0];   // an aster's run: nobody may be at the screen
        if (json_bool(json_get(e, "pending"), false) && (mirrored || away)) {
            for (int i = 0; i < MAX_ASKS; i++) {
                if (m->asks[i].msg) continue;
                ask_msg *a = &m->asks[i];
                snprintf(a->id, sizeof(a->id), "%s", aid);
                snprintf(a->sid, sizeof(a->sid), "%s", sid);
                snprintf(a->summary, sizeof(a->summary), "%s", json_str(json_get(e, "summary"), ""));
                char *text = tool_printf("⚠ %s wants to run:\n%s", s.title, a->summary);
                char *kb = tool_printf("{\"inline_keyboard\":[[{\"text\":\"Allow\",\"callback_data\":\"y:%s:%s\"},"
                                       "{\"text\":\"Always\",\"callback_data\":\"a:%s:%s\"},"
                                       "{\"text\":\"Deny\",\"callback_data\":\"n:%s:%s\"}]]}", sid, aid, sid, aid,
                                       sid, aid);
                a->msg = tg_send(text, kb);
                free(text);
                free(kb);
                break;
            }
        } else if (!json_bool(json_get(e, "pending"), true)) {
            for (int i = 0; i < MAX_ASKS; i++) {
                ask_msg *a = &m->asks[i];
                if (!a->msg || strcmp(a->id, aid) || strcmp(a->sid, sid)) continue;
                char *text = tool_printf("%s %s", json_bool(json_get(e, "allowed"), false) ? "✓ Allowed:" : "✗ Denied:", a->summary);
                tg_edit(a->msg, text, NULL);
                free(text);
                a->msg = 0;
            }
        }
    } else if (mirrored && !strcmp(type, "busy")) {
        if (json_bool(json_get(e, "busy"), false)) {
            m->started = m->edited = os_time();
            m->nlines = 0;
            m->reading = -1;
            m->shown[0] = 0;
            char text[64];
            status_text(m, text, sizeof(text), false);
            m->status = tg_send(text, NULL);
            snprintf(m->shown, sizeof(m->shown), "%s", text);
        } else {
            status_update(m, true);
            m->status = 0;
            const bool again = run_busy(sid);   // a new message from the phone already started the next turn
            pthread_mutex_lock(&bot.mu);
            if (!again) bot.mirror[0] = 0;
            pthread_mutex_unlock(&bot.mu);
        }
    } else if (mirrored && !strcmp(type, "progress")) {
        const double total = json_num(json_get(e, "total"), 0);
        m->reading = total > 0 ? (int)(100 * json_num(json_get(e, "done"), 0) / total) : -1;
    } else if (mirrored && (!strcmp(type, "delta") || !strcmp(type, "call"))) {
        m->reading = -1;
    } else if (mirrored && !strcmp(type, "message")) {
        const jval *msg = json_get(e, "message");
        const jval *calls = json_get(msg, "tool_calls");
        if (strcmp(json_str(json_get(msg, "role"), ""), "assistant")) {}
        else if (calls && calls->len) {
            for (const jval *c = calls->child; c; c = c->next) {
                const char *args = json_str(json_path(c, "function.arguments"), "{}");
                jval *a = json_parse(args, strlen(args), err, sizeof(err));
                char *sum = tool_summary(json_str(json_path(c, "function.name"), ""), a);
                if (m->nlines == 5) { memmove(m->lines[0], m->lines[1], sizeof(m->lines[0]) * 4); m->nlines--; }
                snprintf(m->lines[m->nlines++], sizeof(m->lines[0]), "%.190s", sum);
                free(sum);
                json_free(a);
            }
            status_update(m, false);
        } else {
            const char *content = json_str(json_get(msg, "content"), "");
            if (*content) tg_send(content, NULL);
        }
    } else if (mirrored && !strcmp(type, "error")) tgcmd_say("⚠ %s", json_str(json_get(e, "text"), ""));
    json_free(e);
}

void *tgc_watch(void *stop) {
    volatile int *quit = stop;
    mirror *m = calloc(1, sizeof(mirror));
    uint64_t cur = ev_last();
    while (!*quit) {
        char *ev = ev_next(cur, NULL, 1000, &cur);
        settings st;
        settings_get(&st);
        if (ev && st.tg_token[0] && st.tg_owner) on_event(m, ev);
        free(ev);
        if (m->status && os_time() - m->edited > 5) status_update(m, false);   // the clock keeps moving
    }
    free(m);
    return NULL;
}
