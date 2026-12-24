// Tests of the web UI's C side (web/ui), built natively: the browser is replaced by the js_* functions below, which
// record what the UI draws and asks for. Markdown, escaping, formatting, loading a session, events, the draft and
// attachment flows, and the controls each view draws.
//   make tests/test_ui && ./tests/test_ui
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../web/ui/app.h"
#include "../web/ui/js.h"
#include "../web/ui/net.h"
#include "../web/ui/text/fmt.h"
#include "../web/ui/text/md.h"
#include "../web/ui/views/views.h"

static int g_run, g_failed, composer_draws;
static bool panel_open;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        g_run++;                                                                                   \
        if (!(cond)) { g_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); }   \
    } while (0)

#define HAS(text, part)                                                                                  \
    do {                                                                                                 \
        const char *t_ = (text);                                                                         \
        g_run++;                                                                                         \
        if (!t_ || !strstr(t_, (part))) {                                                                \
            g_failed++;                                                                                  \
            printf("  FAIL %s:%d: \"%s\" not in:\n%s\n", __FILE__, __LINE__, (part), t_ ? t_ : "(null)"); \
        }                                                                                                \
    } while (0)

#define LACKS(text, part)                                                                            \
    do {                                                                                             \
        const char *t_ = (text);                                                                     \
        g_run++;                                                                                     \
        if (t_ && strstr(t_, (part))) {                                                              \
            g_failed++;                                                                              \
            printf("  FAIL %s:%d: \"%s\" should not be in:\n%s\n", __FILE__, __LINE__, (part), t_);  \
        }                                                                                            \
    } while (0)

/* ---------------- the browser, recorded ---------------- */

static struct { char id[32]; buf html; } g_regions[64];
static int g_nregions;

static struct { int req; char method[8]; char url[300]; char body[4096]; } g_fetch[256];
static int g_nfetch;

static char g_sse[300], g_op[32], g_arg[300];
static double g_now = 1765000000000.0;   // 2025-12-06, in ms

static buf *region_buf(const char *id) {
    for (int i = 0; i < g_nregions; i++) if (!strcmp(g_regions[i].id, id)) return &g_regions[i].html;
    snprintf(g_regions[g_nregions].id, sizeof(g_regions[0].id), "%s", id);
    return &g_regions[g_nregions++].html;
}

static const char *region(const char *id) { return buf_str(region_buf(id)); }

void js_render(const char *id, int idn, const char *html, int hn, int append) {
    char name[32];
    snprintf(name, sizeof(name), "%.*s", idn, id);
    if (!strcmp(name, "composer")) composer_draws++;
    buf *b = region_buf(name);
    if (!append) buf_clear(b);
    buf_put(b, html, (size_t)hn);
}

static void record(int req, const char *method, const char *url, int un, const char *body, int bn) {
    int i = g_nfetch++ % 256;
    g_fetch[i].req = req;
    snprintf(g_fetch[i].method, sizeof(g_fetch[i].method), "%s", method);
    snprintf(g_fetch[i].url, sizeof(g_fetch[i].url), "%.*s", un, url);
    snprintf(g_fetch[i].body, sizeof(g_fetch[i].body), "%.*s", bn, body);
}

void js_fetch(int req, const char *method, int mn, const char *url, int un, const char *body, int bn) {
    char m[8];
    snprintf(m, sizeof(m), "%.*s", mn, method);
    record(req, m, url, un, body, bn);
}

void js_upload(int req, const char *url, int un, int slot) { record(req, "UPLOAD", url, un, "", 0); }
void js_sse(const char *url, int un) { snprintf(g_sse, sizeof(g_sse), "%.*s", un, url); }
void js_timer(int id, int ms) {}
double js_now(void) { return g_now; }
int js_tz(void) { return 0; }
void js_do(const char *op, int on, const char *arg, int an) {
    if (!strcmp(op, "panel")) panel_open = *arg != 0;
    snprintf(g_op, sizeof(g_op), "%.*s", on, op);
    snprintf(g_arg, sizeof(g_arg), "%.*s", an, arg);
}
char *js_load(const char *key, int kn) { return NULL; }
int js_confirm(const char *text, int tn) { return 1; }

// the last request with this method whose URL starts with url; -1 if none
static int find_fetch(const char *method, const char *url) {
    for (int i = g_nfetch - 1; i >= 0 && i >= g_nfetch - 256; i--)
        if (!strcmp(g_fetch[i % 256].method, method) && !strncmp(g_fetch[i % 256].url, url, strlen(url))) return i % 256;
    return -1;
}

// answer the last such request, then draw, as main.c does
static void answer(const char *method, const char *url, int status, const char *body) {
    int i = find_fetch(method, url);
    CHECK(i >= 0);
    if (i < 0) { printf("  (no %s %s)\n", method, url); return; }
    net_done(g_fetch[i].req, status, body);
    render_flush();
}

static void event(const char *json) {
    app_event(json);
    render_flush();
}

static void action(const char *name, const char *value, const char *fields) {
    app_action(name, value, fields);
    render_flush();
}

static char *md(const char *src) {
    static buf b;
    buf_clear(&b);
    md_render(&b, src);
    return b.p ? b.p : "";
}

/* ---------------- text ---------------- */

static void test_escaping(void) {
    buf b = {0};
    buf_esc(&b, "<a href=\"x\">'&'</a>");
    CHECK(!strcmp(buf_str(&b), "&lt;a href=&quot;x&quot;&gt;&#39;&amp;&#39;&lt;/a&gt;"));
    buf_clear(&b);
    buf_url(&b, "a b/é?&.txt");
    CHECK(!strcmp(buf_str(&b), "a%20b%2F%C3%A9%3F%26.txt"));
    buf_free(&b);
}

static void test_markdown(void) {
    HAS(md("# Title\nsome **bold** and *it* and `x<y`"), "<h1>Title</h1>");
    HAS(md("some **bold** and *it* and `x<y`"), "<strong>bold</strong> and <em>it</em> and <code>x&lt;y</code>");
    HAS(md("a snake_case_name stays"), "snake_case_name");
    HAS(md("```c\nint a = b < c;\n```"), "<pre><code>int a = b &lt; c;\n</code></pre>");
    HAS(md("```\nstill streaming <b>"), "<pre><code>still streaming &lt;b&gt;\n</code></pre>");
    HAS(md("- one\n- two\n\n1. first\n2. second"), "<ul><li>one</li><li>two</li></ul><ol><li>first</li><li>second</li></ol>");
    HAS(md("| a | b |\n|---|---|\n| 1 | 2 |"), "<table><tr><th>a</th><th>b</th></tr><tr><td>1</td><td>2</td></tr></table>");
    HAS(md("> quoted"), "<blockquote>quoted</blockquote>");
    HAS(md("see [the docs](https://example.com/a?b=1&c=2)."), "<a href=\"https://example.com/a?b=1&amp;c=2\" target=\"_blank\" rel=\"noopener noreferrer\">the docs</a>.");
    HAS(md("at https://example.com/x, then"), "<a href=\"https://example.com/x\"");
    HAS(md("at https://example.com/x, then"), "</a>, then");
    LACKS(md("[click](javascript:alert(1))"), "<a");
    LACKS(md("<script>alert(1)</script> <img src=x onerror=alert(1)>"), "<script");
    LACKS(md("<script>alert(1)</script> <img src=x onerror=alert(1)>"), "<img");
    LACKS(md("[x](https://a.com/\"onmouseover=alert(1))"), "\"onmouseover");
    HAS(md("line one\nline two"), "<p>line one<br>line two</p>");
    HAS(md("---"), "<hr>");
}

static void test_format(void) {
    buf b = {0};
    fmt_count(&b, 1234567);
    CHECK(!strcmp(buf_str(&b), "1,234,567"));
    buf_clear(&b);
    fmt_size(&b, 1536);
    CHECK(!strcmp(buf_str(&b), "1.5 KB"));
    fmt_tz = 0;
    const double now = 1765000000;   // Sat 2025-12-06 05:46 UTC
    buf_clear(&b);
    fmt_ago(&b, now - 300, now);
    CHECK(!strcmp(buf_str(&b), "5 min ago"));
    buf_clear(&b);
    fmt_ago(&b, now - 86400, now);
    CHECK(!strcmp(buf_str(&b), "yesterday"));
    buf_clear(&b);
    fmt_ago(&b, now - 40 * 86400, now);
    CHECK(!strcmp(buf_str(&b), "27 Oct"));
    buf_clear(&b);
    fmt_when(&b, now + 1500, now);
    CHECK(!strcmp(buf_str(&b), "in 25 min"));
    buf_clear(&b);
    fmt_when(&b, now + 2 * 86400, now);
    CHECK(!strcmp(buf_str(&b), "Mon 05:46"));
    buf_clear(&b);
    fmt_tz = 60;
    fmt_when(&b, now + 5 * 3600, now);
    CHECK(!strcmp(buf_str(&b), "today 11:46"));
    fmt_tz = 0;
    const struct { double s; bool tenths; const char *text; } secs[] = {
        {8.42, true, "8.4 s"}, {8.42, false, "8 s"}, {59.97, true, "59 s"}, {60, false, "1 min"},
        {73.4, true, "1 min 13 s"}, {3599.6, false, "60 min"}, {7512, false, "2 h 5 min"},
    };
    for (size_t i = 0; i < sizeof(secs) / sizeof(secs[0]); i++) {
        buf_clear(&b);
        fmt_secs(&b, secs[i].s, secs[i].tenths);
        if (strcmp(buf_str(&b), secs[i].text)) printf("  fmt_secs(%g): %s\n", secs[i].s, buf_str(&b));
        CHECK(!strcmp(buf_str(&b), secs[i].text));
    }
    buf_free(&b);
}

