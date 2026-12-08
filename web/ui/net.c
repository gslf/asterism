// Requests in flight: a small table from request number to callback.
#include "net.h"

#include <stdio.h>
#include <string.h>

#include "js.h"

#define SLOTS 64

static struct {
    int req;
    net_fn fn;
    intptr_t arg;
} g_wait[SLOTS];
static int g_next = 1;

static int remember(net_fn fn, intptr_t arg) {
    int req = g_next++;
    g_wait[req % SLOTS].req = req;
    g_wait[req % SLOTS].fn = fn;
    g_wait[req % SLOTS].arg = arg;
    return req;
}

void net_req(const char *method, const char *url, const char *body, net_fn fn, intptr_t arg) {
    int req = remember(fn, arg);
    js_fetch(req, method, (int)strlen(method), url, (int)strlen(url), body ? body : "", body ? (int)strlen(body) : 0);
}

void net_upload(const char *url, int slot, net_fn fn, intptr_t arg) {
    int req = remember(fn, arg);
    js_upload(req, url, (int)strlen(url), slot);
}

void net_done(int req, int status, const char *text) {
    int i = req % SLOTS;
    if (g_wait[i].req != req) return;   // forgotten: 64 newer requests came after it
    g_wait[i].req = 0;
    if (!g_wait[i].fn) return;
    char err[64];
    jval *body = text && *text ? json_parse(text, strlen(text), err, sizeof(err)) : NULL;
    g_wait[i].fn(status, &body, g_wait[i].arg);
    json_free(body);
}

const char *net_error(int status, const jval *body) {
    static char msg[300];
    const char *e = json_str(json_get(body, "error"), NULL);
    if (e) snprintf(msg, sizeof(msg), "%s", e);
    else if (!status) snprintf(msg, sizeof(msg), "the server does not answer");
    else snprintf(msg, sizeof(msg), "the server answered %d", status);
    return msg;
}
