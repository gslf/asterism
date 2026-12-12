// Telegram commands, messages to the current session, and the mirror: while a turn started from Telegram runs,
// one status message shows its progress and the answer arrives as messages; tool calls that need an OK (in that
// turn or in an aster's run) come with Allow/Deny buttons.
#define _GNU_SOURCE
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "asters.h"
#include "events.h"
#include "os.h"
#include "run.h"
#include "store.h"
#include "telegram_cmd.h"
#include "tools/tools.h"

#define MAX_PENDING 8    // files waiting for the next message
#define MAX_ASKS 32      // approval messages waiting for an answer

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static char g_mirror[32];                 // the session whose turn was started from Telegram
static char g_pending[MAX_PENDING][256];
static int g_npending;
static char g_listed[10][32];             // the last /sessions list, for /use N

static const char *HELP =
    "⁂ asterism\n"
    "Write a message to talk to the current session.\n\n"
    "/new [project] – a new session\n"
    "/sessions – recent sessions of this project\n"
    "/use N – switch to session N of that list\n"
    "/projects – the projects\n"
    "/project NAME – work in a project\n"
    "/mode [manual|auto|full] – what needs your OK in this session\n"
    "/stop – stop the current answer\n"
    "/undo – undo the file changes of the latest turn that made some\n"
    "/skill [NAME] – keep what this session did as a skill\n"
    "/goal TEXT – a long goal, done step by step; /goal pause, resume or drop\n"
    "/status – what is running\n"
    "/asters – scheduled agents; /run ID runs one now\n\n"
    "Files and photos you send go with your next message; voice notes are written out and sent.";

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...) {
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
    snprintf(st.tg_session, sizeof(st.tg_session), "%s", sid);
    settings_put(&st);
}

// The session messages go to; a new one in Chat when there is none.
static bool current(session_info *s) {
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

static void cmd_new(const char *arg) {
    session_info cur, s;
    project p;
    const char *pid = CHAT_PROJECT;
    if (*arg) {
        if (!store_project_find(arg, &p)) { say("There is no project \"%s\"; /projects lists them.", arg); return; }
        pid = p.id;
    } else if (current(&cur)) pid = cur.project;
    if (!store_session_new(pid, NULL, &s)) { say("Cannot create a session."); return; }
    set_current(s.id);
    ev_changed("sessions");
    char name[128];
    project_name(pid, name, sizeof(name));
    say("New session in %s. Write your message.", name);
}

static void cmd_sessions(void) {
    session_info cur, *ss;
    if (!current(&cur)) return;
    int n = store_sessions(cur.project, &ss);
    char name[128], *out = tool_printf("Sessions of %s:\n", (project_name(cur.project, name, sizeof(name)), name));
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < n && i < 10; i++) {
        snprintf(g_listed[i], sizeof(g_listed[i]), "%s", ss[i].id);
        char *line = tool_printf("%s%d. %s%s%s\n", out, i + 1, ss[i].title, !strcmp(ss[i].id, cur.id) ? "  ← current" : "",
                                 run_busy(ss[i].id) ? "  (working)" : "");
        free(out);
        out = line;
    }
    pthread_mutex_unlock(&g_mu);
    tg_send(out, NULL);
    free(out);
    free(ss);
}

static void cmd_use(const char *arg) {
    session_info s;
    int k = atoi(arg);
    char id[32];
    pthread_mutex_lock(&g_mu);
    snprintf(id, sizeof(id), "%s", k >= 1 && k <= 10 ? g_listed[k - 1] : arg);
    pthread_mutex_unlock(&g_mu);
    if (!store_session_get(id, &s)) { say("No such session; /sessions lists them."); return; }
    set_current(s.id);
    say("Now in \"%s\".", s.title);
}