/* ---------------- the page ---------------- */

static const char *STATE =
    "{\"inference_engine\":\"asterism-inferenz\",\"model_id\":\"custom\",\"version\":\"0.9\",\"seq\":10,\"model_url\":\"http://127.0.0.1:9/v1\",\"engine\":false,\"data\":\"/d\","
    "\"catalog\":{\"asterism-inferenz\":[{\"id\":\"custom\",\"disk\":120000000000,\"ram\":20000000000}],"
    "\"ollama\":[{\"id\":\"standard\",\"disk\":2400000000,\"ram\":4300000000,\"tok_s\":23.4}]},"
    "\"updates\":{\"launcher\":true,\"managed\":true,\"previous\":\"0.8.0\"},"
    "\"home\":\"/h\",\"busy\":[],\"settings\":{\"mode\":\"auto\",\"effort\":\"high\",\"context\":32768,"
    "\"listen_host\":\"0.0.0.0\",\"listen_port\":9180,\"remote\":true},"
    "\"telegram\":{\"enabled\":true,\"paired\":false,\"pair_code\":\"123456\",\"bot\":\"astbot\",\"error\":\"\"},"
    "\"projects\":[{\"id\":\"chat\",\"name\":\"Chat\",\"folder\":\"\",\"mode\":\"auto\",\"created\":1},"
    "{\"id\":\"p1\",\"name\":\"Web <app>\",\"folder\":\"/h/web\",\"mode\":\"manual\",\"created\":2}]}";

static const char *SESSIONS =
    "[{\"id\":\"s1\",\"project\":\"p1\",\"title\":\"Fix <b>the</b> build\",\"mode\":\"manual\",\"effort\":\"high\","
    "\"aster\":\"\",\"created\":1,\"updated\":2},"
    "{\"id\":\"s2\",\"project\":\"chat\",\"title\":\"Hello\",\"mode\":\"auto\",\"effort\":\"low\",\"aster\":\"a1\","
    "\"created\":1,\"updated\":1}]";

static const char *SNAPSHOT =
    "{\"seq\":20,\"session\":{\"id\":\"s1\",\"project\":\"p1\",\"title\":\"Fix <b>the</b> build\",\"mode\":\"manual\","
    "\"effort\":\"high\"},\"busy\":false,\"workdir\":\"/h/web\",\"files_dir\":\"/d/sessions/s1/files\","
    "\"messages\":["
    "{\"role\":\"user\",\"content\":\"make it <script>alert(1)</script>\\n\\n[Attached, in /d/f: a.txt (3 bytes)]\","
    "\"files\":[\"\\\"><img src=x onerror=alert(1)>\"]},"
    "{\"role\":\"assistant\",\"content\":\"\",\"reasoning_content\":\"plan\",\"tool_calls\":[{\"id\":\"c1\",\"type\":"
    "\"function\",\"function\":{\"name\":\"write_file\",\"arguments\":\"{\\\"path\\\":\\\"a.c\\\",\\\"content\\\":"
    "\\\"x\\\\ny\\\"}\"}}],\"stats\":{\"prompt\":1200,\"cached\":1000,\"generated\":40,\"tps\":9.5,\"ttft\":1.25}},"
    "{\"role\":\"tool\",\"tool_call_id\":\"c1\",\"name\":\"write_file\",\"content\":\"wrote 3 bytes <ok>\",\"ok\":true},"
    "{\"role\":\"assistant\",\"content\":\"Done: **built**.\"}"
    "],\"files\":[{\"name\":\"a.txt\",\"size\":3}],\"live\":null}";

static void start(void) {
    app_start();
    render_flush();
    answer("GET", "/api/state", 200, STATE);
    answer("GET", "/api/sessions", 200, SESSIONS);   // nothing saved: a draft in Chat
    answer("GET", "/api/asters", 200, "[]");
}

static void test_start_and_sidebar(void) {
    start();
    CHECK(!strcmp(g_sse, "/api/events?after=10"));
    const char *side = region("side");
    HAS(side, "data-a=\"new\" data-v=\"chat\"");
    HAS(side, "data-a=\"project-new\"");
    HAS(side, "Web &lt;app&gt;");
    HAS(side, "Fix &lt;b&gt;the&lt;/b&gt; build");
    HAS(side, "data-a=\"open\" data-v=\"s1\"");
    HAS(side, "class=\"conv active draft\"");          // the draft in Chat
    LACKS(side, "data-a=\"view\" data-v=\"asters\"");
    HAS(side, "data-a=\"del-session\" data-v=\"s1\" title=\"Delete session\"");
    HAS(side, "aria-label=\"Delete session\"><svg");
    HAS(region("composer"), "<textarea id=\"input\" name=\"text\"");
    HAS(region("composer"), "data-a=\"send\"");
    HAS(region("composer"), "<option value=\"auto\" selected>");   // the Chat project's mode
    HAS(region("view"), "<div class=\"empty\"></div>");
    CHECK(!*region("foot"));   // a draft in Chat has no folder yet
}

static void test_session(void) {
    action("open", "s1", "{}");
    CHECK(S.loading);
    answer("GET", "/api/sessions/s1", 200, SNAPSHOT);
    CHECK(!S.loading && S.nmsgs == 4);
    CHECK(!strcmp(g_sse, "/api/events?after=10"));   // the older of the page's and the session's positions
    const char *v = region("view");
    HAS(v, "make it &lt;script&gt;alert(1)&lt;/script&gt;");
    LACKS(v, "[Attached, in");
    HAS(v, "&quot;&gt;&lt;img src=x onerror=alert(1)&gt;");
    LACKS(v, "<img");
    HAS(v, "%22%3E%3Cimg%20src%3Dx%20onerror%3Dalert%281%29%3E");   // the download link
    HAS(v, "<div class=\"tool done\">");
    HAS(v, "<b>write_file</b> <span class=\"brief\">a.c</span>");
    HAS(v, "content:\nx\ny");
    HAS(v, "wrote 3 bytes &lt;ok&gt;");
    HAS(v, "40 tokens · 9.5 tok/s · prompt 1,200 (1,000 cached) · first token 1.2 s");
    HAS(v, "Done: <strong>built</strong>.");
    LACKS(region("head"), "/h/web");
    LACKS(region("head"), "data-a=\"files\"");
    HAS(region("foot"), "data-a=\"copy\" data-v=\"/h/web\"");   // the folders, below the message box
    HAS(region("foot"), "/d/sessions/s1/files");
    HAS(region("controls"), "<option value=\"manual\" selected>");
}

static void test_events(void) {
    event("{\"seq\":21,\"type\":\"busy\",\"session\":\"s1\",\"busy\":true}");
    CHECK(S.busy);
    HAS(region("controls"), "data-a=\"stop\"");
    HAS(region("controls"), "data-a=\"send\">Steer</button>");
    LACKS(region("controls"), ">Send</button>");
    event("{\"seq\":22,\"type\":\"delta\",\"session\":\"s1\",\"r\":\"thinking hard\"}");
    event("{\"seq\":23,\"type\":\"delta\",\"session\":\"s1\",\"c\":\"Hello <you>\"}");
    event("{\"seq\":23,\"type\":\"delta\",\"session\":\"s1\",\"c\":\"Hello <you>\"}");   // repeated: skipped
    HAS(region("live"), "thinking hard");
    HAS(region("live"), "Hello &lt;you&gt;");
    LACKS(region("live"), "Hello &lt;you&gt;Hello");
    event("{\"seq\":24,\"type\":\"delta\",\"session\":\"other\",\"c\":\"NOT MINE\"}");
    LACKS(region("live"), "NOT MINE");
    event("{\"seq\":25,\"type\":\"call\",\"session\":\"s1\",\"i\":0,\"id\":\"c9\",\"name\":\"run_command\",\"a\":\"{\\\"comm\"}");
    event("{\"seq\":26,\"type\":\"call\",\"session\":\"s1\",\"i\":0,\"id\":\"\",\"name\":\"\",\"a\":\"and\\\":\\\"ls\\\"}\"}");
    HAS(region("live"), "<div class=\"tool writing\">");
    HAS(region("live"), "<span class=\"brief\">ls</span>");
    HAS(region("live"), "Writing · ");
    // the reply is saved: it joins the history once, and leaves the live area
    const char *msg = "{\"seq\":27,\"type\":\"message\",\"session\":\"s1\",\"n\":4,\"message\":{\"role\":\"assistant\","
                      "\"content\":\"Hello <you>\",\"tool_calls\":[{\"id\":\"c9\",\"type\":\"function\",\"function\":"
                      "{\"name\":\"run_command\",\"arguments\":\"{\\\"command\\\":\\\"ls\\\"}\"}}]}}";
    event(msg);
    CHECK(S.nmsgs == 5 && S.saved);
    HAS(region("hist"), "id=\"m4\"");
    LACKS(region("live"), "Hello");
    event("{\"seq\":28,\"type\":\"message\",\"session\":\"s1\",\"n\":4,\"message\":{\"role\":\"assistant\",\"content\":\"again\"}}");
    CHECK(S.nmsgs == 5);
    // an approval
    event("{\"seq\":29,\"type\":\"tool\",\"session\":\"s1\",\"i\":0,\"state\":\"waiting\"}");
    event("{\"seq\":30,\"type\":\"approval\",\"session\":\"s1\",\"id\":\"k1\",\"i\":0,\"tool\":\"run_command\","
          "\"summary\":\"ls <dir>\",\"risk\":\"exec\",\"pending\":true}");
    HAS(region("live"), "data-a=\"approve\" data-v=\"1\"");
    HAS(region("live"), "data-a=\"approve\" data-v=\"0\"");
    HAS(region("live"), "ls &lt;dir&gt;");
    HAS(region("m4"), "<div class=\"tool waiting\">");
    action("approve", "1", "{}");
    int i = find_fetch("POST", "/api/sessions/s1/approve");
    CHECK(i >= 0 && strstr(g_fetch[i].body, "\"id\":\"k1\"") && strstr(g_fetch[i].body, "\"allow\":true"));
    event("{\"seq\":31,\"type\":\"approval\",\"session\":\"s1\",\"id\":\"k1\",\"pending\":false,\"allowed\":true}");
    LACKS(region("live"), "data-a=\"approve\"");
    event("{\"seq\":32,\"type\":\"tool\",\"session\":\"s1\",\"i\":0,\"state\":\"running\"}");
    HAS(region("m4"), "<div class=\"tool running\">");
    event("{\"seq\":33,\"type\":\"message\",\"session\":\"s1\",\"n\":5,\"message\":{\"role\":\"tool\",\"tool_call_id\":"
          "\"c9\",\"name\":\"run_command\",\"content\":\"a.c\",\"ok\":false}}");
    HAS(region("m4"), "<div class=\"tool fail\">");
    event("{\"seq\":34,\"type\":\"error\",\"session\":\"s1\",\"text\":\"model <down>\"}");
    HAS(region("live"), "model &lt;down&gt;");
    event("{\"seq\":35,\"type\":\"busy\",\"session\":\"s1\",\"busy\":false}");
    CHECK(!S.busy);
    HAS(region("controls"), "data-a=\"send\">Send</button>");
    LACKS(region("controls"), ">Steer</button>");
    // a gap in the messages: the session is loaded again
    g_nfetch = 0;
    event("{\"seq\":36,\"type\":\"message\",\"session\":\"s1\",\"n\":9,\"message\":{\"role\":\"user\",\"content\":\"?\"}}");
    CHECK(find_fetch("GET", "/api/sessions/s1") >= 0 && S.loading);
    answer("GET", "/api/sessions/s1", 200, SNAPSHOT);
    // other sessions: a busy dot, an approval waiting, notices
    event("{\"seq\":40,\"type\":\"busy\",\"session\":\"s2\",\"busy\":true}");
    HAS(region("side"), "class=\"dot busy\"");
    event("{\"seq\":41,\"type\":\"approval\",\"session\":\"s2\",\"id\":\"k7\",\"i\":0,\"tool\":\"x\",\"pending\":true}");
    HAS(region("side"), "class=\"need\"");
    HAS(region("toasts"), "Hello is waiting for your approval.");
    event("{\"seq\":42,\"type\":\"notify\",\"session\":\"s2\",\"text\":\"Disk <90%>\"}");
    HAS(region("toasts"), "Disk &lt;90%&gt;");
    g_nfetch = 0;
    event("{\"seq\":43,\"type\":\"changed\",\"what\":\"sessions\"}");
    app_timer(T_REFETCH);
    CHECK(find_fetch("GET", "/api/sessions") >= 0);
}

