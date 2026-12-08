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

static int g_run, g_failed;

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
    "{\"version\":\"0.9\",\"seq\":10,\"model_url\":\"http://127.0.0.1:9/v1\",\"engine\":false,\"data\":\"/d\","
    "\"home\":\"/h\",\"busy\":[],\"settings\":{\"mode\":\"auto\",\"effort\":\"high\",\"context\":32768},"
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
    HAS(side, "data-a=\"view\" data-v=\"asters\"");
    HAS(side, "<div class=\"ver\">⁂ asterism 0.9</div>");   // the server's version, below its state
    HAS(region("composer"), "<textarea id=\"input\" name=\"text\"");
    HAS(region("composer"), "data-a=\"send\"");
    HAS(region("composer"), "<option value=\"auto\" selected>");   // the Chat project's mode
    HAS(region("view"), "<div class=\"empty\">⁂</div>");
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
    HAS(region("controls"), "data-a=\"send\"");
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
    action("view", "settings", "{}");
    const char *v = region("view");
    HAS(v, "data-a=\"settings-save\"");
    HAS(v, "data-a=\"tg-save\"");
    HAS(v, "<code>/pair 123456</code>");
    HAS(v, "@astbot");
    action("view", "asters", "{}");
    answer("GET", "/api/asters", 200,
           "[{\"id\":\"a1\",\"name\":\"Disk <watch>\",\"project\":\"chat\",\"schedule\":\"every 2h\",\"check\":\"df -h\","
           "\"when\":\"changes\",\"mode\":\"auto\",\"prompt\":\"Tell me\",\"enabled\":true,\"created\":1,"
           "\"last_run\":0,\"next_run\":1765001500,\"last_note\":\"\",\"last_session\":\"s2\"}]");
    v = region("view");
    HAS(v, "Disk &lt;watch&gt;");
    HAS(v, "data-a=\"aster-run\" data-v=\"a1\"");
    HAS(v, "data-a=\"open\" data-v=\"s2\"");
    HAS(v, "wakes the model when its output changes");
    HAS(v, "next in 25 min");
    HAS(region("head"), "data-a=\"aster-new\"");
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
    HAS(region("view"), "No engine in this server");
    CHECK(!*region("foot") && !*region("plan"));
}

static void test_monitor(void) {
    char err[64];
    const char *st = "{\"engine\":true,\"seq\":1,\"projects\":[]}";
    json_free(S.st);
    S.st = json_parse(st, strlen(st), err, sizeof(err));
    const char *diag =
        "{\"state\":\"decoding\",\"model\":\"Qwen3.8-Flash-Next\",\"recipe\":\"experts=8 <x>\",\"isa\":\"avx2\","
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
    const char *v = region("view");
    HAS(v, "9.87 tok/s");
    HAS(v, "80.0%");
    HAS(v, "experts=8 &lt;x&gt; · two-stage head");
    HAS(v, "<svg class=\"spark\"");
    HAS(v, "<td>experts</td><td>60.0%</td>");
    HAS(v, "class=\"heat\"");
    HAS(v, "data-a=\"trace\"");
    HAS(region("card"), "Qwen3.8-Flash-Next");
    HAS(region("card"), "decoding · 9.87 tok/s");
    HAS(region("card"), "<div class=\"ver\">⁂ asterism ");
    HAS(region("head"), "9.87 tok/s");
}

// A page loaded in the middle of a turn: the reply is already saved (its text is in the messages) and its call
// waits for an OK. The text is drawn once, and the approval shows its tool and risk.
static void test_snapshot_mid_turn(void) {
    action("open", "s1", "{}");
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
    action("open", "s1", "{}");
    answer("GET", "/api/sessions/s1", 200,
           "{\"seq\":60,\"session\":{\"id\":\"s1\",\"project\":\"p1\",\"title\":\"T\",\"mode\":\"auto\",\"effort\":\"low\"},"
           "\"busy\":false,\"workdir\":\"/h/web\",\"files_dir\":\"/d/f\",\"messages\":["
           "{\"role\":\"user\",\"content\":\"old\"},"
           "{\"role\":\"tool\",\"tool_call_id\":\"p0\",\"name\":\"plan\",\"ok\":true,\"plan\":[{\"step\":\"old step\",\"status\":\"pending\"}]},"
           "{\"role\":\"user\",\"content\":\"go\"}],\"live\":null}");
    CHECK(!*region("plan"));   // the old turn's plan belongs to the old turn
    event("{\"seq\":61,\"type\":\"busy\",\"session\":\"s1\",\"busy\":true}");
    HAS(region("controls"), "data-a=\"stop\"");
    HAS(region("controls"), "data-a=\"send\"");   // a message steers the turn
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
    // the working line counts minutes
    S.started = now_s() - 73;
    buf b = {0};
    view_status(&b);
    HAS(buf_str(&b), "1 min 13 s");
    buf_free(&b);
    // stopped with steps left: the plan stays in view; once every step is done it goes
    event("{\"seq\":69,\"type\":\"busy\",\"session\":\"s1\",\"busy\":false}");
    HAS(region("plan"), "<div class=\"plan\">");
    LACKS(region("controls"), "data-a=\"stop\"");
    event("{\"seq\":70,\"type\":\"message\",\"session\":\"s1\",\"n\":8,\"message\":{\"role\":\"tool\",\"tool_call_id\":\"p2\","
          "\"name\":\"plan\",\"ok\":true,\"plan\":[{\"step\":\"Read\",\"status\":\"completed\"}]}}");
    CHECK(!*region("plan"));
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
    test_attach_and_send();
    test_draft();
    test_views();
    test_monitor();
    printf("%d checks, %d failed\n", g_run, g_failed);
    return g_failed ? 1 : 0;
}
