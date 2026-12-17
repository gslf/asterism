// The terminal client. One thread: it sends a message, then follows the session's events until the turn ends,
// printing reasoning (dim), the answer, tool calls with their results, and asking y/n when a call needs an OK.
// Ctrl+C stops the turn; a second Ctrl+C leaves.
#define _GNU_SOURCE
#include "cli.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "../json.h"
#include "hclient.h"
#include "os.h"

#define DIM "\x1b[2m"
#define BOLD "\x1b[1m"
#define RED "\x1b[31m"
#define GREEN "\x1b[32m"
#define YELLOW "\x1b[33m"
#define RESET "\x1b[0m"
#define ARGS_SHOWN 400   // how much of a tool call's arguments is shown while it is written

static char g_url[512] = "http://127.0.0.1:8080";
static char g_auth[300];   // "Authorization: Bearer KEY\r\n" for an agent on another computer (--key), or ""
static char g_sid[32], g_project[32];
static volatile int g_interrupt;
static bool g_tty;

static void on_sigint(int s) {
    (void)s;
    if (g_interrupt) _exit(130);   // the second Ctrl+C leaves at once
    g_interrupt = 1;
}

// GET or POST to the agent API; the parsed answer, or NULL (with a message printed) on failure.
static jval *api(const char *method, const char *path, const char *body) {
    char url[1024];
    snprintf(url, sizeof(url), "%s%s", g_url, path);
    hc_result res;
    char *text = hc_fetch(method, url, g_auth[0] ? g_auth : NULL, body, &res);
    if (!text) {
        fprintf(stderr, RED "cannot reach ⁂ asterism at %s (%s). Start it with: asterism serve" RESET "\n", g_url, res.err);
        return NULL;
    }
    char err[64];
    jval *v = json_parse(text, strlen(text), err, sizeof(err));
    free(text);
    if (res.status != 200) {
        fprintf(stderr, RED "%s" RESET "\n", json_str(json_get(v, "error"), "request failed"));
        json_free(v);
        return NULL;
    }
    return v;
}

static char *body_of(const char *k1, const char *v1, const char *k2, const char *v2) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    if (k1) jw_kstr(&w, k1, v1);
    if (k2) jw_kstr(&w, k2, v2);
    jw_obj_end(&w);
    return w.buf;
}

static bool new_session(void) {
    char *b = body_of("project", g_project, NULL, NULL);
    jval *v = api("POST", "/api/sessions", b);
    free(b);
    if (!v) return false;
    snprintf(g_sid, sizeof(g_sid), "%s", json_str(json_path(v, "session.id"), ""));
    json_free(v);
    return g_sid[0] != 0;
}

/* ---------------- following a turn ---------------- */

typedef struct {
    sse_parser sse;
    uint64_t seq;
    bool done;
    int mode;               // what was printed last: 0 nothing/newline, 1 reasoning, 2 answer, 3 call arguments
    size_t args_shown[16];
    bool plan_shown;        // the whole plan was printed once: then only its progress
    bool goal;              // follow the long goal's steps until it stops running, not one turn
} follow;

static void to_mode(follow *f, int m) {
    if (f->mode == m) return;
    if (f->mode) fputs(RESET "\n", stdout);
    if (m == 1) fputs(DIM, stdout);
    f->mode = m;
}

static void answer_approval(const jval *e) {
    char line[64] = "", body[200];
    printf(YELLOW "⚠ Allow %s? [y]es / [a]lways / [N]o " RESET, json_str(json_get(e, "summary"), "this call"));
    fflush(stdout);
    if (!g_tty) { printf("\n" DIM "(waiting for an answer in the web UI or on Telegram)" RESET "\n"); return; }
    if (!fgets(line, sizeof(line), stdin)) line[0] = 0;
    const bool always = line[0] == 'a' || line[0] == 'A', allow = always || line[0] == 'y' || line[0] == 'Y';
    snprintf(body, sizeof(body), "{\"id\":\"%s\",\"allow\":%s,\"always\":%s}", json_str(json_get(e, "id"), ""),
             allow ? "true" : "false", always ? "true" : "false");
    char path[128];
    snprintf(path, sizeof(path), "/api/sessions/%s/approve", g_sid);
    json_free(api("POST", path, body));
}

