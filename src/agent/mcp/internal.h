#ifndef ASTERISM_INTERNAL_RPC_H
#define ASTERISM_INTERNAL_RPC_H

#include "../mcp.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../util.h"
#include "../os.h"
#include "../store.h"
#include "../tools/tools.h"

#define MAX_SERVERS 16
#define START_SECS 60     // to start and answer initialize (npx may download the server first)
#define CALL_SECS 300
#define LINE_MAX_BYTES (32 << 20)

typedef struct {
    char name[64];
    int pid, to, from;   // pid 0: not running
    char err[300];       // why it failed, "" when it did not
    jval *tools;         // its tools (array), once listed
    char *rb;            // what was read and is not yet a whole line
    size_t rn, rcap;
    int next_id;
    pthread_mutex_t mu;  // one request at a time
} server;

typedef struct {
    pthread_mutex_t mu;  // Guards the server table. Each connection owns a separate lock.
    server *servers[MAX_SERVERS];
    int count;
} mcp_registry;
extern mcp_registry registry;

// config.c
const jval *rpc_servers_conf(jval **root);
void rpc_stop(server *s);

// stdio.c
jval *rpc_request(server *s, const char *method, const char *params, double secs, volatile int *cancel, char *err,
                  size_t errlen);
bool rpc_start(server *s, const jval *conf, volatile int *cancel);

#endif
