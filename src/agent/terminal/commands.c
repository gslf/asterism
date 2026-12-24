// Send messages and manage sessions, projects and attachments.
#define _GNU_SOURCE
#include "internal.h"

bool term_send_message(const char *text, const char *files_json, bool goal) {
    char path[128];
    snprintf(path, sizeof(path), "/api/sessions/%s", terminal.sid);
    jval *s = term_api("GET", path, NULL);
    if (!s) return false;
    uint64_t seq = (uint64_t)json_num(json_get(s, "seq"), 0);
    json_free(s);
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "text", text);
    if (files_json) { jw_key(&w, "files"); jw_raw(&w, files_json); }
    jw_obj_end(&w);
    snprintf(path, sizeof(path), "/api/sessions/%s/send", terminal.sid);
    jval *r = term_api("POST", path, w.buf);
    jw_free(&w);
    if (!r) return false;
    json_free(r);
    term_follow_turn(seq, goal);
    return true;
}

/* ---------------- commands ---------------- */

void term_help(void) {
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

void term_show_session(void) {
    char path[128];
    snprintf(path, sizeof(path), "/api/sessions/%s", terminal.sid);
    jval *s = term_api("GET", path, NULL);
    if (!s) return;
    printf(DIM "session %s · %s · mode %s · effort %s · work folder %s" RESET "\n", terminal.sid,
           json_str(json_path(s, "session.title"), ""), json_str(json_path(s, "session.mode"), ""),
           json_str(json_path(s, "session.effort"), ""), json_str(json_get(s, "workdir"), ""));
    json_free(s);
}

void term_list_sessions(void) {
    char path[128];
    snprintf(path, sizeof(path), "/api/sessions?project=%s", terminal.project);
    jval *v = term_api("GET", path, NULL);
    int i = 0;
    for (const jval *s = v ? v->child : NULL; s && i < 20; s = s->next, i++) {
        snprintf(terminal.listed[i], sizeof(terminal.listed[i]), "%s", json_str(json_get(s, "id"), ""));
        printf("%2d. %s%s\n", i + 1, json_str(json_get(s, "title"), ""), !strcmp(terminal.listed[i], terminal.sid) ? "  ← current" : "");
    }
    if (!i) printf("no sessions\n");
    json_free(v);
}

// a project by name or id; "" = the one whose folder holds the current directory, else Chat
bool term_pick_project(const char *name) {
    jval *st = term_api("GET", "/api/state", NULL);
    if (!st) return false;
    char cwd[4096] = "";
    if (!getcwd(cwd, sizeof(cwd))) cwd[0] = 0;
    char *here = *cwd ? os_abspath(cwd, NULL) : strdup("");
    size_t best = 0;
    snprintf(terminal.project, sizeof(terminal.project), "chat");
    bool found = !*name;
    for (const jval *p = json_get(st, "projects") ? json_get(st, "projects")->child : NULL; p; p = p->next) {
        const char *id = json_str(json_get(p, "id"), ""), *folder = json_str(json_get(p, "folder"), "");
        if (*name && (!strcasecmp(json_str(json_get(p, "name"), ""), name) || !strcmp(id, name))) {
            snprintf(terminal.project, sizeof(terminal.project), "%s", id);
            found = true;
            break;
        }
        if (!*name && *folder && os_inside(here, folder) && strlen(folder) > best) {
            best = strlen(folder);
            snprintf(terminal.project, sizeof(terminal.project), "%s", id);
        }
    }
    free(here);
    json_free(st);
    if (!found) fprintf(stderr, RED "there is no project \"%s\"" RESET "\n", name);
    return found;
}

void term_list_projects(void) {
    jval *st = term_api("GET", "/api/state", NULL);
    for (const jval *p = st && json_get(st, "projects") ? json_get(st, "projects")->child : NULL; p; p = p->next)
        printf("• %s%s%s%s\n", json_str(json_get(p, "name"), ""), *json_str(json_get(p, "folder"), "") ? " — " : "",
               json_str(json_get(p, "folder"), ""), !strcmp(json_str(json_get(p, "id"), ""), terminal.project) ? "  ← current" : "");
    json_free(st);
}

void term_undo(void) {
    char path[128];
    snprintf(path, sizeof(path), "/api/sessions/%s/undo", terminal.sid);
    jval *r = term_api("POST", path, "{}");
    if (r) printf(DIM "↶ changes undone" RESET "\n");
    json_free(r);
}

void term_set_field(const char *key, const char *value) {
    char path[128];
    snprintf(path, sizeof(path), "/api/sessions/%s", terminal.sid);
    char *b = term_body_of(key, value, NULL, NULL);
    json_free(term_api("POST", path, b));
    free(b);
    term_show_session();
}

// upload a file to the session; adds its name to the JSON array in *files
void term_attach(const char *path, char **files) {
    size_t n;
    char *data = os_read_file(path, &n);
    if (!data) { fprintf(stderr, RED "cannot read %s" RESET "\n", path); return; }
    const char *base = strrchr(path, '/') ? strrchr(path, '/') + 1 : path;
    jw q;
    jw_init(&q);
    jw_str(&q, base);   // the name, URL-escaped by hand below
    char url[2048];
    int k = snprintf(url, sizeof(url), "%s/api/sessions/%s/files?name=", terminal.url, terminal.sid);
    for (const char *p = base; *p && k < (int)sizeof(url) - 4; p++)
        k += (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || strchr("-_.", *p)
                 ? snprintf(url + k, sizeof(url) - (size_t)k, "%c", *p)
                 : snprintf(url + k, sizeof(url) - (size_t)k, "%%%02X", (unsigned char)*p);
    hc_result res;
    int rc = hc_request("POST", url, terminal.auth[0] ? terminal.auth : NULL, data, n, NULL, NULL, NULL, &res);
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
