#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include "sampler.h"
static float values[257];
static int compare(const void *a, const void *b) {
    int i = *(const int *)a, j = *(const int *)b;
    return values[i] < values[j] ? 1 : values[i] > values[j] ? -1 : (i > j) - (i < j);
}
int main(void) {
    for (int trial = 0; trial < 64; trial++) {
        int want[257], got[257];
        for (int i = 0; i < 257; i++) { values[i] = rand() % 17 - 8; want[i] = i; }
        qsort(want, 257, sizeof(int), compare);
        for (int k = 0; k <= 260; k++) {
            int count = topk_f32(values, 257, k, got);
            assert(count == (k <= 0 || k > 257 ? 257 : k));
            for (int i = 0; i < count; i++) assert(got[i] == want[i]);
        }
    }
    sampler_params p; sampler_default(&p);
    p.temperature = 1; p.top_p = 1; p.top_k = 0;
    sampler s; sampler_init(&s, &p, 10000);
    float *l = calloc(10000, sizeof(float));
    const int *ix; const float *pr;
    int n = sampler_dist(&s, l, NULL, 0, &ix, &pr);
    printf("support %d\n", n);
    s.p.top_k = 1; l[9999] = 0.001f;
    sampler_dist(&s, l, NULL, 0, &ix, &pr);
    printf("winner %d\n", ix[0]);
    s.p.temperature = 0; s.p.repeat_penalty = 2; l[0] = 4;
    int32_t h[] = {0, 0};
    sampler_dist(&s, l, h, 2, &ix, &pr);
    printf("repeat_logit %g\n", l[0]);
    sampler_free(&s); free(l);
    return 0;
}