static void test_attach_and_send(void) {
    g_nfetch = 0;
    app_pick(3, "a b.txt", 2048);
    render_flush();
    int i = find_fetch("UPLOAD", "/api/sessions/s1/files?name=a%20b.txt");
    CHECK(i >= 0);
    HAS(region("attach"), "uploading");
    action("send", "", "{\"text\":\"look at it\"}");
    CHECK(find_fetch("POST", "/api/sessions/s1/send") < 0);   // the file is still on its way
    net_done(g_fetch[i].req, 200, "{\"ok\":true}");
    render_flush();
    i = find_fetch("POST", "/api/sessions/s1/send");
    CHECK(i >= 0 && strstr(g_fetch[i].body, "\"text\":\"look at it\"") && strstr(g_fetch[i].body, "\"files\":[\"a b.txt\"]"));
    CHECK(S.npicks == 0);
    CHECK(!strcmp(g_op, "clear") || !strcmp(g_op, "save"));
}

static void test_draft(void) {
    g_nfetch = 0;
    action("new", "p1", "{}");
    CHECK(!S.cur[0] && !strcmp(S.draft_project, "p1"));
    HAS(region("controls"), "<option value=\"manual\" selected>");   // the project's mode
    action("effort", "low", "{}");
    CHECK(!strcmp(S.draft_effort, "low") && g_nfetch == 0);
    action("send", "", "{\"text\":\"start here\"}");
    int i = find_fetch("POST", "/api/sessions");
    CHECK(i >= 0 && strstr(g_fetch[i].body, "\"project\":\"p1\""));
    const char *made = "{\"seq\":50,\"session\":{\"id\":\"s9\",\"project\":\"p1\",\"title\":\"New session\",\"mode\":"
                       "\"manual\",\"effort\":\"high\"},\"busy\":false,\"workdir\":\"/h/web\",\"files_dir\":\"/d/s9\","
                       "\"messages\":[],\"files\":[],\"live\":null}";
    answer("POST", "/api/sessions", 200, made);
    CHECK(!strcmp(S.cur, "s9"));
    i = find_fetch("POST", "/api/sessions/s9");
    CHECK(i >= 0 && strstr(g_fetch[i].body, "\"effort\":\"low\""));
    CHECK(find_fetch("POST", "/api/sessions/s9/send") < 0);   // after the effort is set
    answer("POST", "/api/sessions/s9", 200, "{\"id\":\"s9\",\"project\":\"p1\",\"title\":\"New session\",\"mode\":"
                                            "\"manual\",\"effort\":\"low\"}");
    i = find_fetch("POST", "/api/sessions/s9/send");
    CHECK(i >= 0 && strstr(g_fetch[i].body, "start here"));
}

