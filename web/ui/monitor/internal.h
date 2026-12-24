#ifndef ASTERISM_INTERNAL_MONITOR_H
#define ASTERISM_INTERNAL_MONITOR_H

#include <string.h>

#include "../text/fmt.h"
#include "../views/views.h"

static inline double num(const jval *v, const char *path) { return json_num(json_path(v, path), 0); }
#define CARD(key, hist, color, ...) do { buf_clear(&v); buf_clear(&s); __VA_ARGS__; monitor_card(b, key, &v, &s, hist, color); } while (0)

// cards.c
void monitor_card(buf *b, const char *k, const buf *v, const buf *s, const float *hist, const char *color);
void monitor_gpu_cards(buf *b, const jval *d);
void monitor_cards(buf *b, const jval *d);

// external.c
void monitor_external_cards(buf *b, const jval *d);

#endif
