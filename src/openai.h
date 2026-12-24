#ifndef ASTERISM_OPENAI_H
#define ASTERISM_OPENAI_H
#include "http.h"
#include "agent/activity.h"

typedef struct {
    const char *path, *method;
    double when, start, duration;
    int status, port, input, output;
    unsigned epoch;
    bool stream;
} api_entry;

void openai_start(int web_port, const char *host, bool auth, http_handler handler);
void openai_stop(void);
bool openai_authorized(const char *bearer, const char *header, const char *cli_key);
void openai_control(http_req *r, http_conn *c);
const char *openai_path(const char *path);
bool openai_begin(api_entry *entry, http_req *r, int dedicated, const char *path);
void openai_end(api_entry *entry, http_conn *c);
#endif