static void test_views(void) {
    action("view", "explore", "{}");
    HAS(region("panel-head"), ">Explorer<");
    LACKS(region("side"), "data-a=\"view\"");
    HAS(region("panel-content"), "Inspect next token");
    action("explore", "start", "{\"prompt\":\"The <test>\"}");
    const char *choices = "{\"candidates\":[{\"text\":\" yes\",\"id\":1,\"prob\":0.6,\"logprob\":-0.510826,\"filtered\":1,\"pick\":true},"
                          "{\"text\":\" <no>\",\"id\":2,\"prob\":0.2,\"logprob\":-1.60944,\"filtered\":0,\"pick\":false}]}";
    answer("POST", "/api/explore", 200, choices);
    HAS(region("panel-content"), "60.00%");
    HAS(region("panel-content"), "&lt;no&gt;");
    HAS(region("panel-content"), "Temperature slider");
    HAS(region("panel-content"), "Min P slider");
    action("explore", "tune", "{\"temperature\":\"1.5\",\"min_p\":\"0.01\"}");
    int tune = find_fetch("POST", "/api/explore");
    HAS(g_fetch[tune].body, "\"temperature\":1.5");
    HAS(g_fetch[tune].body, "\"min_p\":0.01");
    action("explore", "tune", "{\"temperature\":\"2\",\"min_p\":\"0.001\"}");
    CHECK(find_fetch("POST", "/api/explore") == tune);
    answer("POST", "/api/explore", 200, choices);
    tune = find_fetch("POST", "/api/explore");
    HAS(g_fetch[tune].body, "\"temperature\":2");
    HAS(g_fetch[tune].body, "\"tokens\":[]");
    const char *many = "{\"seed\":32,\"total\":300,\"page_size\":64,\"candidates\":["
        "{\"id\":1,\"text\":\" yes\",\"prob\":0.4,\"pick\":true},{\"id\":2,\"text\":\" no\"}]}";
    answer("POST", "/api/explore", 200, many);
    HAS(region("lab-results"), "300 match Min P");
    HAS(region("lab-results"), "Next page");
    action("explore", "page-go", "{\"rank\":\"200\"}");
    tune = find_fetch("POST", "/api/explore");
    HAS(g_fetch[tune].body, "\"offset\":199");
    HAS(g_fetch[tune].body, "\"seed\":32");
    answer("POST", "/api/explore", 200, "{\"total\":300,\"offset\":192,\"page_size\":64,\"draw\":{\"id\":1,\"text\":\" yes\",\"pick\":true},"
        "\"candidates\":[{\"id\":193,\"text\":\" later\"},{\"id\":194,\"text\":\" other\"}]}");
    HAS(region("lab-results"), "193–194 of 300");
    HAS(region("lab-results"), "Show draw");
    action("explore", "pick-1", "{}");
    tune = find_fetch("POST", "/api/explore");
    HAS(g_fetch[tune].body, "\"tokens\":[194]");
    HAS(g_fetch[tune].body, "\"min_p\":0.001");
    answer("POST", "/api/explore", 200, choices);
    action("explore", "back-0", "{}");
    action("explore", "defaults", "{}");
    answer("POST", "/api/explore", 200, choices);
    action("explore", "peek-1", "{}");
    answer("POST", "/api/explore", 200, "{\"preview\":\" <result>\"}");
    HAS(region("panel-content"), "&lt;result&gt;");
    action("explore", "pick-1", "{}");
    int step = find_fetch("POST", "/api/explore");
    CHECK(step >= 0 && strstr(g_fetch[step].body, "\"tokens\":[2]"));
    answer("POST", "/api/explore", 200, choices);
    HAS(region("panel-content"), "class=\"forced\"");
    HAS(region("panel-content"), "Perplexity <b>5.00</b>");
    action("explore", "next", "{}");
    answer("POST", "/api/explore", 200, choices);
    HAS(region("panel-content"), "Perplexity <b>2.89</b> · 2 tokens");
    action("explore", "back-1", "{}");
    HAS(region("panel-content"), "Perplexity <b>5.00</b>");
    action("explore", "back-0", "{}");
    HAS(region("panel-content"), "Perplexity <b>—</b>");
    LACKS(region("panel-content"), "class=\"forced\"");
    action("explore", "next", "{}");
    step = find_fetch("POST", "/api/explore");
    CHECK(step >= 0 && strstr(g_fetch[step].body, "\"tokens\":[1]"));
    answer("POST", "/api/explore", 200, "{\"done\":true}");
    HAS(region("panel-content"), "End of generation");
    HAS(region("panel-content"), "Perplexity <b>1.67</b>");
    action("explore", "reset", "{}");
    HAS(region("panel-content"), "Reasoning on");
    action("explore", "start", "{\"mode\":\"2\",\"prompt\":\"Two days?\"}");
    step = find_fetch("POST", "/api/explore");
    HAS(g_fetch[step].body, "\"reasoning\":true");
    const char *thinking =
        "{\"phase\":\"reasoning\",\"context\":19,\"context_limit\":4096,\"cached_tokens\":5,\"prompt_tokens\":19,"
        "\"reasoning_tokens\":0,\"answer_tokens\":0,\"top_gap\":0.45,\"top5_mass\":0.85,\"entropy_bits\":2.5,"
        "\"sample_entropy_bits\":1.2,\"experts_per_layer\":512,\"routing\":["
        "{\"mass\":0.55,\"ids\":[3,7],\"weights\":[0.75,0.25]},{\"mass\":0.3,\"ids\":[121,9],\"weights\":[0.7,0.3]}],"
        "\"end_reasoning\":{\"id\":12,\"text\":\"</think>\"},\"candidates\":[{\"id\":5,\"text\":\" test\",\"pick\":true}]}";
    answer("POST", "/api/explore", 200, thinking);
    HAS(region("panel-content"), "End reasoning");
    HAS(region("panel-content"), "19 / 4096 tokens");
    HAS(region("panel-content"), "4077 remaining");
    HAS(region("panel-content"), "5 cached");
    HAS(region("panel-content"), "2.50 bits");
    HAS(region("panel-content"), "1.20 bits");
    HAS(region("panel-content"), "45.00 pp");
    HAS(region("panel-content"), "85.00%");
    HAS(region("panel-content"), "Expert routing");
    action("explore", "layer-1", "{}");
    HAS(region("panel-content"), "Layer 2");
    HAS(region("panel-content"), "#121");
    HAS(region("panel-content"), "70.0%");
    action("explore", "end-reasoning", "{}");
    step = find_fetch("POST", "/api/explore");
    HAS(g_fetch[step].body, "\"tokens\":[12]");
    HAS(g_fetch[step].body, "\"reasoning\":true");
    answer("POST", "/api/explore", 200, choices);
    HAS(region("panel-content"), "Answer");
    LACKS(region("panel-content"), "End reasoning");
    action("explore", "mode-1", "{}");
    step = find_fetch("POST", "/api/explore");
    HAS(g_fetch[step].body, "\"reasoning\":false");
    HAS(g_fetch[step].body, "\"tokens\":[]");
    answer("POST", "/api/explore", 200, choices);
    int prior = g_nfetch;
    action("explore", "mode-2", "{}");
    CHECK(g_nfetch == prior);
    HAS(region("panel-content"), "&lt;/think&gt;");
    action("explore", "back-0", "{}");
    HAS(region("panel-content"), "End reasoning");
    action("explore", "mode-0", "{}");
    step = find_fetch("POST", "/api/explore");
    LACKS(g_fetch[step].body, "\"reasoning\"");
    answer("POST", "/api/explore", 200, choices);
    LACKS(region("panel-content"), "Expert routing");
    action("explore", "reset", "{}");
    action("view", "settings", "{}");
    const char *v = region("panel-content");
    HAS(v, "data-a=\"settings-save\"");
    HAS(v, "name=\"temperature\"");
    HAS(v, "name=\"min_p\"");
    HAS(v, "data-a=\"tg-save\"");
    HAS(v, "All network interfaces");
    HAS(v, "0.0.0.0:9180");
    HAS(v, "Turn off remote access");
    HAS(v, "OpenAI-compatible API");
    HAS(v, "aria-label=\"Help for Remote access\"");
    const char *topics[] = {"remote", "telegram", "sandbox", "tools", "memory", "skills", "defaults", "inference", "sampling"};
    for (size_t i = 0; i < sizeof(topics) / sizeof(topics[0]); i++) {
        int requests = g_nfetch;
        action("help", topics[i], "{}");
        HAS(region("modal"), "aria-labelledby=\"help-title\"");
        HAS(region("modal"), "Close help");
        if (!i) HAS(region("modal"), "API keys cannot open your chats");
        action("close", "", "{}");
        CHECK(!*region("modal") && S.view == V_SETTINGS && g_nfetch == requests);
    }
    LACKS(v, "Key saved · local only");
    HAS(v, "<code>/pair 123456</code>");
    HAS(v, "@astbot");
    HAS(v, "Check for updates");
    HAS(v, "Restore 0.8.0");
    HAS(v, "Stop Asterism");
    LACKS(v, "Update and restart");
    action("update", "check", "{}");
    HAS(region("updates"), "Checking GitHub");
    answer("POST", "/api/updates/check", 200,
           "{\"updates\":{\"launcher\":true,\"managed\":true,\"latest\":\"1.0.0\",\"available\":true}}");
    HAS(region("updates"), "releases/tag/v1.0.0");
    HAS(region("updates"), "Update and restart");
    HAS(v, "custom · 120.0 GB");
    LACKS(v, "standard ·");
    action("engine", "ollama", "{}");
    HAS(region("card"), "lamp red\">Not loaded");
    LACKS(region("card"), "ollama");
    LACKS(region("card"), "standard");
    v = region("panel-content");
    HAS(v, "standard · 2.4 GB disk · 4.3 GB RAM");
    LACKS(v, "custom ·");
    HAS(v, "model-download");
    HAS(v, "~23.4 tok/s");
    HAS(v, "Benchmark hardware");
    S.ticks = 4;
    app_timer(T_TICK);
    answer("GET", "/api/downloads", 200,
           "[{\"model\":\"Test\",\"name\":\"model.gguf\",\"received\":1250000000,\"total\":2000000000,\"percent\":62.5},"
           "{\"engine\":\"vllm\",\"name\":\"torch\",\"percent\":29},{\"engine\":\"vllm\",\"name\":\"a<b\"}]");
    HAS(region("downloads"), "62.5%");
    HAS(region("downloads"), "1.25 / 2.00 GB");
    HAS(region("downloads"), "29.0%");
    HAS(region("downloads"), "a&lt;b");
    HAS(region("downloads"), "Downloading…");
    action("view", "explore", "{}");
    HAS(region("side-downloads"), "62.5%");
    app_timer(T_TICK);
    answer("GET", "/api/downloads", 200, "[]");
    CHECK(!*region("side-downloads"));
    action("view", "settings", "{}");
    action("benchmark", "", "{}");
    CHECK(find_fetch("POST", "/api/benchmark") >= 0);
    action("model-save", "", "{\"inference_engine\":\"ollama\",\"model_id\":\"standard\"}");
    int post = find_fetch("POST", "/api/settings");
    CHECK(post >= 0 && strstr(g_fetch[post].body, "standard"));
    action("view", "asters", "{}");
    answer("GET", "/api/asters", 200,
           "[{\"id\":\"a1\",\"name\":\"Disk <watch>\",\"project\":\"chat\",\"schedule\":\"every 2h\",\"check\":\"df -h\","
           "\"when\":\"changes\",\"mode\":\"auto\",\"prompt\":\"Tell me\",\"enabled\":true,\"created\":1,"
           "\"last_run\":0,\"next_run\":1765001500,\"last_note\":\"\",\"last_session\":\"s2\"}]");
    v = region("panel-content");
    HAS(v, "Disk &lt;watch&gt;");
    HAS(v, "data-a=\"aster-run\" data-v=\"a1\"");
    HAS(v, "data-a=\"open\" data-v=\"s2\"");
    HAS(v, "wakes the model when its output changes");
    HAS(v, "next in 25 min");
    HAS(region("panel-head"), "data-a=\"aster-new\"");
    action("aster-edit", "a1", "{}");
    HAS(region("modal"), "data-a=\"aster-save\"");
    HAS(region("modal"), "value=\"Disk &lt;watch&gt;\"");
    action("aster-save", "", "{\"name\":\"\",\"project\":\"chat\",\"schedule\":\"often\",\"prompt\":\"x\",\"enabled\":true}");
    answer("POST", "/api/asters/a1", 400, "{\"error\":\"an aster needs a <name>\"}");
    HAS(region("merr"), "an aster needs a &lt;name&gt;");
    CHECK(S.modal == M_ASTER);
    action("close", "", "{}");
    CHECK(S.modal == M_NONE);
    action("project-new", "", "{}");
    HAS(region("modal"), "data-a=\"project-save\"");
    HAS(region("modal"), "name=\"folder\"");
    action("project-save", "", "{\"name\":\"New\",\"folder\":\"~/x\",\"mode\":\"full\"}");
    int i = find_fetch("POST", "/api/projects");
    CHECK(i >= 0 && strstr(g_fetch[i].body, "\"folder\":\"~/x\"") && strstr(g_fetch[i].body, "\"mode\":\"full\""));
    answer("POST", "/api/projects", 200, "{\"id\":\"p7\",\"name\":\"New\",\"folder\":\"/h/x\",\"mode\":\"full\"}");
    CHECK(S.modal == M_NONE && !strcmp(S.draft_project, "p7") && S.view == V_CHAT);
    action("view", "monitor", "{}");
    HAS(region("panel-content"), "No active model");
    CHECK(!*region("foot") && !*region("plan"));
    action("view", "monitor", "{}");   // toggle the current tool
    CHECK(S.view == V_CHAT && !panel_open);
}

