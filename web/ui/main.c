// The functions app.js calls. Each hands the call to its module, then draws what changed.
#include <stdlib.h>

#include "app.h"
#include "net.h"

#define EXPORT(name) __attribute__((export_name(#name)))

EXPORT(ui_alloc) void *ui_alloc(int n) { return malloc((size_t)n); }
EXPORT(ui_free) void ui_free(void *p) { free(p); }

EXPORT(ui_start) void ui_start(void) {
    app_start();
    render_flush();
}

// a click or change on an element with data-a; fields: its form as JSON
EXPORT(ui_action) void ui_action(const char *name, const char *value, const char *fields) {
    app_action(name, value, fields);
    render_flush();
}

EXPORT(ui_fetched) void ui_fetched(int req, int status, const char *body) {
    net_done(req, status, body);
    render_flush();
}

EXPORT(ui_event) void ui_event(const char *json) {
    app_event(json);
    render_flush();
}

EXPORT(ui_sse_lost) void ui_sse_lost(void) {
    app_sse_lost();
    render_flush();
}

EXPORT(ui_timer) void ui_timer(int id) {
    app_timer(id);
    render_flush();
}

// the user picked or dropped a file; app.js keeps it as `slot`
EXPORT(ui_pick) void ui_pick(int slot, const char *name, double size) {
    app_pick(slot, name, size);
    render_flush();
}