// a question of the model: its options numbered; a number picks one, other text is the answer as it is
static void answer_question(const jval *e) {
    printf(YELLOW "? %s" RESET "\n", json_str(json_get(e, "text"), ""));
    int k = 0;
    const jval *opts = json_get(e, "options");
    for (const jval *o = opts ? opts->child : NULL; o; o = o->next) printf("  %d. %s\n", ++k, json_str(o, ""));
    if (!g_tty) { printf(DIM "(waiting for an answer in the web UI or on Telegram)" RESET "\n"); return; }
    printf(BOLD "› " RESET);
    fflush(stdout);
    char line[4096] = "";
    if (!fgets(line, sizeof(line), stdin)) return;
    line[strcspn(line, "\n")] = 0;
    char *end;
    const long n = strtol(line, &end, 10);
    const char *text = *line && !*end && n >= 1 && n <= k ? json_str(json_at(opts, (size_t)(n - 1)), line) : line;
    if (!*text) return;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "id", json_str(json_get(e, "id"), ""));
    jw_kstr(&w, "text", text);
    jw_obj_end(&w);
    char path[128];
    snprintf(path, sizeof(path), "/api/sessions/%s/answer", g_sid);
    json_free(api("POST", path, w.buf));
    jw_free(&w);
}

static void show_result(const jval *m) {
    const char *text = json_str(json_get(m, "content"), "");
    const bool ok = json_bool(json_get(m, "ok"), false);
    size_t first = strcspn(text, "\n"), lines = 0;
    for (const char *p = text; *p; p++) lines += *p == '\n';
    printf("  %s%.*s%s" RESET, ok ? GREEN "✓ " RESET DIM : RED "✗ ", (int)(first > 160 ? 160 : first), text,
           first > 160 ? "…" : "");
    if (lines) printf(DIM " (+%zu lines)" RESET, lines);
    printf("\n");
}

// The plan: every step the first time, then one line for each change.
static void show_plan(follow *f, const jval *plan) {
    int done = 0, n = 0;
    const char *now = NULL;
    for (const jval *s = plan->child; s; s = s->next, n++) {
        const char *st = json_str(json_get(s, "status"), ""), *step = json_str(json_get(s, "step"), "");
        if (!strcmp(st, "completed")) done++;
        else if (!now || !strcmp(st, "in_progress")) now = step;
        if (!f->plan_shown)
            printf("  %s %s" RESET "\n", !strcmp(st, "completed") ? GREEN "✓" RESET DIM : !strcmp(st, "in_progress") ? YELLOW "▸" RESET : DIM "○", step);
    }
    if (f->plan_shown) printf(DIM "  plan %d/%d" RESET "%s%s\n", done, n, now ? YELLOW " ▸ " RESET : "", now ? now : "");
    f->plan_shown = true;
}