static void test_api_view(void) {
    const char *state = "{\"host\":\"127.0.0.1\",\"port\":9500,\"web_port\":8080,\"logging\":true,\"enabled\":true,"
                        "\"readiness\":{\"model\":\"a<b\",\"engine\":\"vllm\",\"engine_state\":\"ready\",\"model_state\":\"ready\"},"
                        "\"log\":[{\"status\":200,\"method\":\"GET\",\"path\":\"/v1/models\"},"
                        "{\"status\":401,\"method\":\"POST\",\"path\":\"/v1/completions\"}]}";
    action("view", "api", "{}");
    CHECK(S.view == V_API);
    HAS(region("panel-head"), "Help for OpenAI-compatible API");
    answer("GET", "/api/openai", 200, state);
    HAS(region("panel-content"), "Help for API keys");
    HAS(region("panel-content"), "Help for Request log");
    HAS(region("panel-content"), "127.0.0.1:9500/v1");
    HAS(region("panel-content"), "a&lt;b");
    HAS(region("panel-content"), "GET /v1/models");
    action("api", "filter", "{}");
    HAS(region("api-status"), "class=\"api-error\">401");
    LACKS(region("api-status"), "<td><code>GET /v1/models");
    int n = g_nfetch;
    action("api", "save", "{\"port\":\"65536\"}");
    CHECK(n == g_nfetch);
    app_timer(T_TICK);
    int old = find_fetch("GET", "/api/openai");
    action("api", "save", "{\"port\":\"9200\",\"enabled\":true,\"logging\":false}");
    int post = find_fetch("POST", "/api/openai");
    CHECK(post >= 0 && strstr(g_fetch[post].body, "\"port\":9200") && strstr(g_fetch[post].body, "\"logging\":false"));
    answer("POST", "/api/openai", 200, "{\"host\":\"127.0.0.1\",\"port\":9200,\"enabled\":true,\"logging\":false}");
    net_done(g_fetch[old].req, 200, state);
    render_flush();
    HAS(region("api-status"), "127.0.0.1:9200/v1");
    HAS(region("api-status"), "Logging is off");
    action("api", "generate", "{\"name\":\"Laptop\"}");
    HAS(g_fetch[find_fetch("POST", "/api/openai")].body, "\"create_key\":\"Laptop\"");
    answer("POST", "/api/openai", 200, "{\"secret\":\"private\",\"keyed\":true,\"keys\":[{\"id\":\"abc\",\"name\":\"A<b\"}]}");
    HAS(region("modal"), "private");
    HAS(region("api-status"), "A&lt;b");
    LACKS(region("api-status"), "private");
    CHECK(!json_get(S.api, "secret"));
    action("close", "", "{}");
    CHECK(!S.api_secret && !*region("modal"));
    action("api", "revoke:abc", "{}");
    HAS(g_fetch[find_fetch("POST", "/api/openai")].body, "\"revoke_key\":\"abc\"");
    answer("POST", "/api/openai", 200, "{\"keyed\":true,\"keys\":[]}");
    HAS(region("api-status"), "No active keys");
}

static void test_monitor(void) {
    char err[64];
    const char *st = "{\"engine\":true,\"seq\":1,\"projects\":[],\"readiness\":{\"engine\":\"asterism-inferenz\","
                     "\"model\":\"Qwen3.8-Flash-Next\",\"engine_state\":\"ready\",\"model_state\":\"ready\"}}";
    json_free(S.st);
    S.st = json_parse(st, strlen(st), err, sizeof(err));
    const char *diag =
        "{\"state\":\"decoding\",\"model\":\"Qwen3.8-Flash-Next\",\"recipe\":\"experts=8 <x>\",\"isa\":\"avx2\","
        "\"host_gpus\":[{\"id\":\"nvidia-0\",\"name\":\"Test <GPU>\",\"utilization_fraction\":0.72,"
        "\"vram_used_bytes\":3221225472,\"vram_total_bytes\":8589934592,\"temperature_celsius\":57.5,"
        "\"power_watts\":93.2,\"power_limit_watts\":180,\"energy_joules\":5400},"
        "{\"id\":\"nvidia-1\",\"name\":\"Other\",\"utilization_fraction\":0}],"
        "\"threads\":12,\"checkpoint\":40,\"cache\":{\"slots\":100,\"resident\":90,\"hit_rate\":0.5,"
        "\"hit_rate_recent\":0.8,\"bytes_read\":5000000},\"memory\":{\"rss_gb\":41.5},\"head\":{\"two_stage\":true},"
        "\"diag\":{\"decode_tps_8\":9.87,\"decode_tps_64\":9.5,\"peak_ram_gbs\":80,\"phases\":{\"decode\":{\"tokens\":64,"
        "\"seconds\":6.5,\"stages\":[{\"name\":\"experts\",\"share\":0.6,\"ms_per_token\":60,\"calls\":64}]}},"
        "\"layers\":[{\"attn\":0.1,\"experts\":0.3,\"wait\":0.05,\"other\":0.01,\"adj_overlap\":0.5}],"
        "\"lookahead\":{\"precision\":0.7,\"recall\":0.6}}}";
    action("view", "monitor", "{}");
    for (int i = 0; i < 3; i++) {   // three polls: the sparklines get points
        app_timer(T_TICK);
        answer("GET", "/v1/diag", 200, diag);
    }
    const char *v = region("panel-content");
    HAS(v, "9.87 tok/s");
    HAS(v, "80.0%");
    HAS(v, "Host GPU · Test &lt;GPU&gt; · nvidia-0");
    HAS(v, "72.0%");
    HAS(v, "37.5%");
    HAS(v, "3.0 GB of 8.0 GB");
    HAS(v, "57.5 °C");
    HAS(v, "93.2 W");
    HAS(v, "180.0 W limit");
    HAS(v, "1.50 Wh");
    HAS(v, "Other · nvidia-1");
    HAS(v, ">0.0%</div>");
    CHECK(S.gpus[0].load[S.nh - 1] > .71 && S.gpus[1].load[S.nh - 1] == 0);
    CHECK(S.gpus[1].temp[S.nh - 1] < 0);
    HAS(v, "experts=8 &lt;x&gt; · two-stage head");
    HAS(v, "<svg class=\"spark\"");
    HAS(v, "<td>experts</td><td>60.0%</td>");
    HAS(v, "class=\"heat\"");
    HAS(v, "data-a=\"trace\"");
    LACKS(region("card"), "Qwen3.8-Flash-Next");
    HAS(region("card"), "lamp green\">Ready");
    LACKS(region("card"), "tok/s");
    LACKS(region("card"), "asterism");
    HAS(region("panel-head"), "9.87 tok/s");
    app_timer(T_READINESS);
    answer("GET", "/api/readiness", 200,
           "{\"engine\":\"asterism-inferenz\",\"model\":\"weights\",\"activating\":true,"
           "\"engine_state\":\"loading\",\"model_state\":\"loading\",\"weights_percent\":42}");
    HAS(region("card"), "lamp yellow\">Weights 42%");
    HAS(region("card"), "lamp yellow\">Loading");
    LACKS(region("card"), "tok/s");
    app_timer(T_READINESS);
    answer("GET", "/api/readiness", 200,
           "{\"engine\":\"ollama\",\"model\":\"qwen\",\"engine_state\":\"ready\",\"model_state\":\"unloaded\"}");
    HAS(region("card"), "lamp green\">Ready");
    HAS(region("card"), "lamp red\">Not loaded");
    app_timer(T_READINESS);
    answer("GET", "/api/readiness", 503, "{}");
    LACKS(region("card"), "lamp green");
    HAS(region("card"), "lamp red\">Offline");

    load_state();
    answer("GET", "/api/state", 200, "{\"engine\":false,\"diagnostics\":true,\"inference_engine\":\"vllm\","
           "\"model_id\":\"qwen\",\"device\":\"CPU\"}");
    HAS(region("panel-content"), "Loading");
    LACKS(region("panel-content"), "9.87 tok/s");
    answer("GET", "/v1/diag", 200, "{\"engine\":\"vllm\",\"model\":\"qwen\",\"running\":1,\"waiting\":3,"
           "\"host_gpus\":[{\"id\":\"card-1\",\"name\":\"Intel\",\"clock_mhz\":850,\"awake_fraction\":0.31}],"
           "\"decode_tps\":9.43,\"telemetry_available\":1,\"kv_fraction\":0.125,\"generation_tokens_total\":166}");
    HAS(region("panel-content"), "vLLM · qwen · CPU");
    HAS(region("panel-content"), "9.43 tok/s");
    HAS(region("panel-content"), "12.5%");
    HAS(region("panel-content"), "Queued requests");
    HAS(region("panel-content"), "GPU awake");
    HAS(region("panel-content"), "31.0%");
    HAS(region("panel-content"), "850 MHz");
    LACKS(region("panel-content"), "GPU utilization");
    LACKS(region("panel-content"), "GPU temperature");
    LACKS(region("panel-content"), "GPU power");
    LACKS(region("panel-content"), "VRAM in use");
    LACKS(region("panel-content"), "data-a=\"trace\"");
    LACKS(region("panel-content"), "Expert cache");
    app_timer(T_TICK);
    g_now += 1000;
    answer("GET", "/v1/diag", 200, "{\"engine\":\"vllm\",\"model\":\"qwen\",\"running\":0,\"active_calls\":1,"
           "\"call_seconds\":3.25,\"call_chunks\":0,\"telemetry_available\":1,\"generation_tokens_total\":166}");
    LACKS(region("panel-content"), "Host GPU");
    HAS(region("panel-content"), "Awaiting first token");
    HAS(region("panel-content"), "Current call");
    app_timer(T_TICK);
    g_now += 1000;
    answer("GET", "/v1/diag", 200, "{\"engine\":\"vllm\",\"model\":\"qwen\",\"running\":1,\"active_calls\":1,"
           "\"call_seconds\":4.25,\"call_chunks\":11,\"call_prompt\":1024,\"call_output\":12,\"call_tps\":11.84,"
           "\"telemetry_available\":1,\"generation_tokens_total\":178}");
    HAS(region("panel-content"), "12.0 <small>tok/s");
    HAS(region("panel-content"), "11.84 tok/s");
    HAS(region("panel-content"), "1,024");
    app_timer(T_TICK);
    int old = find_fetch("GET", "/v1/diag");
    load_state();
    answer("GET", "/api/state", 200, "{\"engine\":false,\"diagnostics\":true,\"inference_engine\":\"ollama\","
           "\"model_id\":\"other\"}");
    net_done(g_fetch[old].req, 200, diag);
    CHECK(!S.diag && !S.nh);
    answer("GET", "/v1/diag", 503, "{}");
    HAS(region("panel-content"), "Retrying");
    app_timer(T_TICK);
    answer("GET", "/v1/diag", 200, "{\"engine\":\"ollama\",\"model\":\"other\",\"model_loaded\":1,"
           "\"telemetry_available\":1,\"model_bytes\":2147483648,\"vram_bytes\":1073741824,\"context_length\":4096}");
    HAS(region("panel-content"), "Ollama · other");
    HAS(region("panel-content"), "1.0 GB in VRAM");
    HAS(region("panel-content"), "4,096");
    LACKS(region("panel-content"), "KV cache");
}

