// The build check of the floating-point model (FloatingPoint.h). Compiled with the same options and pragmas as every
// other translation unit of nazori_core, so its probes show what the compiler does to the port's arithmetic.
#include "FloatingPoint.h"

namespace nazori::dsp
{

void probeMultiplyAdd (const double* a, const double* b, const double* c, double* out, size_t n) noexcept
{
    for (size_t i = 0; i < n; ++i)
        out[i] = a[i] * b[i] + c[i];   // one statement in a vectorisable loop: the shape a contracting compiler fuses
}

double probeAddSubtract (double a, double b) noexcept
{
    return (a + b) - a;
}

// ---------------------------------------------------------------- the compile-time settings as text
#if defined(__clang__)
 #define NAZORI_FP_COMPILER "Clang " __clang_version__
#elif defined(_MSC_VER)
 #define NAZORI_FP_STR2(x) #x
 #define NAZORI_FP_STR(x) NAZORI_FP_STR2 (x)
 #define NAZORI_FP_COMPILER "MSVC " NAZORI_FP_STR (_MSC_VER)
#elif defined(__GNUC__)
 #define NAZORI_FP_COMPILER "GCC " __VERSION__
#else
 #define NAZORI_FP_COMPILER "unknown compiler"
#endif

#if defined(_M_ARM64) || defined(__aarch64__)
 #define NAZORI_FP_ARCH "arm64"
#elif defined(_M_X64) || defined(__x86_64__)
 #if defined(__FMA__) || defined(__AVX2__)
  #define NAZORI_FP_ARCH "x64 with FMA / AVX2 instructions"
 #else
  #define NAZORI_FP_ARCH "x64 (no FMA instructions)"
 #endif
#else
 #define NAZORI_FP_ARCH "other architecture"
#endif

// MSVC defines _M_FP_PRECISE / _M_FP_STRICT only when the option is given explicitly; without any /fp option the model
// is /fp:precise, its default (/fp:fast is refused by FloatingPoint.h)
#if defined(_M_FP_STRICT)
 #define NAZORI_FP_MODEL "/fp:strict"
#elif defined(_M_FP_PRECISE)
 #define NAZORI_FP_MODEL "/fp:precise"
#elif defined(_MSC_VER) && ! defined(__clang__)
 #define NAZORI_FP_MODEL "/fp:precise (the default; no /fp option given)"
#else
 #define NAZORI_FP_MODEL "no fast math"   // __FAST_MATH__ is refused by FloatingPoint.h
#endif

#if defined(__clang__)
 #define NAZORI_FP_CONTRACT "#pragma clang fp contract (off)"
#elif defined(_MSC_VER)
 #define NAZORI_FP_CONTRACT "#pragma fp_contract (off)"
#else
 #define NAZORI_FP_CONTRACT "no pragma (needs -ffp-contract=off on the command line)"
#endif

const char* floatingPointSettings() noexcept
{
    return NAZORI_FP_COMPILER ", " NAZORI_FP_ARCH ", " NAZORI_FP_MODEL ", contraction: " NAZORI_FP_CONTRACT;
}

#undef NAZORI_FP_COMPILER
#undef NAZORI_FP_STR
#undef NAZORI_FP_STR2
#undef NAZORI_FP_ARCH
#undef NAZORI_FP_MODEL
#undef NAZORI_FP_CONTRACT

} // namespace nazori::dsp
