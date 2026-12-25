// Numeric helpers with numpy / scipy semantics (see Numeric.h for what each one mirrors).
#include "Numeric.h"

#include <algorithm>
#include <limits>

namespace nazori::dsp
{

namespace
{
    constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
    constexpr double kPi = 3.141592653589793;   // numpy.pi
    constexpr size_t kPairwiseBlock = 128;      // numpy PW_BLOCKSIZE
    constexpr size_t kUfuncBuffer = 8192;       // numpy's default ufunc buffer size (np.getbufsize())

    bool anyNaN (const double* x, size_t n) noexcept
    {
        for (size_t i = 0; i < n; ++i)
            if (std::isnan (x[i]))
                return true;
        return false;
    }

    /** numpy _lerp (numpy 1.26 lib/function_base.py). */
    double numpyLerp (double a, double b, double t) noexcept
    {
        const double d = b - a;
        double r = a + d * t;
        if (t >= 0.5)
            r = b - d * (1.0 - t);
        return r;
    }

    /** Cephes chbevl: Chebyshev series sum (numpy _chbevl, scipy xsf::cephes::chbevl). */
    double chbevl (double x, const double* c, int n) noexcept
    {
        double b0 = c[0], b1 = 0.0, b2 = 0.0;
        for (int i = 1; i < n; ++i)
        {
            b2 = b1;
            b1 = b0;
            b0 = x * b1 - b2 + c[i];
        }
        return 0.5 * (b0 - b2);
    }

    // Cephes i0 coefficients (numpy lib/function_base.py _i0A / _i0B; scipy xsf cephes i0_A / i0_B)
    constexpr double kI0A[30] = {
        -4.41534164647933937950E-18, 3.33079451882223809783E-17, -2.43127984654795469359E-16,
        1.71539128555513303061E-15, -1.16853328779934516808E-14, 7.67618549860493561688E-14,
        -4.85644678311192946090E-13, 2.95505266312963983461E-12, -1.72682629144155570723E-11,
        9.67580903537323691224E-11, -5.18979560163526290666E-10, 2.65982372468238665035E-9,
        -1.30002500998624804212E-8, 6.04699502254191894932E-8, -2.67079385394061173391E-7,
        1.11738753912010371815E-6, -4.41673835845875056359E-6, 1.64484480707288970893E-5,
        -5.75419501008210370398E-5, 1.88502885095841655729E-4, -5.76375574538582365885E-4,
        1.63947561694133579842E-3, -4.32430999505057594430E-3, 1.05464603945949983183E-2,
        -2.37374148058994688156E-2, 4.93052842396707084878E-2, -9.49010970480476444210E-2,
        1.71620901522208775349E-1, -3.04682672343198398683E-1, 6.76795274409476084995E-1 };
    constexpr double kI0B[25] = {
        -7.23318048787475395456E-18, -4.83050448594418207126E-18, 4.46562142029675999901E-17,
        3.46122286769746109310E-17, -2.82762398051658348494E-16, -3.42548561967721913462E-16,
        1.77256013305652638360E-15, 3.81168066935262242075E-15, -9.55484669882830764870E-15,
        -4.15056934728722208663E-14, 1.54008621752140982691E-14, 3.85277838274214270114E-13,
        7.18012445138366623367E-13, -1.79417853150680611778E-12, -1.32158118404477131188E-11,
        -3.14991652796324136454E-11, 1.18891471078464383424E-11, 4.94060238822496958910E-10,
        3.39623202570838634515E-9, 2.26666899049817806459E-8, 2.04891858946906374183E-7,
        2.89137052083475648297E-6, 6.88975834691682398426E-5, 3.36911647825569408990E-3,
        8.04490411014108831608E-1 };

    /** a < b in np.sort order (NaN last). */
    bool sortLess (double a, double b) noexcept
    {
        if (std::isnan (a)) return false;
        if (std::isnan (b)) return true;
        return a < b;
    }

