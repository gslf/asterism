// A/B test for the non-repacked MXFP4 path, using ten pairs of actual W1/W2 projections.
#include <ggml.h>
#include <ggml-cpu.h>
#include <dlfcn.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

int main(int argc, char **argv) {
    if (argc != 3) return 1;
    auto lib = dlopen(argv[1],RTLD_NOW | RTLD_LOCAL | RTLD_DEEPBIND);
    if (!lib) { fprintf(stderr, "%s\n",dlerror()); return 1; }
    auto traits = (decltype(&ggml_get_type_traits_cpu))dlsym(lib, "ggml_get_type_traits_cpu");
    auto init = (decltype(&ggml_cpu_init))dlsym(lib, "ggml_cpu_init");
    if (!traits || !init) return 1;
    init();
    ggml_cpu_init();
    const ggml_vec_dot_t dot[] = {traits(GGML_TYPE_MXFP4)->vec_dot,ggml_get_type_traits_cpu(GGML_TYPE_MXFP4)->vec_dot};
    auto *f = fopen(argv[2], "rb");
    if (!f || dot[0] == dot[1]) return 1;
    constexpr int groups = 4096*768/32, experts = 10;
    std::vector<uint8_t> data(groups*17*experts*2), raw(groups*17);
    for (int i=0; i<2*experts; ++i) {
        if (fread(raw.data(),1,raw.size(),f) != raw.size()) return 1;
        for (int g=0; g<groups; ++g) {
            uint8_t *dst = data.data() + (i*groups+g)*17;
            dst[0] = raw[groups*16+g];
            for (int j=0; j<16; j++) {
                auto nibble = [&](int k) {return (raw[16*g+k/2] >> (4*(k%2))) & 15;};
                dst[1+j] = nibble(j) | nibble(j+16)<<4;
            }
        }
    }
    fclose(f);
    puts("cols,rows,reference_us,candidate_us,speedup");
    for (int n : {768,4096}) {
        int rows = groups*32/n;
        float x[4096];
        uint8_t y[4096/32*34];
        for (int i=0; i<n; i++) x[i] = sinf(i*.0097f)*cosf(i);
        ggml_get_type_traits_cpu(GGML_TYPE_Q8_0)->from_float(x,y,n);
        std::vector<float> out(rows*experts),ref;
        std::vector<double> times[2];
        for (int i=0; i<42; i++) {
            int fast = i%4==1 || i%4==2;
            auto start = std::chrono::steady_clock::now();
            for (int e=0; e<experts; e++) {
                const auto *w = data.data() + (2*e + (n==4096))*groups*17;
                for (int r=0; r<rows; r++) dot[fast](n,&out[e*rows+r],0,w+r*(n/32*17),0,y,0,1);
            }
            if (i>=2) times[fast].push_back(std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count());
            if (!i) ref = out;
            if (ref != out) std::abort();
        }
        for (auto &t : times) std::sort(t.begin(),t.end());
        printf("%d,%d,%.3f,%.3f,%.3f\n",n,rows*experts,times[0][10],times[1][10],times[0][10]/times[1][10]);
    }
}
