// Minimal HTTP/1.1 client: one connection per request, Content-Length, chunked or read-to-close bodies.
#define _GNU_SOURCE
#include "hclient.h"
#include "../util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define close_sock closesocket
#define poll WSAPoll
#define BAD_SOCK INVALID_SOCKET
#else
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int sock_t;
#define close_sock close
#define BAD_SOCK (-1)
#endif

static _Thread_local double deadline;
static _Thread_local const atomic_bool *shutdown_requested;

static bool cancelled(volatile int *cancel) {
    return (cancel && *cancel) || (shutdown_requested && *shutdown_requested) ||
           (deadline && asterism_now() >= deadline);
}

static void seterr(hc_result *r, const char *fmt, const char *a) { snprintf(r->err, sizeof(r->err), fmt, a); }

static sock_t dial(const char *host, const char *port, hc_result *res) {
#ifdef _WIN32
    static int started;
    if (!started) { WSADATA w; WSAStartup(MAKEWORD(2, 2), &w); started = 1; }
#endif
    struct addrinfo hints = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM}, *ai = NULL;
    if (getaddrinfo(host, port, &hints, &ai) != 0) { seterr(res, "cannot resolve %s", host); return BAD_SOCK; }
    sock_t s = BAD_SOCK;
    for (struct addrinfo *a = ai; a && s == BAD_SOCK; a = a->ai_next) {
        s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s == BAD_SOCK) continue;
        if (connect(s, a->ai_addr, (int)a->ai_addrlen) != 0) { close_sock(s); s = BAD_SOCK; }
    }
    freeaddrinfo(ai);
    if (s == BAD_SOCK) { seterr(res, "cannot connect to %s", host); return BAD_SOCK; }
    int one = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
    return s;
}

static bool send_all(sock_t s, const char *p, size_t n) {
    while (n) {
        int w = (int)send(s, p, n > 1 << 30 ? 1 << 30 : (int)n, 0);
        if (w <= 0) return false;
        p += w;
        n -= (size_t)w;
    }
    return true;
}

// Body decoding state, fed with raw bytes after the headers.
typedef struct {
    bool chunked;
    long long left;          // bytes left in the current chunk, or in a Content-Length body (-1 = until close)
    int stage;               // chunked: 0 size line, 1 data, 2 CRLF after data, 3 done
    char line[64];
    size_t line_len;
    hc_body_fn fn;
    void *ud;
    bool stopped;
} body_state;

static bool deliver(body_state *b, const char *p, size_t n) {
    if (n && b->fn && !b->fn(b->ud, p, n)) b->stopped = true;
    return !b->stopped;
}

// Returns false when the body is complete or the reader stopped.
static bool body_feed(body_state *b, const char *p, size_t n) {
    if (!b->chunked) {
        if (b->left >= 0 && (long long)n > b->left) n = (size_t)b->left;
        if (!deliver(b, p, n)) return false;
        if (b->left >= 0) { b->left -= (long long)n; return b->left > 0; }
        return true;
    }
    while (n) {
        if (b->stage == 0 || b->stage == 2) {          // a line: chunk size, or the CRLF after a chunk
            char c = *p++;
            n--;
            if (c == '\n') {
                b->line[b->line_len] = 0;
                if (b->stage == 2) b->stage = 0;
                else {
                    b->left = strtoll(b->line, NULL, 16);
                    b->stage = b->left > 0 ? 1 : 3;
                    if (b->stage == 3) return false;
                }
                b->line_len = 0;
            } else if (c != '\r' && b->line_len + 1 < sizeof(b->line)) b->line[b->line_len++] = c;
        } else if (b->stage == 1) {
            size_t k = (long long)n < b->left ? n : (size_t)b->left;
            if (!deliver(b, p, k)) return false;
            p += k;
            n -= k;
            b->left -= (long long)k;
            if (!b->left) b->stage = 2;
        } else return false;
    }
    return true;
}