// A page loaded in the middle of a turn: the reply is already saved (its text is in the messages) and its call
// waits for an OK. The text is drawn once, and the approval shows its tool and risk.
static void test_snapshot_mid_turn(void) {
    reload_session();
    answer("GET", "/api/sessions/s1", 200,
           "{\"seq\":50,\"session\":{\"id\":\"s1\",\"project\":\"p1\",\"title\":\"T\",\"mode\":\"auto\",\"effort\":\"low\"},"
           "\"busy\":true,\"workdir\":\"/h/web\",\"files_dir\":\"/d/f\",\"messages\":["
           "{\"role\":\"user\",\"content\":\"go\"},"
           "{\"role\":\"assistant\",\"content\":\"Saved reply\",\"tool_calls\":[{\"id\":\"c5\",\"type\":\"function\","
           "\"function\":{\"name\":\"run_command\",\"arguments\":\"{\\\"command\\\":\\\"make\\\"}\"}}]}],"
           "\"files\":[],\"live\":{\"started\":1765000000,\"reasoning\":\"\",\"content\":\"Saved reply\",\"saved\":true,"
           "\"calls\":[{\"id\":\"c5\",\"name\":\"run_command\",\"args\":\"{\\\"command\\\":\\\"make\\\"}\",\"state\":\"waiting\"}],"
           "\"approval\":{\"id\":\"k3\",\"i\":0,\"tool\":\"run_command\",\"risk\":\"exec\",\"summary\":\"run_command: make\"}}}");
    CHECK(S.busy && S.saved && !strcmp(S.approval, "k3"));
    const char *v = region("view"), *first = strstr(v, "Saved reply");
    CHECK(first && !strstr(first + 1, "Saved reply"));   // drawn once
    HAS(v, "class=\"risk high\"");
    HAS(v, "data-a=\"approve\" data-v=\"1\"");
    HAS(v, "<div class=\"tool waiting\">");
    event("{\"seq\":51,\"type\":\"approval\",\"session\":\"s1\",\"id\":\"k3\",\"pending\":false,\"allowed\":false}");
    event("{\"seq\":52,\"type\":\"busy\",\"session\":\"s1\",\"busy\":false}");
    CHECK(!S.busy && !S.approval[0]);
}

// A turn with a plan, a message written while it runs, a note about an unfinished plan, and a cut reply.
static void test_plan_and_steer(void) {
    reload_session();
    answer("GET", "/api/sessions/s1", 200,
           "{\"seq\":60,\"session\":{\"id\":\"s1\",\"project\":\"p1\",\"title\":\"T\",\"mode\":\"auto\",\"effort\":\"low\"},"
           "\"busy\":false,\"workdir\":\"/h/web\",\"files_dir\":\"/d/f\",\"messages\":["
           "{\"role\":\"user\",\"content\":\"old\"},"
           "{\"role\":\"tool\",\"tool_call_id\":\"p0\",\"name\":\"plan\",\"ok\":true,\"plan\":[{\"step\":\"old step\",\"status\":\"pending\"}]},"
           "{\"role\":\"user\",\"content\":\"go\"}],\"live\":null}");
    CHECK(!*region("plan"));   // the old turn's plan belongs to the old turn
    event("{\"seq\":61,\"type\":\"busy\",\"session\":\"s1\",\"busy\":true}");
    HAS(region("controls"), "data-a=\"stop\"");
    HAS(region("controls"), "data-a=\"send\">Steer</button>");
    LACKS(region("controls"), ">Send</button>");
    event("{\"seq\":62,\"type\":\"message\",\"session\":\"s1\",\"n\":3,\"message\":{\"role\":\"assistant\",\"content\":\"\","
          "\"tool_calls\":[{\"id\":\"p1\",\"type\":\"function\",\"function\":{\"name\":\"plan\",\"arguments\":\"{}\"}}]}}");
    event("{\"seq\":63,\"type\":\"message\",\"session\":\"s1\",\"n\":4,\"message\":{\"role\":\"tool\",\"tool_call_id\":\"p1\","
          "\"name\":\"plan\",\"ok\":true,\"content\":\"Plan saved\",\"plan\":[{\"step\":\"Read <it>\",\"status\":\"completed\"},"
          "{\"step\":\"Write\",\"status\":\"in_progress\"},{\"step\":\"Test\",\"status\":\"pending\"}]}}");
    const char *p = region("plan");
    HAS(p, "<div class=\"plan busy\">");
    HAS(p, "Plan <span>1/3</span>");
    HAS(p, "<li class=\"done\"><span class=\"mark\"></span>Read &lt;it&gt;</li>");
    HAS(p, "<li class=\"now\"><span class=\"mark\"></span>Write</li>");
    HAS(p, "<li class=\"todo\"><span class=\"mark\"></span>Test</li>");
    HAS(p, "data-to=\".now\"");
    HAS(region("m3"), "<b>Plan</b> <span class=\"brief\">1/3 · Write</span>");   // the card in the history
    // the user writes while it works: the message waits, then goes in
    g_nfetch = 0;
    action("send", "", "{\"text\":\"use tabs\"}");
    int i = find_fetch("POST", "/api/sessions/s1/send");
    CHECK(i >= 0 && strstr(g_fetch[i].body, "use tabs"));
    answer("POST", "/api/sessions/s1/send", 200, "{\"ok\":true,\"queued\":true}");
    event("{\"seq\":64,\"type\":\"queued\",\"session\":\"s1\",\"messages\":[{\"role\":\"user\",\"content\":\"use <tabs>\",\"steer\":true}]}");
    HAS(region("live"), "<div class=\"msg user queued\"><div class=\"bubble\">use &lt;tabs&gt;</div><div class=\"qtag\">queued</div>");
    event("{\"seq\":65,\"type\":\"message\",\"session\":\"s1\",\"n\":5,\"message\":{\"role\":\"assistant\",\"content\":\"Writ\","
          "\"interrupted\":true}}");
    HAS(region("hist"), "Interrupted by your message");
    event("{\"seq\":66,\"type\":\"message\",\"session\":\"s1\",\"n\":6,\"message\":{\"role\":\"user\",\"content\":\"use <tabs>\",\"steer\":true}}");
    event("{\"seq\":67,\"type\":\"queued\",\"session\":\"s1\",\"messages\":[]}");
    LACKS(region("live"), "queued");
    HAS(region("plan"), "Plan <span>1/3</span>");   // a message written during the turn keeps its plan
    // the model stops with steps left: the harness says so, and the turn goes on
    event("{\"seq\":68,\"type\":\"message\",\"session\":\"s1\",\"n\":7,\"message\":{\"role\":\"user\",\"content\":\"[Note]\",\"note\":true}}");
    HAS(region("hist"), "<div id=\"m7\" class=\"msg note\"><div class=\"pnote\">");
    LACKS(region("hist"), "[Note]");
    // the context fills up: the model writes the summary, which then replaces the older messages for it
    event("{\"seq\":69,\"type\":\"compacting\",\"session\":\"s1\",\"on\":true}");
    event("{\"seq\":70,\"type\":\"delta\",\"session\":\"s1\",\"c\":\"## Goal\"}");
    buf c = {0};
    view_status(&c);
    HAS(buf_str(&c), "Compacting the context");
    buf_free(&c);
    HAS(region("live"), "Goal");
    event("{\"seq\":71,\"type\":\"message\",\"session\":\"s1\",\"n\":8,\"message\":{\"role\":\"user\",\"content\":"
          "\"## Goal\\nship it\",\"compact\":true,\"kept\":5}}");
    event("{\"seq\":72,\"type\":\"compacting\",\"session\":\"s1\",\"on\":false}");
    HAS(region("hist"), "<div id=\"m8\" class=\"msg note\"><details class=\"compact\"");
    HAS(region("hist"), "<summary>⁂ Context compacted</summary>");
    HAS(region("hist"), "ship it");
    LACKS(region("live"), "Goal");
    HAS(region("plan"), "Plan <span>1/3</span>");   // the turn and its plan go on
    // the working line counts minutes
    S.started = now_s() - 73;
    buf b = {0};
    view_status(&b);
    HAS(buf_str(&b), "1 min 13 s");
    buf_free(&b);
    // stopped with steps left: the plan stays in view; once every step is done it goes
    event("{\"seq\":73,\"type\":\"busy\",\"session\":\"s1\",\"busy\":false}");
    HAS(region("plan"), "<div class=\"plan\">");
    LACKS(region("controls"), "data-a=\"stop\"");
    event("{\"seq\":74,\"type\":\"message\",\"session\":\"s1\",\"n\":9,\"message\":{\"role\":\"tool\",\"tool_call_id\":\"p2\","
          "\"name\":\"plan\",\"ok\":true,\"plan\":[{\"step\":\"Read\",\"status\":\"completed\"}]}}");
    CHECK(!*region("plan"));
}

