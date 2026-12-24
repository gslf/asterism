// Private HTTP helpers and route entry points. JSON request bodies belong to the caller.
#ifndef ASTERISM_API_INTERNAL_H
#define ASTERISM_API_INTERNAL_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../api.h"
#include "../store.h"
#include "../../runtime.h"

void api_reply(http_conn *c, int status, jw *w);
void api_fail(http_conn *c, int status, const char *msg);
void api_ok(http_conn *c);
void api_url_decode(char *s);
bool api_query(const char *q, const char *key, char *out, size_t n);
jval *api_body(http_req *r);
void api_set_str(char *dst, size_t n, const jval *b, const char *key);
void api_model_action(http_req *r, http_conn *c, runtime_action action, jval *b);
void api_updates(http_req *r, http_conn *c, const char *action);
void api_state(http_req *r, http_conn *c);
void api_set_settings(http_req *r, http_conn *c);
void api_projects(http_req *r, http_conn *c, const char *id);
void api_sessions(http_req *r, http_conn *c, char **seg, int nseg);
void api_asters(http_req *r, http_conn *c, char **seg, int nseg);
void api_search(http_req *r, http_conn *c);
const char *api_content_type(const char *name);
bool api_file_name_ok(const char *name);
void api_session_files(http_req *r, http_conn *c, const session_info *s, const char *name);

#endif
