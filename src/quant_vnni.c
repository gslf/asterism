// Build the optional AVX-VNNI specialization for portable x86 binaries.
#if !defined(__aarch64__) && !defined(__AVXVNNI__) && !defined(__AVX512VNNI__)
#define QUANT_VNNI
#ifdef __clang__
#pragma clang attribute push(__attribute__((target("avxvnni"))), apply_to = function)
#else
#pragma GCC target("avxvnni")
#endif
#include "quant/kernels.h"
#ifdef __clang__
#pragma clang attribute pop
#endif
#endif
