// Bind listeners and accept new connections on Windows and POSIX.
#define _GNU_SOURCE
#include "http/internal.h"

#ifdef _WIN32
static int winsock_result;
static void init_winsock(void) {
    WSADATA wsa;
    winsock_result = WSAStartup(MAKEWORD(2, 2), &wsa);
}
#endif

static socket_fd bind_listener(const char *host, int port) {
#ifdef _WIN32
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, init_winsock);
    if (winsock_result) return INVALID_SOCKET;
    socket_fd s = WSASocketW(AF_INET, SOCK_STREAM, 0, NULL, 0, WSA_FLAG_NO_HANDLE_INHERIT);
#else
    signal(SIGPIPE, SIG_IGN);
    socket_fd s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
#endif
    if (s == INVALID_SOCKET) return INVALID_SOCKET;
    int one = 1;
#ifdef _WIN32
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&one, sizeof(one));
#else
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof(one));
#endif
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    if (inet_pton(AF_INET, host, &a.sin_addr) != 1) { fprintf(stderr, "bad host %s\n", host); close_socket(s); return INVALID_SOCKET; }
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) < 0) { perror("bind"); close_socket(s); return INVALID_SOCKET; }
    if (listen(s, 64) < 0) { perror("listen"); close_socket(s); return INVALID_SOCKET; }
    return s;
}

static void accept_one(socket_fd s, http_handler h, void *ud) {
    int one = 1;
    struct sockaddr_in ca;
    socklen_t cl = sizeof(ca);
#ifdef _WIN32
    socket_fd fd = accept(s, (struct sockaddr *)&ca, &cl);
#else
    socket_fd fd = accept4(s, (struct sockaddr *)&ca, &cl, SOCK_CLOEXEC);
#endif
    if (fd == INVALID_SOCKET) return;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
    http_conn *c = calloc(1, sizeof(*c));
    c->fd = fd;
    c->h = h;
    c->ud = ud;
    inet_ntop(AF_INET, &ca.sin_addr, c->remote, sizeof(c->remote));
    pthread_t t;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&at, 1 << 20);
    if (pthread_create(&t, &at, net_conn_thread, c) != 0) { close_socket(fd); free(c); }
    pthread_attr_destroy(&at);
}

// Only the optional API-only socket is reconfigured. Accepted requests
// outlive the listener, so their handler receives just the port number.
struct http_listener {
    socket_fd fd;
    int port;
    http_handler handler;
    atomic_bool stop;
    pthread_t thread;
};

static void *listen_local(void *arg) {
    http_listener *l = arg;
    while (!atomic_load(&l->stop)) {
        struct pollfd pf = {.fd = l->fd, .events = POLLIN};
        if (poll(&pf, 1, 100) > 0 && (pf.revents & POLLIN))
            accept_one(l->fd, l->handler, (void *)(intptr_t)l->port);
    }
    return NULL;
}

http_listener *http_listen_local(int port, http_handler handler) {
    http_listener *l = calloc(1, sizeof(*l));
    if (!l) return NULL;
    atomic_init(&l->stop, false);
    l->handler = handler;
    l->port = port;
    l->fd = bind_listener("127.0.0.1", port);
    if (l->fd == INVALID_SOCKET || pthread_create(&l->thread, NULL, listen_local, l)) {
        if (l->fd != INVALID_SOCKET) close_socket(l->fd);
        free(l);
        return NULL;
    }
    return l;
}

void http_unlisten(http_listener *l) {
    if (!l) return;
    atomic_store(&l->stop, true);
    pthread_join(l->thread, NULL);
    close_socket(l->fd);
    free(l);
}

int http_serve(const char *host, int port, http_handler h, void *ud, volatile int *stop) {
    socket_fd s = bind_listener(host, port);
    if (s == INVALID_SOCKET) return -1;
    while (!stop || !*stop) {
        struct pollfd pf = {.fd = s, .events = POLLIN};
        if (poll(&pf, 1, 500) > 0 && (pf.revents & POLLIN)) accept_one(s, h, ud);
    }
    close_socket(s);
    return 0;
}
