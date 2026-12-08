// Telegram bot: long polling of the Bot API with the curl program (the token goes on curl's standard input, so it
// never shows in the process list), pairing with a code, and a watcher that mirrors events to the phone.
// The commands are in telegram_cmd.c.
#define _GNU_SOURCE
#include "telegram.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../json.h"
#include "events.h"
#include "os.h"
#include "run.h"
#include "store.h"
#include "telegram_cmd.h"
#include "tools/tools.h"

static pthread_t g_poll, g_watch;
static volatile int g_stop;
static bool g_started;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static char g_pair[8], g_bot[64], g_error[256];

/* ---------------- transport ---------------- */

typedef struct { char *p; size_t n, cap; } buf;

static void put(buf *b, const char *s, bool quoted) {   // quoted: as a value of curl's config syntax
    for (; *s; s++) {
        if (b->n + 4 > b->cap) b->p = realloc(b->p, b->cap = b->cap * 2 + 256);
        if (quoted && (*s == '\\' || *s == '"')) b->p[b->n++] = '\\';
        b->p[b->n++] = *s;
    }
    if (!b->p) b->p = realloc(b->p, b->cap = 256);
    b->p[b->n] = 0;
}

// curl's options for one request: address, body and output file (JSON and URLs have no raw newlines)
static char *config(const settings *st, const char *path, const char *body, const char *output) {
    buf b = {0};
    put(&b, "url = \"", false);
    put(&b, st->tg_api, true);
    put(&b, "/", false);
    put(&b, path, true);
    put(&b, "\"\n", false);
    if (body) {
        put(&b, "header = \"Content-Type: application/json\"\ndata-binary = \"", false);
        put(&b, body, true);
        put(&b, "\"\n", false);
    }
    if (output) {
        put(&b, "output = \"", false);
        put(&b, output, true);
        put(&b, "\"\n", false);
    }
    return b.p;
}

// POST a method; returns the response's "result" inside *resp (json_free(*resp) when done), NULL on failure.
static const jval *call(const settings *st, const char *method, const char *body, int timeout_s, jval **resp) {
    *resp = NULL;
    char path[300], tmax[16];
    snprintf(path, sizeof(path), "bot%s/%s", st->tg_token, method);
    snprintf(tmax, sizeof(tmax), "%d", timeout_s);
    char *cfg = config(st, path, body ? body : "{}", NULL);
    char *argv[] = {"curl", "-sS", "--max-time", tmax, "-K", "-", NULL};
    os_result r;
    int rc = os_run(argv, NULL, cfg, strlen(cfg), timeout_s + 10, 4 << 20, &g_stop, &r);
    free(cfg);
    char err[64];
    *resp = rc == 0 && r.status == 0 ? json_parse(r.out, r.out_len, err, sizeof(err)) : NULL;
    pthread_mutex_lock(&g_mu);
    if (!*resp) snprintf(g_error, sizeof(g_error), "cannot reach Telegram: %.200s", r.out_len ? r.out : "curl failed");
    else if (!json_bool(json_get(*resp, "ok"), false))
        snprintf(g_error, sizeof(g_error), "Telegram: %.200s", json_str(json_get(*resp, "description"), "error"));
    else g_error[0] = 0;
    pthread_mutex_unlock(&g_mu);
    os_result_free(&r);
    if (*resp && !json_bool(json_get(*resp, "ok"), false)) { json_free(*resp); *resp = NULL; }
    return *resp ? json_get(*resp, "result") : NULL;
}

static bool ready(settings *st) {
    settings_get(st);
    return st->tg_token[0] && st->tg_owner;
}

