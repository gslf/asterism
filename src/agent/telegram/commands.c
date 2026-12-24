// Resolve session and project commands from a Telegram chat.
#define _GNU_SOURCE
#include "internal.h"

static char g_listed[10][32];             // the last /sessions list, for /use N

void tgcmd_say(const char *fmt, ...) {
    char t[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof(t), fmt, ap);
    va_end(ap);
    tg_send(t, NULL);
}

static void set_current(const char *sid) {
    settings st;
    settings_get(&st);
    if (strcmp(st.tg_session, sid)) {
        pthread_mutex_lock(&bot.mu);
        bot.npending = 0;
        pthread_mutex_unlock(&bot.mu);
    }
    snprintf(st.tg_session, sizeof(st.tg_session), "%s", sid);
    settings_put(&st);
}

// The session messages go to; a new one in Chat when there is none.
bool tgcmd_current(session_info *s) {
    settings st;
    settings_get(&st);
    if (st.tg_session[0] && store_session_get(st.tg_session, s)) return true;
    if (!store_session_new(CHAT_PROJECT, NULL, s)) return false;
    set_current(s->id);
    ev_changed("sessions");
    return true;
}

static void project_name(const char *id, char *out, size_t n) {
    project p;
    snprintf(out, n, "%s", store_project_get(id, &p) ? p.name : id);
}

void tgcmd_new(const char *arg) {
    session_info cur, s;
    project p;
    const char *pid = CHAT_PROJECT;
    if (*arg) {
        if (!store_project_find(arg, &p)) { tgcmd_say("There is no project \"%s\"; /projects lists them.", arg); return; }
        pid = p.id;
    } else if (tgcmd_current(&cur)) pid = cur.project;
    if (!store_session_new(pid, NULL, &s)) { tgcmd_say("Cannot create a session."); return; }
    set_current(s.id);
    ev_changed("sessions");
    char name[128];
    project_name(pid, name, sizeof(name));
    tgcmd_say("New session in %s. Write your message.", name);
}

void tgcmd_sessions(void) {
    session_info cur, *ss;
    if (!tgcmd_current(&cur)) return;
    int n = store_sessions(cur.project, &ss);
    char name[128], *out = tool_printf("Sessions of %s:\n", (project_name(cur.project, name, sizeof(name)), name));
    pthread_mutex_lock(&bot.mu);
    for (int i = 0; i < n && i < 10; i++) {
        snprintf(g_listed[i], sizeof(g_listed[i]), "%s", ss[i].id);
        char *line = tool_printf("%s%d. %s%s%s\n", out, i + 1, ss[i].title, !strcmp(ss[i].id, cur.id) ? "  ← current" : "",
                                 run_busy(ss[i].id) ? "  (working)" : "");
        free(out);
        out = line;
    }
    pthread_mutex_unlock(&bot.mu);
    tg_send(out, NULL);
    free(out);
    free(ss);
}

void tgcmd_use(const char *arg) {
    session_info s;
    int k = atoi(arg);
    char id[32];
    pthread_mutex_lock(&bot.mu);
    snprintf(id, sizeof(id), "%s", k >= 1 && k <= 10 ? g_listed[k - 1] : arg);
    pthread_mutex_unlock(&bot.mu);
    if (!store_session_get(id, &s)) { tgcmd_say("No such session; /sessions lists them."); return; }
    set_current(s.id);
    tgcmd_say("Now in \"%s\".", s.title);
}

void tgcmd_projects(void) {
    project *ps;
    int n = store_projects(&ps);
    char *out = tool_printf("Projects:\n");
    for (int i = 0; i < n; i++) {
        char *line = tool_printf("%s• %s%s%s\n", out, ps[i].name, ps[i].folder[0] ? " — " : "", ps[i].folder);
        free(out);
        out = line;
    }
    char *tail = tool_printf("%s\n/project NAME switches to one.", out);
    tg_send(tail, NULL);
    free(tail);
    free(out);
    free(ps);
}

void tgcmd_project(const char *arg) {
    project p;
    if (!*arg || !store_project_find(arg, &p)) { tgcmd_projects(); return; }
    session_info *ss, s;
    int n = store_sessions(p.id, &ss);
    bool ok = n > 0 ? (s = ss[0], true) : store_session_new(p.id, NULL, &s);
    free(ss);
    if (!ok) { tgcmd_say("Cannot open a session in %s.", p.name); return; }
    set_current(s.id);
    ev_changed("sessions");
    tgcmd_say("Now in %s, session \"%s\".", p.name, s.title);
}

void tgcmd_mode(const char *arg) {
    session_info s;
    if (!tgcmd_current(&s)) return;
    if (*arg && !mode_valid(arg)) { tgcmd_say("The modes are manual, auto and full."); return; }
    if (*arg) {
        snprintf(s.mode, sizeof(s.mode), "%s", arg);
        store_session_put(&s);
        ev_changed("sessions");
    }
    tgcmd_say("This session's mode: %s.\nmanual: every tool call needs your OK\nauto: reading and editing inside the work "
        "folder go ahead; commands, deleting, the network and anything outside it need your OK\nfull: nothing needs "
        "your OK",
        s.mode);
}

void tgcmd_status(void) {
    session_info s, b;
    if (!tgcmd_current(&s)) return;
    char name[128], err[64], *busy = run_active_json();
    jval *ids = json_parse(busy, strlen(busy), err, sizeof(err));
    char *list = tool_printf("%s", ids && ids->len ? "" : " nothing");
    for (const jval *i = ids ? ids->child : NULL; i; i = i->next) {
        char *more = tool_printf("%s\n• %s", list, store_session_get(i->str, &b) ? b.title : i->str);
        free(list);
        list = more;
    }
    project_name(s.project, name, sizeof(name));
    tgcmd_say("Project: %s\nSession: %s (%s)\nMode: %s\nWorking now:%s", name, s.title, run_busy(s.id) ? "working" : "idle",
        s.mode, list);
    free(list);
    json_free(ids);
    free(busy);
}

void tgcmd_asters(void) {
    aster *all;
    int n = asters_list(&all);
    char *out = tool_printf("%s", n ? "Asters:\n" : "There are no asters. Ask me to make one, e.g. \"every hour check "
                                                    "the disk and tell me if it is above 90%\".");
    for (int i = 0; i < n; i++) {
        char when[32] = "-";
        struct tm tm;
        if (all[i].enabled && all[i].next_run) { os_localtime(all[i].next_run, &tm); strftime(when, sizeof(when), "%a %H:%M", &tm); }
        char *line = tool_printf("%s• %s (%s) — %s, next %s\n  /run %s\n", out, all[i].name, all[i].id, all[i].schedule,
                                 when, all[i].id);
        free(out);
        out = line;
    }
    tg_send(out, NULL);
    free(out);
    asters_free(all, n);
}

// "/goal ...": the session's long goal (goal.h); you are told when it is reached or pauses
void tgcmd_goal(const char *text, const char *arg) {
    session_info s;
    if (!tgcmd_current(&s)) { tgcmd_say("Cannot open a session."); return; }
    char err[256];
    if (!run_send(s.id, text, NULL, 0, NULL, err, sizeof(err))) tgcmd_say("%s", err);
    else if (!strcmp(arg, "pause")) tgcmd_say("Goal paused.");
    else if (!strcmp(arg, "resume")) tgcmd_say("Goal resumed.");
    else if (!strcmp(arg, "drop")) tgcmd_say("Goal dropped.");
    else tgcmd_say("Goal set: it runs step by step.");
}
