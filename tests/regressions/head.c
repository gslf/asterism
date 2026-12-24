#include <fcntl.h>
#include <assert.h>
#include "forward/internal.h"
int main(void) {
    asterism_engine *e = calloc(1, sizeof(*e));
    float *l = calloc(Q_VOCAB, sizeof(float));
    float x[Q_H] = {0};
    e->tp = tp_create(1, NULL);
    e->head.type = ASTERISM_T_F16;
    e->head_fd = open("/dev/zero", O_RDONLY);
    if (e->head_fd < 0) return 2;
    for (int i = 1; i < Q_VOCAB; i++) l[i] = -2;
    fwd_head_rescore(e, x, l, NULL);
    for (int i = 0; i < Q_VOCAB; i++) l[i] = 0;
    l[Q_VOCAB - 1] = 0.001f;
    static q_draft_vocab recent;
    fwd_head_rescore(e, x, l, &recent);
    assert(recent.count == 1 && recent.ring[0] == Q_VOCAB - 1);
    assert(l[Q_VOCAB - 1] == 0);
    assert(e->head_cands <= 2 * HEAD_MAX_CAND);
    puts("returned");
    close(e->head_fd); tp_destroy(e->tp); free(l); free(e);
    return 0;
}