static bool on_event(void *ud, const char *data) {
    follow *f = ud;
    char err[64];
    jval *e = json_parse(data, strlen(data), err, sizeof(err));
    if (!e) return true;
    f->seq = (uint64_t)json_num(json_get(e, "seq"), (double)f->seq);
    const char *type = json_str(json_get(e, "type"), "");
    if (!strcmp(type, "delta")) {
        const char *r = json_str(json_get(e, "r"), NULL), *c = json_str(json_get(e, "c"), NULL);
        if (r) { to_mode(f, 1); fputs(r, stdout); }
        if (c) { to_mode(f, 2); fputs(c, stdout); }
    } else if (!strcmp(type, "call")) {
        int i = (int)json_num(json_get(e, "i"), 0) & 15;
        const char *name = json_str(json_get(e, "name"), ""), *a = json_str(json_get(e, "a"), "");
        if (*name) {
            to_mode(f, 0);
            f->args_shown[i] = !strcmp(name, "plan") ? ARGS_SHOWN : 0;   // the plan is printed from its result
            if (!f->args_shown[i]) { printf(BOLD "⚙ %s " RESET DIM, name); f->mode = 3; }
        }
        size_t n = strlen(a);
        if (f->args_shown[i] < ARGS_SHOWN) {
            size_t k = n < ARGS_SHOWN - f->args_shown[i] ? n : ARGS_SHOWN - f->args_shown[i];
            for (size_t j = 0; j < k; j++) putchar(a[j] == '\n' ? ' ' : a[j]);
            if (f->args_shown[i] + n >= ARGS_SHOWN) fputs("…", stdout);
        }
        f->args_shown[i] += n;
    } else if (!strcmp(type, "approval") && json_bool(json_get(e, "pending"), false)) {
        to_mode(f, 0);
        answer_approval(e);
    } else if (!strcmp(type, "question") && json_bool(json_get(e, "pending"), false)) {
        to_mode(f, 0);
        answer_question(e);
    } else if (!strcmp(type, "message")) {
        const jval *m = json_get(e, "message");
        const char *role = json_str(json_get(m, "role"), "");
        const jval *plan = json_get(m, "plan");
        if (!strcmp(role, "tool")) {
            to_mode(f, 0);
            if (plan && plan->type == JARR) show_plan(f, plan);
            else show_result(m);
        } else if (json_bool(json_get(m, "note"), false)) {
            to_mode(f, 0);
            printf(DIM "%s" RESET "\n", json_str(json_get(m, "title"), "↻ plan not finished: going on"));
        } else if (json_bool(json_get(m, "undo"), false)) {
            to_mode(f, 0);
            printf(DIM "↶ changes undone" RESET "\n");
        } else if (json_bool(json_get(m, "goal"), false)) {
            to_mode(f, 0);
            printf(BOLD "◎ goal · step %d" RESET "\n", (int)json_num(json_get(m, "step"), 0));
        } else if (json_bool(json_get(m, "compact"), false)) {
            to_mode(f, 0);
            printf(DIM "⁂ context compacted" RESET "\n");
        } else if (json_bool(json_get(m, "event"), false)) {
            to_mode(f, 0);
            printf(DIM "⚙ %s" RESET "\n", json_str(json_get(m, "title"), ""));
        } else if (json_bool(json_get(m, "steer"), false)) {
            to_mode(f, 0);
            printf(BOLD "› %s" RESET "\n", json_str(json_get(m, "content"), ""));
        } else if (!strcmp(role, "assistant")) {
            to_mode(f, 0);
            if (json_bool(json_get(m, "interrupted"), false)) printf(DIM "[interrupted by a new message]" RESET "\n");
            const jval *st = json_get(m, "stats");
            if (st && json_num(json_get(st, "generated"), 0) > 0)
                printf(DIM "[%d tokens · %.1f tok/s · prompt %d, %d reused]" RESET "\n", (int)json_num(json_get(st, "generated"), 0),
                       json_num(json_get(st, "tps"), 0), (int)json_num(json_get(st, "prompt"), 0), (int)json_num(json_get(st, "cached"), 0));
        }
    } else if (!strcmp(type, "error")) {
        to_mode(f, 0);
        printf(RED "⚠ %s" RESET "\n", json_str(json_get(e, "text"), ""));
    } else if (!strcmp(type, "notify")) {
        to_mode(f, 0);
        printf(YELLOW "⁂ %s" RESET "\n", json_str(json_get(e, "text"), ""));
    } else if (!strcmp(type, "goal") && f->goal) {
        const jval *g = json_get(e, "goal");
        const char *state = json_str(json_get(g, "state"), "");
        if (strcmp(state, "running")) {
            to_mode(f, 0);
            if (!g || g->type != JOBJ) printf(DIM "◎ goal dropped" RESET "\n");
            else if (!strcmp(state, "done")) printf(BOLD "◎ goal reached" RESET "\n");
            else printf(YELLOW "◎ goal paused: %s" RESET "\n", json_str(json_get(g, "why"), ""));
            f->done = true;
        }
    } else if (!strcmp(type, "busy") && !json_bool(json_get(e, "busy"), true) && !f->goal) f->done = true;
    fflush(stdout);
    json_free(e);
    return !f->done;
}

static bool on_bytes(void *ud, const char *data, size_t n) {
    follow *f = ud;
    return sse_feed(&f->sse, data, n, on_event, f);
}

// Follow the session's events from seq until its turn ends (goal: until its long goal stops running). Ctrl+C
// stops the turn and keeps following.
static void follow_turn(uint64_t seq, bool goal) {
    follow f = {.seq = seq, .goal = goal};
    for (;;) {
        char url[1024];
        snprintf(url, sizeof(url), "%s/api/events?session=%s&after=%llu", g_url, g_sid, (unsigned long long)f.seq);
        hc_result res;
        hc_request("GET", url, g_auth[0] ? g_auth : NULL, NULL, 0, on_bytes, &f, &g_interrupt, &res);
        sse_free(&f.sse);
        if (f.done) break;
        if (g_interrupt) {
            g_interrupt = 0;
            to_mode(&f, 0);
            printf(YELLOW "stopping…" RESET "\n");
            char path[128];
            snprintf(path, sizeof(path), "/api/sessions/%s/stop", g_sid);
            json_free(api("POST", path, "{}"));
            continue;
        }
        if (res.err[0]) { fprintf(stderr, RED "lost the connection: %s" RESET "\n", res.err); break; }
    }
    to_mode(&f, 0);
}

