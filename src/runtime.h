#ifndef ASTERISM_RUNTIME_H
#define ASTERISM_RUNTIME_H
#include "catalog.h"

typedef enum { ACTIVATE, DOWNLOAD, MEASURE } runtime_action;
void runtime_configure(int argc, char **argv, const char *initial, const char *id, const char *custom, const char *key);
const char *runtime_cli(void);
void runtime_start(void);
bool runtime_begin_exit(void);
void runtime_stop(void);
const char *runtime_submit(runtime_action action, const char *engine, const char *id);
void runtime_state(jw *w);
void runtime_readiness(jw *w);
char *runtime_monitor(bool prometheus);
void runtime_downloads(jw *w);
bool runtime_retune(void);
bool runtime_enter(void);
void runtime_leave(void);
#endif