static void cmd_projects(void) {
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

static void cmd_project(const char *arg) {
    project p;
    if (!*arg || !store_project_find(arg, &p)) { cmd_projects(); return; }
    session_info *ss, s;
    int n = store_sessions(p.id, &ss);
    bool ok = n > 0 ? (s = ss[0], true) : store_session_new(p.id, NULL, &s);
    free(ss);
    if (!ok) { say("Cannot open a session in %s.", p.name); return; }
    set_current(s.id);
    ev_changed("sessions");
    say("Now in %s, session \"%s\".", p.name, s.title);
}

static void cmd_mode(const char *arg) {
    session_info s;
    if (!current(&s)) return;
    if (*arg && !mode_valid(arg)) { say("The modes are manual, auto and full."); return; }
    if (*arg) {
        snprintf(s.mode, sizeof(s.mode), "%s", arg);
        store_session_put(&s);
        ev_changed("sessions");
    }
    say("This session's mode: %s.\nmanual: every tool call needs your OK\nauto: reading and editing inside the work "
        "folder go ahead; commands, deleting, the network and anything outside it need your OK\nfull: nothing needs "
        "your OK",
        s.mode);
}

static void cmd_status(void) {
    session_info s, b;
    if (!current(&s)) return;
    char name[128], err[64], *busy = run_active_json();
    jval *ids = json_parse(busy, strlen(busy), err, sizeof(err));
    char *list = tool_printf("%s", ids && ids->len ? "" : " nothing");
    for (const jval *i = ids ? ids->child : NULL; i; i = i->next) {
        char *more = tool_printf("%s\n• %s", list, store_session_get(i->str, &b) ? b.title : i->str);
        free(list);
        list = more;
    }
    project_name(s.project, name, sizeof(name));
    say("Project: %s\nSession: %s (%s)\nMode: %s\nWorking now:%s", name, s.title, run_busy(s.id) ? "working" : "idle",
        s.mode, list);
    free(list);
    json_free(ids);
    free(busy);
}

static void cmd_asters(void) {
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
static void cmd_goal(const char *text, const char *arg) {
    session_info s;
    if (!current(&s)) { say("Cannot open a session."); return; }
    char err[256];
    if (!run_send(s.id, text, NULL, 0, NULL, err, sizeof(err))) say("%s", err);
    else if (!strcmp(arg, "pause")) say("Goal paused.");
    else if (!strcmp(arg, "resume")) say("Goal resumed.");
    else if (!strcmp(arg, "drop")) say("Goal dropped.");
    else say("Goal set: it runs step by step.");
}

static void send_text(const char *text) {
    session_info s;
    if (!current(&s)) { say("Cannot open a session."); return; }
    char err[256];
    const char *files[MAX_PENDING];
    pthread_mutex_lock(&g_mu);
    int nf = g_npending;
    for (int i = 0; i < nf; i++) files[i] = g_pending[i];
    snprintf(g_mirror, sizeof(g_mirror), "%s", s.id);
    pthread_mutex_unlock(&g_mu);
    bool queued;
    if (!run_send(s.id, text, files, nf, &queued, err, sizeof(err))) say("%s", err);
    else if (queued) say("Got it: the model reads it at its next step.");
    pthread_mutex_lock(&g_mu);
    g_npending = 0;
    pthread_mutex_unlock(&g_mu);
}

// A document or photo goes to the session's files folder and waits for the next message.
static void save_file(const jval *msg) {
    const jval *doc = json_get(msg, "document"), *photos = json_get(msg, "photo");
    const jval *photo = photos && photos->len ? json_at(photos, photos->len - 1) : NULL;   // the largest size
    const char *fid = json_str(json_get(doc ? doc : photo, "file_id"), NULL);
    if (!fid) return;
    char name[200];
    const char *fn = json_str(json_get(doc, "file_name"), NULL);
    if (fn) snprintf(name, sizeof(name), "%s", fn);
    else snprintf(name, sizeof(name), "photo-%lld.jpg", (long long)os_time());
    for (char *p = name; *p; p++) if (*p == '/' || *p == '\\' || (p == name && *p == '.')) *p = '_';
    session_info s;
    if (!current(&s)) return;
    char *dir = store_files_dir(s.id), path[4400];
    os_mkdirs(dir);
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    free(dir);
    if (!tg_download(fid, path)) { say("Could not download %s.", name); return; }
    pthread_mutex_lock(&g_mu);
    if (g_npending < MAX_PENDING) snprintf(g_pending[g_npending++], sizeof(g_pending[0]), "%s", name);
    pthread_mutex_unlock(&g_mu);
    char ev[300];
    snprintf(ev, sizeof(ev), "{\"type\":\"files\",\"session\":\"%s\"}", s.id);
    ev_emit(s.id, ev);
}

// A voice note, transcribed on this computer (ffmpeg, then whisper-cli): the text, or NULL after saying why not.
static char *transcribe(const jval *msg) {
    const jval *v = json_get(msg, "voice") ? json_get(msg, "voice") : json_get(msg, "audio");
    const char *fid = json_str(json_get(v, "file_id"), NULL);
    settings st;
    settings_get(&st);
    if (!fid) return NULL;
    if (!st.whisper[0] || !st.whisper_model[0]) { say("Voice notes need a transcriber: set it in Settings."); return NULL; }
    char dir[] = "/tmp/asterism-voice-XXXXXX";
    if (!mkdtemp(dir)) return NULL;
    char *in = tool_printf("%s/note", dir), *wav = tool_printf("%s/note.wav", dir), *text = NULL;
    os_result r = {0};
    char *ff[] = {"ffmpeg", "-nostdin", "-loglevel", "error", "-i", in, "-ar", "16000", "-ac", "1", "-y", wav, NULL};
    char *wh[] = {st.whisper, "-m", st.whisper_model, "-f", wav, "-l", "auto", "-nt", "-np", NULL};
    if (!tg_download(fid, in)) say("Could not download the voice note.");
    else if (os_run_quiet(ff, NULL, 120, 1 << 16, NULL, &r) != 0 || r.status) say("Could not convert the voice note: is ffmpeg installed?");
    else {
        os_result_free(&r);
        if (os_run_quiet(wh, NULL, 600, 1 << 20, NULL, &r) != 0 || r.status) say("The transcriber failed.");
        else {   // its lines, joined
            text = calloc(1, r.out_len + 1);
            size_t k = 0;
            for (const char *p = r.out; *p; p++) {
                const char ch = *p == '\n' || *p == '\r' ? ' ' : *p;
                if (ch == ' ' && (!k || text[k - 1] == ' ')) continue;
                text[k++] = ch;
            }
            while (k && text[k - 1] == ' ') text[--k] = 0;
            if (!k) { say("The voice note is silent."); free(text); text = NULL; }
        }
    }
    os_result_free(&r);
    os_rmtree(dir);
    free(in);
    free(wav);
    return text;
}

void tgc_message(const jval *msg) {
    if (json_get(msg, "voice") || json_get(msg, "audio")) {   // said, not typed: the same as a message
        char *said = transcribe(msg);
        if (said) {
            say("🎤 %s", said);
            send_text(said);
        }
        free(said);
        return;
    }
    const char *text = json_str(json_get(msg, "text"), json_str(json_get(msg, "caption"), ""));
    const bool file = json_get(msg, "document") || json_get(msg, "photo");
    if (file) save_file(msg);
    if (text[0] != '/') {
        if (*text) send_text(text);
        else if (file) say("Saved. It goes with your next message.");
        return;
    }
    char cmd[32];
    size_t n = strcspn(text, " @");   // "/new@my_bot args"
    snprintf(cmd, sizeof(cmd), "%.*s", (int)(n < 31 ? n : 31), text);
    const char *arg = strchr(text, ' ');
    arg = arg ? arg + 1 : "";
    while (*arg == ' ') arg++;
    session_info s;
    if (!strcmp(cmd, "/new")) cmd_new(arg);
    else if (!strcmp(cmd, "/sessions")) cmd_sessions();
    else if (!strcmp(cmd, "/use")) cmd_use(arg);
    else if (!strcmp(cmd, "/projects")) cmd_projects();
    else if (!strcmp(cmd, "/project")) cmd_project(arg);
    else if (!strcmp(cmd, "/mode")) cmd_mode(arg);
    else if (!strcmp(cmd, "/stop")) say(current(&s) && run_stop(s.id) ? "Stopping." : "Nothing is running.");
    else if (!strcmp(cmd, "/undo")) {
        char err[200] = "there is no session";
        if (current(&s) && run_undo(s.id, err, sizeof(err))) say("Changes undone.");
        else say("Cannot undo: %s.", err);
    }
    else if (!strcmp(cmd, "/skill")) send_text(text);   // run_send turns it into the request
    else if (!strcmp(cmd, "/goal")) cmd_goal(text, arg);
    else if (!strcmp(cmd, "/status")) cmd_status();
    else if (!strcmp(cmd, "/asters")) cmd_asters();
    else if (!strcmp(cmd, "/run")) {
        char err[256];
        if (aster_run_now(arg, err, sizeof(err))) say("Started.");
        else say("%s", err);
    } else tg_send(HELP, NULL);
}

void tgc_callback(const jval *cb) {
    // "y:<session>:<approval>", "a:..." (always) or "n:..."; "q:<session>:<question>:<option>"
    const char *data = json_str(json_get(cb, "data"), "");
    char sid[32] = "", aid[32] = "";
    bool done = false;
    int option = -1;
    if (!strncmp(data, "q:", 2) && sscanf(data + 2, "%31[^:]:%31[^:]:%d", sid, aid, &option) == 3) {
        char *text = run_question_option(sid, aid, option);
        done = text && run_answer(sid, aid, text);
        free(text);
        tg_answer(json_str(json_get(cb, "id"), ""), done ? "Answered" : "Already answered");
        return;
    }
    if (data[0] && strchr("yan", data[0]) && data[1] == ':' && sscanf(data + 2, "%31[^:]:%31s", sid, aid) == 2)
        done = run_approve(sid, aid, data[0] != 'n', data[0] == 'a');
    tg_answer(json_str(json_get(cb, "id"), ""),
              !done ? "Already answered" : data[0] == 'n' ? "Denied" : data[0] == 'a' ? "Always allowed" : "Allowed");
}

/* ---------------- the mirror ---------------- */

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
    pthread_mutex_lock(&g_mu);
    const bool mirrored = *sid && !strcmp(sid, g_mirror);
    pthread_mutex_unlock(&g_mu);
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
            pthread_mutex_lock(&g_mu);
            if (!again) g_mirror[0] = 0;
            pthread_mutex_unlock(&g_mu);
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
    } else if (mirrored && !strcmp(type, "error")) say("⚠ %s", json_str(json_get(e, "text"), ""));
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
