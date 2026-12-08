// The agent's HTTP API (see api.c for the routes). agent.c checks who is asking before calling it.
#ifndef ASTERISM_AGENT_API_H
#define ASTERISM_AGENT_API_H

#include <stdbool.h>

#include "../http.h"

void api_handle(http_req *r, http_conn *c, bool engine);

#endif
