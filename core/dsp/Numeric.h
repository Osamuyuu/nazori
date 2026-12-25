// Numeric helpers with numpy / scipy semantics, for the C++ port of the Python reference (proto/nazori).
//
// Every function here states which numpy / scipy / Python operation it mirrors and whether the result is the same
// bit for bit (same algorithm, same operation order: verified by tools/parity/check_infra.py) or only within a stated
// tolerance. The versions mirrored are the ones the oracle runs with: numpy 1.26.4, scipy 1.17.1, numba 0.63.1,
// CPython 3.11 (Windows x64, MSVC runtime).
//
// Conventions of the port (docs/port.md): float64 everywhere Python uses float64; frame k centred at k * hop;
// sample positions int64. Nothing here throws except std::bad_alloc from the functions that allocate (documented);
// the engine entry points (Engine.h) catch everything.
//
// Floating point: nazori_core is compiled with MSVC /fp:precise and no /arch:AVX2, so no FMA contraction and no
// reassociation: a C++ expression evaluates exactly as written, as numpy's and numba's scalar code does. Keep it so
// (an /arch:AVX2 or /fp:fast build breaks the bit-exact parity of the helpers marked "bit for bit").
#pragma once

#include "FloatingPoint.h"   // first: the port's floating-point model (no contraction) for the whole translation unit

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace nazori::dsp
{

//==============================================================================
// Summation. numpy, numba and Python sum in different orders; port each call site with the one its Python uses.

/** numpy's pairwise summation of n doubles (DOUBLE_pairwise_sum, numpy/core/src/umath/loops_utils.h.src):
    n < 8: sequential from -0.0; n <= 128: eight interleaved accumulators combined as
    ((r0 + r1) + (r2 + r3)) + ((r4 + r5) + (r6 + r7)), then the rest sequentially; larger n: split at n / 2 rounded
    down to a multiple of 8, both halves recursively. Bit for bit. */
double pairwiseSum (const double* x, size_t n, ptrdiff_t stride = 1) noexcept;

/** np.sum (x) / np.add.reduce of a contiguous float64 array, and np.sum (a, axis = -1) per row of a C-contiguous
    2-D array: 0.0 + the pairwise sums of consecutive 8192-element blocks (the ufunc buffer size), accumulated in
    order. Bit for bit (measured on numpy 1.26: one pairwise pass over more than 8192 elements would differ). */
double npSum (const double* x, size_t n) noexcept;

/** np.mean (x) of a contiguous float64 array = npSum (x) / n. NaN for n == 0 (numpy warns and returns NaN). */
double npMean (const double* x, size_t n) noexcept;

/** Sequential sum 0.0 + x[0] + x[1] + ...: numba's arr.sum() / np.sum inside @njit, Python's sum(), np.cumsum's
    running value, and np.sum (a, axis = 0) / np.mean (a, axis = 0) over the rows of a C-contiguous 2-D array (numpy
    adds row by row there; stride = number of columns). Bit for bit. */
double sequentialSum (const double* x, size_t n, ptrdiff_t stride = 1) noexcept;

/** numba's arr.mean() / np.mean inside @njit: sequentialSum / n (NaN for n == 0). */
double sequentialMean (const double* x, size_t n) noexcept;

//==============================================================================
// Order statistics (copies; the input is not modified). All allocate (may throw std::bad_alloc).

/** np.median (x): NaN if n == 0 or any element is NaN; odd n: the middle order statistic; even n: (a + b) / 2 of
    the two middle order statistics (numpy takes their mean). Also numba's np.median for NaN-free input. Bit for bit. */
double npMedian (const double* x, size_t n);

/** np.median of a vector that may be reordered (no copy). */
double npMedianInPlace (double* x, size_t n) noexcept;

/** np.quantile (x, q) with numpy's default method 'linear' (numpy 1.26 _quantile, Hyndman & Fan type 7):
    virtual index v = (n - 1) * q; v >= n - 1 -> the maximum; else a = s[floor v], b = s[floor v + 1],
    t = v - floor v, result a + (b - a) * t, or b - (b - a) * (1 - t) when t >= 0.5 (numpy's _lerp). NaN if any
    element is NaN or n == 0 (numpy raises on n == 0). q in [0, 1]. Bit for bit. */
double npQuantile (const double* x, size_t n, double q);

/** np.percentile (x, p) = npQuantile (x, p / 100) with p / 100 computed as numpy does (true_divide). */
double npPercentile (const double* x, size_t n, double p);

//==============================================================================
// Searching, sorting, extremes

/** np.argmax / np.argmin (and numba's): index of the first maximum / minimum; a NaN wins (index of the first NaN).
    Returns 0 for n == 0 (numpy raises). */
size_t npArgmax (const double* x, size_t n) noexcept;
size_t npArgmin (const double* x, size_t n) noexcept;

/** np.max / np.min: NaN if any element is NaN. NaN for n == 0 (numpy raises). */
double npMax (const double* x, size_t n) noexcept;
double npMin (const double* x, size_t n) noexcept;

/** np.sort order: ascending, NaN last. In place. */
void npSort (double* x, size_t n) noexcept;

/** np.searchsorted (a, v, side='left' / 'right') on an ascending array a. */
size_t searchSortedLeft (const double* a, size_t n, double v) noexcept;
size_t searchSortedRight (const double* a, size_t n, double v) noexcept;

/** np.digitize (x, bins) for increasing bins, right = False: the i with bins[i-1] <= x < bins[i]
    (= searchsorted (bins, x, 'right')). */
inline size_t npDigitize (double x, const double* bins, size_t n) noexcept { return searchSortedRight (bins, n, x); }

//==============================================================================
// NaN-aware reductions (as used by the modules)

/** np.nanmean (x): npSum of x with NaN replaced by 0, divided by the number of non-NaN elements (numpy's
    implementation, so the pairwise grouping includes the zeros); NaN if every element is NaN. Bit for bit.
    Allocates. */
double npNanMean (const double* x, size_t n);

//==============================================================================
// Interpolation

/** np.interp (x, xp, fp) for one x (numpy 1.26 compiled_base.c arr_interp), xp non-decreasing, n = len (xp):
    x NaN -> NaN; x < xp[0] -> left; x > xp[n-1] -> right; j = the last index with xp[j] <= x; j == n - 1 -> fp[n-1];
    xp[j] == x -> fp[j]; else slope = (fp[j+1] - fp[j]) / (xp[j+1] - xp[j]), slope * (x - xp[j]) + fp[j], and if
    that is NaN, slope * (x - xp[j+1]) + fp[j+1], and if that is NaN too and fp[j] == fp[j+1], fp[j].
    n == 1: x < xp[0] -> left, x > xp[0] -> right, else (also for NaN x) fp[0]. n == 0: NaN (numpy raises).
    Bit for bit. */
double npInterp (double x, const double* xp, const double* fp, size_t n, double left, double right) noexcept;

/** np.interp with numpy's defaults left = fp[0], right = fp[n-1]. */
double npInterp (double x, const double* xp, const double* fp, size_t n) noexcept;

/** Element-wise np.interp: out[i] = npInterp (x[i], ...). out may alias x. */
void npInterp (const double* x, size_t nx, const double* xp, const double* fp, size_t n, double* out) noexcept;

//==============================================================================
// Rounding and integer division. Check which one the Python line uses:
//   Python round(x), np.round, np.rint, np.around  -> half to even
//   math.floor(x + 0.5), np.floor(x + 0.5), align._iround / _rint -> half up
//   int(x) / .astype(np.int64)                     -> truncation toward zero (C++ static_cast)
//   a // b, a % b on ints (Python)                 -> floor division, remainder with the sign of b

/** Python round (x) (no ndigits), np.round / np.rint: nearest integer, ties to even. Independent of the FPU rounding
    mode. NaN and infinities pass through. */
double roundHalfEven (double x) noexcept;

/** floor (x + 0.5): ties up (the form f0.py, marks.py and align.py use for index rounding). */
inline double roundHalfUp (double x) noexcept { return std::floor (x + 0.5); }

inline int64_t iroundHalfEven (double x) noexcept { return (int64_t) roundHalfEven (x); }
inline int64_t iroundHalfUp (double x) noexcept { return (int64_t) std::floor (x + 0.5); }

/** Python a // b and a % b on integers (b != 0). */
inline int64_t floorDiv (int64_t a, int64_t b) noexcept
{
    const int64_t q = a / b;
    return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}
inline int64_t floorMod (int64_t a, int64_t b) noexcept
{
    const int64_t r = a % b;
    return (r != 0 && ((r < 0) != (b < 0))) ? r + b : r;
}

/** Python / numpy float a // b and a % b (CPython float_divmod = numpy npy_divmod: fmod-based, the quotient snapped
    to the nearest integral value). Bit for bit. b == 0: a / b and NaN (Python raises). */
double pyFloorDiv (double a, double b) noexcept;
double pyMod (double a, double b) noexcept;

//==============================================================================
// Special functions and windows

/** np.sinc (x): y = pi * (x == 0 ? 1e-20 : x), sin (y) / y (numpy 1.26 lib/function_base.py). Bit for bit given the
    same libm sin (check_infra.py checks the MSVC runtime's against numpy's). */
double npSinc (double x) noexcept;

/** Modified Bessel function of the first kind, order 0, as Cephes computes it (Chebyshev series, 30 terms for
    |x| <= 8, 25 terms with 1 / sqrt (x) beyond): np.i0 and scipy.special.i0 use this algorithm with these
    coefficients. Bit for bit with np.i0. scipy.special.i0 (scipy 1.17.1 wheel, MinGW-w64 build) sums the series
    identically but its exp differs in the last bit for ~14 % of arguments: <= 3 ulp from this. */
double besselI0 (double x) noexcept;

/** np.hanning (M): symmetric Hann window 0.5 + 0.5 cos (pi n / (M - 1)), n = 1 - M, 3 - M, ..., M - 1. Empty for
    M < 1, {1} for M == 1. Allocates. */
std::vector<double> npHanning (int64_t M);

/** np.linspace (start, stop, num, endpoint): y[i] = i * step + start with step = (stop - start) / div
    (div = num - 1 with endpoint, else num), the last element = stop when endpoint and num > 1; numpy's special
    case step == 0: y[i] = i / div * delta + start. Allocates. */
std::vector<double> npLinspace (double start, double stop, int64_t num, bool endpoint = true);

//==============================================================================
// Filters

/** scipy.signal.sosfilt (sos, x) with zero initial state (scipy _sosfilt.pyx, direct form II transposed):
    for each sample, for each section s: y = b0 x + z0; z0 = (b1 x - a1 y) + z1; z1 = b2 x - a2 y; x = y.
    sos rows are (b0, b1, b2, a0, a1, a2) with a0 == 1 (scipy refuses anything else; a0 is not used); at most 64
    sections (more are ignored). y may alias x. Bit for bit. */
void sosfilt (const double (*sos)[6], size_t numSections, const double* x, double* y, size_t n) noexcept;

enum class ConvolveMode { full, same, valid };

/** np.convolve (a, v, mode): output length and alignment as numpy (the longer argument is a; 'same' returns
    max (len a, len v) values: full[i + (min (len a, len v) - 1) / 2]; 'valid' returns max - min + 1 values).
    Each output is summed in index order; numpy's own sums with a BLAS dot product (OpenBLAS, FMA, several
    accumulators), so the values agree within a few ulp of the terms' magnitude, not bit for bit. Empty input:
    empty output (numpy raises). Allocates. */
std::vector<double> npConvolve (const double* a, size_t na, const double* v, size_t nv, ConvolveMode mode);

} // namespace nazori::dsp
