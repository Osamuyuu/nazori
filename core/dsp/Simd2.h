// The SSE2 double-pair operations core/analysis/F0.cpp uses for its lag sums (two lags per register) and the energies
// of _lower_partials_db, core/plan/PlannerParts.cpp for its per-point loops, on every
// architecture: on x86 / x64 the real intrinsics (<emmintrin.h>; SSE2 is the x86-64 baseline), elsewhere (AArch64:
// the arm64 half of the macOS universal binary) a scalar stand-in with the same names and the same arithmetic.
//
// Why the stand-in gives the same bits: every operation used is lane-wise IEEE-754 double arithmetic (add, subtract,
// multiply)
// or a plain load / store / broadcast, each rounded once, and FloatingPoint.h (included first) turns contraction off,
// so a separate multiply and add are never fused into one FMA. Only these eight are provided; F0.cpp uses nothing
// else of SSE (its MXCSR access is behind its own architecture guard).
#pragma once

#include "FloatingPoint.h"   // first: no contraction in this translation unit

#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
 #include <emmintrin.h>
 #define NAZORI_SIMD2_NATIVE 1
#else
 #define NAZORI_SIMD2_NATIVE 0

// (the names are the SSE2 ones on purpose, so F0.cpp reads the same on every architecture; they are not defined by
// any header on these targets)
struct __m128d
{
    double v[2];
};

static inline __m128d _mm_setzero_pd() noexcept { return __m128d { { 0.0, 0.0 } }; }
static inline __m128d _mm_set1_pd (double a) noexcept { return __m128d { { a, a } }; }
static inline __m128d _mm_loadu_pd (const double* p) noexcept { return __m128d { { p[0], p[1] } }; }
static inline void _mm_storeu_pd (double* p, __m128d a) noexcept
{
    p[0] = a.v[0];
    p[1] = a.v[1];
}
static inline __m128d _mm_add_pd (__m128d a, __m128d b) noexcept
{
    const double lo = a.v[0] + b.v[0];
    const double hi = a.v[1] + b.v[1];
    return __m128d { { lo, hi } };
}
static inline __m128d _mm_sub_pd (__m128d a, __m128d b) noexcept
{
    const double lo = a.v[0] - b.v[0];
    const double hi = a.v[1] - b.v[1];
    return __m128d { { lo, hi } };
}
static inline __m128d _mm_mul_pd (__m128d a, __m128d b) noexcept
{
    const double lo = a.v[0] * b.v[0];
    const double hi = a.v[1] * b.v[1];
    return __m128d { { lo, hi } };
}
#endif
