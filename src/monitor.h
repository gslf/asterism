#ifndef ASTERISM_MONITOR_H
#define ASTERISM_MONITOR_H
#include "json.h"
#include "agent/run.h"

// Collect only the selected model's metrics. Never proxy arbitrary upstream
// data (process details, paths, other tenants' models) to the public listener.
char *monitor_external(const char *engine, const char *model, const char *base, const char *key,
                       run_usage usage, bool prometheus);
#endif
