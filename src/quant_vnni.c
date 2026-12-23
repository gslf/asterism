// The int8 kernels of quant.c once more, compiled for AVX-VNNI: a build without VNNI (a release) calls them when
// the CPU has it. A build that has VNNI already leaves this file empty.
#if !defined(__aarch64__) && !defined(__AVXVNNI__) && !defined(__AVX512VNNI__)
#define QUANT_VNNI
#ifdef __clang__
#pragma clang attribute push(__attribute__((target("avxvnni"))), apply_to = function)
#else
#pragma GCC target("avxvnni")
#endif
#include "quant.c"
#ifdef __clang__
#pragma clang attribute pop
#endif
#endif
