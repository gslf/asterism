// Measure CPU and hybrid execution during real draft and verify steps.
#define _GNU_SOURCE
#include "internal.h"

// A faster isolated projection can still slow a full step on systems with a
// shared power budget. Time real draft + verify work, without replaying tokens
// or including client callbacks. Compare equal-size batches in ABBA order.
enum { PLACEMENT_WARMUP = 2, PLACEMENT_BLOCK = 2, PLACEMENT_END = PLACEMENT_WARMUP + 8 * PLACEMENT_BLOCK };

double eng_placement_begin(asterism_engine *e, int k) {
    if (!e->benchmark_cuda || (!e->gpu_head && !e->gpu_experts)) return 0;
    int step = e->placement[k].steps;
    if (e->placement[k].decided && e->placement[k].prefer_cpu &&
        gpu_expert_resident(e->gpu_experts) > e->placement[k].resident_at_decision + 512) {
        memset(&e->placement[k], 0, sizeof(e->placement[k]));
        step = 0;
    }
    if (e->placement[k].decided) {
        e->cpu_decode_step = e->placement[k].prefer_cpu;
        return 0;
    }
    if (step < PLACEMENT_WARMUP) {
        e->placement[k].steps++;
        return 0;
    }
    int block = ((step - PLACEMENT_WARMUP) / PLACEMENT_BLOCK) % 4;
    e->measuring_placement = true;
    e->cpu_decode_step = block == 1 || block == 2;
    return asterism_now();
}

void eng_placement_end(asterism_engine *e, int k, double start) {
    if (start && (e->gpu_head || e->gpu_experts)) {
        e->placement[k].ms[e->cpu_decode_step] += (asterism_now() - start) * 1e3;
        int steps = ++e->placement[k].steps - PLACEMENT_WARMUP;
        double hybrid = e->placement[k].ms[0], cpu = e->placement[k].ms[1];
        if ((steps == 4 * PLACEMENT_BLOCK && fabs(hybrid - cpu) > 0.12 * fmin(hybrid,cpu)) ||
            steps == PLACEMENT_END - PLACEMENT_WARMUP) {
            hybrid /= steps / 2;
            cpu /= steps / 2;
            e->placement[k].decided = true;
            e->placement[k].resident_at_decision = gpu_expert_resident(e->gpu_experts);
            e->placement[k].prefer_cpu = cpu < hybrid;
            LOGI("decode placement (drafts=%d): CPU %.2f ms/step, hybrid %.2f ms/step, selected %s",
                 k, cpu, hybrid, cpu < hybrid ? "CPU" : "hybrid");
        }
    }
    e->cpu_decode_step = false;
    e->measuring_placement = false;
}
