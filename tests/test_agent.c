// Unit tests of the agent: schedules, paths, running programs, the tools and their permission check, the store,
// the event ring, the SSE parser and asters. Everything runs in a temporary folder; no model, no network.
//   make tests/test_agent && ./tests/test_agent
#define _GNU_SOURCE
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "../src/agent/allow.h"
#include "../src/agent/projects.h"
#include "../src/agent/asters.h"
#include "../src/agent/diary.h"
#include "../src/agent/memory.h"
#include "../src/agent/skills.h"
#include "../src/agent/events.h"
#include "../src/agent/hclient.h"
#include "../src/agent/jobs.h"
#include "../src/agent/run.h"
#include "../src/agent/os.h"
#include "../src/agent/prompt.h"
#include "../src/agent/sandbox.h"
#include "../src/agent/schedule.h"
#include "../src/agent/store.h"
#include "../src/agent/tools/tools.h"
#include "../src/agent/undo.h"

static int g_run, g_failed;

#define CHECK(cond)                                                              \
    do {                                                                         \
        g_run++;                                                                 \
        if (!(cond)) { g_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
    } while (0)

// CHECK that `text` contains `part`, and show the text when it does not
#define HAS(text, part)                                                                              \
    do {                                                                                             \
        const char *t_ = (text);                                                                     \
        g_run++;                                                                                     \
        if (!t_ || !strstr(t_, (part))) {                                                            \
            g_failed++;                                                                              \
            printf("  FAIL %s:%d: \"%s\" not in:\n%s\n", __FILE__, __LINE__, (part), t_ ? t_ : "(null)"); \
        }                                                                                            \
    } while (0)

static char g_tmp[2048];   // the test's temporary folder

static char *tmp_path(const char *name) {
    static char p[8][4096];
    static int k;
    char *out = p[k++ % 8];
    snprintf(out, 4096, "%s/%s", g_tmp, name);
    return out;
}

static double now_s(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

// ---------------------------------------------------------------------------------------------------- schedules

static void test_schedule(void) {
    puts("schedule");
    schedule s;
    char err[256];
    struct { const char *text; int every, days, minute; } good[] = {
        {"every 30m", 30, 0, 0},           {"every 2h", 120, 0, 0},
        {"every 1d", 1440, 0, 0},          {"every hour", 60, 0, 0},
        {"every 30 minutes", 30, 0, 0},    {"Every 3 Hours", 180, 0, 0},
        {"every day at 08:00", 0, 0x7f, 480},       {"every weekday at 18:30", 0, 0x3e, 1110},
        {"every weekend at 10", 0, 0x41, 600},      {"every mon,fri at 9:15", 0, 0x22, 555},
        {"every Monday and Friday at 09:30", 0, 0x22, 570},
    };
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); i++) {
        bool ok = sched_parse(good[i].text, &s, err, sizeof(err));
        CHECK(ok);
        if (ok && (s.every_min != good[i].every || s.days != good[i].days || s.minute != good[i].minute))
            printf("  FAIL \"%s\" read as every=%d days=%#x minute=%d\n", good[i].text, s.every_min, s.days, s.minute),
                g_failed++;
    }
    const char *bad[] = {"daily", "every", "every 0m", "every 5x", "every day at 25:00", "every day at 10:61",
                         "every blursday at 10:00", "every day 10:00", "every 2h at 10:00", "", "at 10:00"};
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CHECK(!sched_parse(bad[i], &s, err, sizeof(err)));
        HAS(err, "examples");
    }

    // next runs, in UTC; 2024-01-01 00:00 UTC was a Monday
    setenv("TZ", "UTC", 1);
    tzset();
    const double mon = 1704067200, H = 3600, D = 86400;
    sched_parse("every 30m", &s, err, sizeof(err));
    CHECK(sched_next(&s, mon) == mon + 1800);
    sched_parse("every day at 08:00", &s, err, sizeof(err));
    CHECK(sched_next(&s, mon) == mon + 8 * H);
    CHECK(sched_next(&s, mon + 8 * H) == mon + D + 8 * H);   // strictly after
    sched_parse("every weekday at 18:00", &s, err, sizeof(err));
    CHECK(sched_next(&s, mon + 4 * D + 19 * H) == mon + 7 * D + 18 * H);   // Friday evening -> Monday
    sched_parse("every weekend at 10:00", &s, err, sizeof(err));
    CHECK(sched_next(&s, mon) == mon + 5 * D + 10 * H);                    // Saturday
    sched_parse("every sun at 0:00", &s, err, sizeof(err));
    CHECK(sched_next(&s, mon) == mon + 6 * D);
    unsetenv("TZ");
    tzset();
}

// ---------------------------------------------------------------------------------------------------- paths, glob, html

static void test_paths(void) {
    puts("paths");
    char *p = os_abspath("a/../b/./c//d", g_tmp);
    CHECK(!strcmp(p, tmp_path("b/c/d")));
    free(p);
    p = os_abspath("~/x", "/");
    char want[4096];
    snprintf(want, sizeof(want), "%s/x", os_home());
    CHECK(!strcmp(p, want));
    free(p);
    p = os_abspath("/../..", "/x");
    CHECK(!strcmp(p, "/"));
    free(p);
    CHECK(os_inside("/a/b", "/a"));
    CHECK(os_inside("/a", "/a"));
    CHECK(!os_inside("/ab", "/a"));
    CHECK(!os_inside("/a", "/a/b"));
    CHECK(os_inside("/a/b", "/"));

    // a link inside a folder that points out of it resolves to where it points
    os_mkdirs(tmp_path("p/in"));
    symlink("/etc", tmp_path("p/in/out"));
    p = os_abspath("out/passwd", tmp_path("p/in"));
    CHECK(!strcmp(p, "/etc/passwd"));
    free(p);

    puts("glob");
    CHECK(glob_match("*.c", "main.c"));
    CHECK(!glob_match("*.c", "main.h"));
    CHECK(!glob_match("*.c", "src/main.c"));     // '*' stays inside one name
    CHECK(glob_match("src/*.c", "src/a.c"));
    CHECK(!glob_match("src/*.c", "src/x/a.c"));
    CHECK(glob_match("**/*.c", "a/b/c.c"));
    CHECK(glob_match("**/*.c", "c.c"));          // "**/" also matches no folder
    CHECK(glob_match("src/**", "src/a/b"));
    CHECK(glob_match("?.c", "a.c"));
    CHECK(!glob_match("?.c", "ab.c"));
    CHECK(glob_match("", ""));

    puts("html");
    char *t = html_to_text("<html><head><style>p{}</style><script>var x=1;</script></head><body>"
                           "<h1>Title</h1><p>Hello &amp;   <b>world</b>&#33;</p><ul><li>one</li><li>two</li></ul>"
                           "<!-- hidden --></body></html>");
    HAS(t, "Title");
    HAS(t, "Hello & world!");
    HAS(t, "- one");
    HAS(t, "- two");
    CHECK(!strstr(t, "var x"));
    CHECK(!strstr(t, "hidden"));
    CHECK(!strstr(t, "p{}"));
    free(t);
}

// ---------------------------------------------------------------------------------------------------- running programs

typedef struct { volatile int *flag; int after_ms; } canceller;

static void *cancel_later(void *ud) {
    canceller *c = ud;
    os_sleep_ms(c->after_ms);
    *c->flag = 1;
    return NULL;
}

static void test_run(void) {
    puts("os_run");
    os_result r;
    char *echo[] = {"sh", "-c", "echo out; echo err >&2; exit 3", NULL};
    CHECK(os_run(echo, g_tmp, NULL, 0, 10, 1 << 20, NULL, &r) == 0);
    CHECK(r.status == 3 && !r.timed_out && !r.cancelled);
    HAS(r.out, "out");
    HAS(r.out, "err");
    os_result_free(&r);

    char *pwd[] = {"pwd", NULL};
    os_run(pwd, g_tmp, NULL, 0, 10, 1 << 20, NULL, &r);
    HAS(r.out, g_tmp);
    os_result_free(&r);

    char *cat[] = {"cat", NULL};
    os_run(cat, NULL, "hello stdin", 11, 10, 1 << 20, NULL, &r);
    CHECK(r.status == 0 && !strcmp(r.out, "hello stdin"));
    os_result_free(&r);

    char *big[] = {"sh", "-c", "head -c 100000 /dev/zero | tr '\\0' x", NULL};
    os_run(big, NULL, NULL, 0, 10, 1000, NULL, &r);
    CHECK(r.truncated && r.out_len == 1000);
    os_result_free(&r);

    double t0 = now_s();
    char *slow[] = {"sh", "-c", "sleep 20", NULL};
    os_run(slow, NULL, NULL, 0, 0.5, 1 << 20, NULL, &r);
    CHECK(r.timed_out && now_s() - t0 < 4);
    os_result_free(&r);

    volatile int stop = 0;
    canceller c = {&stop, 300};
    pthread_t th;
    pthread_create(&th, NULL, cancel_later, &c);
    t0 = now_s();
    os_run(slow, NULL, NULL, 0, 60, 1 << 20, &stop, &r);
    pthread_join(th, NULL);
    CHECK(r.cancelled && now_s() - t0 < 4);
    os_result_free(&r);

    // a program that leaves a child holding the output open: the run ends soon after the program itself
    t0 = now_s();
    char *bg[] = {"sh", "-c", "sleep 30 & echo started", NULL};
    os_run(bg, NULL, NULL, 0, 60, 1 << 20, NULL, &r);
    CHECK(r.status == 0 && now_s() - t0 < 4);
    HAS(r.out, "started");
    os_result_free(&r);

    char *none[] = {"no-such-program-asterism", NULL};
    CHECK(os_run(none, NULL, NULL, 0, 5, 1 << 20, NULL, &r) != 0 || r.status != 0);
    os_result_free(&r);
}