    /** CPython float_divmod / numpy npy_divmod: returns the floor quotient, sets mod. */
    double divmodPy (double vx, double wx, double& mod) noexcept
    {
        if (wx == 0.0)
        {
            mod = kNaN;
            return vx / wx;
        }
        mod = std::fmod (vx, wx);
        double div = (vx - mod) / wx;
        if (mod != 0.0)
        {
            if ((wx < 0) != (mod < 0))
            {
                mod += wx;
                div -= 1.0;
            }
        }
        else
        {
            mod = std::copysign (0.0, wx);
        }
        double floordiv;
        if (div != 0.0)
        {
            floordiv = std::floor (div);
            if (div - floordiv > 0.5)
                floordiv += 1.0;
        }
        else
        {
            floordiv = std::copysign (0.0, vx / wx);
        }
        return floordiv;
    }
}

//==============================================================================
double pairwiseSum (const double* x, size_t n, ptrdiff_t stride) noexcept
{
    // mirrors DOUBLE_pairwise_sum (numpy 1.26 numpy/core/src/umath/loops_utils.h.src)
    if (n < 8)
    {
        double res = -0.0;
        for (size_t i = 0; i < n; ++i)
            res += x[(ptrdiff_t) i * stride];
        return res;
    }
    if (n <= kPairwiseBlock)
    {
        double r[8];
        for (int j = 0; j < 8; ++j)
            r[j] = x[(ptrdiff_t) j * stride];
        size_t i = 8;
        for (; i < n - (n % 8); i += 8)
            for (int j = 0; j < 8; ++j)
                r[j] += x[(ptrdiff_t) (i + (size_t) j) * stride];
        double res = ((r[0] + r[1]) + (r[2] + r[3])) + ((r[4] + r[5]) + (r[6] + r[7]));
        for (; i < n; ++i)
            res += x[(ptrdiff_t) i * stride];
        return res;
    }
    size_t n2 = n / 2;
    n2 -= n2 % 8;
    return pairwiseSum (x, n2, stride) + pairwiseSum (x + (ptrdiff_t) n2 * stride, n - n2, stride);
}

double npSum (const double* x, size_t n) noexcept
{
    double acc = 0.0;   // the add reduction's initial value (its identity)
    for (size_t i = 0; i < n; i += kUfuncBuffer)
        acc += pairwiseSum (x + i, std::min (kUfuncBuffer, n - i));
    return acc;
}

double npMean (const double* x, size_t n) noexcept
{
    return n == 0 ? kNaN : npSum (x, n) / (double) n;
}

double sequentialSum (const double* x, size_t n, ptrdiff_t stride) noexcept
{
    double acc = 0.0;
    for (size_t i = 0; i < n; ++i)
        acc += x[(ptrdiff_t) i * stride];
    return acc;
}

double sequentialMean (const double* x, size_t n) noexcept
{
    return n == 0 ? kNaN : sequentialSum (x, n) / (double) n;
}

//==============================================================================
double npMedianInPlace (double* x, size_t n) noexcept
{
    // numpy 1.26 lib/function_base.py _median: partition, then the mean of the middle one / two
    if (n == 0 || anyNaN (x, n))
        return kNaN;
    const size_t h = n / 2;
    std::nth_element (x, x + h, x + n);
    if (n % 2 == 1)
        return x[h];
    const double lo = *std::max_element (x, x + h);     // the (h-1)-th order statistic
    return (lo + x[h]) / 2.0;
}

double npMedian (const double* x, size_t n)
{
    std::vector<double> v (x, x + n);
    return npMedianInPlace (v.data(), n);
}

double npQuantile (const double* x, size_t n, double q)
{
    // numpy 1.26 lib/function_base.py _quantile, method 'linear'
    if (n == 0 || anyNaN (x, n) || std::isnan (q))
        return kNaN;
    std::vector<double> s (x, x + n);
    const double vi = (double) (n - 1) * q;
    if (vi >= (double) (n - 1))
    {
        const double top = *std::max_element (s.begin(), s.end());
        return numpyLerp (top, top, vi + 1.0);      // numpy uses index -1 for both neighbours here
    }
    if (vi < 0.0)
    {
        const double bottom = *std::min_element (s.begin(), s.end());
        return numpyLerp (bottom, bottom, vi);
    }
    const double prevF = std::floor (vi);
    const size_t prev = (size_t) prevF;
    std::nth_element (s.begin(), s.begin() + (ptrdiff_t) prev, s.end());
    const double a = s[prev];
    const double b = *std::min_element (s.begin() + (ptrdiff_t) prev + 1, s.end());
    return numpyLerp (a, b, vi - prevF);
}

double npPercentile (const double* x, size_t n, double p)
{
    return npQuantile (x, n, p / 100.0);
}

//==============================================================================
size_t npArgmax (const double* x, size_t n) noexcept
{
    size_t best = 0;
    for (size_t i = 0; i < n; ++i)
    {
        if (std::isnan (x[i]))
            return i;
        if (x[i] > x[best])
            best = i;
    }
    return best;
}

size_t npArgmin (const double* x, size_t n) noexcept
{
    size_t best = 0;
    for (size_t i = 0; i < n; ++i)
    {
        if (std::isnan (x[i]))
            return i;
        if (x[i] < x[best])
            best = i;
    }
    return best;
}

double npMax (const double* x, size_t n) noexcept
{
    if (n == 0)
        return kNaN;
    double m = x[0];
    for (size_t i = 0; i < n; ++i)
    {
        if (std::isnan (x[i]))
            return kNaN;
        if (x[i] > m)
            m = x[i];
    }
    return m;
}

double npMin (const double* x, size_t n) noexcept
{
    if (n == 0)
        return kNaN;
    double m = x[0];
    for (size_t i = 0; i < n; ++i)
    {
        if (std::isnan (x[i]))
            return kNaN;
        if (x[i] < m)
            m = x[i];
    }
    return m;
}

void npSort (double* x, size_t n) noexcept
{
    std::sort (x, x + n, sortLess);
}

size_t searchSortedLeft (const double* a, size_t n, double v) noexcept
{
    return (size_t) (std::lower_bound (a, a + n, v, sortLess) - a);
}

size_t searchSortedRight (const double* a, size_t n, double v) noexcept
{
    return (size_t) (std::upper_bound (a, a + n, v, sortLess) - a);
}

//==============================================================================
double npNanMean (const double* x, size_t n)
{
    // numpy 1.26 lib/nanfunctions.py nanmean: _replace_nan (a, 0), np.sum of that, divided by the count
    std::vector<double> v (x, x + n);
    size_t count = 0;
    for (auto& e : v)
    {
        if (std::isnan (e))
            e = 0.0;
        else
            ++count;
    }
    if (count == 0)
        return kNaN;
    return npSum (v.data(), n) / (double) count;
}

//==============================================================================
double npInterp (double x, const double* xp, const double* fp, size_t n, double left, double right) noexcept
{
    // numpy 1.26 numpy/core/src/multiarray/compiled_base.c arr_interp
    if (n == 0)
        return kNaN;
    if (n == 1)
        return x < xp[0] ? left : (x > xp[0] ? right : fp[0]);
    if (std::isnan (x))
        return x;
    if (x > xp[n - 1])
        return right;
    if (x < xp[0])
        return left;
    // binary_search_with_guess returns the last j with xp[j] <= x (its guess only speeds the search up)
    const size_t j = (size_t) (std::upper_bound (xp, xp + n, x) - xp) - 1;
    if (j == n - 1)
        return fp[j];
    if (xp[j] == x)
        return fp[j];
    const double slope = (fp[j + 1] - fp[j]) / (xp[j + 1] - xp[j]);
    double r = slope * (x - xp[j]) + fp[j];
    if (std::isnan (r))
    {
        r = slope * (x - xp[j + 1]) + fp[j + 1];
        if (std::isnan (r) && fp[j] == fp[j + 1])
            r = fp[j];
    }
    return r;
}

double npInterp (double x, const double* xp, const double* fp, size_t n) noexcept
{
    if (n == 0)
        return kNaN;
    return npInterp (x, xp, fp, n, fp[0], fp[n - 1]);
}

void npInterp (const double* x, size_t nx, const double* xp, const double* fp, size_t n, double* out) noexcept
{
    for (size_t i = 0; i < nx; ++i)
        out[i] = npInterp (x[i], xp, fp, n);
}

//==============================================================================
double roundHalfEven (double x) noexcept
{
    const double r = std::floor (x);
    const double d = x - r;      // exact: 0 <= d < 1 (or NaN)
    double v;
    if (d > 0.5)
        v = r + 1.0;
    else if (d < 0.5)
        v = r;
    else if (d == 0.5)
        v = std::fmod (r, 2.0) == 0.0 ? r : r + 1.0;
    else
        return x;                // NaN (infinities have d == NaN too: inf - inf)
    return v == 0.0 ? std::copysign (0.0, x) : v;     // np.rint (-0.4) = -0.0, as round (-0.4) in Python
}

double pyFloorDiv (double a, double b) noexcept
{
    double mod;
    return divmodPy (a, b, mod);
}

double pyMod (double a, double b) noexcept
{
    double mod;
    divmodPy (a, b, mod);
    return mod;
}

//==============================================================================
double npSinc (double x) noexcept
{
    const double y = kPi * (x == 0.0 ? 1.0e-20 : x);
    return std::sin (y) / y;
}

double besselI0 (double x) noexcept
{
    // Cephes i0 as numpy (_i0_1 / _i0_2) and scipy.special (xsf::cephes::i0) evaluate it
    if (x < 0.0)
        x = -x;
    if (x <= 8.0)
        return std::exp (x) * chbevl (x / 2.0 - 2.0, kI0A, 30);
    return std::exp (x) * chbevl (32.0 / x - 2.0, kI0B, 25) / std::sqrt (x);
}

std::vector<double> npHanning (int64_t M)
{
    if (M < 1)
        return {};
    if (M == 1)
        return { 1.0 };
    std::vector<double> w ((size_t) M);
    const double Mf = (double) M;
    for (int64_t i = 0; i < M; ++i)
    {
        const double n = (1.0 - Mf) + 2.0 * (double) i;     // np.arange (1 - M, M, 2): exact integers
        w[(size_t) i] = 0.5 + 0.5 * std::cos (kPi * n / (Mf - 1.0));
    }
    return w;
}

std::vector<double> npLinspace (double start, double stop, int64_t num, bool endpoint)
{
    if (num <= 0)
        return {};
    std::vector<double> y ((size_t) num);
    const int64_t div = endpoint ? num - 1 : num;
    const double delta = stop - start;
    if (div > 0)
    {
        const double step = delta / (double) div;
        for (int64_t i = 0; i < num; ++i)
            y[(size_t) i] = step == 0.0 ? ((double) i / (double) div) * delta : (double) i * step;
    }
    else
    {
        for (int64_t i = 0; i < num; ++i)
            y[(size_t) i] = (double) i * delta;
    }
    for (auto& v : y)
        v += start;
    if (endpoint && num > 1)
        y.back() = stop;
    return y;
}

//==============================================================================
void sosfilt (const double (*sos)[6], size_t numSections, const double* x, double* y, size_t n) noexcept
{
    // scipy/signal/_sosfilt.pyx _sosfilt_float, zero initial state
    constexpr size_t kMaxSections = 64;
    double z[kMaxSections][2] = {};
    numSections = std::min (numSections, kMaxSections);
    for (size_t i = 0; i < n; ++i)
    {
        double cur = x[i];
        for (size_t s = 0; s < numSections; ++s)
        {
            const double* c = sos[s];
            const double nw = c[0] * cur + z[s][0];
            z[s][0] = c[1] * cur - c[4] * nw + z[s][1];
            z[s][1] = c[2] * cur - c[5] * nw;
            cur = nw;
        }
        y[i] = cur;
    }
}

std::vector<double> npConvolve (const double* a, size_t na, const double* v, size_t nv, ConvolveMode mode)
{
    if (na == 0 || nv == 0)
        return {};
    if (nv > na)
    {
        std::swap (a, v);
        std::swap (na, nv);
    }
    const size_t nFull = na + nv - 1;
    size_t first = 0, count = nFull;
    if (mode == ConvolveMode::same)
    {
        first = (nv - 1) / 2;
        count = na;
    }
    else if (mode == ConvolveMode::valid)
    {
        first = nv - 1;
        count = na - nv + 1;
    }
    std::vector<double> out (count);
    for (size_t o = 0; o < count; ++o)
    {
        const size_t m = first + o;                        // full[m] = sum_k a[k] v[m - k]
        const size_t k0 = m >= nv - 1 ? m - (nv - 1) : 0;
        const size_t k1 = std::min (m, na - 1);
        double acc = 0.0;
        for (size_t k = k0; k <= k1; ++k)
            acc += a[k] * v[m - k];
        out[o] = acc;
    }
    return out;
}

} // namespace nazori::dsp
