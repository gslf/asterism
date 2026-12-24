// Follow the event stream and handle interactive approval requests.
#define _GNU_SOURCE
#include "internal.h"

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
    if (!terminal.tty) { printf("\n" DIM "(waiting for an answer in the web UI or on Telegram)" RESET "\n"); return; }
    if (!fgets(line, sizeof(line), stdin)) line[0] = 0;
    const bool always = line[0] == 'a' || line[0] == 'A', allow = always || line[0] == 'y' || line[0] == 'Y';
    snprintf(body, sizeof(body), "{\"id\":\"%s\",\"allow\":%s,\"always\":%s}", json_str(json_get(e, "id"), ""),
             allow ? "true" : "false", always ? "true" : "false");
    char path[128];
    snprintf(path, sizeof(path), "/api/sessions/%s/approve", terminal.sid);
    json_free(term_api("POST", path, body));
}

// a question of the model: its options numbered; a number picks one, other text is the answer as it is
static void answer_question(const jval *e) {
    printf(YELLOW "? %s" RESET "\n", json_str(json_get(e, "text"), ""));
    int k = 0;
    const jval *opts = json_get(e, "options");
    for (const jval *o = opts ? opts->child : NULL; o; o = o->next) printf("  %d. %s\n", ++k, json_str(o, ""));
    if (!terminal.tty) { printf(DIM "(waiting for an answer in the web UI or on Telegram)" RESET "\n"); return; }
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
    snprintf(path, sizeof(path), "/api/sessions/%s/answer", terminal.sid);
    json_free(term_api("POST", path, w.buf));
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
void term_follow_turn(uint64_t seq, bool goal) {
    follow f = {.seq = seq, .goal = goal};
    for (;;) {
        char url[1024];
        snprintf(url, sizeof(url), "%s/api/events?session=%s&after=%llu", terminal.url, terminal.sid, (unsigned long long)f.seq);
        hc_result res;
        hc_request("GET", url, terminal.auth[0] ? terminal.auth : NULL, NULL, 0, on_bytes, &f, &terminal.interrupt, &res);
        sse_free(&f.sse);
        if (f.done) break;
        if (terminal.interrupt) {
            terminal.interrupt = 0;
            to_mode(&f, 0);
            printf(YELLOW "stopping…" RESET "\n");
            char path[128];
            snprintf(path, sizeof(path), "/api/sessions/%s/stop", terminal.sid);
            json_free(term_api("POST", path, "{}"));
            continue;
        }
        if (res.err[0]) { fprintf(stderr, RED "lost the connection: %s" RESET "\n", res.err); break; }
    }
    to_mode(&f, 0);
}
