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

#include "../src/agent/asters.h"
#include "../src/agent/events.h"
#include "../src/agent/hclient.h"
#include "../src/agent/os.h"
#include "../src/agent/prompt.h"
#include "../src/agent/schedule.h"
#include "../src/agent/store.h"
#include "../src/agent/tools/tools.h"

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
    r = call(&ok, "read_file", "{\"path\":\"src/a.txt\",\"offset\":2,\"limit\":1}");
    HAS(r, "     2| two");
    CHECK(!strstr(r, "three"));
    HAS(r, "[more: read on with offset=3]");
    free(r);

    r = call(&ok, "edit_file", "{\"path\":\"src/a.txt\",\"old_text\":\"two\",\"new_text\":\"TWO\"}");
    CHECK(ok);
    HAS(r, "TWO");
    free(r);
    r = call(&ok, "edit_file", "{\"path\":\"src/a.txt\",\"old_text\":\"missing\",\"new_text\":\"x\"}");
    CHECK(!ok);
    HAS(r, "not found");
    free(r);
    call(&ok, "write_file", "{\"path\":\"b.txt\",\"content\":\"x x x\"}");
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

    r = call(&ok, "fetch_url", "{\"url\":\"file:///etc/passwd\"}");
    CHECK(!ok);
    HAS(r, "http");
    free(r);

    char *all = tools_json();
    jval *v = json_parse(all, strlen(all), NULL, 0);
    CHECK(v && v->type == JARR && v->len == 12);
    for (size_t i = 0; v && i < v->len; i++) {
        const char *name = json_str(json_path(json_at(v, i), "function.name"), "");
        CHECK(tool_find(name) != NULL);
        CHECK(json_path(json_at(v, i), "function.parameters") != NULL);
    }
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
    CHECK(risk("run_command", "{\"command\":\"ls\"}") == RISK_EXEC);
    CHECK(risk("fetch_url", "{\"url\":\"http://x\"}") == RISK_EXEC);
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
    CHECK(!plan_of("{\"steps\":[{\"step\":\"a\",\"status\":\"in_progress\"},{\"step\":\"b\",\"status\":\"in_progress\"}]}", err));
    HAS(err, "one step");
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
    const char *small = "[{\"role\":\"user\",\"content\":\"hi\",\"t\":1},"
                        "{\"role\":\"assistant\",\"content\":\"\",\"reasoning_content\":\"think\",\"stats\":{},"
                        "\"tool_calls\":[{\"id\":\"c1\",\"type\":\"function\",\"function\":{\"name\":\"read_file\",\"arguments\":\"{}\"}}]},"
                        "{\"role\":\"tool\",\"tool_call_id\":\"c1\",\"name\":\"read_file\",\"content\":\"x\",\"ok\":true}]";
    jval *msgs = json_parse(small, strlen(small), NULL, 0);
    char *req = prompt_request("SYSTEM", "[CTX]", msgs, "low", 32768, "[]");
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

    // a long session: the oldest messages go, the rest starts at a user message, the system text says so
    jw w;
    jw_init(&w);
    jw_arr(&w);
    char big[3001];
    memset(big, 'a', 3000);
    big[3000] = 0;
    for (int i = 0; i < 20; i++) {
        big[0] = (char)('A' + i);
        jw_obj(&w);
        jw_kstr(&w, "role", i % 2 ? "assistant" : "user");
        jw_kstr(&w, "content", big);
        jw_obj_end(&w);
    }
    jw_arr_end(&w);
    msgs = json_parse(w.buf, w.len, NULL, 0);
    req = prompt_request("SYSTEM", "[CTX]", msgs, "none", 4096, "[]");
    r = json_parse(req, strlen(req), NULL, 0);
    m = json_get(r, "messages");
    CHECK(m->len > 2 && m->len < 20);
    CHECK(!strcmp(json_str(json_get(json_at(m, 0), "content"), ""), "SYSTEM"));   // the opening stays the same
    CHECK(!strcmp(json_str(json_get(json_at(m, 1), "role"), ""), "user"));
    HAS(json_str(json_get(json_at(m, 1), "content"), ""), "[CTX]");
    HAS(json_str(json_get(json_at(m, 1), "content"), ""), "left out");
    CHECK(json_str(json_get(json_at(m, m->len - 1), "content"), "")[0] == 'A' + 19);        // the newest stays
    size_t kept = 0;
    for (size_t i = 2; i < m->len; i++) kept += strlen(json_str(json_get(json_at(m, i), "content"), ""));
    kept += 3001;   // the first, without the context
    CHECK(kept <= 16000 * 6 / 10);   // down to 60% of the room, so the next cut is far away
    json_free(r);
    free(req);
    json_free(msgs);
    jw_free(&w);
}

// ---------------------------------------------------------------------------------------------------- store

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

    CHECK(store_project_delete(p.id));
    CHECK(!store_session_get(s.id, &g));
    CHECK(os_is_dir(p.folder));             // the work folder stays
    CHECK(!store_project_delete(CHAT_PROJECT));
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
    test_permissions();
    test_plan();
    test_prompt();
    test_store();
    test_asters();
    test_events();
    test_sse();
    os_rmtree(g_tmp);
    printf("%d checks, %d failed\n", g_run, g_failed);
    return g_failed ? 1 : 0;
}
