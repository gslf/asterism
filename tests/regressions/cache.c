#include <assert.h>
#include <string.h>
#include "expert_cache.h"
int main(void) {
    uint64_t offsets[] = {0, 4096};
    ec_config cfg = {.path = "/dev/zero", .n_layer = 1, .n_expert = 2,
                     .offset = offsets, .blob_bytes = 4096, .cache_bytes = 4096};
    char err[256];
    ec_cache *c = ec_open(&cfg, err, sizeof(err));
    assert(!c && strstr(err, "cache needs at least"));
}