static bool send_message(const char *text, const char *files_json, bool goal) {
    char path[128];
    snprintf(path, sizeof(path), "/api/sessions/%s", g_sid);
    jval *s = api("GET", path, NULL);
    if (!s) return false;
    uint64_t seq = (uint64_t)json_num(json_get(s, "seq"), 0);
    json_free(s);
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "text", text);
    if (files_json) { jw_key(&w, "files"); jw_raw(&w, files_json); }
    jw_obj_end(&w);
    snprintf(path, sizeof(path), "/api/sessions/%s/send", g_sid);
    jval *r = api("POST", path, w.buf);
    jw_free(&w);
    if (!r) return false;
    json_free(r);
    follow_turn(seq, goal);
    return true;
}

/* ---------------- commands ---------------- */

static void help(void) {
    printf("Type a message and press Enter (end a line with \\ to go on writing). Commands:\n"
           "  /new                a new session        /sessions      this project's sessions\n"
           "  /use N              switch to session N  /projects      the projects\n"
           "  /project NAME       work in a project    /mode [M]      manual, auto or full\n"
           "  /effort [E]         none, low, medium, high\n"
           "  /attach FILE        send a file with the next message\n"
           "  /undo               undo the file changes of the latest turn that made some\n"
           "  /skill [NAME]       keep what this session did as a skill\n"
           "  /goal TEXT          a long goal, done step by step; /goal pause, resume or drop\n"
           "  /quit               leave (Ctrl+C stops an answer)\n");
}

static void show_session(void) {
    char path[128];
    snprintf(path, sizeof(path), "/api/sessions/%s", g_sid);
    jval *s = api("GET", path, NULL);
    if (!s) return;
    printf(DIM "session %s · %s · mode %s · effort %s · work folder %s" RESET "\n", g_sid,
           json_str(json_path(s, "session.title"), ""), json_str(json_path(s, "session.mode"), ""),
           json_str(json_path(s, "session.effort"), ""), json_str(json_get(s, "workdir"), ""));
    json_free(s);
}

static char g_listed[20][32];

static void list_sessions(void) {
    char path[128];
    snprintf(path, sizeof(path), "/api/sessions?project=%s", g_project);
    jval *v = api("GET", path, NULL);
    int i = 0;
    for (const jval *s = v ? v->child : NULL; s && i < 20; s = s->next, i++) {
        snprintf(g_listed[i], sizeof(g_listed[i]), "%s", json_str(json_get(s, "id"), ""));
        printf("%2d. %s%s\n", i + 1, json_str(json_get(s, "title"), ""), !strcmp(g_listed[i], g_sid) ? "  ← current" : "");
    }
    if (!i) printf("no sessions\n");
    json_free(v);
}

// a project by name or id; "" = the one whose folder holds the current directory, else Chat
static bool pick_project(const char *name) {
    jval *st = api("GET", "/api/state", NULL);
    if (!st) return false;
    char cwd[4096] = "";
    if (!getcwd(cwd, sizeof(cwd))) cwd[0] = 0;
    char *here = *cwd ? os_abspath(cwd, NULL) : strdup("");
    size_t best = 0;
    snprintf(g_project, sizeof(g_project), "chat");
    bool found = !*name;
    for (const jval *p = json_get(st, "projects") ? json_get(st, "projects")->child : NULL; p; p = p->next) {
        const char *id = json_str(json_get(p, "id"), ""), *folder = json_str(json_get(p, "folder"), "");
        if (*name && (!strcasecmp(json_str(json_get(p, "name"), ""), name) || !strcmp(id, name))) {
            snprintf(g_project, sizeof(g_project), "%s", id);
            found = true;
            break;
        }
        if (!*name && *folder && os_inside(here, folder) && strlen(folder) > best) {
            best = strlen(folder);
            snprintf(g_project, sizeof(g_project), "%s", id);
        }
    }
    free(here);
    json_free(st);
    if (!found) fprintf(stderr, RED "there is no project \"%s\"" RESET "\n", name);
    return found;
}