long long tg_send(const char *text, const char *keyboard) {
    settings st;
    if (!ready(&st)) return 0;
    long long id = 0;
    for (size_t off = 0, n = strlen(text); off < n || !n; ) {   // Telegram takes at most 4096 characters a message
        size_t k = n - off > 3900 ? 3900 : n - off;
        if (n - off > 3900) {   // cut after a line end when there is one past the first 1000 bytes
            size_t cut = k;
            while (cut > 1000 && text[off + cut - 1] != '\n') cut--;
            if (cut > 1000) k = cut;
        }
        jw w;
        jw_init(&w);
        jw_obj(&w);
        jw_kint(&w, "chat_id", st.tg_owner);
        jw_key(&w, "text");
        jw_strn(&w, n ? text + off : "(empty)", n ? k : 7);
        if (keyboard && off + k >= n) { jw_key(&w, "reply_markup"); jw_raw(&w, keyboard); }
        jw_obj_end(&w);
        jval *resp;
        const jval *res = call(&st, "sendMessage", w.buf, 30, &resp);
        id = (long long)json_num(json_get(res, "message_id"), 0);
        json_free(resp);
        jw_free(&w);
        if (!n) break;
        off += k;
    }
    return id;
}

void tg_edit(long long message_id, const char *text, const char *keyboard) {
    settings st;
    if (!ready(&st) || !message_id) return;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kint(&w, "chat_id", st.tg_owner);
    jw_kint(&w, "message_id", message_id);
    jw_key(&w, "text");
    jw_strn(&w, text, strlen(text) > 3900 ? 3900 : strlen(text));
    jw_key(&w, "reply_markup");
    jw_raw(&w, keyboard ? keyboard : "{\"inline_keyboard\":[]}");
    jw_obj_end(&w);
    jval *resp;
    call(&st, "editMessageText", w.buf, 30, &resp);
    json_free(resp);
    jw_free(&w);
}

void tg_answer(const char *callback_id, const char *text) {
    settings st;
    if (!ready(&st)) return;
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kstr(&w, "callback_query_id", callback_id);
    jw_kstr(&w, "text", text);
    jw_obj_end(&w);
    jval *resp;
    call(&st, "answerCallbackQuery", w.buf, 30, &resp);
    json_free(resp);
    jw_free(&w);
}

bool tg_download(const char *file_id, const char *dest) {
    settings st;
    if (!ready(&st)) return false;
    char body[300];
    snprintf(body, sizeof(body), "{\"file_id\":\"%.200s\"}", file_id);
    jval *resp;
    const char *fp = json_str(json_get(call(&st, "getFile", body, 30, &resp), "file_path"), NULL);
    bool ok = false;
    if (fp) {
        char path[600], *cfg;
        snprintf(path, sizeof(path), "file/bot%s/%s", st.tg_token, fp);
        cfg = config(&st, path, NULL, dest);
        char *argv[] = {"curl", "-sSf", "--max-time", "300", "-K", "-", NULL};
        os_result r;
        ok = os_run(argv, NULL, cfg, strlen(cfg), 310, 1 << 16, &g_stop, &r) == 0 && r.status == 0;
        os_result_free(&r);
        free(cfg);
    }
    json_free(resp);
    return ok;
}

bool tg_notify(const char *text) {
    settings st;
    if (!ready(&st)) return false;
    char *t = tool_printf("⁂ %s", text);
    bool ok = tg_send(t, NULL) != 0;
    free(t);
    return ok;
}

char *tg_status_json(void) {
    settings st;
    settings_get(&st);
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kbool(&w, "enabled", st.tg_token[0] != 0);
    jw_kbool(&w, "paired", st.tg_owner != 0);
    pthread_mutex_lock(&g_mu);
    jw_kstr(&w, "pair_code", st.tg_token[0] && !st.tg_owner ? g_pair : "");
    jw_kstr(&w, "bot", g_bot);
    jw_kstr(&w, "error", st.tg_token[0] ? g_error : "");
    pthread_mutex_unlock(&g_mu);
    jw_obj_end(&w);
    return w.buf;
}

/* ---------------- polling ---------------- */

