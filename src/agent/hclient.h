// Minimal HTTP/1.1 client for plain http:// URLs (the local engine, a model server on the network, the agent API),
// with a parser for server-sent events.
#ifndef ASTERISM_AGENT_HCLIENT_H
#define ASTERISM_AGENT_HCLIENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdatomic.h>

// Receives the response body as it arrives (chunked encoding already removed); return false to stop reading.
typedef bool (*hc_body_fn)(void *ud, const char *data, size_t n);

typedef struct {
    int status;        // HTTP status, 0 when there was no response
    char err[256];     // why the request failed, empty otherwise
} hc_result;

// extra_headers: "Name: value\r\n" lines or NULL. No timeout once connected (a long prompt may take minutes before
// the first byte); *cancel (may be NULL) stops the request within 100 ms. Returns 0 when a response arrived.
int hc_request(const char *method, const char *url, const char *extra_headers, const char *body, size_t body_len,
               hc_body_fn fn, void *ud, volatile int *cancel, hc_result *res);

// The whole body as a malloc'ed string (NULL on failure; res says why).
char *hc_fetch(const char *method, const char *url, const char *extra_headers, const char *body, hc_result *res);

char *hc_probe(const char *url, const char *headers, const char *body, double seconds, const atomic_bool *stop, hc_result *res);

// Server-sent events: feed body bytes, get the data of each event (multi-line data joined with '\n').
typedef bool (*sse_fn)(void *ud, const char *data);
typedef struct { char *buf; size_t len, cap; } sse_parser;
bool sse_feed(sse_parser *p, const char *data, size_t n, sse_fn fn, void *ud);   // false when fn stopped
void sse_free(sse_parser *p);

#endif
