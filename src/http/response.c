// Write HTTP responses and server-sent events to a connection.
#define _GNU_SOURCE
#include "internal.h"

static const char *status_text(int s) {
    switch (s) {
    case 200: return "OK";
    case 204: return "No Content";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 413: return "Payload Too Large";
    case 429: return "Too Many Requests";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    default: return "OK";
    }
}

bool http_write_raw(http_conn *c, const void *p, size_t n) {
    const char *b = p;
    while (n && !c->dead) {
        ssize_t w = send(c->fd, b, n > INT_MAX ? INT_MAX : (int)n, MSG_NOSIGNAL);
        if (w <= 0) {
            if (w < 0 && interrupted()) continue;
            c->dead = true;
            return false;
        }
        b += w;
        n -= (size_t)w;
    }
    return !c->dead;
}

bool http_conn_alive(http_conn *c) {
    if (c->dead) return false;
    struct pollfd pf = {.fd = c->fd, .events = POLLIN};
    if (poll(&pf, 1, 0) > 0) {
        if (pf.revents & (POLLHUP | POLLERR)) { c->dead = true; return false; }
        char b;
        ssize_t r = recv(c->fd, &b, 1, MSG_PEEK | MSG_DONTWAIT);
        if (r == 0) { c->dead = true; return false; }
    }
    return true;
}

void http_conn_close_after(http_conn *c) { c->close_after = true; }

void http_conn_private(http_conn *c) { c->private_ = true; }

void http_conn_header(http_conn *c, const char *line) { snprintf(c->extra, sizeof(c->extra), "%s\r\n", line); }

static const char *CORS =
    "Access-Control-Allow-Origin: *\r\n"
    "Access-Control-Allow-Headers: *\r\n"
    "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n";

bool http_send(http_conn *c, int status, const char *ctype, const void *body, size_t len) {
    c->status = status;
    char hdr[1800];
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n%s%sConnection: %s\r\n\r\n",
                     status, status_text(status), ctype, len, c->private_ ? "" : CORS, c->extra,
                     c->close_after ? "close" : "keep-alive");
    c->extra[0] = 0;
    return http_write_raw(c, hdr, (size_t)n) && (len == 0 || http_write_raw(c, body, len));
}

bool http_send_json(http_conn *c, int status, const char *json) {
    return http_send(c, status, "application/json", json, strlen(json));
}

bool http_sse_begin(http_conn *c) {
    c->close_after = true;
    c->status = 200;
    char hdr[512];
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\n"
                     "X-Accel-Buffering: no\r\n%sConnection: close\r\n\r\n", c->private_ ? "" : CORS);
    return http_write_raw(c, hdr, (size_t)n);
}

bool http_sse_data(http_conn *c, const char *data) {
    return http_write_raw(c, "data: ", 6) && http_write_raw(c, data, strlen(data)) && http_write_raw(c, "\n\n", 2);
}

bool http_sse_event(http_conn *c, const char *event, const char *data) {
    return http_write_raw(c, "event: ", 7) && http_write_raw(c, event, strlen(event)) &&
           http_write_raw(c, "\n", 1) && http_sse_data(c, data);
}

int http_response_status(const http_conn *c) { return c->dead ? 499 : c->status; }