static void list_projects(void) {
    jval *st = api("GET", "/api/state", NULL);
    for (const jval *p = st && json_get(st, "projects") ? json_get(st, "projects")->child : NULL; p; p = p->next)
        printf("• %s%s%s%s\n", json_str(json_get(p, "name"), ""), *json_str(json_get(p, "folder"), "") ? " — " : "",
               json_str(json_get(p, "folder"), ""), !strcmp(json_str(json_get(p, "id"), ""), g_project) ? "  ← current" : "");
    json_free(st);
}

static void undo(void) {
    char path[128];
    snprintf(path, sizeof(path), "/api/sessions/%s/undo", g_sid);
    jval *r = api("POST", path, "{}");
    if (r) printf(DIM "↶ changes undone" RESET "\n");
    json_free(r);
}

static void set_field(const char *key, const char *value) {
    char path[128];
    snprintf(path, sizeof(path), "/api/sessions/%s", g_sid);
    char *b = body_of(key, value, NULL, NULL);
    json_free(api("POST", path, b));
    free(b);
    show_session();
}

// upload a file to the session; adds its name to the JSON array in *files
static void attach(const char *path, char **files) {
    size_t n;
    char *data = os_read_file(path, &n);
    if (!data) { fprintf(stderr, RED "cannot read %s" RESET "\n", path); return; }
    const char *base = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
    jw q;
    jw_init(&q);
    jw_str(&q, base);   // the name, URL-escaped by hand below
    char url[2048];
    int k = snprintf(url, sizeof(url), "%s/api/sessions/%s/files?name=", g_url, g_sid);
    for (const char *p = base; *p && k < (int)sizeof(url) - 4; p++)
        k += (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || strchr("-_.", *p)
                 ? snprintf(url + k, sizeof(url) - (size_t)k, "%c", *p)
                 : snprintf(url + k, sizeof(url) - (size_t)k, "%%%02X", (unsigned char)*p);
    hc_result res;
    int rc = hc_request("POST", url, g_auth[0] ? g_auth : NULL, data, n, NULL, NULL, NULL, &res);
    free(data);
    if (rc != 0 || res.status != 200) fprintf(stderr, RED "upload failed: %s" RESET "\n", res.err[0] ? res.err : "refused");
    else {
        char *more = malloc(strlen(*files) + q.len + 2);
        size_t l = strlen(*files);
        snprintf(more, l + q.len + 2, "%.*s%s%s]", (int)(l - 1), *files, l > 2 ? "," : "", q.buf);
        free(*files);
        *files = more;
        printf(DIM "attached %s; it goes with your next message" RESET "\n", base);
    }
    jw_free(&q);
}

static void usage(void) {
    fprintf(stderr, "usage: asterism chat [--url URL] [--key KEY] [--project NAME] [--continue] [--session ID]\n"
                    "                     [--mode manual|auto|full] [--effort none|low|medium|high] [message]\n"
                    "With a message it answers once and exits; without, it keeps the conversation going.\n"
                    "It works in the project whose folder holds the current directory, else in Chat.\n"
                    "--key: the remote key of an agent on another computer (Settings); also ASTERISM_KEY.\n");
}

int cli_main(int argc, char **argv) {
    const char *project = "", *session = NULL, *mode = NULL, *effort = NULL;
    bool cont = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1] == '-'; i++) {
        const char *a = argv[i], *v = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--continue")) cont = true;
        else if (!strcmp(a, "--help")) { usage(); return 0; }
        else if (!v) { usage(); return 1; }
        else if (!strcmp(a, "--url")) { snprintf(g_url, sizeof(g_url), "%s", v); i++; }
        else if (!strcmp(a, "--key")) { snprintf(g_auth, sizeof(g_auth), "Authorization: Bearer %s\r\n", v); i++; }
        else if (!strcmp(a, "--project")) { project = v; i++; }
        else if (!strcmp(a, "--session")) { session = v; i++; }
        else if (!strcmp(a, "--mode")) { mode = v; i++; }
        else if (!strcmp(a, "--effort")) { effort = v; i++; }
        else { usage(); return 1; }
    }
    while (*g_url && g_url[strlen(g_url) - 1] == '/') g_url[strlen(g_url) - 1] = 0;
    const char *env_key = getenv("ASTERISM_KEY");
    if (!g_auth[0] && env_key && *env_key) snprintf(g_auth, sizeof(g_auth), "Authorization: Bearer %s\r\n", env_key);
    g_tty = isatty(0);
    signal(SIGINT, on_sigint);