// ---------------------------------------------------------------------------------------------------- tools

static tool_ctx g_ctx;

// run a tool with arguments written as printf; returns the result (malloc'ed) and sets *ok
static char *call(bool *ok, const char *name, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static char *call(bool *ok, const char *name, const char *fmt, ...) {
    char args[8192];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(args, sizeof(args), fmt, ap);
    va_end(ap);
    *ok = false;
    return tool_run(name, args, &g_ctx, ok);
}

static void test_tools(void) {
    puts("tools");
    static char work[4096], files[4096];
    snprintf(work, sizeof(work), "%s", tmp_path("work"));
    snprintf(files, sizeof(files), "%s", tmp_path("files"));
    os_mkdirs(work);
    os_mkdirs(files);
    g_ctx = (tool_ctx){.workdir = work, .files_dir = files, .session = "s1", .project = "chat"};
    bool ok;
    char *r;

    r = call(&ok, "write_file", "{\"path\":\"src/a.txt\",\"content\":\"one\\ntwo\\nthree\\n\"}");
    CHECK(ok);
    HAS(r, "created");
    free(r);
    r = call(&ok, "read_file", "{\"path\":\"src/a.txt\"}");
    CHECK(ok);
    HAS(r, "     2| two");
    HAS(r, "(3 lines)");
    free(r);
    // keys and passwords: no tool reads, lists or changes them, in any mode
    char *home = strdup(tmp_path("home"));
    os_mkdirs(tmp_path("home/.ssh"));
    os_write_file(tmp_path("home/.ssh/id_ed25519"), "SECRET-KEY\n", 11);
    os_write_file(tmp_path("home/notes.txt"), "SECRET-KEY is not here\n", 23);
    const char *old_home = getenv("HOME");
    char *saved_home = old_home ? strdup(old_home) : NULL;
    setenv("HOME", home, 1);
    char *args = tool_printf("{\"path\":\"%s/.ssh/id_ed25519\"}", home);
    r = call(&ok, "read_file", args);
    CHECK(!ok);
    HAS(r, "holds keys or passwords");
    free(r);
    free(args);
    args = tool_printf("{\"from\":\"%s/notes.txt\",\"to\":\"%s/.ssh/notes.txt\"}", home, home);
    r = call(&ok, "move_path", args);
    CHECK(!ok && os_exists(tmp_path("home/notes.txt")));
    free(r);
    free(args);
    args = tool_printf("{\"pattern\":\"SECRET\",\"path\":\"%s\"}", home);
    r = call(&ok, "search_text", args);
    HAS(r, "notes.txt");
    CHECK(!strstr(r, "id_ed25519"));
    free(r);
    free(args);
    if (saved_home) setenv("HOME", saved_home, 1);
    else unsetenv("HOME");
    free(saved_home);
    free(home);
    r = call(&ok, "read_file", "{\"path\":\"src/a.txt\",\"offset\":2,\"limit\":1}");
    HAS(r, "     2| two");
    CHECK(!strstr(r, "three"));
    HAS(r, "[more: read on with offset=3]");
    free(r);
    // without limit a long file stops near 4 KB; with limit it shows what was asked
    {
        char *rows = malloc(150 * 64 + 1);
        size_t n = 0;
        for (int i = 1; i <= 150; i++) n += (size_t)sprintf(rows + n, "%d,2026-01-%02d,widget,%d.50,North\n", i, i % 28 + 1, i * 7);
        os_write_file(tmp_path("work/rows.csv"), rows, n);
        free(rows);
        r = call(&ok, "read_file", "{\"path\":\"rows.csv\"}");
        CHECK(ok && strlen(r) < 4096 + 400);
        HAS(r, "[more: read on with offset=");
        free(r);
        r = call(&ok, "read_file", "{\"path\":\"rows.csv\",\"limit\":150}");
        HAS(r, "   150| 150,");
        free(r);
    }

    r = call(&ok, "edit_file", "{\"path\":\"src/a.txt\",\"old_text\":\"two\",\"new_text\":\"TWO\"}");
    CHECK(ok);
    HAS(r, "TWO");
    free(r);
    r = call(&ok, "edit_file", "{\"path\":\"src/a.txt\",\"old_text\":\"missing\",\"new_text\":\"x\"}");
    CHECK(!ok);
    HAS(r, "not found");
    free(r);
    free(call(&ok, "write_file", "{\"path\":\"b.txt\",\"content\":\"x x x\"}"));
    CHECK(ok);
    r = call(&ok, "edit_file", "{\"path\":\"b.txt\",\"old_text\":\"x\",\"new_text\":\"y\"}");
    CHECK(!ok);
    HAS(r, "3 times");
    free(r);
    r = call(&ok, "edit_file", "{\"path\":\"b.txt\",\"old_text\":\"x\",\"new_text\":\"y\",\"replace_all\":true}");
    CHECK(ok);
    free(r);
    char *text = os_read_file(tmp_path("work/b.txt"), NULL);
    CHECK(text && !strcmp(text, "y y y"));
    free(text);

    os_write_file(tmp_path("work/bin.dat"), "a\0b", 3);
    r = call(&ok, "read_file", "{\"path\":\"bin.dat\"}");
    HAS(r, "binary");
    free(r);

    r = call(&ok, "list_files", "{}");
    CHECK(ok);
    HAS(r, "src/");
    HAS(r, "  a.txt");
    free(r);
    r = call(&ok, "list_files", "{\"pattern\":\"*.txt\"}");
    HAS(r, "src/a.txt");
    HAS(r, "b.txt");
    free(r);

    r = call(&ok, "search_text", "{\"pattern\":\"T[A-Z]O\"}");
    CHECK(ok);
    HAS(r, "src/a.txt:2: TWO");
    free(r);
    r = call(&ok, "search_text", "{\"pattern\":\"two\",\"ignore_case\":true,\"glob\":\"*.md\"}");
    HAS(r, "no match");
    free(r);
    r = call(&ok, "search_text", "{\"pattern\":\"(\"}");
    CHECK(!ok);
    free(r);
    r = call(&ok, "search_text", "{\"pattern\":\"x\",\"path\":\"nowhere\"}");
    CHECK(!ok);
    HAS(r, "does not exist");
    free(r);

    r = call(&ok, "move_path", "{\"from\":\"b.txt\",\"to\":\"src/a.txt\"}");
    CHECK(!ok);
    HAS(r, "already exists");
    free(r);
    r = call(&ok, "move_path", "{\"from\":\"b.txt\",\"to\":\"c.txt\"}");
    CHECK(ok && os_exists(tmp_path("work/c.txt")) && !os_exists(tmp_path("work/b.txt")));
    free(r);
    r = call(&ok, "delete_path", "{\"path\":\".\"}");
    CHECK(!ok);
    HAS(r, "refusing");
    free(r);
    r = call(&ok, "delete_path", "{\"path\":\"src\"}");
    CHECK(ok && !os_exists(tmp_path("work/src")));
    free(r);

    r = call(&ok, "run_command", "{\"command\":\"pwd; echo hi\"}");
    CHECK(ok);
    HAS(r, work);
    HAS(r, "exit code 0");
    free(r);
    if (os_exists("/bin/bash")) {
        r = call(&ok, "run_command", "{\"command\":\"(exit 2) 2>&1 | tail -30\"}");
        CHECK(!ok);
        HAS(r, "exit code 2");
        free(r);
    }
    if (os_exists("/usr/bin/python3")) {
        r = call(&ok, "test_terminal", "{\"command\":\"cat\",\"send\":\"hello\",\"expect\":\"hello\"}");
        CHECK(ok);
        HAS(r, "PASS: command displayed 'hello'");
        free(r);
        r = call(&ok, "test_terminal", "{\"command\":\"sh -c 'read x'\",\"send\":\"hello\",\"expect\":\"hello\"}");
        CHECK(!ok);   // the terminal's own echo cannot pass the check
        HAS(r, "exited");
        free(r);
        r = call(&ok, "test_terminal",
                 "{\"command\":\"sh -c 'read x; echo diagnostic; for i in $(seq 1 24); do printf "
                 "\\\"|%%78s|\\\\n\\\" x; done'\",\"send\":\"hello\",\"expect\":\"missing\"}");
        CHECK(!ok);
        HAS(r, "diagnostic");
        free(r);
        r = call(&ok, "test_terminal",
                 "{\"command\":\"sh -c 'printf \\\"\\\\033[?1049h\\\\033[H\\\"; seq 24; read x; echo ready'\","
                 "\"send\":\"go\",\"expect\":\"ready\"}");
        CHECK(ok);
        HAS(r, "scroll the title");
        HAS(r, "PASS: command");
        free(r);
        r = call(&ok, "run_command", "{\"command\":\"mkfifo left right\"}");
        CHECK(ok);
        free(r);
        r = call(&ok, "test_terminal",
                 "{\"command\":\"sh -c 'read x; echo $x > left; cat right'\","
                 "\"peer\":\"sh -c 'cat left; read x; echo $x > right; sleep 2'\","
                 "\"send\":\"alpha\",\"reply\":\"beta\"}");
        CHECK(ok);
        HAS(r, "PASS: peer displayed 'alpha'");
        HAS(r, "PASS: command displayed 'beta'");
        free(r);
    }
    r = call(&ok, "run_command", "{\"command\":\"exit 3\"}");
    CHECK(!ok);
    HAS(r, "exit code 3");
    free(r);
    r = call(&ok, "run_command", "{\"command\":\"sleep 10\",\"timeout\":1}");
    CHECK(!ok);
    HAS(r, "timeout");
    free(r);

    r = call(&ok, "no_such_tool", "{}");
    CHECK(!ok);
    free(r);
    r = call(&ok, "read_file", "{not json");
    CHECK(!ok);
    free(r);
    r = call(&ok, "read_file", "{}");
    CHECK(!ok);
    free(r);

    r = call(&ok, "web", "{\"action\":\"fetch\",\"url\":\"file:///etc/passwd\"}");
    CHECK(!ok);
    HAS(r, "http");
    free(r);

    char *all = tools_json(false);
    jval *v = json_parse(all, strlen(all), NULL, 0);
    CHECK(v && v->type == JARR && v->len == 17u + os_exists("/usr/bin/python3") + test_ui_available(NULL));
    for (size_t i = 0; v && i < v->len; i++) {
        const char *name = json_str(json_path(json_at(v, i), "function.name"), "");
        CHECK(tool_find(name) != NULL);
        CHECK(json_path(json_at(v, i), "function.parameters") != NULL);
    }
    json_free(v);
    free(all);

    // Every advertised tool and argument must survive the shorter local format.
    all = tools_json(true);
    v = json_parse(all, strlen(all), NULL, 0);
    char *system = prompt_system(all);
    CHECK(v && v->type == JARR && v->len == 17u + os_exists("/usr/bin/python3") + test_ui_available(NULL));
    CHECK(strlen(system) < strlen(all) / 2);
    HAS(system, "plan(steps:[{step,status:pending|in_progress|completed}])");
    HAS(system, "read_file(path,offset?:int,limit?:int)");
    HAS(system, "skill(action:use|create|list,name?");
    CHECK(!!strstr(system, "outside_sandbox?:bool") == sandbox_ready());
    CHECK(!!strstr(system, "test_ui(") == test_ui_available(NULL));
    for (size_t i = 0; v && i < v->len; i++) {
        const jval *fn = json_get(json_at(v, i), "function");
        const char *name = json_str(json_get(fn, "name"), "");
        char *start = tool_printf("\n%s(", name);
        const char *line = strstr(system, start);
        CHECK(line != NULL);
        const jval *props = json_path(fn, "parameters.properties");
        for (const jval *arg = props ? props->child : NULL; arg && line; arg = arg->next) {
            const char *key = strstr(line + strlen(start), arg->key);
            CHECK(key && key < strchr(line + 1, '\n'));
        }
        free(start);
    }
    free(system);
    json_free(v);
    free(all);

    char err[64];
    jval *a = json_parse("{\"command\":\"make test\"}", 23, err, sizeof(err));
    r = tool_summary("run_command", a);
    CHECK(!strcmp(r, "run_command: make test"));
    free(r);
    json_free(a);
}

// ---------------------------------------------------------------------------------------------------- permissions

static tool_risk risk(const char *name, const char *args) {
    jval *a = json_parse(args, strlen(args), NULL, 0);
    tool_risk r = tool_risk_of(tool_find(name), &g_ctx, a);
    json_free(a);
    return r;
}

static void test_permissions(void) {
    puts("permissions");
    CHECK(risk("read_file", "{\"path\":\"/etc/passwd\"}") == RISK_READ);
    CHECK(risk("list_files", "{\"path\":\"/\"}") == RISK_READ);
    CHECK(risk("search_text", "{\"pattern\":\"x\"}") == RISK_READ);
    CHECK(risk("notify", "{\"text\":\"x\"}") == RISK_READ);
    CHECK(risk("write_file", "{\"path\":\"x.txt\"}") == RISK_WRITE);
    CHECK(risk("edit_file", "{\"path\":\"deep/x.txt\"}") == RISK_WRITE);
    char args[8192];
    snprintf(args, sizeof(args), "{\"path\":\"%s/out.txt\"}", g_ctx.files_dir);
    CHECK(risk("write_file", args) == RISK_WRITE);                      // the session's files folder
    CHECK(risk("write_file", "{\"path\":\"/tmp/x.txt\"}") == RISK_EXEC);  // outside both folders
    CHECK(risk("write_file", "{\"path\":\"../x.txt\"}") == RISK_EXEC);
    CHECK(risk("move_path", "{\"from\":\"a\",\"to\":\"b\"}") == RISK_WRITE);
    CHECK(risk("move_path", "{\"from\":\"a\",\"to\":\"/tmp/b\"}") == RISK_EXEC);
    CHECK(risk("delete_path", "{\"path\":\"a\"}") == RISK_EXEC);
    CHECK(risk("test_terminal", "{\"command\":\"ls\"}") == (sandbox_ready() ? RISK_WRITE : RISK_EXEC));
    CHECK(risk("run_command", "{\"command\":\"ls\"}") == RISK_READ);   // the judge: it only reads
    CHECK(risk("run_command", "{\"command\":\"make\"}") == (sandbox_ready() ? RISK_WRITE : RISK_EXEC));
    CHECK(risk("run_command", "{\"command\":\"make\",\"outside_sandbox\":true}") == RISK_EXEC);
    CHECK(risk("web", "{\"action\":\"fetch\",\"url\":\"http://x\"}") == RISK_EXEC);
    CHECK(risk("web", "{\"action\":\"search\",\"query\":\"x\"}") == RISK_EXEC);
    CHECK(risk("web", "{\"action\":\"render\",\"url\":\"site/index.html\"}") == RISK_READ);
    CHECK(risk("web", "{\"action\":\"screenshot\",\"url\":\"file:///etc/passwd\"}") == RISK_EXEC);
    CHECK(risk("asters", "{\"action\":\"list\"}") == RISK_READ);
    CHECK(risk("asters", "{\"action\":\"create\"}") == RISK_EXEC);
    CHECK(risk("asters", "{\"action\":\"delete\"}") == RISK_EXEC);
    CHECK(risk("plan", "{\"steps\":[]}") == RISK_NONE);

    // a link in the work folder that leads out of it does not make a write safe
    symlink("/tmp", tmp_path("work/escape"));
    CHECK(risk("write_file", "{\"path\":\"escape/x.txt\"}") == RISK_EXEC);

    const char *modes[] = {"manual", "auto", "full", "bogus"};
    // RISK_NONE, READ, WRITE, EXEC
    const bool need[4][4] = {{false, true, true, true}, {false, false, false, true}, {false, false, false, false},
                             {false, true, true, true}};
    for (int m = 0; m < 4; m++)
        for (int k = 0; k < 4; k++) CHECK(tool_needs_ok(modes[m], (tool_risk)k) == need[m][k]);
}

// The command judge: what only reads runs without asking in auto mode.
static void test_judge(void) {
    puts("judge");
    static const char *const READS[] = {
        "ls", "ls -la src", "cat a.txt", "grep -rn TODO .", "grep -n '^\\[' settings.ini | head -100",
        "wc -l app.log && grep -c E42 app.log && grep E42 app.log | head",
        "cut -c1-10 app.log | sort -u | head -20 && echo --- && cut -c12-13 app.log | sort | uniq -c",
        "grep -E '^2026-11-30T10:' app.log | grep -oE 'err=[A-Z0-9]+' | sort | uniq -c",
        "grep -c \"err=E42($|[^0-9])\" app.log", "find . -type f -name '*.c' | sort", "head -20 src/*.c",
        "sed -n '10,20p' a.txt", "sed -n '/start/,/end/p' a.txt", "sed 's/a/b/g' a.txt", "git status", "git log --oneline -5",
        "git diff HEAD~1 -- src", "git -C src log", "git branch -a", "awk -F, '{print $2}' data.csv | sort -n",
        "awk '$1>=604' a.txt", "jq '.items[0]' data.json", "diff a.txt b.txt", "cd src && ls && cat main.c",
        "test -f a.txt && echo yes", "ls 2>/dev/null; echo done >/dev/null 2>&1", "cat < a.txt", "date +%F",
        "stat -c %s a.txt", "du -sh .", "tail -n 5 log.txt", "command -v gcc", "rg --files src",
    };
    static const char *const ASKS[] = {
        "rm a.txt", "make", "python3 x.py", "cat /etc/passwd", "cat ~/.ssh/id_ed25519", "ls ..", "cd .. && ls",
        "grep -r x /etc", "echo hi > a.txt", "cat a.txt | tee b.txt", "sed -i 's/a/b/' a.txt", "sed 's/a/b/w out' a.txt",
        "sed '1e date' a.txt", "find . -delete", "find . -exec rm {} \\;", "git commit -m x", "git push", "git branch x",
        "git tag v1", "git -c core.pager=sh log", "git diff --output=x", "sort -o out a.txt", "awk '{print > \"x\"}' a.txt",
        "awk '{system(\"rm x\")}' a.txt", "cat $HOME/x", "cat `which ls`", "echo $(id)", "ls &", "(ls)", "ls | sh",
        "xargs rm < list", "curl http://x", "VAR=1 ls", "./ls", "cat <<EOF\nx\nEOF", "uniq a.txt b.txt", "xxd -r a b",
        "tree -o out", "date -s 10:00", "cat a.txt > /tmp/x", "ls /", "rg --pre sh x", "bash -c ls", "env",
    };
    for (size_t i = 0; i < sizeof(READS) / sizeof(READS[0]); i++) {
        const bool r = judge_reads_only(&g_ctx, READS[i]);
        if (!r) printf("  judge should allow: %s\n", READS[i]);
        CHECK(r);
    }
    for (size_t i = 0; i < sizeof(ASKS) / sizeof(ASKS[0]); i++) {
        const bool r = judge_reads_only(&g_ctx, ASKS[i]);
        if (r) printf("  judge should ask: %s\n", ASKS[i]);
        CHECK(!r);
    }
}

// The sandbox: writes only in the work and files folders, no network, keys hidden.
static void test_interfaces(void) {
    puts("isolated UI tests");
    bool ok;
    char *r = call(&ok, "test_ui", "{\"kind\":\"invalid\",\"steps\":[\"key:a\"]}");
    CHECK(!ok);
    free(r);
    if (test_ui_available("web")) {
        const char *html = "<canvas></canvas><script>let active=false;onkeydown=e=>active=e.code==='Space';"
                           "onkeyup=e=>{if(e.code==='KeyP')document.title='paused'};"
                           "ontouchstart=()=>document.title=active?'restarted':'bad';</script>";
        CHECK(os_write_file(tmp_path("work/demo.html"), html, strlen(html)));
        char *shot = NULL;
        g_ctx.picture = &shot;
        r = call(&ok, "test_ui", "{\"path\":\"demo.html\",\"screenshot\":true,\"steps\":[\"key:Space\","
                 "\"assert:active\",\"tap:canvas\",\"assert:document.title==='restarted'\","
                 "\"key:KeyP\",\"assert:document.title==='paused'\"]}");
        HAS(r, "3 inputs, 3 checks");
        HAS(r, "Touch gestures: 1");
        CHECK(ok && shot && tool_picture_kind(shot));
        free(shot);
        g_ctx.picture = NULL;
        free(r);
        r = call(&ok, "test_ui", "{\"path\":\"demo.html\",\"steps\":[\"assert:!active\",\"key:Space\"]}");
        CHECK(!ok);
        HAS(r, "end with an assertion");
        free(r);
        html = "<script>throw Error('broken game')</script><p>Ready</p>";
        CHECK(os_write_file(tmp_path("work/demo.html"), html, strlen(html)));
        r = call(&ok, "test_ui", "{\"path\":\"demo.html\",\"steps\":[\"expect:Ready\"]}");
        CHECK(!ok);
        HAS(r, "broken game");
        free(r);
    }
    if (test_ui_available("tui")) {
        const char *menu = "echo Ready; read a; echo ok-$a; read b";
        CHECK(os_write_file(tmp_path("work/menu.sh"), menu, strlen(menu)));
        r = call(&ok, "test_ui", "{\"kind\":\"tui\",\"command\":\"[\\\"sh\\\",\\\"%s/menu.sh\\\"]\","
                 "\"steps\":[\"expect:Ready\",\"text:Hi\",\"key:Enter\",\"expect:ok-Hi\"]}", g_ctx.workdir);
        CHECK(ok);
        HAS(r, "2 inputs, 2 checks");
        free(r);
        for (int code = 0; code <= 7; code += 7) {
            r = call(&ok, "test_ui", "{\"kind\":\"tui\",\"command\":\"sh -c 'echo Ready; read a; exit %d'\","
                     "\"steps\":[\"expect:Ready\",\"key:Enter\",\"exit:0\"]}", code);
            CHECK(ok == (code == 0));
            HAS(r, code ? "app exited with 7" : "clean exit");
            free(r);
        }
        r = call(&ok, "test_ui", "{\"kind\":\"tui\",\"command\":\"sh -c 'echo Ready; read a; echo ok-$a; read b'\","
                 "\"steps\":\"[\\\"expect:Ready\\\",\\\"text:Hi\\\",\\\"key:Enter\\\",\\\"expect:ok-Hi\\\"]\"}");
        HAS(r, "2 inputs, 2 checks");
        CHECK(ok);
        free(r);
    }
    if (test_ui_available("gui") && os_exists("/usr/bin/Xwayland") && os_exists("/usr/lib/libXtst.so.6")
        && os_exists("/usr/share/tessdata/eng.traineddata")) {
        const char *app = "import tkinter as t\nr=t.Tk()\nl=t.Label(r,text='Waiting',font=('Sans',32))\n"
                          "l.pack(expand=True)\nr.bind('<Button-1>',lambda e:l.configure(text='Clicked'))\n"
                          "r.bind('<space>',lambda e:l.configure(text='Success'))\nr.mainloop()\n";
        CHECK(os_write_file(tmp_path("work/demo.py"), app, strlen(app)));
        r = call(&ok, "test_ui", "{\"kind\":\"gui\",\"command\":\"python3 demo.py\",\"steps\":[\"expect:Waiting\","
                 "\"click:480,320\",\"expect:Clicked\",\"key:Space\",\"expect:Success\"]}");
        if (!strstr(r, "No module named")) {
            HAS(r, "2 inputs, 3 checks");
            CHECK(ok);
        }
        free(r);
    }
}

static void test_sandbox(void) {
    puts("sandbox");
    if (!sandbox_ready()) { puts("  (no bubblewrap here: skipped)"); return; }
    bool ok;
    char *out = call(&ok, "run_command", "{\"command\":\"echo in > inside.txt && cat inside.txt\"}");
    CHECK(ok);
    HAS(out, "in");
    free(out);
    CHECK(os_exists(tmp_path("work/inside.txt")));
    out = call(&ok, "run_command", "{\"command\":\"touch $HOME/asterism-sandbox-test\"}");
    CHECK(!ok);
    HAS(out, "Read-only file system");
    free(out);
    out = call(&ok, "run_command", "{\"command\":\"ls -A $HOME/.ssh 2>/dev/null | wc -l\"}");
    HAS(out, "0\n");
    free(out);
    out = call(&ok, "run_command", "{\"command\":\"echo x > /tmp/scratch && cat /tmp/scratch\"}");   // its own /tmp
    CHECK(ok);
    free(out);
    out = call(&ok, "run_command", "{\"command\":\"exec 3<>/dev/tcp/1.1.1.1/53\"}");
    CHECK(!ok);
    free(out);
}

// ---------------------------------------------------------------------------------------------------- the plan

static char *plan_of(const char *args, char *err) {
    jval *a = json_parse(args, strlen(args), NULL, 0);
    char *p = plan_json(a, err, 96);
    json_free(a);
    return p;
}

static void test_plan(void) {
    puts("plan");
    char err[96];
    char *p = plan_of("{\"steps\":[{\"step\":\"read\",\"status\":\"completed\"},{\"step\":\"write\",\"status\":\"in_progress\"},"
                      "{\"step\":\"test\",\"status\":\"pending\"}]}", err);
    CHECK(p && !strcmp(p, "[{\"step\":\"read\",\"status\":\"completed\"},{\"step\":\"write\",\"status\":\"in_progress\"},"
                          "{\"step\":\"test\",\"status\":\"pending\"}]"));
    free(p);
    p = plan_of("{\"steps\":\"[{\\\"step\\\":\\\"a\\\",\\\"status\\\":\\\"pending\\\"}]\"}", err);   // the list as a string
    CHECK(p && !strcmp(p, "[{\"step\":\"a\",\"status\":\"pending\"}]"));
    free(p);
    p = plan_of("{\"steps\":[\"a\",\"b\"]}", err);   // plain strings are pending steps
    CHECK(p && !strcmp(p, "[{\"step\":\"a\",\"status\":\"pending\"},{\"step\":\"b\",\"status\":\"pending\"}]"));
    free(p);
    CHECK(!plan_of("{\"steps\":[]}", err));
    CHECK(!plan_of("{}", err));
    CHECK(!plan_of("{\"steps\":[{\"step\":\"a\",\"status\":\"done\"}]}", err));
    HAS(err, "status");
    p = plan_of("{\"steps\":[{\"step\":\"a\",\"status\":\"in_progress\"},{\"step\":\"b\",\"status\":\"in_progress\"}]}", err);
    CHECK(p && !strcmp(p, "[{\"step\":\"a\",\"status\":\"in_progress\"},{\"step\":\"b\",\"status\":\"pending\"}]"));
    free(p);
    CHECK(!plan_of("{\"steps\":[{\"step\":\"\",\"status\":\"pending\"}]}", err));

    bool ok;
    char *r = tool_run("plan", "{\"steps\":[{\"step\":\"read\",\"status\":\"completed\"},{\"step\":\"write\",\"status\":\"pending\"},"
                               "{\"step\":\"test\",\"status\":\"in_progress\"}]}", &g_ctx, &ok);
    CHECK(ok);
    HAS(r, "1 of 3 steps done. Now: test");   // the step in progress, before the first pending one
    free(r);
    r = tool_run("plan", "{\"steps\":[{\"step\":\"read\",\"status\":\"completed\"}]}", &g_ctx, &ok);
    CHECK(ok);
    HAS(r, "all 1 steps are done");
    free(r);
    r = tool_run("plan", "{\"steps\":3}", &g_ctx, &ok);
    CHECK(!ok);
    HAS(r, "error:");
    free(r);

    jval *a = json_parse("{\"steps\":[{\"step\":\"a\",\"status\":\"completed\"},{\"step\":\"b\",\"status\":\"pending\"}]}", 85, NULL, 0);
    r = tool_summary("plan", a);
    CHECK(!strcmp(r, "plan: 1/2 · b"));
    free(r);
    json_free(a);

    // the plan of a turn is the last one saved from its first message on
    const char *msgs = "[{\"role\":\"tool\",\"name\":\"plan\",\"plan\":[{\"step\":\"old\",\"status\":\"pending\"}]},"
                       "{\"role\":\"user\",\"content\":\"go\"},"
                       "{\"role\":\"tool\",\"name\":\"plan\",\"plan\":[{\"step\":\"a\",\"status\":\"pending\"},{\"step\":\"b\",\"status\":\"pending\"}]},"
                       "{\"role\":\"tool\",\"name\":\"read_file\",\"content\":\"x\"},"
                       "{\"role\":\"tool\",\"name\":\"plan\",\"plan\":[{\"step\":\"a\",\"status\":\"completed\"},{\"step\":\"b\",\"status\":\"in_progress\"}]}]";
    jval *m = json_parse(msgs, strlen(msgs), NULL, 0);
    int at;
    const jval *plan = plan_latest(m, 1, &at);
    CHECK(plan && at == 4 && plan_left(plan, NULL) == 1);
    char *note = plan_note(plan);
    HAS(note, "Steps left: 2. b.");
    free(note);
    CHECK(!plan_latest(m, 5, &at) && at == -1);
    json_free(m);
    m = json_parse("[{\"step\":\"a\",\"status\":\"completed\"}]", 37, NULL, 0);
    CHECK(!plan_note(m));
    json_free(m);
}

// ---------------------------------------------------------------------------------------------------- prompt

static void test_prompt(void) {
    puts("prompt");
    char large[900];
    memset(large, 'A', sizeof(large) - 1);
    large[sizeof(large) - 1] = 0;
    char *duplicate_reads = tool_printf("[{\"role\":\"user\",\"content\":\"review\"},"
        "{\"role\":\"tool\",\"name\":\"read_file\",\"ok\":true,\"content\":\"%s\"},"
        "{\"role\":\"tool\",\"name\":\"read_file\",\"ok\":true,\"content\":\"%s\"},"
        "{\"role\":\"tool\",\"name\":\"read_file\",\"ok\":true,\"content\":\"%s!\"}]", large, large, large);
    jval *dup = json_parse(duplicate_reads, strlen(duplicate_reads), NULL, 0);
    char *body = prompt_request("sys", "ctx", dup, "low", "[]", NULL, 8192, false);
    jval *response = json_parse(body, strlen(body), NULL, 0);
    const jval *items = json_get(response, "messages");
    HAS(json_str(json_get(json_at(items, 2), "content"), ""), large);
    HAS(json_str(json_get(json_at(items, 3), "content"), ""), "identical");
    HAS(json_str(json_get(json_at(items, 4), "content"), ""), "AAAA!");
    json_free(response);
    json_free(dup);
    free(body);
    free(duplicate_reads);
    const char *small = "[{\"role\":\"user\",\"content\":\"hi\",\"t\":1},"
                        "{\"role\":\"assistant\",\"content\":\"\",\"reasoning_content\":\"think\",\"stats\":{},"
                        "\"tool_calls\":[{\"id\":\"c1\",\"type\":\"function\",\"function\":{\"name\":\"read_file\",\"arguments\":\"{}\"}}]},"
                        "{\"role\":\"tool\",\"tool_call_id\":\"c1\",\"name\":\"read_file\",\"content\":\"x\",\"ok\":true}]";
    jval *msgs = json_parse(small, strlen(small), NULL, 0);
    char *req = prompt_request("SYSTEM", "[CTX]", msgs, "low", "[]", NULL, 0, false);
    jval *r = json_parse(req, strlen(req), NULL, 0);
    const jval *m = json_get(r, "messages");
    CHECK(m && m->len == 4 && !strcmp(json_str(json_get(json_at(m, 0), "content"), ""), "SYSTEM"));
    CHECK(!strcmp(json_str(json_get(r, "reasoning_effort"), ""), "low") && json_bool(json_get(r, "stream"), false));
    CHECK(!strcmp(json_str(json_get(json_at(m, 1), "content"), ""), "[CTX]\n\nhi"));      // the session's context first
    CHECK(!json_get(json_at(m, 1), "t") && !json_get(json_at(m, 2), "stats"));                // only what the API knows
    CHECK(!strcmp(json_str(json_get(json_at(m, 2), "reasoning_content"), ""), "think"));    // goes back, for reuse
    const jval *tc = json_get(json_at(m, 2), "tool_calls");
    CHECK(tc && tc->len == 1 && !strcmp(json_str(json_path(json_at(tc, 0), "function.name"), ""), "read_file"));
    CHECK(!strcmp(json_str(json_get(json_at(m, 3), "tool_call_id"), ""), "c1"));
    json_free(r);
    free(req);
    json_free(msgs);
    const char *history = "[{\"role\":\"assistant\",\"content\":\"prior\",\"reasoning_content\":\"old\"},"
                          "{\"role\":\"user\",\"content\":\"summary\",\"compact\":true,\"kept\":0},"
                          "{\"role\":\"assistant\",\"content\":\"current\",\"reasoning_content\":\"recent\"}]";
    msgs = json_parse(history, strlen(history), NULL, 0);
    req = prompt_bounded("SYSTEM", "[CTX]", msgs, "medium", "[]", NULL, 8192, false, 384);
    r = json_parse(req, strlen(req), NULL, 0);
    m = json_get(r, "messages");
    CHECK(json_int(json_get(r, "asterism_thinking_tokens"), -1) == 384);
    CHECK(!json_get(r, "tools") && json_get(r, "asterism_tool_schemas"));
    CHECK(!json_get(json_at(m, 2), "reasoning_content"));
    CHECK(!strcmp(json_str(json_get(json_at(m, 2), "content"), ""), "prior"));
    CHECK(!strcmp(json_str(json_get(json_at(m, 3), "reasoning_content"), ""), "recent"));
    json_free(r);
    free(req);
    json_free(msgs);
}

// a session that fills the context: the user's request, a plan, 20 files read, one written, a failing command
static char *long_session(int *n) {
    jw w;
    jw_init(&w);
    jw_arr(&w);
    jw_raw(&w, "{\"role\":\"user\",\"content\":\"fix the build; do not touch main.c\"}");
    jw_raw(&w, "{\"role\":\"assistant\",\"content\":\"\",\"tool_calls\":[{\"id\":\"p\",\"function\":{\"name\":\"plan\","
               "\"arguments\":\"{}\"}}],\"stats\":{\"prompt\":2000,\"generated\":40}}");
    jw_raw(&w, "{\"role\":\"tool\",\"tool_call_id\":\"p\",\"name\":\"plan\",\"content\":\"ok\",\"ok\":true,"
               "\"plan\":[{\"step\":\"read\",\"status\":\"completed\"},{\"step\":\"fix\",\"status\":\"in_progress\"}]}");
    char big[3001];
    memset(big, 'a', 3000);
    big[3000] = 0;
    *n = 3;
    for (int i = 0; i < 20; i++, *n += 2) {
        char id[16], args[64];
        snprintf(id, sizeof(id), "c%d", i);
        snprintf(args, sizeof(args), "{\"path\":\"f%d.c\"}", i);
        jw_obj(&w);
        jw_kstr(&w, "role", "assistant");
        jw_kstr(&w, "content", "");
        jw_key(&w, "tool_calls");
        jw_arr(&w);
        jw_obj(&w);
        jw_kstr(&w, "id", id);
        jw_key(&w, "function");
        jw_obj(&w);
        jw_kstr(&w, "name", i == 18 ? "write_file" : i == 19 ? "run_command" : "read_file");
        jw_kstr(&w, "arguments", i == 19 ? "{\"command\":\"make\"}" : args);
        jw_obj_end(&w);
        jw_obj_end(&w);
        jw_arr_end(&w);
        jw_key(&w, "stats");
        jw_obj(&w);
        jw_kint(&w, "prompt", 2100 + i * 1500);
        jw_kint(&w, "generated", 50);
        jw_obj_end(&w);
        jw_obj_end(&w);
        jw_obj(&w);
        jw_kstr(&w, "role", "tool");
        jw_kstr(&w, "tool_call_id", id);
        jw_kstr(&w, "name", i == 18 ? "write_file" : i == 19 ? "run_command" : "read_file");
        jw_kstr(&w, "content", big);
        jw_kbool(&w, "ok", i != 19);
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    return w.buf;
}

static void test_compact(void) {
    puts("compact");
    int n;
    char *text = long_session(&n);
    jval *msgs = json_parse(text, strlen(text), NULL, 0);
    CHECK(msgs && (int)msgs->len == n);
    // the latest reply as the engine counted it, and the result after it by size
    const int tokens = prompt_tokens(msgs, 5000);
    CHECK(tokens == 2100 + 19 * 1500 + 50 + (3000 + 64) / 2);
    CHECK(prompt_full(msgs, 5000, 32768) && prompt_full(msgs, 5000, 40000) && !prompt_full(msgs, 5000, 40960));
    CHECK(prompt_summary_tokens(4096) == 1024 && prompt_summary_tokens(32768) == 1536 && prompt_summary_tokens(1 << 20) == 1536);

    // the newest replies with their results, about an eighth of the context
    const int kept = prompt_tail(msgs, 32768);
    const jval *first = json_at(msgs, (size_t)kept);
    CHECK(!strcmp(json_str(json_get(first, "role"), ""), "assistant"));
    CHECK(kept == n - 4);   // 2 calls of 3 KB in 8 KB
    CHECK(prompt_tail(msgs, 4096) == n);   // not even the latest result fits: the summary has it

    char *ask = prompt_compact_ask(32768);
    HAS(ask, "## Facts");
    HAS(ask, "300 words");
    free(ask);
    char *ledger = prompt_ledger(NULL, msgs, kept, "## Goal\nmake it build", 32768);
    HAS(ledger, "1. fix the build; do not touch main.c");
    HAS(ledger, "Files changed: f18.c (written).");
    HAS(ledger, "Commands run: 1, 1 failed. The latest: `make` (failed).");
    HAS(ledger, "Plan: 1. [completed] read; 2. [in_progress] fix.");
    HAS(ledger, "## Goal\nmake it build");
    CHECK(!strstr(ledger, "read_file"));

    // the request after the compaction: the ledger with the session's context, then the kept messages
    jw w;
    jw_init(&w);
    jw_raw(&w, text);
    w.len--;   // reopen the array
    w.buf[w.len] = 0;
    jw_raw(&w, ",");
    jw_obj(&w);
    jw_kstr(&w, "role", "user");
    jw_kstr(&w, "content", ledger);
    jw_kbool(&w, "compact", true);
    jw_kint(&w, "kept", kept);
    jw_obj_end(&w);
    jw_raw(&w, "]");
    jval *after = json_parse(w.buf, w.len, NULL, 0);
    CHECK(after && (int)after->len == n + 1);
    char *req = prompt_request("SYSTEM", "[CTX]", after, "low", "[]", NULL, 0, false);
    jval *r = json_parse(req, strlen(req), NULL, 0);
    const jval *m = json_get(r, "messages");
    CHECK(m && (int)m->len == 2 + (n - kept));
    HAS(json_str(json_get(json_at(m, 1), "content"), ""), "[CTX]\n\n[Summary of this session");
    CHECK(!strcmp(json_str(json_get(json_at(m, 2), "role"), ""), "assistant"));
    CHECK(!json_get(r, "max_tokens"));
    // no reply since: estimated by size, far below the limit
    const int now = prompt_tokens(after, 5000);
    CHECK(now > 0 && now < 16384 && !prompt_full(after, 5000, 4096));   // and no second compaction before a reply
    json_free(r);
    free(req);
    // the summary request: the prompt as it is, then the ask
    req = prompt_request("SYSTEM", "[CTX]", msgs, "low", "[]", "SUM", 4096, false);
    r = json_parse(req, strlen(req), NULL, 0);
    m = json_get(r, "messages");
    CHECK((int)m->len == n + 2 && !strcmp(json_str(json_get(json_at(m, m->len - 1), "content"), ""), "SUM"));
    CHECK(json_num(json_get(r, "max_tokens"), 0) == 4096);
    json_free(r);
    free(req);
    json_free(after);
    jw_free(&w);
    free(ledger);
    json_free(msgs);

    // a long message is cut in the middle, never inside a character
    char *longmsg = malloc(4100);
    strcpy(longmsg, "[{\"role\":\"user\",\"content\":\"");
    for (int i = 0; i < 1500; i++) strcat(longmsg, "è");
    strcat(longmsg, "\"}]");
    jval *one = json_parse(longmsg, strlen(longmsg), NULL, 0);
    char *cut = prompt_ledger(NULL, one, 1, NULL, 32768);
    int lead = 0, cont = 0;
    for (const unsigned char *p = (const unsigned char *)strstr(cut, "1. "); *p; p++) lead += *p == 0xC3, cont += *p == 0xA8;
    CHECK(lead == cont && lead < 1500 && strstr(cut, " […] "));
    free(cut);
    json_free(one);
    free(longmsg);

    session_info s;
    CHECK(store_session_new(CHAT_PROJECT, "undo", &s));

    // undo: a changed file, a deleted folder and a new file go back to how they were before the turn
    os_mkdirs(tmp_path("u/d"));
    os_write_file(tmp_path("u/a.txt"), "A", 1);
    os_write_file(tmp_path("u/d/x.txt"), "X", 1);
    CHECK(undo_latest(s.id) == -1);
    undo_save(s.id, 4, tmp_path("u/a.txt"));
    undo_save(s.id, 4, tmp_path("u/d"));
    undo_save(s.id, 4, tmp_path("u/new.txt"));
    os_write_file(tmp_path("u/a.txt"), "B", 1);
    undo_save(s.id, 4, tmp_path("u/a.txt"));   // saved once per turn: the first state counts
    os_rmtree(tmp_path("u/d"));
    os_write_file(tmp_path("u/new.txt"), "N", 1);
    undo_save(s.id, 9, tmp_path("u/a.txt"));    // a later turn
    os_write_file(tmp_path("u/a.txt"), "C", 1);
    CHECK(undo_latest(s.id) == 9);
    int turn;
    char uerr[100];
    char *what = undo_last(s.id, &turn, uerr, sizeof(uerr));
    CHECK(turn == 9 && what && strstr(what, "restored"));
    free(what);
    size_t un;
    char *a = os_read_file(tmp_path("u/a.txt"), &un);
    CHECK(a && !strcmp(a, "B"));
    free(a);
    what = undo_last(s.id, &turn, uerr, sizeof(uerr));
    CHECK(turn == 4 && what && strstr(what, "removed"));
    free(what);
    a = os_read_file(tmp_path("u/a.txt"), &un);
    char *x = os_read_file(tmp_path("u/d/x.txt"), &un);
    CHECK(a && !strcmp(a, "A") && x && !strcmp(x, "X") && !os_exists(tmp_path("u/new.txt")));
    free(a);
    free(x);
    CHECK(!undo_last(s.id, &turn, uerr, sizeof(uerr)) && strstr(uerr, "no changes"));
    free(text);
}

// ---------------------------------------------------------------------------------------------------- allowed calls

static void test_allow(void) {
    puts("allow");
    jval *make = json_parse("{\"command\":\" make test \"}", strlen("{\"command\":\" make test \"}"), NULL, 0);
    jval *other = json_parse("{\"command\":\"make\"}", strlen("{\"command\":\"make\"}"), NULL, 0);
    const char *p1 = "{\"action\":\"fetch\",\"url\":\"https://example.com/a?b\"}";
    const char *p2 = "{\"action\":\"render\",\"url\":\"http://example.com:80/x\"}";
    jval *page = json_parse(p1, strlen(p1), NULL, 0), *page2 = json_parse(p2, strlen(p2), NULL, 0);
    jval *none = json_parse("{}", strlen("{}"), NULL, 0);
    CHECK(!allow_has("pa", "run_command", make, RISK_EXEC));
    CHECK(allow_add("pa", "run_command", make, RISK_EXEC));
    CHECK(allow_has("pa", "run_command", make, RISK_EXEC));
    CHECK(!allow_has("pa", "run_command", other, RISK_EXEC));   // the same command only
    CHECK(!allow_has("pb", "run_command", make, RISK_EXEC));    // in that project only
    CHECK(allow_add("pa", "web", page, RISK_EXEC));
    CHECK(allow_has("pa", "web", page2, RISK_EXEC));            // the same site
    CHECK(allow_add("pa", "write_file", none, RISK_WRITE));
    CHECK(allow_has("pa", "write_file", none, RISK_WRITE));
    CHECK(!allow_has("pa", "write_file", none, RISK_EXEC));     // not outside the work folder
    char *j = allow_json("pa");
    HAS(j, "\"match\":\"make test\"");
    HAS(j, "\"match\":\"example.com\"");
    free(j);
    CHECK(allow_remove("pa", 0));
    CHECK(!allow_has("pa", "run_command", make, RISK_EXEC));
    CHECK(!allow_remove("pa", 7));
    const char *args = "{\"command\":\"cat\",\"send\":\"x\",\"peer\":\"cat\"}";
    jval *term = json_parse(args, strlen(args), NULL, 0);
    CHECK(allow_add("pa", "test_terminal", term, RISK_WRITE));
    CHECK(allow_has("pa", "test_terminal", term, RISK_WRITE));
    CHECK(!allow_has("pa", "test_terminal", term, RISK_EXEC));
    const char *other_args = "{\"command\":\"cat\",\"send\":\"x\",\"peer\":\"sh\"}";
    jval *term2 = json_parse(other_args, strlen(other_args), NULL, 0);
    CHECK(!allow_has("pa", "test_terminal", term2, RISK_WRITE));
    json_free(term);
    json_free(term2);
    allow_delete_project("pa");
    CHECK(!allow_has("pa", "web", page, RISK_EXEC));
    json_free(make);
    json_free(other);
    json_free(page);
    json_free(page2);
    json_free(none);
}

// ---------------------------------------------------------------------------------------------------- memory

static void test_memory(void) {
    puts("memory");
    project p = {.id = "pm", .name = "Demo", .mode = "auto"};
    snprintf(p.folder, sizeof(p.folder), "%s", tmp_path("work"));
    CHECK(store_project_put(&p));
    session_info s;
    CHECK(store_session_new(p.id, "Memory", &s));
    tool_ctx mc = {.workdir = tmp_path("work"), .session = s.id, .project = "pm"};
    bool ok;
    char *out = tool_run("memory", "{\"action\":\"save\",\"text\":\"The staging server is staging.example.org, port 7311\"}", &mc, &ok);
    CHECK(ok);
    HAS(out, "saved as m");
    free(out);
    os_write_file(tmp_path("work/deploy.sh"), "v1", 2);
    out = tool_run("memory", "{\"action\":\"save\",\"text\":\"Deploy with deploy.sh\",\"files\":[\"deploy.sh\"]}", &mc, &ok);
    free(out);
    out = tool_run("memory", "{\"action\":\"save\",\"scope\":\"global\",\"rule\":true,\"text\":\"Answer in Italian\"}", &mc, &ok);
    HAS(out, "rule");
    free(out);
    out = tool_run("memory", "{\"action\":\"save\",\"scope\":\"session\",\"text\":\"tests take 3 minutes\"}", &mc, &ok);
    free(out);
    out = tool_run("memory", "{\"action\":\"search\",\"query\":\"staging port\"}", &mc, &ok);
    HAS(out, "7311");
    CHECK(!strstr(out, "Italian"));
    free(out);
    out = tool_run("memory", "{\"action\":\"search\",\"query\":\"tests\"}", &mc, &ok);
    HAS(out, "session] tests take 3 minutes");
    free(out);
    sleep(1);
    os_write_file(tmp_path("work/deploy.sh"), "v2", 2);   // the file a memory is about changed
    out = tool_run("memory", "{\"action\":\"search\",\"query\":\"deploy\"}", &mc, &ok);
    HAS(out, "deploy.sh changed since");
    free(out);
    char *rules = memory_rules("pm");
    HAS(rules, "- Answer in Italian");
    free(rules);
    CHECK(memory_count("pm") == 2);
    CHECK(memory_count("other") == 0);
    char *notes = memory_notes(s.id);
    HAS(notes, "tests take 3 minutes");
    free(notes);
    out = tool_run("memory", "{\"action\":\"list\"}", &mc, &ok);
    char id[16] = "";
    const char *at = strstr(out, "[m");
    if (at) snprintf(id, sizeof(id), "%.*s", (int)strcspn(at + 1, ","), at + 1);
    free(out);
    char *del = tool_printf("{\"action\":\"delete\",\"id\":\"%s\"}", id);
    out = tool_run("memory", del, &mc, &ok);
    CHECK(ok);
    free(out);
    free(del);
    out = tool_run("memory", "{\"action\":\"delete\",\"id\":\"nope\"}", &mc, &ok);
    CHECK(!ok);
    free(out);

    // the session context carries the rules, the count and the diary
    s.created = 0;
    const char *turn_json = "[{\"role\":\"user\",\"content\":\"Fix the build\\nplease\"},"
                            "{\"role\":\"assistant\",\"content\":\"\",\"tool_calls\":[{\"id\":\"a\",\"function\":{\"name\":"
                            "\"edit_file\",\"arguments\":\"{\\\"path\\\":\\\"src/main.c\\\"}\"}}]},"
                            "{\"role\":\"tool\",\"content\":\"ok\"},{\"role\":\"assistant\",\"content\":\"Fixed: a missing include.\"}]";
    jval *msgs = json_parse(turn_json, strlen(turn_json), NULL, 0);
    CHECK(msgs != NULL);
    diary_turn("pm", "Build", msgs, 0);
    json_free(msgs);
    CHECK(os_write_file(tmp_path("work/present.c"), "PRIVATE_CONTENT", 15));
    CHECK(os_write_file(tmp_path("work/.hidden-test"), "hidden", 6));
    char *ctx = prompt_context(&s, &p, tmp_path("work"), tmp_path("files"), false);
    CHECK(!strstr(ctx, "present.c"));
    free(ctx);
    ctx = prompt_context(&s, &p, tmp_path("work"), tmp_path("files"), true);
    HAS(ctx, "'present.c'");
    CHECK(!strstr(ctx, ".hidden-test") && !strstr(ctx, "PRIVATE_CONTENT"));
    HAS(ctx, "The user's rules:\n- Answer in Italian");
    HAS(ctx, "Memory: 2 notes");
    HAS(ctx, "- Asked: Fix the build please");
    HAS(ctx, "- Changed: main.c");
    HAS(ctx, "- Answer: Fixed: a missing include.");
    free(ctx);

    CHECK(store_session_delete(s.id));

    // skills: our own folder and the SKILL.md of other agents
    char err[200];
    CHECK(!skill_create("Bad Name", "x", "y", err, sizeof(err)));
    CHECK(skill_create("release-notes", "When the user asks for \"release notes\"", "1. git log\n2. group by kind", err, sizeof(err)));
    char *home = strdup(tmp_path("home2"));
    os_mkdirs(tmp_path("home2/.claude/skills/fold"));
    const char *fold_md = "---\nname: fold\ndescription: >\n  Long text\n  on two lines.\n---\n\nDo it.\n";
    os_write_file(tmp_path("home2/.claude/skills/fold/SKILL.md"), fold_md, strlen(fold_md));
    os_write_file(tmp_path("home2/.claude/skills/fold/extra.md"), "x", 1);
    const char *old_home = getenv("HOME");
    char *saved = old_home ? strdup(old_home) : NULL;
    setenv("HOME", home, 1);
    char *lines = skills_lines();
    HAS(lines, "release-notes: When the user asks for 'release notes'");
    HAS(lines, "fold: Long text on two lines.");
    free(lines);
    out = tool_run("skill", "{\"action\":\"use\",\"name\":\"fold\"}", &mc, &ok);
    CHECK(ok);
    HAS(out, "Do it.");
    HAS(out, "extra.md");
    CHECK(!strstr(out, "description:"));
    free(out);
    out = tool_run("skill", "{\"action\":\"use\",\"name\":\"none\"}", &mc, &ok);
    CHECK(!ok);
    free(out);
    char *tj = tools_json(false);
    HAS(tj, "The skills: release-notes");
    free(tj);
    tj = tools_json(true);
    HAS(tj, "release-notes");
    CHECK(!strstr(tj, "When the user asks"));
    free(tj);
    out = tool_run("skill", "{\"action\":\"list\"}", &mc, &ok);
    CHECK(ok);
    HAS(out, "release-notes: When the user asks");
    free(out);
    if (saved) setenv("HOME", saved, 1);
    free(saved);
    free(home);
}

// ---------------------------------------------------------------------------------------------------- store

static void *delete_branch(void *arg) {
    return store_session_delete(arg) ? arg : NULL;
}

static void test_session_cleanup(void) {
    puts("session cleanup");
    session_info s, b, c;
    CHECK(store_session_new(CHAT_PROJECT, "Source", &s));
    char *files = store_files_dir(s.id);
    char *attachment = tool_printf("%s/photo.png", files);
    CHECK(os_write_file(attachment, "photo", 5));
    CHECK(store_branch(s.id, 0, &b));
    CHECK(store_branch(b.id, 0, &c));
    char *temp = store_temp_dir(s.id);
    CHECK(temp && os_is_dir(temp));
    CHECK(store_session_delete(s.id));
    CHECK(temp && !os_exists(temp));
    free(temp);
    CHECK(!store_temp_dir(s.id));
    CHECK(!store_session_put(&s));   // stale title/mode change
    CHECK(!store_save_attachment(s.id, "late.txt", "late", 4));
    CHECK(store_save_attachment(c.id, "other.txt", "ok", 2));
    CHECK(os_exists(attachment));
    pthread_t left, right;
    CHECK(!pthread_create(&left, NULL, delete_branch, b.id));
    CHECK(!pthread_create(&right, NULL, delete_branch, c.id));
    void *x, *y;
    pthread_join(left, &x);
    pthread_join(right, &y);
    CHECK(x && y);
    CHECK(!os_exists(files) && !os_exists(attachment));
    CHECK(!store_session_put(&c));
    free(attachment);
    free(files);

    CHECK(store_session_new(CHAT_PROJECT, "Commands", &s));
    uint64_t before = ev_last(), seq;
    ev_emit(s.id, "{\"type\":\"message\",\"text\":\"deleted\"}");
    char *args[] = {"sh", "-c", "echo started; sleep 20", NULL};
    char log[1200], err[256];
    CHECK(jobs_start(s.id, args[2], args, g_tmp, 30, log, sizeof(log), err, sizeof(err)) > 0);
    for (int i = 0; i < 100 && os_size(log) <= 0; i++) os_sleep_ms(20);
    CHECK(os_size(log) > 0);
    CHECK(run_delete_session(s.id));
    CHECK(!os_exists(log));
    char *jobs = jobs_text(s.id);
    HAS(jobs, "no background commands");
    free(jobs);
    char *event = ev_next(before, s.id, 0, &seq);
    CHECK(event == NULL);
    free(event);
}

static void test_store(void) {
    puts("store");
    char err[256];
    CHECK(store_open(tmp_path("data"), err, sizeof(err)));
    project *ps;
    int n = store_projects(&ps);
    CHECK(n == 1 && !strcmp(ps[0].id, CHAT_PROJECT) && !ps[0].folder[0]);
    free(ps);

    project p = {0};
    store_new_id('p', p.id);
    snprintf(p.name, sizeof(p.name), "Zeta Work");
    snprintf(p.folder, sizeof(p.folder), "%s", tmp_path("work"));
    snprintf(p.mode, sizeof(p.mode), "full");
    CHECK(store_project_put(&p));
    project a = p;
    store_new_id('p', a.id);
    snprintf(a.name, sizeof(a.name), "alpha");
    a.folder[0] = 0;
    CHECK(strcmp(a.id, p.id));   // ids differ even when made in the same millisecond
    CHECK(store_project_put(&a));
    n = store_projects(&ps);
    CHECK(n == 3 && !strcmp(ps[0].id, CHAT_PROJECT) && !strcmp(ps[1].name, "alpha") && !strcmp(ps[2].name, "Zeta Work"));
    free(ps);
    project f;
    CHECK(store_project_find("zeta work", &f) && !strcmp(f.id, p.id));
    CHECK(store_project_find(p.id, &f));
    CHECK(!store_project_find("nobody", &f));
    CHECK(!store_project_get("../../etc", &f));

    session_info s;
    CHECK(store_session_new(p.id, NULL, &s));
    CHECK(!strcmp(s.mode, "full") && !strcmp(s.project, p.id) && s.title[0]);
    char *wd = store_workdir(&s);
    CHECK(!strcmp(wd, p.folder));
    free(wd);
    session_info c;
    CHECK(store_session_new(CHAT_PROJECT, "hello", &c));
    wd = store_workdir(&c);
    char *fd = store_files_dir(c.id);
    CHECK(!strcmp(wd, fd) && os_is_dir(fd));   // Chat sessions work in their own files folder
    free(wd);
    free(fd);

    CHECK(store_append(s.id, "{\"role\":\"user\",\"content\":\"one\"}") == 0);
    CHECK(store_append(s.id, "{\"role\":\"assistant\",\"content\":\"two\"}") == 1);
    CHECK(store_append(s.id, "{\"role\":\"user\",\"content\":\"three \\\"q\\\"\"}") == 2);
    jval *m = store_messages(s.id);
    CHECK(m->type == JARR && m->len == 3 && !strcmp(json_str(json_get(json_at(m, 2), "content"), ""), "three \"q\""));
    json_free(m);
    char *mt = store_messages_text(s.id);
    m = json_parse(mt, strlen(mt), NULL, 0);
    CHECK(m && m->len == 3);
    json_free(m);
    free(mt);
    m = store_messages(c.id);
    CHECK(m->type == JARR && m->len == 0);
    json_free(m);

    session_info *ss;
    n = store_sessions(NULL, &ss);
    CHECK(n == 2);
    free(ss);
    n = store_sessions(p.id, &ss);
    CHECK(n == 1 && !strcmp(ss[0].id, s.id));
    free(ss);

    snprintf(s.title, sizeof(s.title), "renamed");
    CHECK(store_session_put(&s));
    session_info g;
    CHECK(store_session_get(s.id, &g) && !strcmp(g.title, "renamed"));

    CHECK(store_project_begin_removal(p.id));
    CHECK(!store_session_new(p.id, "late", &g));
    CHECK(!store_branch(s.id, 0, &g));
    CHECK(!store_project_update(&p));
    CHECK(store_project_finish_removal(p.id, false));
    CHECK(project_remove(p.id) == PROJECT_REMOVED);
    CHECK(!store_project_update(&p));
    char late_id[16];
    CHECK(!memory_save(p.id, "late memory", false, NULL, 0, late_id));
    CHECK(!store_session_get(s.id, &g));
    CHECK(os_is_dir(p.folder));             // the work folder stays
    CHECK(store_project_begin_removal(CHAT_PROJECT));
    CHECK(!store_project_finish_removal(CHAT_PROJECT, true));
    CHECK(store_session_delete(c.id));
    CHECK(!store_session_get(c.id, &g));

    settings st;
    settings_get(&st);
    CHECK(!strcmp(st.mode, "auto") && !strcmp(st.effort, "medium") && st.context == 32768 && !st.tg_token[0]);
    snprintf(st.tg_token, sizeof(st.tg_token), "123:abc");
    st.tg_owner = 9876543210LL;
    st.context = 65536;
    CHECK(settings_put(&st));
    settings st2;
    settings_get(&st2);
    CHECK(!strcmp(st2.tg_token, "123:abc") && st2.tg_owner == 9876543210LL && st2.context == 65536);

    CHECK(mode_valid("manual") && mode_valid("auto") && mode_valid("full") && !mode_valid("yolo"));
    CHECK(effort_valid("none") && effort_valid("high") && !effort_valid("max"));
}

// ---------------------------------------------------------------------------------------------------- asters

static bool set_aster(const char *id, const char *json, char out[32], char *err, size_t n) {
    jval *v = json_parse(json, strlen(json), NULL, 0);
    bool ok = aster_set(id, v, out, err, n);
    json_free(v);
    return ok;
}

static void test_asters(void) {
    puts("asters");
    char id[32], err[256];
    CHECK(!set_aster(NULL, "{\"name\":\"x\",\"schedule\":\"sometimes\",\"prompt\":\"p\"}", id, err, sizeof(err)));
    HAS(err, "schedule");
    CHECK(!set_aster(NULL, "{\"name\":\"x\",\"schedule\":\"every 1h\",\"prompt\":\"p\",\"project\":\"nope\"}", id, err,
                     sizeof(err)));
    CHECK(!set_aster(NULL, "{\"name\":\"x\",\"schedule\":\"every 1h\",\"prompt\":\"p\",\"when\":\"maybe\"}", id, err,
                     sizeof(err)));
    CHECK(set_aster(NULL, "{\"name\":\"Disk\",\"schedule\":\"every 2h\",\"prompt\":\"check the disk\","
                          "\"check\":\"df -h\",\"when\":\"changes\"}", id, err, sizeof(err)));
    aster a;
    CHECK(aster_get(id, &a));
    CHECK(!strcmp(a.name, "Disk") && !strcmp(a.when, "changes") && a.enabled && !strcmp(a.project, CHAT_PROJECT));
    CHECK(a.next_run > os_time() + 7000 && a.next_run < os_time() + 7300);
    aster_clear(&a);
    CHECK(set_aster(id, "{\"enabled\":false}", NULL, err, sizeof(err)));
    CHECK(aster_get(id, &a) && !a.enabled && !strcmp(a.prompt, "check the disk"));   // other fields stay
    aster_clear(&a);
    aster *all;
    int n = asters_list(&all);
    CHECK(n == 1);
    asters_free(all, n);
    CHECK(aster_delete(id));
    CHECK(!aster_get(id, &a));
}

// ---------------------------------------------------------------------------------------------------- events and SSE

static void test_events(void) {
    puts("events");
    uint64_t base = ev_last(), seq;
    ev_emit("a", "{\"type\":\"x\",\"k\":1}");
    ev_emit("b", "{\"type\":\"x\",\"k\":2}");
    ev_changed("projects");
    char *e = ev_next(base, "a", 100, &seq);
    HAS(e, "\"k\":1");
    HAS(e, "\"seq\":");
    free(e);
    e = ev_next(seq, "a", 100, &seq);   // b's event is skipped, the list change is for everybody
    HAS(e, "\"changed\"");
    free(e);
    double t0 = now_s();
    e = ev_next(seq, "a", 200, &seq);
    CHECK(!e && now_s() - t0 >= 0.15 && seq == ev_last());
    e = ev_next(base, NULL, 100, &seq);
    HAS(e, "\"k\":1");
    free(e);
    for (int i = 0; i < EV_RING + 10; i++) ev_emit("a", "{}");
    e = ev_next(base, "a", 100, &seq);
    HAS(e, "reset");
    CHECK(seq == ev_last());
    free(e);
}

typedef struct { char got[8][256]; int n; int stop_at; } sse_sink;

static bool on_event(void *ud, const char *data) {
    sse_sink *s = ud;
    snprintf(s->got[s->n++], 256, "%s", data);
    return s->n != s->stop_at;
}

static void test_sse(void) {
    puts("sse");
    const char *stream = "data: {\"a\":1}\r\n\r\n: ping\n\ndata: line1\ndata: line2\n\nevent: x\ndata:{\"b\":2}\n\n";
    sse_sink s = {.stop_at = -1};
    sse_parser p = {0};
    for (const char *c = stream; *c; c++) sse_feed(&p, c, 1, on_event, &s);   // one byte at a time
    CHECK(s.n == 3);
    CHECK(!strcmp(s.got[0], "{\"a\":1}"));
    CHECK(!strcmp(s.got[1], "line1\nline2"));
    CHECK(!strcmp(s.got[2], "{\"b\":2}"));
    sse_free(&p);
    sse_sink t = {.stop_at = 1};
    CHECK(!sse_feed(&p, stream, strlen(stream), on_event, &t) && t.n == 1);
    sse_free(&p);
}

// ----------------------------------------------------------------------------------------------------

int main(void) {
    snprintf(g_tmp, sizeof(g_tmp), "%s/asterism-test-XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    if (!mkdtemp(g_tmp)) { perror("mkdtemp"); return 1; }
    char *real = os_abspath(g_tmp, "/");   // the canonical name, as the tools report it
    snprintf(g_tmp, sizeof(g_tmp), "%s", real);
    free(real);
    test_schedule();
    test_paths();
    test_run();
    test_tools();
    test_interfaces();
    test_permissions();
    test_judge();
    test_sandbox();
    test_plan();
    test_prompt();
    test_store();
    test_session_cleanup();
    test_compact();
    test_allow();
    test_memory();
    test_asters();
    test_events();
    test_sse();
    os_rmtree(g_tmp);
    printf("%d checks, %d failed\n", g_run, g_failed);
    return g_failed ? 1 : 0;
}