static void reply_to(const settings *st, long long chat, const char *text) {
    jw w;
    jw_init(&w);
    jw_obj(&w);
    jw_kint(&w, "chat_id", chat);
    jw_kstr(&w, "text", text);
    jw_obj_end(&w);
    jval *resp;
    call(st, "sendMessage", w.buf, 30, &resp);
    json_free(resp);
    jw_free(&w);
}

static void pair(settings *st, const jval *msg) {
    const long long from = (long long)json_num(json_path(msg, "from.id"), 0);
    const long long chat = (long long)json_num(json_path(msg, "chat.id"), 0);
    const char *text = json_str(json_get(msg, "text"), "");
    const char *code = strchr(text, ' ');
    if ((!strncmp(text, "/pair", 5) || !strncmp(text, "/start", 6)) && code && !strcmp(code + 1, g_pair) && from == chat) {
        st->tg_owner = from;
        settings_put(st);
        ev_changed("settings");
        reply_to(st, chat, "⁂ Paired. Write to me to talk to ⁂ asterism; /help lists the commands.");
    } else reply_to(st, chat, "⁂ This bot is not paired yet. Send /pair followed by the code shown in the ⁂ asterism "
                              "web UI, under Settings.");
}

static void *poll_loop(void *arg) {
    (void)arg;
    long long offset = 0;
    char token[128] = "";
    while (!g_stop) {
        settings st;
        settings_get(&st);
        if (!st.tg_token[0]) { os_sleep_ms(1000); continue; }
        if (strcmp(token, st.tg_token)) {   // a new token: find the bot's name, start from the newest update
            snprintf(token, sizeof(token), "%s", st.tg_token);
            jval *resp;
            const char *name = json_str(json_get(call(&st, "getMe", NULL, 20, &resp), "username"), "");
            pthread_mutex_lock(&g_mu);
            snprintf(g_bot, sizeof(g_bot), "%s", name);
            pthread_mutex_unlock(&g_mu);
            json_free(resp);
            ev_changed("settings");
        }
        char body[160];
        snprintf(body, sizeof(body), "{\"offset\":%lld,\"timeout\":25,\"allowed_updates\":[\"message\",\"callback_query\"]}", offset);
        jval *resp;
        const jval *ups = call(&st, "getUpdates", body, 40, &resp);
        if (!ups) {
            json_free(resp);
            for (int i = 0; i < 50 && !g_stop; i++) os_sleep_ms(100);   // Telegram unreachable: try again in 5 s
            continue;
        }
        for (const jval *u = ups->child; u && !g_stop; u = u->next) {
            long long id = (long long)json_num(json_get(u, "update_id"), 0);
            if (id >= offset) offset = id + 1;
            const jval *msg = json_get(u, "message"), *cb = json_get(u, "callback_query");
            const long long from = (long long)json_num(json_path(msg ? msg : cb, "from.id"), 0);
            settings_get(&st);
            if (msg && !st.tg_owner) pair(&st, msg);
            else if (from != st.tg_owner) continue;   // only the paired user controls the agent
            else if (msg) tgc_message(msg);
            else if (cb) tgc_callback(cb);
        }
        json_free(resp);
    }
    return NULL;
}

void tg_start(void) {
    unsigned v = 0;
    FILE *f = fopen("/dev/urandom", "rb");
    if (!f || fread(&v, sizeof(v), 1, f) != 1) v = (unsigned)(os_time() * 1e6);
    if (f) fclose(f);
    snprintf(g_pair, sizeof(g_pair), "%06u", v % 1000000);
    g_stop = 0;
    g_started = pthread_create(&g_poll, NULL, poll_loop, NULL) == 0 && pthread_create(&g_watch, NULL, tgc_watch, (void *)&g_stop) == 0;
}

void tg_stop(void) {
    if (!g_started) return;
    g_stop = 1;
    pthread_join(g_poll, NULL);
    pthread_join(g_watch, NULL);
    g_started = false;
}
