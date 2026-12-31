// Exercise the same GGML graph with and without the NemoChonk GDP specialization.
#include <ggml.h>
#include <ggml-cpu.h>
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <vector>

static void check(int tokens, int sequences, int threads, bool replay) {
    constexpr int H = 24, D = 128;
    int steps = 3*tokens;
    ggml_context *ctx = ggml_init({128u << 20, nullptr, false});
    auto tensor = [&](int width, int length) {
        return ggml_new_tensor_4d(ctx, GGML_TYPE_F32, width, H, length, sequences);
    };
    auto fill = [](ggml_tensor *x, int kind) {
        auto *p = (float *)x->data;
        for (int i = 0; i < ggml_nelements(x); i++) {
            int row = i / x->ne[0], step = row/H;
            float v = .05f*sinf(i*.71f + kind);
            if (kind == 0 && step%3 != 2) v = 0;
            if (kind == 2 && i%D >= 64) v = 0;
            if (kind == 3) v = step%3 ? 0 : -.12f;
            if (kind == 4) v += .5f;
            if (kind == 5 && row%D >= 64) v = 0;
            p[i] = v;
        }
    };
    auto *q = tensor(D, steps), *k = tensor(D, steps), *v = tensor(D, steps);
    auto *g = tensor(1, steps), *b = tensor(1, steps);
    auto *state = ggml_new_tensor_4d(ctx, GGML_TYPE_F32, D, D, H, sequences);
    fill(q,0); fill(k,1); fill(v,2); fill(g,3); fill(b,4); fill(state,5);
    auto *pk = tensor(D,3), *pv = tensor(D,3), *pgb = tensor(1,6);
    auto *nr = ggml_new_tensor_1d(ctx, GGML_TYPE_I32, sequences);
    fill(pk,1); fill(pv,2); fill(pgb,4);
    for (int i=0; i<sequences; i++) ((int *)nr->data)[i] = i%2 ? 0 : 3;
    auto *y = ggml_gated_delta_net_ext(ctx,q,k,v,g,b,state,replay?pk:nullptr,replay?pv:nullptr,
                                       replay?pgb:nullptr,replay?nr:nullptr,replay);
    auto *graph = ggml_new_graph(ctx);
    ggml_build_forward_expand(graph,y);
    auto plan = ggml_graph_plan(graph, threads, nullptr);
    std::vector<uint8_t> work(plan.work_size);
    plan.work_data = work.data();
    auto run = [&](bool fast) {
        y->op_params[3] = fast ? 0x47445033 : 0;
        if (ggml_graph_compute(graph, &plan) != GGML_STATUS_SUCCESS) std::abort();
    };
    run(false);
    float *out = (float *)y->data;
    std::vector<float> ref(out, out+ggml_nelements(y));
    std::fill_n(out, ref.size(), NAN);
    run(true);
    for (size_t i=0; i<ref.size(); ++i) {
        if (!std::isfinite(out[i]) || out[i] != ref[i]) {
            fprintf(stderr,"mismatch at %zu: %.9g vs %.9g\n",i,out[i],ref[i]);
            std::abort();
        }
    }
    std::vector<double> timings[2];
    for (int i=0; i<40; i++) {
        int fast = i%4==1 || i%4==2;
        auto start = std::chrono::steady_clock::now();
        for (int j=0; j<4; j++) run(fast);
        timings[fast].push_back(std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count()/4);
    }
    for (auto &t : timings) std::sort(t.begin(),t.end());
    printf("%d,%d,%d,%d,%.3f,%.3f,%.3f\n",tokens,sequences,threads,replay,
           timings[0][10],timings[1][10],timings[0][10]/timings[1][10]);
    ggml_free(ctx);
}
int main() {
    ggml_cpu_init();
    puts("tokens,sequences,threads,replay,reference_us,fused_us,speedup");
    for (int n : {1,8}) {
        check(1,1,n,false);
        check(4,2,n,true);
        check(32,1,n,false);
    }
}