#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
#endif
    if (session) {
        char path[128];
        snprintf(path, sizeof(path), "/api/sessions/%s", session);
        jval *s = api("GET", path, NULL);
        if (!s) return 1;
        snprintf(g_sid, sizeof(g_sid), "%s", session);
        snprintf(g_project, sizeof(g_project), "%s", json_str(json_path(s, "session.project"), "chat"));
        json_free(s);
    } else {
        if (!pick_project(project)) return 1;
        char path[128];
        snprintf(path, sizeof(path), "/api/sessions?project=%s", g_project);
        jval *list = cont ? api("GET", path, NULL) : NULL;
        if (list && list->child) snprintf(g_sid, sizeof(g_sid), "%s", json_str(json_get(list->child, "id"), ""));
        json_free(list);
        if (!g_sid[0] && !new_session()) return 1;
    }
    if (mode) set_field("mode", mode);
    if (effort) set_field("effort", effort);
    if (i < argc) {   // one message from the command line
        size_t n = 0;
        for (int k = i; k < argc; k++) n += strlen(argv[k]) + 1;
        char *msg = calloc(1, n + 1);
        for (int k = i; k < argc; k++) { strcat(msg, argv[k]); if (k + 1 < argc) strcat(msg, " "); }
        bool ok = send_message(msg, NULL, !strncmp(msg, "/goal", 5) && (!msg[5] || msg[5] == ' '));
        free(msg);
        return ok ? 0 : 1;
    }
    printf(BOLD "⁂ asterism" RESET DIM " · /help for commands" RESET "\n");
    if (!mode && !effort) show_session();
    char *files = strdup("[]");
    char line[65536], text[262144];
    for (;;) {
        printf(BOLD "› " RESET);
        fflush(stdout);
        text[0] = 0;
        bool more = true;
        while (more && fgets(line, sizeof(line), stdin)) {   // a line ending with \ goes on
            size_t n = strcspn(line, "\n");
            line[n] = 0;
            more = n && line[n - 1] == '\\';
            if (more) line[n - 1] = '\n';
            strncat(text, line, sizeof(text) - strlen(text) - 1);
            if (more) printf("  ");
        }
        if (feof(stdin) && !text[0]) break;
        g_interrupt = 0;
        char *arg = strchr(text, ' ');
        arg = arg ? arg + 1 : text + strlen(text);
        if (!text[0]) continue;
        if (!strcmp(text, "/quit") || !strcmp(text, "/exit")) break;
        else if (!strcmp(text, "/help")) help();
        else if (!strcmp(text, "/new")) { if (new_session()) show_session(); }
        else if (!strcmp(text, "/sessions")) list_sessions();
        else if (!strncmp(text, "/use ", 5)) {
            int k = atoi(arg);
            if (k >= 1 && k <= 20 && g_listed[k - 1][0]) { snprintf(g_sid, sizeof(g_sid), "%s", g_listed[k - 1]); show_session(); }
            else printf("run /sessions first, then /use N\n");
        } else if (!strcmp(text, "/projects")) list_projects();
        else if (!strncmp(text, "/project ", 9)) { if (pick_project(arg) && new_session()) show_session(); }
        else if (!strncmp(text, "/mode", 5)) { if (*arg) set_field("mode", arg); else show_session(); }
        else if (!strncmp(text, "/effort", 7)) { if (*arg) set_field("effort", arg); else show_session(); }
        else if (!strncmp(text, "/attach ", 8)) attach(arg, &files);
        else if (!strcmp(text, "/undo")) undo();
        else if (!strncmp(text, "/goal", 5) && (!text[5] || text[5] == ' ')) send_message(text, NULL, true);
        else if (text[0] == '/' && strncmp(text, "/skill", 6)) printf("unknown command; /help lists them\n");
        else {
            send_message(text, strcmp(files, "[]") ? files : NULL, false);
            free(files);
            files = strdup("[]");
        }
    }
    free(files);
    return 0;
}
