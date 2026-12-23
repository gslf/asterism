// Keep the quantized layout and reduction order identical across host ISAs.
#ifndef ASTERISM_SIMD_H
#define ASTERISM_SIMD_H
#if defined(__aarch64__)
#define SIMDE_ENABLE_NATIVE_ALIASES
#include <simde/x86/avx2.h>
#include <simde/x86/f16c.h>
#include <simde/x86/fma.h>
#ifndef _MM_FROUND_NO_EXC
#define _MM_FROUND_NO_EXC SIMDE_MM_FROUND_NO_EXC
#endif
static inline float _cvtsh_ss(uint16_t h) {
    return simde_float16_to_float32(simde_uint16_as_float16(h));
}
static inline uint16_t _cvtss_sh(float f, int rounding) {
    (void)rounding; // all callers use round-to-nearest
    return simde_float16_as_uint16(simde_float16_from_float32(f));
}
#else
#include <immintrin.h>
#endif
#endif