// The latest turn that changed files can be undone, from a button under its last reply, between turns.
static void test_undo(void) {
    reload_session();
    answer("GET", "/api/sessions/s1", 200,
           "{\"seq\":80,\"session\":{\"id\":\"s1\",\"project\":\"p1\",\"title\":\"T\",\"mode\":\"auto\",\"effort\":\"low\"},"
           "\"busy\":false,\"undo\":2,\"workdir\":\"/h/web\",\"files_dir\":\"/d/f\",\"messages\":["
           "{\"role\":\"user\",\"content\":\"one\"},{\"role\":\"assistant\",\"content\":\"first\"},"
           "{\"role\":\"user\",\"content\":\"two\"},{\"role\":\"assistant\",\"content\":\"\",\"tool_calls\":[]},"
           "{\"role\":\"assistant\",\"content\":\"second\"}],\"live\":null}");
    event("{\"seq\":81,\"type\":\"busy\",\"session\":\"s1\",\"busy\":true}");
    LACKS(region("hist"), "data-a=\"undo\"");   // not while a turn runs
    event("{\"seq\":82,\"type\":\"busy\",\"session\":\"s1\",\"busy\":false}");
    const char *h = region("hist");
    const char *m4 = strstr(h, "id=\"m4\"");
    CHECK(m4 && strstr(m4, "data-a=\"undo\""));   // under the turn's last reply only
    CHECK(strstr(h, "data-a=\"undo\"") > m4);
    g_nfetch = 0;
    action("undo", "", "{}");
    CHECK(find_fetch("POST", "/api/sessions/s1/undo") >= 0);
    event("{\"seq\":83,\"type\":\"message\",\"session\":\"s1\",\"n\":5,\"message\":{\"role\":\"user\","
          "\"content\":\"[The user undid...]\",\"undo\":true}}");
    event("{\"seq\":84,\"type\":\"undo\",\"session\":\"s1\",\"turn\":-1}");
    h = region("hist");
    LACKS(h, "data-a=\"undo\"");
    HAS(h, "<div id=\"m5\" class=\"msg note\"><div class=\"pnote\">↶ Changes undone</div>");
    LACKS(h, "[The user undid");
}

// pictures: one the user attached, a screenshot the model took, and one it opened outside the files folder
static void test_pictures(void) {
    reload_session();
    answer("GET", "/api/sessions/s1", 200,
           "{\"seq\":85,\"session\":{\"id\":\"s1\",\"project\":\"p1\",\"title\":\"T\",\"mode\":\"auto\",\"effort\":\"low\"},"
           "\"busy\":false,\"undo\":0,\"workdir\":\"/h/web\",\"files_dir\":\"/d/f\",\"messages\":["
           "{\"role\":\"user\",\"content\":\"see\\n\\n[Attached, in /d/f: a b.png, notes.txt]\",\"files\":[\"a b.png\",\"notes.txt\"]},"
           "{\"role\":\"assistant\",\"content\":\"\",\"tool_calls\":["
           "{\"id\":\"w1\",\"type\":\"function\",\"function\":{\"name\":\"web\",\"arguments\":\"{}\"}},"
           "{\"id\":\"r1\",\"type\":\"function\",\"function\":{\"name\":\"read_file\",\"arguments\":\"{}\"}}]},"
           "{\"role\":\"tool\",\"tool_call_id\":\"w1\",\"ok\":true,\"content\":\"saved\",\"pictures\":[\"/d/f/shot-1.png\"]},"
           "{\"role\":\"tool\",\"tool_call_id\":\"r1\",\"ok\":true,\"content\":\"read\",\"pictures\":[\"/h/web/logo.png\"]},"
           "{\"role\":\"assistant\",\"content\":\"ok\"}],\"live\":null}");
    const char *h = region("view");
    HAS(h, "<a class=\"timg\" target=\"_blank\" href=\"/api/sessions/s1/files/a%20b.png\"><img alt=\"\" "
           "src=\"/api/sessions/s1/files/a%20b.png\"></a>");
    HAS(h, "<a class=\"chip\" download href=\"/api/sessions/s1/files/notes.txt\"><svg class=\"ico\" aria-hidden=\"true\"><use href=\"#i-file\"/></svg>notes.txt</a>");
    HAS(h, "</details><a class=\"timg\" target=\"_blank\" href=\"/api/sessions/s1/files/shot-1.png\">");
    LACKS(h, "logo.png\"");   // not in the files folder: nothing to show it from
}

// the engine reads the prompt, the model writes a file, asks a question; the turn's files with a diff
static void test_turn_extras(void) {
    reload_session();
    answer("GET", "/api/sessions/s1", 200,
           "{\"seq\":90,\"session\":{\"id\":\"s1\",\"project\":\"p1\",\"title\":\"T\",\"mode\":\"auto\",\"effort\":\"low\"},"
           "\"busy\":false,\"undo\":0,\"workdir\":\"/h/web\",\"files_dir\":\"/d/f\",\"messages\":["
           "{\"role\":\"user\",\"content\":\"one\"},{\"role\":\"assistant\",\"content\":\"first\"}],"
           "\"changes\":{\"0\":[{\"path\":\"/h/web/src/a<b>.c\",\"status\":\"changed\",\"kind\":\"text\",\"added\":3,"
           "\"removed\":1,\"size\":40},{\"path\":\"/d/f/chart.png\",\"status\":\"written\",\"kind\":\"binary\",\"added\":0,"
           "\"removed\":0,\"size\":2048}]},\"live\":null}");
    const char *h = region("view");   // the whole view is drawn again, the messages with it
    HAS(h, "Files <span>2</span>");
    HAS(h, "src/a&lt;b&gt;.c");   // inside the work folder: without it
    HAS(h, "<span class=\"plus\">+3</span><span class=\"minus\">−1</span>");
    HAS(h, ">chart.png");
    HAS(h, "href=\"/api/sessions/s1/changed?turn=0&amp;path=%2Fd%2Ff%2Fchart.png\"");
    g_nfetch = 0;
    action("diff", "0:0", "{}");
    int i = find_fetch("GET", "/api/sessions/s1/diff?turn=0&path=%2Fh%2Fweb%2Fsrc%2Fa%3Cb%3E.c");
    CHECK(i >= 0);
    HAS(region("m1"), "<span class=\"spin\">");
    answer("GET", "/api/sessions/s1/diff?turn=0&path=%2Fh%2Fweb%2Fsrc%2Fa%3Cb%3E.c", 200,
           "{\"diff\":\"@@ -1,2 +1,2 @@\\n a\\n-<old>\\n+new\\n\"}");
    h = region("m1");
    HAS(h, "<span class=\"hunk\">@@ -1,2 +1,2 @@</span>");
    HAS(h, "<span class=\"del\">-&lt;old&gt;</span>");
    HAS(h, "<span class=\"add\">+new</span>");
    action("diff", "0:1", "{}");   // an image: shown, not compared
    h = region("m1");
    LACKS(h, "class=\"diff\"");
    HAS(h, "<img class=\"cimg\" alt=\"\" src=\"/api/sessions/s1/changed?turn=0&amp;path=%2Fd%2Ff%2Fchart.png\">");
    action("diff", "0:1", "{}");
    LACKS(region("m1"), "cimg");

    event("{\"seq\":91,\"type\":\"busy\",\"session\":\"s1\",\"busy\":true}");
    event("{\"seq\":92,\"type\":\"message\",\"session\":\"s1\",\"n\":2,\"message\":{\"role\":\"user\",\"content\":\"two\"}}");
    event("{\"seq\":93,\"type\":\"progress\",\"session\":\"s1\",\"done\":1024,\"total\":4096,\"secs\":30}");
    buf c = {0};
    view_status(&c);
    HAS(buf_str(&c), "Reading the prompt 25% · 1 min 30 s left");
    buf_clear(&c);
    event("{\"seq\":94,\"type\":\"call\",\"session\":\"s1\",\"i\":0,\"id\":\"c1\",\"name\":\"write_file\","
          "\"a\":\"{\\\"path\\\":\\\"site/index.html\\\",\\\"content\\\":\\\"<html>\"}");
    view_status(&c);
    HAS(buf_str(&c), "Writing index.html · ");
    LACKS(buf_str(&c), "Reading");
    buf_free(&c);
    event("{\"seq\":95,\"type\":\"question\",\"session\":\"s1\",\"id\":\"q1\",\"i\":0,\"text\":\"Which <color>?\","
          "\"options\":[\"red\",\"blue <dark>\"],\"pending\":true}");
    h = region("live");
    HAS(h, "Which &lt;color&gt;?");
    HAS(h, "data-a=\"answer\" data-v=\"1\">blue &lt;dark&gt;</button>");
    g_nfetch = 0;
    action("answer", "1", "{}");
    i = find_fetch("POST", "/api/sessions/s1/answer");
    CHECK(i >= 0 && strstr(g_fetch[i].body, "\"id\":\"q1\"") && strstr(g_fetch[i].body, "\"text\":\"blue <dark>\""));
    event("{\"seq\":96,\"type\":\"question\",\"session\":\"s1\",\"id\":\"q1\",\"pending\":false,\"answer\":\"blue <dark>\"}");
    LACKS(region("live"), "data-a=\"answer\"");
    event("{\"seq\":97,\"type\":\"question\",\"session\":\"s2\",\"id\":\"q2\",\"text\":\"?\",\"options\":[],\"pending\":true}");
    HAS(region("toasts"), "Hello has a question.");
    // the turn ends: its files come
    event("{\"seq\":98,\"type\":\"message\",\"session\":\"s1\",\"n\":3,\"message\":{\"role\":\"assistant\",\"content\":\"done\"}}");
    event("{\"seq\":99,\"type\":\"changes\",\"session\":\"s1\",\"turn\":2,\"files\":[{\"path\":\"/h/web/site/index.html\","
          "\"status\":\"added\",\"kind\":\"text\",\"added\":12,\"removed\":0,\"size\":300}]}");
    event("{\"seq\":100,\"type\":\"busy\",\"session\":\"s1\",\"busy\":false}");
    h = strstr(region("hist"), "id=\"m3\"");   // the turn ended: every message is drawn again
    CHECK(h && strstr(h, "site/index.html") && strstr(h, "<span class=\"cst added\">new</span>"));
    event("{\"seq\":101,\"type\":\"changes\",\"session\":\"s1\",\"turn\":2,\"files\":[]}");   // undone
    LACKS(region("m3"), "site/index.html");

    // a long goal: its bar, its steps, and what can be done to it
    event("{\"seq\":102,\"type\":\"goal\",\"session\":\"s1\",\"goal\":{\"text\":\"Port <it>\",\"state\":\"running\","
          "\"step\":2,\"why\":\"\",\"notes\":[\"a\"]}}");
    h = region("plan");
    HAS(h, "<div class=\"goalbar running\">");
    HAS(h, ">Port &lt;it&gt;</span><span class=\"gs\">step 2 · running</span>");
    HAS(h, "data-a=\"goal\" data-v=\"pause\">Pause</button>");
    g_nfetch = 0;
    action("goal", "pause", "{}");
    i = find_fetch("POST", "/api/sessions/s1/send");
    CHECK(i >= 0 && strstr(g_fetch[i].body, "\"text\":\"/goal pause\""));
    event("{\"seq\":103,\"type\":\"goal\",\"session\":\"s1\",\"goal\":{\"text\":\"Port\",\"state\":\"paused\","
          "\"step\":2,\"why\":\"paused by the user\",\"notes\":[]}}");
    h = region("plan");
    HAS(h, "step 2 · paused · paused by the user");
    HAS(h, "data-v=\"resume\">Resume</button>");
    event("{\"seq\":104,\"type\":\"message\",\"session\":\"s1\",\"n\":4,\"message\":{\"role\":\"user\",\"compact\":true,"
          "\"goal\":true,\"step\":3,\"kept\":5,\"content\":\"[Goal, step 3: Port]\"}}");
    HAS(region("hist"), "◎ Goal · step 3");
    event("{\"seq\":105,\"type\":\"goal\",\"session\":\"s1\",\"goal\":null}");
    LACKS(region("plan"), "goalbar");
}

