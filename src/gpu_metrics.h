#ifndef ASTERISM_GPU_METRICS_H
#define ASTERISM_GPU_METRICS_H
#include <stdbool.h>

// Add host-wide sensor values to a heap-owned diagnostic response. Takes ownership.
char *monitor_add_gpus(char *response, bool prometheus);
#endif
