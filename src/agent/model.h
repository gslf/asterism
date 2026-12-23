// One streamed call to an OpenAI-compatible /chat/completions endpoint (the local engine by default).
#ifndef ASTERISM_AGENT_MODEL_H
#define ASTERISM_AGENT_MODEL_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    // text as it arrives: reasoning and/or answer
    void (*on_text)(void *ud, const char *reasoning, size_t nr, const char *content, size_t nc);
    // a tool call as it is written: index, and what is new of its id, name and arguments (each may be "")
    void (*on_call)(void *ud, int index, const char *id, const char *name, const char *args_delta);
    // the reading of the prompt: tokens read of those to read, seconds since the request (the local engine tells it)
    void (*on_progress)(void *ud, int done, int total, double secs);
    void *ud;
    volatile int *cancel;
    struct activity *activity;
} model_cb;

typedef struct {
    char *content, *reasoning;   // malloc'ed, never NULL after model_chat
    char *tool_calls;            // OpenAI tool_calls JSON array (malloc'ed), NULL when the model called none
    char finish[24];             // stop, tool_calls, length, ...
    int prompt_tokens, cached_tokens, gen_tokens;
    double gen_tps, ttft;
    char err[300];               // set when the call failed or was cancelled
} model_reply;

// request: the JSON body; "stream": true is expected. Returns 0 on success.
int model_chat(const char *base_url, const char *api_key, const char *request, const model_cb *cb, model_reply *out);
void model_reply_free(model_reply *r);

#endif
