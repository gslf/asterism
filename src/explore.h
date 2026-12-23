#ifndef ASTERISM_EXPLORE_H
#define ASTERISM_EXPLORE_H
#include "engine.h"
#include "http.h"

// Worker entry (engine mutex held), and local agent API entry respectively.
const char *explore_local(asterism_engine *e, const jval *request, jw *result);
void explore_request(http_conn *c, const jval *request);
#endif