static void test_search(void) {
    CHECK(S.view == V_CHAT);
    g_nfetch = 0;
    action("search", "build <x>", "{}");
    HAS(region("found"), "class=\"spin\"");
    CHECK(find_fetch("GET", "/api/search?q=build%20%3Cx%3E") >= 0);
    answer("GET", "/api/search?q=build%20%3Cx%3E", 200,
           "[{\"session\":\"s1\",\"title\":\"Fix the Build\",\"project\":\"p1\",\"n\":-1,\"text\":\"\"},"
           "{\"session\":\"s1\",\"title\":\"Fix the Build\",\"project\":\"p1\",\"n\":3,\"role\":\"assistant\","
           "\"text\":\"…the build of <x> works\"}]");
    const char *f = region("found");
    HAS(f, "Fix the <mark>Build</mark> <span>· Web &lt;app&gt;</span>");
    HAS(f, "the <mark>build</mark> of <mark>&lt;x&gt;</mark> works");
    HAS(f, "data-a=\"hit\" data-v=\"s1:3\"");
    action("search", "", "{}");
    LACKS(region("found"), "hit");
    g_nfetch = 0;
    action("hit", "s1:3", "{}");
    CHECK(find_fetch("GET", "/api/sessions/s1") >= 0);
    answer("GET", "/api/sessions/s1", 200, SNAPSHOT);
    CHECK(S.view == V_CHAT && !strcmp(g_op, "reveal") && !strcmp(g_arg, "m3"));
}

int main(void) {
    printf("web UI tests\n");
    test_escaping();
    test_markdown();
    test_format();
    test_start_and_sidebar();
    test_session();
    test_events();
    test_snapshot_mid_turn();
    test_plan_and_steer();
    test_undo();
    test_pictures();
    test_turn_extras();
    test_search();
    test_attach_and_send();
    test_draft();
    test_views();
    test_monitor();
    test_api_view();
    action("open", "s1", "{}");
    answer("GET", "/api/sessions/s1", 200, SNAPSHOT);
    int draws = composer_draws;
    action("view", "monitor", "{}");
    CHECK(panel_open);
    event("{\"type\":\"reset\"}");
    answer("GET", "/api/sessions/s1", 200, SNAPSHOT);
    CHECK(S.view == V_MONITOR && panel_open);
    action("close", "", "{}");
    CHECK(S.view == V_CHAT && !panel_open && composer_draws == draws);
    HAS(region("composer"), "id=\"input\"");
    HAS(region("controls"), ">Send</button>");
    load_state();
    answer("GET", "/api/state", 200, STATE);
    action("view", "settings", "{}");
    HAS(region("panel-content"), "data-a=\"project-del\" data-v=\"p1\"");
    LACKS(region("panel-content"), "data-a=\"project-del\" data-v=\"chat\"");
    action("project-edit", "chat", "{}");
    LACKS(region("modal"), "project-del");
    HAS(region("modal"), "Clear Chat");
    action("project-clear", "chat", "{}");
    answer("DELETE", "/api/projects/chat/contents", 200, "{}");
    CHECK(S.modal == M_NONE && !strcmp(S.cur, "s1"));
    action("project-edit", "p1", "{}");
    HAS(region("modal"), "Delete project");
    HAS(region("modal"), "Attachments and generated files");
    action("project-del", "p1", "{}");
    answer("DELETE", "/api/projects/p1", 409, "{\"error\":\"Stop active sessions\"}");
    HAS(region("merr"), "Stop active sessions");
    CHECK(S.modal == M_PROJECT);
    action("project-del", "p1", "{}");
    answer("DELETE", "/api/projects/p1", 200, "{}");
    CHECK(S.modal == M_NONE && !S.cur[0] && !strcmp(S.draft_project, "chat"));
    action("open", "s1", "{}");
    answer("GET", "/api/sessions/s1", 200, SNAPSHOT);
    action("del-session", "s1", "{}");
    answer("DELETE", "/api/sessions/s1", 200, "{}");
    CHECK(!S.cur[0] && !strcmp(S.draft_project, "p1"));
    load_state();
    answer("GET", "/api/state", 200, "{\"inference_engine\":\"setup\",\"readiness\":{\"activating\":true,"
           "\"model_state\":\"loading\"},\"projects\":[{\"id\":\"p1\",\"name\":\"Work\"}]}");
    CHECK(S.view == V_CHAT);
    HAS(region("side"), "Fix &lt;b&gt;");
    LACKS(region("side"), "Search");
    LACKS(region("side"), "Monitor");
    HAS(region("controls"), "data-a=\"send\" disabled");
    draws = composer_draws;
    int requests = g_nfetch;
    action("send", "", "{\"text\":\"pending\"}");
    CHECK(requests == g_nfetch && !S.send_text);
    load_state();
    answer("GET", "/api/state", 200, STATE);
    CHECK(S.view == V_CHAT && composer_draws == draws);
    LACKS(region("controls"), "disabled");
    CHECK(!strcmp(S.draft_project, "p1") && composer_draws == draws);
    // /api/state can arrive before /api/sessions. The draft must not hide first-run settings.
    S.ready = false;
    app_start();
    answer("GET", "/api/state", 200, "{\"inference_engine\":\"setup\",\"catalog\":{\"vllm\":[{\"id\":\"qwen\"}]}}");
    answer("GET", "/api/sessions", 200, "[]");
    CHECK(S.view == V_SETTINGS);
    HAS(region("panel-content"), "Choose a model");
    HAS(region("card"), "lamp red\">Not loaded");
    LACKS(region("card"), "qwen");
    load_state();
    answer("GET", "/api/state", 200,
           "{\"inference_engine\":\"setup\",\"downloading\":true,\"catalog\":{\"ollama\":[{\"id\":\"other\"}],"
           "\"vllm\":[{\"id\":\"qwen\"},{\"id\":\"selected\"}]},\"readiness\":{\"activating\":true,"
           "\"engine\":\"vllm\",\"model\":\"selected\",\"engine_state\":\"loading\",\"model_state\":\"loading\"}}");
    HAS(region("panel-content"), "Preparing vllm · selected");
    HAS(region("panel-content"), "<option selected>vllm</option>");
    HAS(region("panel-content"), "value=\"selected\" selected");
    HAS(region("card"), "lamp yellow\">Loading");
    LACKS(region("panel-content"), "Choose a model");
    printf("%d checks, %d failed\n", g_run, g_failed);
    return g_failed ? 1 : 0;
}
