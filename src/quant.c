// Baseline kernels and CPU dispatch. Only portable x86 builds need runtime selection.
#include "quant/kernels.h"

#if !defined(QUANT_VNNI) && !defined(QUANT_DISPATCH)
const char *asterism_kernel_isa(void) {
#if defined(__aarch64__)
    return "NEON (SIMDe)";
#elif defined(__AVX512VNNI__) && defined(__AVX512VL__)
    return "AVX2+AVX512-VNNI(ymm)";
#elif defined(__AVXVNNI__)
    return "AVX2+AVX-VNNI";
#else
    return "AVX2";
#endif
}
#endif
#ifdef QUANT_DISPATCH
#undef asterism_matvec_rows
#undef asterism_matmul_rows
#undef asterism_gemm_rows
#include <cpuid.h>

void asterism_matvec_rows_vnni(const asterism_qmat *m, const asterism_act *a, float *y, int r0, int r1);
void asterism_matmul_rows_vnni(const asterism_qmat *m, const asterism_act *acts, int nt, float *Y, int ldy, int r0, int r1);
void asterism_gemm_rows_vnni(const asterism_qmat *m, const asterism_xq *x, float *Y, int ldy, int r0, int r1, uint8_t *tilebuf);

// whether the CPU has AVX-VNNI (ASTERISM_VNNI=0 turns it off)
static int g_vnni = -1;
static bool cpu_vnni(void) {
    if (g_vnni < 0) {
        unsigned a = 0, b, c, d;
        const char *env = getenv("ASTERISM_VNNI");
        g_vnni = !(env && !strcmp(env, "0")) && __get_cpuid_count(7, 1, &a, &b, &c, &d) && ((a >> 4) & 1);
    }
    return g_vnni;
}

const char *asterism_kernel_isa(void) { return cpu_vnni() ? "AVX2+AVX-VNNI" : "AVX2"; }

void asterism_matvec_rows(const asterism_qmat *m, const asterism_act *a, float *y, int r0, int r1) {
    if (cpu_vnni()) asterism_matvec_rows_vnni(m, a, y, r0, r1);
    else asterism_matvec_rows_avx2(m, a, y, r0, r1);
}

void asterism_matmul_rows(const asterism_qmat *m, const asterism_act *acts, int nt, float *Y, int ldy, int r0, int r1) {
    if (cpu_vnni()) asterism_matmul_rows_vnni(m, acts, nt, Y, ldy, r0, r1);
    else asterism_matmul_rows_avx2(m, acts, nt, Y, ldy, r0, r1);
}

void asterism_gemm_rows(const asterism_qmat *m, const asterism_xq *x, float *Y, int ldy, int r0, int r1, uint8_t *tilebuf) {
    if (cpu_vnni()) asterism_gemm_rows_vnni(m, x, Y, ldy, r0, r1, tilebuf);
    else asterism_gemm_rows_avx2(m, x, Y, ldy, r0, r1, tilebuf);
}
#endif
