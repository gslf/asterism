// Requests to the server. The answer comes back to a callback with the status (0 = no answer) and the body parsed
// as JSON (NULL if it is not JSON). The callback may take the tree by setting *body = NULL; otherwise it is freed.
#ifndef UI_NET_H
#define UI_NET_H

#include <stdint.h>

#include "../../src/json.h"

typedef void (*net_fn)(int status, jval **body, intptr_t arg);

void net_req(const char *method, const char *url, const char *body, net_fn fn, intptr_t arg);
void net_upload(const char *url, int slot, net_fn fn, intptr_t arg);
void net_done(int req, int status, const char *text);   // the answer, from app.js
// the error to show for a failed request: the server's "error", or what went wrong
const char *net_error(int status, const jval *body);

#endif
