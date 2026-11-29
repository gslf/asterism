#ifndef ASMODEL_OPENAI_DECODE_H
#define ASMODEL_OPENAI_DECODE_H
#include "asmodel.h"
int asmodel_openai_decode(const char *body, int responses, int sse,
    asmodel_generation_info *info, asmodel_tool_calls *calls, char **text, int *reasoning_known);
/* Live view of a Chat Completions stream. Feed the whole reply received so
 * far after each read; every complete "data:" line is reported once. */
typedef struct {
  asmodel_delta_fn fn;
  void *ud;
  size_t scanned;
} asmodel_openai_live;
void asmodel_openai_live_feed(asmodel_openai_live *live, const char *reply, size_t n);
int asmodel_openai_vectors(const char *body, size_t count, int dim,
    float *out, int *tokens, int *usage_known);
#endif
