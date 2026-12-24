#ifndef ASTERISM_SERVER_H
#define ASTERISM_SERVER_H

#include "agent/agent.h"
#include "engine.h"

const char *server_listen_host(void);
int server_listen_port(void);
void server_request_exit(bool restart);

// e: the local engine, or NULL when the agent uses a model served elsewhere (then /v1 answers 503).
// effort: reasoning effort for chat requests that do not set one (NULL = the template's default).
int server_run(asterism_engine *e, const char *host, int port, const char *api_key, const char *effort,
               const agent_opts *agent);

#endif
