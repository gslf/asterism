#ifndef ASTERISM_INTERNAL_NET_H
#define ASTERISM_INTERNAL_NET_H

#include "../http.h"
#include <limits.h>
#include <stdint.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET socket_fd;
#define close_socket closesocket
#define poll WSAPoll
#define MSG_NOSIGNAL 0
#define MSG_DONTWAIT 0
static inline bool interrupted(void) { return WSAGetLastError() == WSAEINTR; }
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <errno.h>
typedef int socket_fd;
#define close_socket close
#define INVALID_SOCKET (-1)
static inline bool interrupted(void) { return errno == EINTR; }
#endif
#include <pthread.h>
#include <stdatomic.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

struct http_conn {
    socket_fd fd;
    int status;
    bool close_after;
    bool dead;
    bool private_;   // answer without CORS headers
    char extra[600];   // one more header line for the next answer, with its CRLF, or ""
    http_handler h;
    void *ud;
    char remote[64];
};

// request.c
void *net_conn_thread(void *arg);

#endif
