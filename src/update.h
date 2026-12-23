#ifndef ASTERISM_UPDATE_H
#define ASTERISM_UPDATE_H
#include "json.h"

void update_state(jw *w);
const char *update_action(const char *action, const char *version, bool *exit_server);
#endif
