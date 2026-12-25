// Floating-point model of the port (docs/port.md section 2, "No FMA, no reassociation"): every expression evaluates
// exactly as written, each operation rounded to double, as numpy's and numba's scalar code does (numba runs with
// fastmath=False). The bit-for-bit parity rows and the ties documented in docs/port_f0.md / port_align.md depend on it.
//
// Every core/dsp header includes this file first, so every translation unit of the port (each includes dsp/Common.h
// or dsp/Numeric.h before its own code) compiles under the settings below. A new core .cpp must include a dsp header
// before it defines any function that computes in floating point.
//
// What it guards against: contraction, i.e. a * b + c compiled to one fused multiply-add (rounded once, so the last
// bits change). It is allowed by default by
//   - MSVC before Visual Studio 2022 17.0 (this house builds with VS 2019, MSVC 19.29) even under /fp:precise
//     (fp_contract defaults to on); it can emit FMA only for a target that has it, i.e. with /arch:AVX2 or higher
//     (the default x64 target has no FMA instruction). Measured (2026-12-20): the same sources built with
//     /arch:AVX2 and without this pragma contain 56 vfmadd231pd in nazori_core (core/analysis/F0.cpp: lagSumsBatch,
//     stage1Frame) and fail 8 rows of check_f0.py --quick; with it, 0 FMA instructions and the parity tables of
//     check_infra / check_f0 --quick / check_align equal those of the default build (docs/port.md section 2).
//   - Clang (Apple clang included): -ffp-contract=on is the documented default for C and C++: it fuses within one
//     statement, scalar code included, wherever the target has FMA (arm64 always; x86-64 only with -mfma or
//     -march=haswell and later, so not the x86_64 half of the default universal binary). Not measured here (no
//     Clang on the build machine).
//   - GCC in the GNU language modes (-std=gnu++17, CMake's default) uses -ffp-contract=fast.
// The pragmas below turn contraction off for the rest of the including translation unit (Clang honours them under
// its default -ffp-contract=on; MSVC under every /fp model). They cannot undo -ffp-contract=fast or -ffast-math
// (Clang ignores contract pragmas then), hence the #errors for fast math; GCC has no such pragma, so a GCC build
// needs -ffp-contract=off on its command line. dsp::probeMultiplyAdd shows at run time whether contraction is really
// off (tools/parity/check_infra.py, section build), whatever the compiler and its flags.
#pragma once

#include <cfloat>
#include <cstddef>
#include <limits>

#if defined(__FAST_MATH__)
 #error "nazori_core must not be compiled with -ffast-math: the port evaluates floating point exactly as written (docs/port.md section 2)"
#endif
#if defined(_MSC_VER) && defined(_M_FP_FAST)
 #error "nazori_core must be compiled with /fp:precise, not /fp:fast (docs/port.md section 2)"
#endif
#if defined(FLT_EVAL_METHOD) && FLT_EVAL_METHOD != 0
 #error "nazori_core needs double arithmetic evaluated in double (FLT_EVAL_METHOD 0; no x87 extended precision)"
#endif
static_assert (std::numeric_limits<double>::is_iec559, "nazori_core needs IEEE-754 binary64 doubles");

#if defined(__clang__)
 #pragma clang fp contract (off)
#elif defined(_MSC_VER)
 #pragma fp_contract (off)
#endif

namespace nazori::dsp
{

/** out[i] = a[i] * b[i] + c[i] for i < n, computed in nazori_core under the settings above, for the build check. A
    loop because MSVC fuses in its vectorised loops: MSVC 19.29 /arch:AVX2 without the pragma fused 64 of 67 elements
    (the vector body), not the 3 of the scalar tail, and did not fuse the same expression as a scalar function;
    Clang's statement-level contraction would fuse both. With a = b = 1 + 2^-30 and c = -(1 + 2^-29) every element
    is 0 when multiplication and addition are rounded separately, 2^-60 where they were fused. The arrays must be
    run-time data (the dump file), so nothing is folded at compile time. */
void probeMultiplyAdd (const double* a, const double* b, const double* c, double* out, size_t n) noexcept;

/** (a + b) - a computed in nazori_core: with a = 2^53, b = 1 it returns 0 as written, 1 if the compiler reassociated
    it (fast math). Arguments from run-time data, as above. */
double probeAddSubtract (double a, double b) noexcept;

/** The floating-point settings nazori_core was compiled with, from the predefined macros of its own translation
    unit, e.g. "MSVC 1929, x64 (no FMA instructions), /fp:precise (the default; ...), contraction: #pragma
    fp_contract (off)". Informative: the contraction part names the pragma this header issues for the compiler; that
    it took effect is shown by probeMultiplyAdd, not by this text. */
const char* floatingPointSettings() noexcept;

} // namespace nazori::dsp
