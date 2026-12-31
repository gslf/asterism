#include "engine.h"
#include "catalog.h"
#include "util.h"
#include <string.h>

void asterism_opts_default(asterism_opts *o) {
    memset(o, 0, sizeof(*o));
    // the recommended recipe (README), in the models folder beside the program
    static char model[4200];
    snprintf(model, sizeof(model), "%s/models/%s", asterism_model_root(), catalog_default_file());
    o->model_path = model;
    o->ctx = 32768;
    o->ram_reserve_gb = 0;    // auto: max(10 GB, 30% of RAM)
    o->cache_decay = 0.01f;
    o->sqpoll_cpu = -2;       // auto: a low-power E-core
    o->spec = true;
    o->spec_k = 0;           // automatic for greedy CPU decoding
    o->lookahead = 1;
    o->prefix_cache = 2;      // agent harnesses: one opening for tool calls, one spare
    o->read_ahead = true;
    o->state_dir = "auto";    // ~/.cache/asterism/state
    o->state_space_gb = 16;
    o->hotlist = "auto";      // ~/.cache/asterism/<model file>.<size>.scores
}
