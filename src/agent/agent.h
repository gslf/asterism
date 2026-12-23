// ⁂ asterism agent: projects, sessions, tools, permissions, asters and Telegram, run by `asterism serve`.
// The agent reaches the model only through the OpenAI-compatible API, so it works the same with the local engine
// and with a model served elsewhere (and the tests use a fake one).
#ifndef ASTERISM_AGENT_H
#define ASTERISM_AGENT_H

#include <stdbool.h>
#include <stddef.h>

#include "../http.h"

typedef struct {
    const char *data_dir;    // NULL: the default (~/.local/share/asterism)
    const char *model_url;   // e.g. http://127.0.0.1:8080/v1
    const char *api_key;     // for the model URL, may be NULL
    const char *inference_engine, *model_id;
    bool engine;             // the local engine is active (/v1/diag has its numbers)
} agent_opts;

bool agent_start(const agent_opts *o, char *err, size_t errlen);
// Handles /api/... requests; false for other paths. Only this machine may use the API.
bool agent_http(http_req *r, http_conn *c);
void agent_services(bool local);
void agent_stop(void);

#endif
