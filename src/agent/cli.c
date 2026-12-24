// Read input and dispatch commands. A second interrupt exits the client.
#define _GNU_SOURCE
#include "terminal/internal.h"

terminal_state terminal = { .url = "http://127.0.0.1:8080" };

static void on_sigint(int s) {
    (void)s;
    if (terminal.interrupt) _exit(130);   // the second Ctrl+C leaves at once
    terminal.interrupt = 1;
}

// GET or POST to the agent API; the parsed answer, or NULL (with a message printed) on failure.
jval *term_api(const char *method, const char *path, const char *body) {
    char url[1024];
    snprintf(url, sizeof(url), "%s%s", terminal.url, path);
    hc_result res;
    char *text = hc_fetch(method, url, terminal.auth[0] ? terminal.auth : NULL, body, &res);
    if (!text) {
        fprintf(stderr, RED "cannot reach ⁂ asterism at %s (%s). Start it with: asterism serve" RESET "\n", terminal.url, res.err);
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

char *term_body_of(const char *k1, const char *v1, const char *k2, const char *v2) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    if (k1) jw_kstr(&w, k1, v1);
    if (k2) jw_kstr(&w, k2, v2);
    jw_obj_end(&w);
    return w.buf;
}

static bool new_session(void) {
    char *b = term_body_of("project", terminal.project, NULL, NULL);
    jval *v = term_api("POST", "/api/sessions", b);
    free(b);
    if (!v) return false;
    snprintf(terminal.sid, sizeof(terminal.sid), "%s", json_str(json_path(v, "session.id"), ""));
    json_free(v);
    return terminal.sid[0] != 0;
}

/* ---------------- following a turn ---------------- */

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
        else if (!strcmp(a, "--url")) { snprintf(terminal.url, sizeof(terminal.url), "%s", v); i++; }
        else if (!strcmp(a, "--key")) { snprintf(terminal.auth, sizeof(terminal.auth), "Authorization: Bearer %s\r\n", v); i++; }
        else if (!strcmp(a, "--project")) { project = v; i++; }
        else if (!strcmp(a, "--session")) { session = v; i++; }
        else if (!strcmp(a, "--mode")) { mode = v; i++; }
        else if (!strcmp(a, "--effort")) { effort = v; i++; }
        else { usage(); return 1; }
    }
    while (*terminal.url && terminal.url[strlen(terminal.url) - 1] == '/') terminal.url[strlen(terminal.url) - 1] = 0;
    const char *env_key = getenv("ASTERISM_KEY");
    if (!terminal.auth[0] && env_key && *env_key) snprintf(terminal.auth, sizeof(terminal.auth), "Authorization: Bearer %s\r\n", env_key);
    terminal.tty = isatty(0);
    signal(SIGINT, on_sigint);
#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
#endif
    if (session) {
        char path[128];
        snprintf(path, sizeof(path), "/api/sessions/%s", session);
        jval *s = term_api("GET", path, NULL);
        if (!s) return 1;
        snprintf(terminal.sid, sizeof(terminal.sid), "%s", session);
        snprintf(terminal.project, sizeof(terminal.project), "%s", json_str(json_path(s, "session.project"), "chat"));
        json_free(s);
    } else {
        if (!term_pick_project(project)) return 1;
        char path[128];
        snprintf(path, sizeof(path), "/api/sessions?project=%s", terminal.project);
        jval *list = cont ? term_api("GET", path, NULL) : NULL;
        if (list && list->child) snprintf(terminal.sid, sizeof(terminal.sid), "%s", json_str(json_get(list->child, "id"), ""));
        json_free(list);
        if (!terminal.sid[0] && !new_session()) return 1;
    }
    if (mode) term_set_field("mode", mode);
    if (effort) term_set_field("effort", effort);
    if (i < argc) {   // one message from the command line
        size_t n = 0;
        for (int k = i; k < argc; k++) n += strlen(argv[k]) + 1;
        char *msg = calloc(1, n + 1);
        for (int k = i; k < argc; k++) { strcat(msg, argv[k]); if (k + 1 < argc) strcat(msg, " "); }
        bool ok = term_send_message(msg, NULL, !strncmp(msg, "/goal", 5) && (!msg[5] || msg[5] == ' '));
        free(msg);
        return ok ? 0 : 1;
    }
    printf(BOLD "⁂ asterism" RESET DIM " · /help for commands" RESET "\n");
    if (!mode && !effort) term_show_session();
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
        terminal.interrupt = 0;
        char *arg = strchr(text, ' ');
        arg = arg ? arg + 1 : text + strlen(text);
        if (!text[0]) continue;
        if (!strcmp(text, "/quit") || !strcmp(text, "/exit")) break;
        else if (!strcmp(text, "/help")) term_help();
        else if (!strcmp(text, "/new")) { if (new_session()) term_show_session(); }
        else if (!strcmp(text, "/sessions")) term_list_sessions();
        else if (!strncmp(text, "/use ", 5)) {
            int k = atoi(arg);
            if (k >= 1 && k <= 20 && terminal.listed[k - 1][0]) { snprintf(terminal.sid, sizeof(terminal.sid), "%s", terminal.listed[k - 1]); term_show_session(); }
            else printf("run /sessions first, then /use N\n");
        } else if (!strcmp(text, "/projects")) term_list_projects();
        else if (!strncmp(text, "/project ", 9)) { if (term_pick_project(arg) && new_session()) term_show_session(); }
        else if (!strncmp(text, "/mode", 5)) { if (*arg) term_set_field("mode", arg); else term_show_session(); }
        else if (!strncmp(text, "/effort", 7)) { if (*arg) term_set_field("effort", arg); else term_show_session(); }
        else if (!strncmp(text, "/attach ", 8)) term_attach(arg, &files);
        else if (!strcmp(text, "/undo")) term_undo();
        else if (!strncmp(text, "/goal", 5) && (!text[5] || text[5] == ' ')) term_send_message(text, NULL, true);
        else if (text[0] == '/' && strncmp(text, "/skill", 6)) printf("unknown command; /help lists them\n");
        else {
            term_send_message(text, strcmp(files, "[]") ? files : NULL, false);
            free(files);
            files = strdup("[]");
        }
    }
    free(files);
    return 0;
}
