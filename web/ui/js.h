// What the C side asks of the browser. app.js provides these as wasm imports; the native test build gets them from
// tests/test_ui.c. Strings go as pointer and length; nothing here keeps a pointer after the call returns.
#ifndef UI_JS_H
#define UI_JS_H

#ifdef __wasm__
#define JS(name) __attribute__((import_module("env"), import_name(#name)))
#else
#define JS(name)
#endif

// Set the inner HTML of the element with this id (append = 1: add to its end). Drawn at the next frame.
JS(js_render) void js_render(const char *id, int idn, const char *html, int hn, int append);
// An HTTP request; the answer comes back through ui_fetched(req, status, body). Status 0 = no answer.
JS(js_fetch) void js_fetch(int req, const char *method, int mn, const char *url, int un, const char *body, int bn);
// POST the file the user picked as `slot` (see ui_pick) to url; the answer comes back like js_fetch's.
JS(js_upload) void js_upload(int req, const char *url, int un, int slot);
// Listen to server-sent events at url (an empty url stops); each event comes to ui_event, a lost stream to ui_sse_lost.
JS(js_sse) void js_sse(const char *url, int un);
// Call ui_timer(id) after ms milliseconds.
JS(js_timer) void js_timer(int id, int ms);
JS(js_now) double js_now(void);   // milliseconds since 1970
JS(js_tz) int js_tz(void);        // the local time's offset from UTC, in minutes
// Small page operations: focus and clear (a selector), top and bottom (scroll the main area), pick (open the file
// dialog), theme, save ("key=value"), copy (text to the clipboard), forget (the details the user opened or closed).
JS(js_do) void js_do(const char *op, int on, const char *arg, int an);
// A value saved with js_do("save"), as a string from malloc, or NULL.
JS(js_load) char *js_load(const char *key, int kn);
// Ask the user to confirm; 1 = yes.
JS(js_confirm) int js_confirm(const char *text, int tn);

#endif
