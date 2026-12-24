#ifndef ASTERISM_INTERNAL_SRV_H
#define ASTERISM_INTERNAL_SRV_H

#include "../server.h"
#include "../release.h"
#include <unistd.h>

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "../agent/hclient.h"
#include "../agent/run.h"
#include "../chat.h"
#include "../diag.h"
#include "../http.h"
#include "../runtime.h"
#include "../gpu_metrics.h"
#include "../openai.h"
#include "../explore.h"
#include "../util.h"

typedef struct {
    asterism_engine *eng;
    pthread_mutex_t mu;
    pthread_mutex_t diag_mu;
    chat_prefix prefix;   // protected by mu
    char *diag_json, *metrics;
    double diag_time;
    const char *api_key;
    const char *effort;     // default reasoning effort (asterism serve --effort)
    bool keeps_reasoning;   // the client sends the reasoning back: learned from its last request with an assistant message
    char model_id[256];
    const char *listen_host;
    int listen_port;
    volatile int stop;
} srv;

#define TOOL_STREAM_MAX 32

typedef struct {
    http_conn *c;
    tokenizer *tok;
    tok_stream ts;
    chat_parser cp;
    bool stream, chat, include_usage;
    char id[48];
    long created;
    // non-streaming accumulation
    char *text; size_t text_len, text_cap;
    // stop strings
    const char *stops[8];
    int n_stops;
    bool stopped_by_string;
    bool client_gone;
    size_t emitted_content;   // bytes of content already sent (for stop-string holdback)
    int ntok;
    double t_start;           // when the request came, for the progress of the prompt's reading
    // tool calls already streamed: which were announced, and how much of each one's arguments was sent
    bool call_sent[TOOL_STREAM_MAX];
    size_t args_sent[TOOL_STREAM_MAX];
    // Anthropic Messages: the content block being streamed (B_NONE, thinking, text, or tool_use + its call) and its
    // index among the blocks
    bool anthropic;
    int block, blocks;
} gen_ctx;

enum { B_NONE = -3, B_THINKING = -2, B_TEXT = -1 };   // >= 0: the tool call of that index

extern srv g_srv;

// routes.c
void srv_publish_diag(bool force);
void srv_send_error(http_conn *c, int status, const char *msg);
void srv_inference(http_req *r, http_conn *c, api_entry *entry);

// anthropic.c
char *srv_messages_as_chat(const jval *a);

// events.c
void srv_a_event(gen_ctx *g, const char *type, jw *w);
void srv_a_block_stop(gen_ctx *g);
void srv_a_block(gen_ctx *g, int kind, const char *id, const char *name);
void srv_a_delta(gen_ctx *g, const char *type, const char *key, const char *text, size_t n);
const char *srv_stop_reason(const char *finish, bool by_string);
void srv_a_usage(jw *w, const gen_result *r);
void srv_a_error(http_conn *c, int status, const char *msg);

// stream.c
void srv_append(char **b, size_t *n, size_t *cap, const char *p, size_t k);
void srv_sse_chunk(gen_ctx *g, const char *reasoning, size_t nr, const char *content, size_t nc, const char *tool_calls,
                   const char *finish);
void srv_stream_calls(gen_ctx *g, const char *calls);
void srv_content_delta(gen_ctx *g, bool final, const char **delta, size_t *n);
void srv_on_prefill(void *ud, int done, int total);
bool srv_on_token(void *ud, int token);

// prompt.c
void srv_write_usage(jw *w, const gen_result *r);
void srv_write_timings(jw *w, const gen_result *r);
void srv_parse_sampling(const jval *req, gen_opts *go);
int32_t *srv_chat_tokens(const jval *msgs, const jval *tools, const char *effort, bool gen, int *n_out, char *err,
                         size_t errlen);
int32_t *srv_reply_ids(gen_ctx *g, const char *tool_calls, bool keeps_reasoning, int *n);

// ahead.c
void srv_handle_read_ahead(http_req *r, http_conn *c);
void srv_handle_count_tokens(http_req *r, http_conn *c);

// reply.c
void srv_begin_stream(gen_ctx *g, int n);
void srv_send_reply(gen_ctx *g, const gen_result *res, const char *finish, const char *tool_calls);

// completion.c
void srv_handle_completion(http_req *r, http_conn *c, bool chat, bool anthropic);

// proxy.c
void srv_external_completion(http_req *r, http_conn *c, api_entry *entry);

#endif
