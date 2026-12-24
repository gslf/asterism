// Read and parse a request, then dispatch it to the connection handler.
#define _GNU_SOURCE
#include "internal.h"

const char *http_header(const http_req *r, const char *name, char *buf, size_t buflen) {
    size_t nl = strlen(name);
    const char *p = r->headers;
    while (p && *p) {
        const char *eol = strstr(p, "\r\n");
        if (!eol) eol = p + strlen(p);
        if ((size_t)(eol - p) > nl && !strncasecmp(p, name, nl) && p[nl] == ':') {
            const char *v = p + nl + 1;
            while (*v == ' ' || *v == '\t') v++;
            size_t vl = (size_t)(eol - v);
            if (vl >= buflen) vl = buflen - 1;
            memcpy(buf, v, vl);
            buf[vl] = 0;
            return buf;
        }
        p = *eol ? eol + 2 : eol;
    }
    return NULL;
}

#define MAX_HDR (64 * 1024)
#define MAX_BODY (64 * 1024 * 1024)

void *net_conn_thread(void *arg) {
    http_conn *c = arg;
    char *buf = malloc(MAX_HDR + 1);
    size_t have = 0;
    for (;;) {
        // read until end of headers
        char *hend = NULL;
        buf[have] = 0;
        while (!(hend = strstr(buf, "\r\n\r\n"))) {
            if (have >= MAX_HDR) goto out;
            struct pollfd pf = {.fd = c->fd, .events = POLLIN};
            int pr = poll(&pf, 1, 120000);  // keep-alive idle timeout
            if (pr <= 0) goto out;
            ssize_t r = recv(c->fd, buf + have, MAX_HDR - have, 0);
            if (r <= 0) goto out;
            have += (size_t)r;
            buf[have] = 0;
        }
        size_t hlen = (size_t)(hend - buf) + 4;
        buf[hlen - 2] = 0;
        http_req req;
        memset(&req, 0, sizeof(req));
        snprintf(req.remote, sizeof(req.remote), "%s", c->remote);
        char target[2048] = {0};
        if (sscanf(buf, "%15s %2047s", req.method, target) != 2) goto out;
        char *q = strchr(target, '?');
        if (q) { *q = 0; snprintf(req.query, sizeof(req.query), "%s", q + 1); }
        snprintf(req.path, sizeof(req.path), "%s", target);
        char *line_end = strstr(buf, "\r\n");
        req.headers = line_end ? line_end + 2 : buf + hlen - 2;
        char tmp[64];
        size_t clen = 0;
        if (http_header(&req, "Content-Length", tmp, sizeof(tmp))) clen = strtoull(tmp, NULL, 10);
        if (clen > MAX_BODY) { http_conn_close_after(c); http_send_json(c, 413, "{\"error\":\"body too large\"}"); goto out; }
        c->close_after = false;
        if (http_header(&req, "Connection", tmp, sizeof(tmp)) && !strcasecmp(tmp, "close")) c->close_after = true;
        // copy headers since buf may be reused
        char *hcopy = strdup(req.headers);
        req.headers = hcopy;
        req.body = malloc(clen + 1);
        size_t extra = have - hlen;
        size_t take = extra < clen ? extra : clen;
        memcpy(req.body, buf + hlen, take);
        size_t got = take;
        while (got < clen) {
            ssize_t r = recv(c->fd, req.body + got, clen - got, 0);
            if (r <= 0) { free(req.body); free(hcopy); goto out; }
            got += (size_t)r;
        }
        req.body[clen] = 0;
        req.body_len = clen;
        // keep pipelined leftovers
        size_t consumed = hlen + take;
        memmove(buf, buf + consumed, have - consumed);
        have -= consumed;

        c->status = 0;
        c->private_ = false;
        if (!strcmp(req.method, "OPTIONS") && !strncmp(req.path, "/api/", 5)) {   // the agent API is not for other sites
            c->private_ = true;
            http_send(c, 403, "text/plain", "", 0);
        } else if (!strcmp(req.method, "OPTIONS")) http_send(c, 204, "text/plain", "", 0);
        else c->h(&req, c, c->ud);
        free(req.body);
        free(hcopy);
        if (c->close_after || c->dead) break;
    }
out:
    free(buf);
    close_socket(c->fd);
    free(c);
    return NULL;
}
