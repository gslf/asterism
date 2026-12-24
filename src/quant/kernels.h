// Instantiate identical kernel bodies for the baseline and optional AVX-VNNI targets.
#ifndef ASTERISM_QUANT_KERNELS_H
#define ASTERISM_QUANT_KERNELS_H

#include "internal.h"

#if defined(QUANT_VNNI)
#define asterism_matvec_rows asterism_matvec_rows_vnni
#define asterism_matmul_rows asterism_matmul_rows_vnni
#define asterism_gemm_rows asterism_gemm_rows_vnni
#elif !defined(__aarch64__) && !defined(__AVXVNNI__) && !defined(__AVX512VNNI__)
#define QUANT_DISPATCH
#define asterism_matvec_rows asterism_matvec_rows_avx2
#define asterism_matmul_rows asterism_matmul_rows_avx2
#define asterism_gemm_rows asterism_gemm_rows_avx2
#endif

#include "dot.h"
#include "matvec.inc"
#include "q4n.inc"
#include "rows.inc"
#include "gemm.inc"

#endif
