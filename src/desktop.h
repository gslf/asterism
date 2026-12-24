// The launcher publishes .instance only after its child answers /health.
#ifndef ASTERISM_DESKTOP_H
#define ASTERISM_DESKTOP_H

#include <stdlib.h>
#include "agent/hclient.h"
#include "release.h"

static inline bool desktop_healthy(int port, unsigned long pid, const char *version) {
    char url[96], expected[160];
    snprintf(url, sizeof(url), "http://127.0.0.1:%d/health", port);
    snprintf(expected, sizeof(expected), "\"app\":\"asterism\",\"pid\":%lu,\"version\":\"%s\"", pid, version);
    hc_result res = {0};
    char *body = hc_probe(url, NULL, NULL, .5, NULL, &res);
    bool ok = res.status == 200 && body && strstr(body, expected);
    free(body);
    return ok;
}

static inline bool desktop_instance(const char *file, int *port, unsigned long *pid, char version[VERSION_SIZE]) {
    FILE *f = fopen(file, "r");
    if (!f) return false;
    char extra;
    int fields = fscanf(f, "%d %lu %31s %c", port, pid, version, &extra);
    fclose(f);
    return fields == 3 && *port > 0 && *port <= 65535 && *pid && release_number(version) >= 0;
}

int desktop_command(const char *cmd);

#endif