int hc_request(const char *method, const char *url, const char *extra_headers, const char *body, size_t body_len,
               hc_body_fn fn, void *ud, volatile int *cancel, hc_result *res) {
    memset(res, 0, sizeof(*res));
    if (strncmp(url, "http://", 7)) { seterr(res, "only http:// URLs are supported: %s", url); return -1; }
    char host[256], port[16] = "80";
    const char *h = url + 7, *slash = strchr(h, '/');
    const char *path = slash ? slash : "/";
    size_t hl = slash ? (size_t)(slash - h) : strlen(h);
    if (hl >= sizeof(host)) hl = sizeof(host) - 1;
    memcpy(host, h, hl);
    host[hl] = 0;
    char *colon = strrchr(host, ':');
    if (colon && !strchr(colon, ']')) { snprintf(port, sizeof(port), "%s", colon + 1); *colon = 0; }
    if (host[0] == '[') { memmove(host, host + 1, strlen(host)); host[strcspn(host, "]")] = 0; }
    sock_t s = dial(host, port, res);
    if (s == BAD_SOCK) return -1;
    char head[2048];
    int hn = snprintf(head, sizeof(head),
                      "%s %s HTTP/1.1\r\nHost: %.*s\r\nUser-Agent: asterism\r\nAccept: */*\r\nConnection: close\r\n"
                      "Content-Length: %zu\r\n%s%s\r\n",
                      method, path, (int)hl, h, body ? body_len : 0, body ? "Content-Type: application/json\r\n" : "",
                      extra_headers ? extra_headers : "");
    if (hn < 0 || (size_t)hn >= sizeof(head) || !send_all(s, head, (size_t)hn) || (body && !send_all(s, body, body_len))) {
        seterr(res, "cannot send the request to %s", host);
        close_sock(s);
        return -1;
    }
    // headers
    char *buf = malloc(65536);
    size_t have = 0;
    char *hend = NULL;
    body_state b = {.left = -1, .fn = fn, .ud = ud};
    int rc = -1;
    for (;;) {
        if (cancelled(cancel)) { seterr(res, "%s", "cancelled"); goto out; }
        struct pollfd pf = {.fd = s, .events = POLLIN};
        if (poll(&pf, 1, 100) <= 0) continue;
        int k = (int)recv(s, buf + have, 65535 - have, 0);
        if (k <= 0) break;
        have += (size_t)k;
        buf[have] = 0;
        if (!hend && (hend = strstr(buf, "\r\n\r\n"))) {
            res->status = atoi(buf + 9);
            for (char *l = strstr(buf, "\r\n") + 2; l < hend; l = strstr(l, "\r\n") + 2) {
                if (!strncasecmp(l, "Content-Length:", 15)) b.left = strtoll(l + 15, NULL, 10);
                if (!strncasecmp(l, "Transfer-Encoding:", 18) && strstr(l, "chunked") && strstr(l, "chunked") < strstr(l, "\r\n"))
                    b.chunked = true;
            }
            if (b.chunked) b.left = 0;
            size_t used = (size_t)(hend + 4 - buf);
            rc = 0;
            if ((!b.chunked && b.left == 0) || !body_feed(&b, hend + 4, have - used)) goto out;
            have = 0;
            break;
        }
        if (have >= 65535) { seterr(res, "%s", "response headers too long"); goto out; }
    }
    if (!hend) { if (!res->err[0]) seterr(res, "no response from %s", host); goto out; }
    for (;;) {
        if (cancelled(cancel)) { seterr(res, "%s", "cancelled"); break; }
        struct pollfd pf = {.fd = s, .events = POLLIN};
        if (poll(&pf, 1, 100) <= 0) continue;
        int k = (int)recv(s, buf, 65536, 0);
        if (k <= 0 || !body_feed(&b, buf, (size_t)k)) break;
    }
out:
    free(buf);
    close_sock(s);
    return rc;
}

typedef struct { char *p; size_t n, cap; } sbuf;

static bool collect(void *ud, const char *data, size_t n) {
    sbuf *s = ud;
    if (s->n + n + 1 > s->cap) {
        while (s->n + n + 1 > s->cap) s->cap = s->cap ? s->cap * 2 : 4096;
        s->p = realloc(s->p, s->cap);
    }
    memcpy(s->p + s->n, data, n);
    s->n += n;
    s->p[s->n] = 0;
    return true;
}

char *hc_fetch(const char *method, const char *url, const char *extra_headers, const char *body, hc_result *res) {
    sbuf s = {0};
    if (hc_request(method, url, extra_headers, body, body ? strlen(body) : 0, collect, &s, NULL, res) != 0) {
        free(s.p);
        return NULL;
    }
    if (!s.p) s.p = calloc(1, 1);
    return s.p;
}

char *hc_probe(const char *url, const char *headers, const char *body, double seconds, const atomic_bool *stop, hc_result *res) {
    shutdown_requested = stop;
    deadline = asterism_now() + seconds;
    char *result = hc_fetch(body ? "POST" : "GET", url, headers, body, res);
    deadline = 0;
    shutdown_requested = NULL;
    return result;
}

bool sse_feed(sse_parser *p, const char *data, size_t n, sse_fn fn, void *ud) {
    if (p->len + n + 1 > p->cap) {
        while (p->len + n + 1 > p->cap) p->cap = p->cap ? p->cap * 2 : 8192;
        p->buf = realloc(p->buf, p->cap);
    }
    for (size_t i = 0; i < n; i++)   // CR LF line ends become LF
        if (data[i] != '\r') p->buf[p->len++] = data[i];
    p->buf[p->len] = 0;
    for (;;) {   // events end with a blank line
        char *end = strstr(p->buf, "\n\n");
        if (!end) return true;
        *end = 0;
        char *ev = malloc((size_t)(end - p->buf) + 1);
        size_t el = 0;
        for (char *l = p->buf; l && *l;) {
            char *nl = strchr(l, '\n');
            if (nl) *nl = 0;
            if (!strncmp(l, "data:", 5)) {
                const char *v = l[5] == ' ' ? l + 6 : l + 5;
                if (el) ev[el++] = '\n';
                size_t vl = strlen(v);
                memcpy(ev + el, v, vl);
                el += vl;
            }
            l = nl ? nl + 1 : NULL;
        }
        ev[el] = 0;
        size_t used = (size_t)(end - p->buf) + 2;
        memmove(p->buf, p->buf + used, p->len - used + 1);
        p->len -= used;
        bool go = !el || fn(ud, ev);
        free(ev);
        if (!go) return false;
    }
}

void sse_free(sse_parser *p) {
    free(p->buf);
    memset(p, 0, sizeof(*p));
}
