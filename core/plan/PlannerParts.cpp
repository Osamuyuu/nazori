// The helper functions of plan.py (see PlannerParts.h). Every function names its Python twin; comments mark where the
// operation order or a rounding mirrors a particular numpy / numba / Python operation.
#include "PlannerParts.h"

#include "../dsp/Numeric.h"
#include "../dsp/Simd2.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <limits>

namespace nazori::planner::detail
{

namespace
{
    constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
    constexpr double kInf = std::numeric_limits<double>::infinity();
    constexpr double kPi = 3.141592653589793;      // np.pi

    /** np.clip (x, lo, hi) for float64 (numpy 1.26 _NPY_CLIP: min (max (x, lo), hi) with NaN propagating). */
    inline double npClip (double x, double lo, double hi) noexcept
    {
        const double m = std::isnan (x) ? x : (x > lo ? x : lo);
        return std::isnan (m) ? m : (m < hi ? m : hi);
    }

    /** np.minimum / np.maximum: NaN propagates (the first NaN). */
    inline double npMinimum (double a, double b) noexcept
    {
        if (std::isnan (a)) return a;
        if (std::isnan (b)) return b;
        return a < b ? a : b;   // numpy: (a <= b || isnan (a)) ? a : b -- equal values: a
    }
    inline double npMaximum (double a, double b) noexcept
    {
        if (std::isnan (a)) return a;
        if (std::isnan (b)) return b;
        return a > b ? a : b;
    }

    /** np.sort order: ascending, NaN last. */
    inline bool lessNanLast (double a, double b) noexcept
    {
        return a < b || (! std::isnan (a) && std::isnan (b));
    }

    /** A multiset of doubles kept sorted in np.sort order (insert / erase by binary search). */
    class SortedWindow
    {
    public:
        void clear() noexcept { v_.clear(); }
        void reserve (size_t n) { v_.reserve (n); }
        void insert (double x)
        {
            v_.insert (std::upper_bound (v_.begin(), v_.end(), x, lessNanLast), x);
        }
        void erase (double x) noexcept
        {
            // the first element not ordered before x: x itself (or a value equal to it: +-0.0, which only changes the
            // sign of a zero order statistic, as the choice between equal keys of any sort does)
            auto it = std::lower_bound (v_.begin(), v_.end(), x, lessNanLast);
            if (it != v_.end())
                v_.erase (it);
        }
        size_t size() const noexcept { return v_.size(); }
        double operator[] (size_t i) const noexcept { return v_[i]; }
        /** The median as plan._median_per_run / _octave_err_flags take it: w[m // 2] (odd m),
            0.5 * (w[m // 2 - 1] + w[m // 2]) (even m). */
        double median() const noexcept
        {
            const size_t m = v_.size();
            if (m % 2 == 1)
                return v_[m / 2];
            return 0.5 * (v_[m / 2 - 1] + v_[m / 2]);
        }

    private:
        std::vector<double> v_;
    };
}

//==============================================================================
int64_t iround (double x) noexcept
{
    return (int64_t) std::floor (x + 0.5);
}

double nanToNum (double x) noexcept
{
    if (std::isnan (x))
        return 0.0;
    if (x == kInf)
        return DBL_MAX;
    if (x == -kInf)
        return -DBL_MAX;
    return x;
}

// mirrors plan.conf_weight (for one value)
double confWeight (double c, double lo, double hi) noexcept
{
    c = nanToNum (c);
    const double x = npClip ((c - lo) / (hi - lo), 0.0, 1.0);
    return x * x * (3.0 - 2.0 * x);           // (x * x) * (3.0 - (2.0 * x))
}

// mirrors plan.deadzone_knee
void deadzoneKnee (const double* x, size_t n, double tol, double knee, double* y)
{
    if (! (tol > 0.0) || ! std::isfinite (tol))
    {
        if (y != x)
            std::copy (x, x + n, y);
        return;
    }
    const double k = pyMin (pyMax (knee, 1e-6), 1.0);    // min (max (float (knee), 1e-6), 1.0)
    const double a = tol * (1.0 - k), b = tol * (1.0 + k);
    const double h = b - a;
    for (size_t i = 0; i < n; ++i)
    {
        const double xi = x[i];
        const double ax = std::fabs (xi);
        double v = (ax >= b) ? ax : 0.0;                 // np.where (ax >= b, ax, 0.0)
        if (ax > a && ax < b)
        {
            const double s = (ax - a) / h;
            const double s3 = std::pow (s, 3.0);         // s ** 3: np.power (s, 3) -> the C runtime's pow
            // b * (3.0 * s * s - 2.0 * s ** 3) + h * (s ** 3 - s * s)
            v = b * (3.0 * s * s - 2.0 * s3) + h * (s3 - s * s);
        }
        y[i] = npSign (xi) * v;                          // np.sign (x) * y
    }
}

// mirrors plan.soft_limit
void softLimit (const double* x, size_t n, double m, double knee, double* y)
{
    if (! (m > 0.0) || ! std::isfinite (m))
    {
        if (y != x)
            std::copy (x, x + n, y);
        return;
    }
    const double a = knee * m;
    const double b = m - a;
    for (size_t i = 0; i < n; ++i)
    {
        const double xi = x[i];
        const double ax = std::fabs (xi);
        // y[big] = np.sign (x[big]) * (a + b * np.tanh ((ax[big] - a) / b)); numpy's tanh is its own SIMD code
        y[i] = (ax > a) ? npSign (xi) * (a + b * std::tanh ((ax - a) / b)) : xi;
    }
}

// mirrors plan.true_runs
Runs trueRuns (const uint8_t* mask, size_t n)
{
    Runs r;
    size_t i = 0;
    while (i < n)
    {
        if (! mask[i])
        {
            ++i;
            continue;
        }
        const size_t a = i;
        while (i < n && mask[i])
            ++i;
        r.emplace_back ((int64_t) a, (int64_t) i);
    }
    return r;
}

// mirrors plan.n_window
int64_t nWindow (double windowS, double stepS) noexcept
{
    const int64_t n = iround (windowS / stepS);
    return dsp::floorMod (n, 2) == 0 ? n + 1 : std::max<int64_t> (n, 1);
}

//==============================================================================
// smoothers

// mirrors plan.box_per_run
std::vector<double> boxPerRun (const double* x, const Mask& valid, int64_t n)
{
    const int64_t half = dsp::floorDiv (n, 2);
    std::vector<double> y (valid.size(), kNaN);
    std::vector<double> cs;
    for (const auto& [a, b] : trueRuns (valid.data(), valid.size()))
    {
        const int64_t L = b - a;
        cs.assign ((size_t) L + 1, 0.0);
        double run = x[a];                                // np.cumsum: the first element is x[0] itself
        cs[1] = run;
        for (int64_t k = 1; k < L; ++k)
        {
            run = run + x[a + k];
            cs[(size_t) k + 1] = run;
        }
        for (int64_t i = 0; i < L; ++i)
        {
            const int64_t lo = std::max<int64_t> (i - half, 0);
            const int64_t hi = std::min<int64_t> (i + half + 1, L);
            y[(size_t) (a + i)] = (cs[(size_t) hi] - cs[(size_t) lo]) / (double) (hi - lo);
        }
    }
    return y;
}

// mirrors plan.hann_weights
std::vector<double> hannWeights (int64_t n)
{
    std::vector<double> w ((size_t) std::max<int64_t> (n, 0));
    for (int64_t j = 0; j < n; ++j)
        w[(size_t) j] = 0.5 - 0.5 * std::cos (2.0 * kPi * ((double) j + 1.0) / ((double) n + 1.0));
    return w;
}

// mirrors plan.hann_per_run: num = np.convolve (seg, w)[half : half + L], den = np.convolve (ones (L), w)[...]
// Output i of a run sums seg[base + q] * w[n - 1 - q] over the q where seg exists, base = i + half - (n - 1). Only the
// weights a run of the longest length can reach are computed (hann_weights' formula, the same values), so a window
// longer than every run costs no more than the runs.
std::vector<double> hannPerRun (const double* x, const Mask& valid, int64_t n)
{
    const int64_t half = dsp::floorDiv (n, 2);
    std::vector<double> y (valid.size(), kNaN);
    if (n <= 0)
        return y;
    const Runs runs = trueRuns (valid.data(), valid.size());
    int64_t maxL = 0;
    for (const auto& r : runs)
        maxL = std::max (maxL, r.second - r.first);
    if (maxL == 0)
        return y;
    // weight index j = n - 1 - q reachable: |j - half| <= maxL - 1
    const int64_t jLo = std::max<int64_t> (0, half - (maxL - 1)), jHi = std::min<int64_t> (n - 1, half + (maxL - 1));
    const int64_t qLo = n - 1 - jHi, qHi = n - 1 - jLo;
    std::vector<double> wrv ((size_t) (qHi - qLo + 1));
    for (int64_t q = qLo; q <= qHi; ++q)
    {
        const int64_t j = n - 1 - q;
        wrv[(size_t) (q - qLo)] = 0.5 - 0.5 * std::cos (2.0 * kPi * ((double) j + 1.0) / ((double) n + 1.0));
    }
    const double* wr = wrv.data() - qLo;                   // wr[q], q in [qLo, qHi]
    double fullDen = 0.0;                                  // used only when a whole window fits (then qLo = 0, qHi = n - 1)
    if (qLo == 0 && qHi == n - 1)
        for (int64_t q = 0; q < n; ++q)
            fullDen += wr[q];

    for (const auto& [a, b] : runs)
    {
        const double* seg = x + a;
        const int64_t L = b - a;
        double* out = y.data() + a;
        // outputs whose window lies fully inside the run: base >= 0 and base + n - 1 <= L - 1
        const int64_t iLo = (n - 1) - half;               // first i with base >= 0
        const int64_t iHi = L - 1 - half;                 // last i with base + n - 1 <= L - 1
        auto edge = [&] (int64_t i)
        {
            const int64_t base = i + half - (n - 1);
            const int64_t q0 = std::max<int64_t> (0, -base);
            const int64_t q1 = std::min<int64_t> (n - 1, L - 1 - base);
            double num = 0.0, den = 0.0;
            for (int64_t q = q0; q <= q1; ++q)
            {
                num += seg[base + q] * wr[q];
                den += wr[q];
            }
            out[i] = num / den;
        };
        if (iLo > iHi)
        {
            for (int64_t i = 0; i < L; ++i)
                edge (i);
            continue;
        }
        for (int64_t i = 0; i < iLo && i < L; ++i)
            edge (i);
        int64_t i = iLo;
        // eight outputs per step, two per SSE2 register (each register a separate chain: no reassociation inside one
        // output, every output summed in q order)
        for (; i + 7 <= iHi; i += 8)
        {
            const double* s = seg + (i + half - (n - 1));
            __m128d acc0 = _mm_setzero_pd(), acc1 = _mm_setzero_pd(), acc2 = _mm_setzero_pd(), acc3 = _mm_setzero_pd();
            for (int64_t q = 0; q < n; ++q)
            {
                const __m128d wq = _mm_set1_pd (wr[q]);
                acc0 = _mm_add_pd (acc0, _mm_mul_pd (_mm_loadu_pd (s + q), wq));
                acc1 = _mm_add_pd (acc1, _mm_mul_pd (_mm_loadu_pd (s + q + 2), wq));
                acc2 = _mm_add_pd (acc2, _mm_mul_pd (_mm_loadu_pd (s + q + 4), wq));
                acc3 = _mm_add_pd (acc3, _mm_mul_pd (_mm_loadu_pd (s + q + 6), wq));
            }
            double r[8];
            _mm_storeu_pd (r, acc0);
            _mm_storeu_pd (r + 2, acc1);
            _mm_storeu_pd (r + 4, acc2);
            _mm_storeu_pd (r + 6, acc3);
            for (int j = 0; j < 8; ++j)
                out[i + j] = r[j] / fullDen;
        }
        for (; i <= iHi; ++i)
        {
            const double* s = seg + (i + half - (n - 1));
            double num = 0.0;
            for (int64_t q = 0; q < n; ++q)
                num += s[q] * wr[q];
            out[i] = num / fullDen;
        }
        for (i = std::max<int64_t> (iHi + 1, 0); i < L; ++i)
            edge (i);
    }
    return y;
}

// mirrors plan.median_per_run / plan._median_per_run (numba)
std::vector<double> medianPerRun (const double* x, const Mask& valid, int64_t n)
{
    const int64_t half = dsp::floorDiv (n, 2);
    std::vector<double> y (valid.size(), kNaN);
    SortedWindow win;
    win.reserve ((size_t) std::min<int64_t> (std::max<int64_t> (2 * half + 2, 1), (int64_t) valid.size() + 1));
    for (const auto& [a, b] : trueRuns (valid.data(), valid.size()))
    {
        win.clear();
        int64_t lo = a, hi = a;                           // the window [lo, hi) held
        for (int64_t i = a; i < b; ++i)
        {
            const int64_t wlo = std::max (i - half, a);
            const int64_t whi = std::min (i + half + 1, b);
            while (hi < whi)
                win.insert (x[hi++]);
            while (lo < wlo)
                win.erase (x[lo++]);
            y[(size_t) i] = win.size() ? win.median() : kNaN;
        }
    }
    return y;
}

// mirrors plan.lp_per_run (x is where (valid, x, 0.0) already; n_window with its default step MAP_STEP_S)
std::vector<double> lpPerRun (const double* x, const Mask& valid, const PlanConfig& cfg)
{
    const int64_t n = nWindow (cfg.lpWindowS, dsp::kMapStepS);
    return cfg.lpKind == PlanConfig::LpKind::box ? boxPerRun (x, valid, n) : hannPerRun (x, valid, n);
}

//==============================================================================
// level of r - c

namespace
{
    // plan.py's constants, its names behind them; lengths in level points, one every LEVEL_STEP grid points (5 ms)
    constexpr int64_t kLevelStep = 5;                                    // LEVEL_STEP
    constexpr int64_t kLevelMedianHalf = 25, kLevelMedianMin = 41;       // LEVEL_MEDIAN_HALF, LEVEL_MEDIAN_MIN
    constexpr double kLevelTolC = 40.0, kLevelTolDev = 2.4;              // LEVEL_TOL_C, LEVEL_TOL_DEV
    constexpr double kLevelFarWeight = 1e-3;                             // LEVEL_FAR_WEIGHT
    constexpr double kLevelHalf = 20.0;                                  // LEVEL_HALF
    constexpr double kLevelVibHalfMin = 30.0, kLevelVibHalfMax = 40.0;   // LEVEL_VIB_HALF_MIN, LEVEL_VIB_HALF_MAX
    constexpr int64_t kLevelSmoothHalf = 6;                              // LEVEL_SMOOTH_HALF
    constexpr int64_t kVibStep = 4, kVibHalf = 60, kVibMedianHalf = 25;  // VIB_STEP, VIB_HALF, VIB_MEDIAN_HALF
    constexpr int64_t kVibLagMin = 25, kVibLagMax = 57;                  // VIB_LAG_MIN, VIB_LAG_MAX
    constexpr int64_t kVibMinPairs = 8;                                  // VIB_MIN_PAIRS
    constexpr double kVibExtentLo = 15.0, kVibExtentHi = 35.0;           // VIB_EXTENT_LO, VIB_EXTENT_HI
    constexpr double kVibCorrLo = 0.30, kVibCorrHi = 0.60;               // VIB_CORR_LO, VIB_CORR_HI
    constexpr double kVibFirstPeak = 0.8;                                // VIB_FIRST_PEAK
    constexpr int64_t kVibSpread = 16;                                   // VIB_SPREAD

    // mirrors plan._smoothstep (numba)
    inline double smoothstep (double x) noexcept
    {
        x = pyMin (pyMax (x, 0.0), 1.0);
        return x * x * (3.0 - 2.0 * x);
    }

    // mirrors plan._median_window (numba): both bounds only grow with i
    inline void medianWindow (int64_t i, int64_t n, int64_t& a, int64_t& b) noexcept
    {
        a = std::max<int64_t> (0, i - kLevelMedianHalf);
        b = std::min (n, i + kLevelMedianHalf + 1);
        if (a == 0)
            b = std::min (n, std::max (b, kLevelMedianMin));
        if (b == n)
            a = std::max<int64_t> (0, std::min (a, n - kLevelMedianMin));
    }

    /** The two sums of a vibrato's correlation that depend on the lag, for the lags m = kVibLagMin .. last: over
        j = 0 .. len - m - 1 of z[j] z[j + m] (sxy) and of z[j + m]^2 (syy; zz = z^2). Eight lags at a time, two per
        SSE2 register: every lag is its own chain of additions in j order, as in the Python's loop. */
    void lagSums (const double* z, const double* zz, int64_t len, int64_t last, double* sxy, double* syy) noexcept
    {
        int64_t m = kVibLagMin;
        for (; m + 7 <= last; m += 8)
        {
            const int64_t common = len - (m + 7);                        // the terms all eight lags have
            __m128d xy0 = _mm_setzero_pd(), xy1 = _mm_setzero_pd(), xy2 = _mm_setzero_pd(), xy3 = _mm_setzero_pd();
            __m128d yy0 = _mm_setzero_pd(), yy1 = _mm_setzero_pd(), yy2 = _mm_setzero_pd(), yy3 = _mm_setzero_pd();
            for (int64_t j = 0; j < common; ++j)
            {
                const __m128d u = _mm_set1_pd (z[j]);
                const double* v = z + j + m;
                const double* vv = zz + j + m;
                xy0 = _mm_add_pd (xy0, _mm_mul_pd (u, _mm_loadu_pd (v)));
                xy1 = _mm_add_pd (xy1, _mm_mul_pd (u, _mm_loadu_pd (v + 2)));
                xy2 = _mm_add_pd (xy2, _mm_mul_pd (u, _mm_loadu_pd (v + 4)));
                xy3 = _mm_add_pd (xy3, _mm_mul_pd (u, _mm_loadu_pd (v + 6)));
                yy0 = _mm_add_pd (yy0, _mm_loadu_pd (vv));
                yy1 = _mm_add_pd (yy1, _mm_loadu_pd (vv + 2));
                yy2 = _mm_add_pd (yy2, _mm_loadu_pd (vv + 4));
                yy3 = _mm_add_pd (yy3, _mm_loadu_pd (vv + 6));
            }
            _mm_storeu_pd (sxy + m, xy0);
            _mm_storeu_pd (sxy + m + 2, xy1);
            _mm_storeu_pd (sxy + m + 4, xy2);
            _mm_storeu_pd (sxy + m + 6, xy3);
            _mm_storeu_pd (syy + m, yy0);
            _mm_storeu_pd (syy + m + 2, yy1);
            _mm_storeu_pd (syy + m + 4, yy2);
            _mm_storeu_pd (syy + m + 6, yy3);
            for (int64_t q = m; q < m + 7; ++q)
                for (int64_t j = common; j < len - q; ++j)
                {
                    sxy[q] += z[j] * z[j + q];
                    syy[q] += zz[j + q];
                }
        }
        for (; m <= last; ++m)
        {
            sxy[m] = syy[m] = 0.0;
            for (int64_t j = 0; j < len - m; ++j)
            {
                sxy[m] += z[j] * z[j + m];
                syy[m] += zz[j + m];
            }
        }
    }

    /** The arrays pitchLevel's runs share. */
    struct LevelScratch
    {
        std::vector<int64_t> pos;
        std::vector<double> half, d, x, y0, med, dev, y, z;
        Mask big;
        SortedWindow win;
    };

    // mirrors plan._vibrato_windows (numba): x = s.x
    void vibratoWindows (LevelScratch& s, int64_t first)
    {
        const std::vector<double>& x = s.x;
        std::vector<double>& y = s.y0;
        std::vector<double>& half = s.half;
        const int64_t n = (int64_t) x.size(), nHalf = (int64_t) half.size();
        y.resize ((size_t) n);
        s.win.clear();
        for (int64_t i = 0, lo = 0, hi = 0; i < n; ++i)
        {
            const int64_t a = std::max<int64_t> (0, i - kVibMedianHalf), b = std::min (n, i + kVibMedianHalf + 1);
            while (hi < b)
                s.win.insert (x[(size_t) hi++]);
            while (lo < a)
                s.win.erase (x[(size_t) lo++]);
            y[(size_t) i] = x[(size_t) i] - s.win.median();
        }
        double z[2 * kVibHalf + 1], zz[2 * kVibHalf + 1], sq[2 * kVibHalf + 2];
        double sxy[kVibLagMax + 1], syy[kVibLagMax + 1], rho[kVibLagMax + 1];
        for (int64_t i = 0; i < n; i += kVibStep)
        {
            const int64_t a = std::max<int64_t> (0, i - kVibHalf), b = std::min (n, i + kVibHalf + 1);
            const int64_t len = b - a;
            if (len < kVibLagMin + kVibMinPairs)
                continue;
            double mean = 0.0;
            for (int64_t q = a; q < b; ++q)
                mean += y[(size_t) q];
            mean /= (double) len;
            sq[0] = 0.0;                                                 // sq[k]: the sum of the first k squares
            for (int64_t j = 0; j < len; ++j)
            {
                z[j] = y[(size_t) (a + j)] - mean;
                zz[j] = z[j] * z[j];
                sq[j + 1] = sq[j] + zz[j];
            }
            const double extent = std::sqrt (2.0 * sq[len] / (double) len);
            if (extent <= kVibExtentLo)
                continue;
            const int64_t last = std::min (kVibLagMax, len - kVibMinPairs);
            lagSums (z, zz, len, last, sxy, syy);
            int64_t lag = kVibLagMin;
            for (int64_t m = kVibLagMin; m <= last; ++m)
            {
                rho[m] = sxy[m] / std::sqrt (sq[len - m] * syy[m] + 1e-9);   // sxx: the first len - m squares
                if (rho[m] > rho[lag])
                    lag = m;
            }
            const double best = rho[lag];
            if (best <= kVibCorrLo)
                continue;
            for (int64_t m = kVibLagMin + 1; m < last; ++m)
                if (rho[m] >= rho[m - 1] && rho[m] >= rho[m + 1] && rho[m] >= kVibFirstPeak * best)
                {
                    lag = m;
                    break;
                }
            const double w = smoothstep ((extent - kVibExtentLo) / (kVibExtentHi - kVibExtentLo))
                           * smoothstep ((best - kVibCorrLo) / (kVibCorrHi - kVibCorrLo));
            const double h = kLevelHalf
                           + w * (pyMin (pyMax ((double) lag, kLevelVibHalfMin), kLevelVibHalfMax) - kLevelHalf);
            const int64_t q1 = std::min (nHalf, first + i + kVibSpread + 1);
            for (int64_t q = std::max<int64_t> (0, first + i - kVibSpread); q < q1; ++q)
                if (h > half[(size_t) q])
                    half[(size_t) q] = h;
        }
    }

    // mirrors plan._level_run (numba): one voiced run, cut to its first .. last valid point (valid[0] holds)
    void levelRun (const double* r, const double* c, const uint8_t* valid, int64_t len, double maxC, double* ds,
                   uint8_t* far, LevelScratch& s)
    {
        const int64_t n = (len - 1) / kLevelStep + 1;
        s.half.assign ((size_t) n, kLevelHalf);
        std::vector<int64_t>& pos = s.pos;                               // the valid level points and their r - c
        std::vector<double>& d = s.d;
        pos.clear();
        d.clear();
        for (int64_t i = 0; i < n;)
        {
            if (! valid[i * kLevelStep])
            {
                ++i;
                continue;
            }
            const int64_t p0 = i;
            for (; i < n && valid[i * kLevelStep]; ++i)
            {
                pos.push_back (i);
                d.push_back (r[i * kLevelStep] - c[i * kLevelStep]);
            }
            for (const double* track : { r, c })
            {
                s.x.resize ((size_t) (i - p0));
                for (int64_t q = p0; q < i; ++q)
                    s.x[(size_t) (q - p0)] = track[q * kLevelStep];
                vibratoWindows (s, p0);
            }
        }
        const int64_t m = (int64_t) pos.size();
        std::vector<double>&med = s.med, &dev = s.dev, &y = s.y, &z = s.z;
        med.resize ((size_t) m);
        dev.resize ((size_t) m);
        y.resize ((size_t) m);
        s.big.resize ((size_t) m);
        Mask& big = s.big;
        s.win.clear();
        for (int64_t i = 0, lo = 0, hi = 0; i < m; ++i)
        {
            int64_t a, b;
            medianWindow (i, m, a, b);
            while (hi < b)
                s.win.insert (d[(size_t) hi++]);
            while (lo < a)
                s.win.erase (d[(size_t) lo++]);
            med[(size_t) i] = s.win.median();
            dev[(size_t) i] = std::fabs (d[(size_t) i] - med[(size_t) i]);
        }
        double hann[(size_t) kLevelVibHalfMax + 1], hannOf = -1.0;       // the average's weight at each distance
        s.win.clear();
        for (int64_t i = 0, lo = 0, hi = 0; i < m; ++i)
        {
            int64_t a, b;
            medianWindow (i, m, a, b);
            while (hi < b)
                s.win.insert (dev[(size_t) hi++]);
            while (lo < a)
                s.win.erase (dev[(size_t) lo++]);
            const double tol = pyMax (kLevelTolC, kLevelTolDev * s.win.median());
            const int64_t at = pos[(size_t) i];
            const double h = s.half[(size_t) at], centre = med[(size_t) i];
            if (h != hannOf)
            {
                hannOf = h;
                for (int64_t j = 0; (double) j <= h; ++j)                // cos is even: one side serves both
                    hann[j] = 0.5 + 0.5 * std::cos (kPi * (double) j / (h + 1.0));
            }
            int64_t q = i;
            while (q > 0 && (double) (at - pos[(size_t) q - 1]) <= h)
                --q;
            double num = 0.0, den = 0.0;
            for (; q < m && (double) (pos[(size_t) q] - at) <= h; ++q)
            {
                double w = hann[std::llabs (pos[(size_t) q] - at)];
                const double off = std::fabs (d[(size_t) q] - centre);
                if (off > tol)                                           // the same as u = off / tol > 1.0
                    w *= pyMax (1.0 - smoothstep (off / tol - 1.0), kLevelFarWeight);
                num += w * d[(size_t) q];
                den += w;
            }
            y[(size_t) i] = num / den;
            big[(size_t) i] = std::fabs (y[(size_t) i]) > maxC ? 1 : 0;
        }
        double smooth[kLevelSmoothHalf + 1];
        for (int64_t j = 0; j <= kLevelSmoothHalf; ++j)
            smooth[j] = 0.5 + 0.5 * std::cos (kPi * (double) j / ((double) kLevelSmoothHalf + 1.0));
        z = y;                                                           // smoothed over neighbours that are not big
        for (int64_t i = 0; i < m; ++i)
        {
            if (big[(size_t) i])
                continue;
            int64_t a = i, b = i;
            while (a > 0 && i - a < kLevelSmoothHalf && pos[(size_t) a - 1] == pos[(size_t) a] - 1 && ! big[(size_t) a - 1])
                --a;
            while (b < m - 1 && b - i < kLevelSmoothHalf && pos[(size_t) b + 1] == pos[(size_t) b] + 1
                   && ! big[(size_t) b + 1])
                ++b;
            double num = 0.0, den = 0.0;
            for (int64_t q = a; q <= b; ++q)
            {
                const double w = smooth[std::llabs (q - i)];
                num += w * y[(size_t) q];
                den += w;
            }
            z[(size_t) i] = num / den;
        }
        for (int64_t k = 0, i = 0; k < len; ++k)
        {
            if (! valid[k])
                continue;
            while (i + 1 < m && std::llabs (pos[(size_t) i + 1] * kLevelStep - k) < std::llabs (pos[(size_t) i] * kLevelStep - k))
                ++i;                                                     // the nearest valid level point (ties: the earlier)
            const int64_t x = k - pos[(size_t) i] * kLevelStep;
            const int64_t q = x > 0 ? i + 1 : i - 1;
            far[k] = big[(size_t) i];
            ds[k] = z[(size_t) i];
            if (x != 0 && q >= 0 && q < m && std::llabs (pos[(size_t) q] - pos[(size_t) i]) == 1
                && big[(size_t) q] == big[(size_t) i])
                ds[k] = z[(size_t) i] + (z[(size_t) q] - z[(size_t) i]) * ((double) std::llabs (x) / (double) kLevelStep);
        }
    }
}

// mirrors plan.pitch_level
void pitchLevel (const std::vector<double>& r, const std::vector<double>& c, const Mask& valid, const Mask& voiced,
                 double maxC, std::vector<double>& ds, Mask& far)
{
    ds.assign (r.size(), kNaN);
    far.assign (r.size(), 0);
    LevelScratch s;
    s.win.reserve (2 * (size_t) std::max (kLevelMedianHalf, kVibMedianHalf) + 2);
    for (auto [a, b] : trueRuns (voiced.data(), voiced.size()))
    {
        while (a < b && ! valid[(size_t) a])
            ++a;
        while (b > a && ! valid[(size_t) b - 1])
            --b;
        if (a < b)
            levelRun (r.data() + a, c.data() + a, valid.data() + a, b - a, maxC, ds.data() + a, far.data() + a, s);
    }
}

// mirrors plan.slow_difference
void slowDifference (const std::vector<double>& r, const std::vector<double>& c, const Mask& valid, const Mask& voiced,
                     double maxC, const PlanConfig& cfg, std::vector<double>& ds, Mask& far)
{
    if (cfg.lpKind == PlanConfig::LpKind::level)
        return pitchLevel (r, c, valid, voiced, maxC, ds, far);
    const size_t n = r.size();
    auto lpOf = [&] (const std::vector<double>& x)
    {
        std::vector<double> v (n);
        for (size_t k = 0; k < n; ++k)
            v[k] = valid[k] ? x[k] : 0.0;
        return lpPerRun (v.data(), valid, cfg);
    };
    ds = lpOf (r);
    const std::vector<double> lc = lpOf (c);
    far.assign (n, 0);
    for (size_t k = 0; k < n; ++k)
    {
        ds[k] = ds[k] - lc[k];
        far[k] = (valid[k] && std::fabs (ds[k]) > maxC) ? 1 : 0;
    }
}

//==============================================================================
// which points count

namespace
{
    // plan.py's constants, its names behind them
    constexpr double kIsolatedMaxS = 0.080, kIsolatedNearS = 1.0;        // ISOLATED_MAX_S, ISOLATED_NEAR_S
    constexpr double kIsolatedNearMinS = 0.100;                          // ISOLATED_NEAR_MIN_S
    constexpr double kHoldMinS = 0.250;                                  // HOLD_MIN_S
    constexpr double kHoldReleaseCPerMs = 0.5;                           // HOLD_RELEASE_C_PER_MS
    constexpr double kOtherNoteS = 0.250;                                // OTHER_NOTE_S
}

// mirrors plan.octave_offset
double octaveOffset (double intervalC, double borderC) noexcept
{
    const double n = std::floor ((std::fabs (intervalC) + 1200.0 - borderC) / 1200.0);
    return intervalC >= 0.0 ? 1200.0 * n : 0.0 - 1200.0 * n;
}

std::vector<OctaveStretch> octaveStretches (const std::vector<double>& c, const std::vector<double>& r0, double Km,
                                            const std::vector<double>& foldT, const std::vector<double>& foldR,
                                            const Mask& both, double stepS)
{
    constexpr int kStates = 5, kHome = 2;                                // -2400, -1200, 0, 1200, 2400
    constexpr double kAwayC = 600.0, kChangeC = 600.0, kChangeS = 0.150, kPauseS = 0.100, kPauseShare = 1.0 / 3.0;
    constexpr double kLeastS = 0.200;                                    // compared sound a stretch needs, per octave away
    std::vector<OctaveStretch> out;
    const int64_t n = (int64_t) both.size(), dec = std::max<int64_t> (1, iround (0.010 / stepS));
    const bool folds = ! foldT.empty() || ! foldR.empty();
    // most takes sing in one octave: nothing to do where no point is nearer to another one
    bool any = false;
    std::vector<int64_t> at;
    for (int64_t k = 0; k < n; k += dec)
        if (both[(size_t) k])
        {
            at.push_back (k);
            any = any || std::fabs (r0[(size_t) k] + Km - c[(size_t) k]) > kAwayC;
        }
    if (! any)
        return out;
    const size_t m = at.size();
    const double change = kChangeC * kChangeS / ((double) dec * stepS);  // in points of 10 ms
    std::vector<int8_t> from (m * (size_t) kStates);
    double cost[kStates], next[kStates];
    for (size_t i = 0; i < m; ++i)
    {
        const auto k = (size_t) at[i];
        const double e0 = r0[k] + Km - c[k];
        const double ft = foldT.empty() ? 0.0 : foldT[k], fr = foldR.empty() ? 0.0 : foldR[k];
        double price = change;
        if (i > 0)
        {
            const double gap = (double) (at[i] - at[i - 1] - dec) * stepS;
            price *= 1.0 - (1.0 - kPauseShare) * pyMin (pyMax (gap / kPauseS, 0.0), 1.0);
        }
        int best = 0;
        for (int s = 1; s < kStates; ++s)
            if (i > 0 && cost[s] < cost[best])
                best = s;
        for (int s = 0; s < kStates; ++s)
        {
            const double add = 1200.0 * (double) (s - kHome);
            double off = std::fabs (e0 + add);
            if (folds)
                for (const double f : { -ft, fr, fr - ft })
                    off = pyMin (off, std::fabs (e0 + add + f));
            const double here = off + kAwayC * (double) std::abs (s - kHome);
            if (i == 0)
            {
                next[s] = here;
                from[(size_t) s] = (int8_t) s;
                continue;
            }
            const bool stay = cost[s] <= cost[best] + price;
            next[s] = here + (stay ? cost[s] : cost[best] + price);
            from[i * (size_t) kStates + (size_t) s] = (int8_t) (stay ? s : best);
        }
        std::copy (next, next + kStates, cost);
    }
    int s = kHome;
    for (int q = 0; q < kStates; ++q)
        if (cost[q] < cost[s])
            s = q;
    std::vector<int8_t> path (m);
    for (size_t i = m; i-- > 0;)
    {
        path[i] = (int8_t) s;
        s = from[i * (size_t) kStates + (size_t) s];
    }
    for (size_t i = 0; i < m;)                                           // the borders halfway between two points
    {
        size_t j = i;
        while (j < m && path[j] == path[i])
            ++j;
        if (path[i] != kHome && (double) (j - i) * (double) dec * stepS >= kLeastS * (double) std::abs (path[i] - kHome))
        {
            OctaveStretch o;
            o.g0 = i == 0 ? 0 : (at[i - 1] + at[i]) / 2 + 1;
            o.g1 = j == m ? n : (at[j - 1] + at[j]) / 2 + 1;
            o.cents = 1200.0 * (double) (path[i] - kHome);
            out.push_back (o);
        }
        i = j;
    }
    return out;
}

// mirrors plan.drop_isolated (lengths in frames, as doubles: the Python's integers have no limit)
bool dropIsolated (const F0Input& f0, std::vector<double>& out)
{
    const double nMax = std::floor (kIsolatedMaxS / f0.hopS + 0.5), nNear = std::floor (kIsolatedNearS / f0.hopS + 0.5);
    const double nLong = std::floor (kIsolatedNearMinS / f0.hopS + 0.5);
    Mask voiced (f0.size);
    for (size_t k = 0; k < f0.size; ++k)
        voiced[k] = std::isfinite (f0.f0Cents[k]) ? 1 : 0;
    const Runs runs = trueRuns (voiced.data(), voiced.size());
    std::vector<double> after (runs.size());                             // start of the next long run
    double nxt = kInf;
    for (size_t i = runs.size(); i-- > 0;)
    {
        after[i] = nxt;
        if ((double) (runs[i].second - runs[i].first) >= nLong)
            nxt = (double) runs[i].first;
    }
    bool any = false;
    double before = -kInf;                                               // end of the last long run
    for (size_t i = 0; i < runs.size(); ++i)
    {
        const auto [a, b] = runs[i];
        const double len = (double) (b - a);
        if (len >= nLong)
        {
            before = (double) b;
        }
        else if (len < nMax && after[i] - (double) b >= nNear && (double) a - before >= nNear)
        {
            if (! any)
                out.assign (f0.f0Cents, f0.f0Cents + f0.size);
            any = true;
            std::fill (out.begin() + a, out.begin() + b, kNaN);
        }
    }
    return any;
}

// mirrors plan.drop_rejected_rests
Mask dropRejectedRests (const Mask& valid, const Mask& rejected, const Mask& voiced, int64_t nMin)
{
    Mask out = valid;
    for (const auto& [a, b] : trueRuns (voiced.data(), voiced.size()))
    {
        int64_t n = 0, nRej = 0;
        for (int64_t k = a; k < b; ++k)
        {
            n += out[(size_t) k] ? 1 : 0;
            nRej += rejected[(size_t) k] ? 1 : 0;
        }
        if (0 < n && n < nMin && n < nRej)
            std::fill (out.begin() + a, out.begin() + b, (uint8_t) 0);
    }
    return out;
}

//==============================================================================
// run rules

// mirrors plan.drop_short_runs
Mask dropShortRuns (const Mask& mask, int64_t nMin, const Mask* container)
{
    Mask out (mask.size());
    for (size_t i = 0; i < mask.size(); ++i)
        out[i] = mask[i] ? 1 : 0;
    if (nMin <= 1)
        return out;
    if (container == nullptr)
    {
        for (const auto& [a, b] : trueRuns (out.data(), out.size()))
            if (b - a < nMin)
                std::fill (out.begin() + a, out.begin() + b, (uint8_t) 0);
        return out;
    }
    for (const auto& [ca, cb] : trueRuns (container->data(), container->size()))
    {
        Runs sub = trueRuns (out.data() + ca, (size_t) (cb - ca));
        bool anyLong = false;
        for (const auto& r : sub)
            anyLong = anyLong || (r.second - r.first >= nMin);
        if (! anyLong)
            continue;
        for (const auto& [a, b] : sub)
            if (b - a < nMin)
                std::fill (out.begin() + ca + a, out.begin() + ca + b, (uint8_t) 0);
    }
    return out;
}

// mirrors plan.drop_inconsistent_fragments
Mask dropInconsistentFragments (const Mask& valid, const Mask& container, const std::vector<double>& ds,
                                const std::vector<double>& c, double marginC, int64_t& nDropped)
{
    Mask out (valid.size());
    for (size_t i = 0; i < valid.size(); ++i)
        out[i] = valid[i] ? 1 : 0;
    nDropped = 0;
    if (! (marginC >= 0.0))
        return out;
    for (const auto& [ca, cb] : trueRuns (container.data(), container.size()))
    {
        Runs sub = trueRuns (out.data() + ca, (size_t) (cb - ca));
        if (sub.size() < 2)
            continue;
        for (auto& r : sub)
        {
            r.first += ca;
            r.second += ca;
        }
        const size_t m = sub.size();
        // sorted (range (len (sub)), key=lambda i: (-(length), start)): longest first, ties by start
        std::vector<size_t> order (m);
        for (size_t i = 0; i < m; ++i)
            order[i] = i;
        std::stable_sort (order.begin(), order.end(), [&] (size_t p, size_t q)
        {
            const int64_t lp = sub[p].second - sub[p].first, lq = sub[q].second - sub[q].first;
            if (lp != lq)
                return lp > lq;
            return sub[p].first < sub[q].first;
        });
        std::vector<double> medD (m), medC (m);
        for (size_t i = 0; i < m; ++i)
        {
            const auto [a, b] = sub[i];
            medD[i] = dsp::npMedian (ds.data() + a, (size_t) (b - a));     // float (np.median (ds[a:b]))
            medC[i] = dsp::npMedian (c.data() + a, (size_t) (b - a));
        }
        std::vector<size_t> kept { order[0] };
        for (size_t oi = 1; oi < m; ++oi)
        {
            const size_t i = order[oi];
            const auto [a, b] = sub[i];
            // k = min (kept, key=lambda j: min (abs (sub[j][0] - b), abs (a - sub[j][1]))): the first minimum
            size_t k = kept[0];
            int64_t best = std::min (std::llabs (sub[k].first - b), std::llabs (a - sub[k].second));
            for (size_t ki = 1; ki < kept.size(); ++ki)
            {
                const size_t j = kept[ki];
                const int64_t dj = std::min (std::llabs (sub[j].first - b), std::llabs (a - sub[j].second));
                if (dj < best)
                {
                    best = dj;
                    k = j;
                }
            }
            if (2 * (b - a) <= sub[k].second - sub[k].first
                && std::fabs (medD[i] - medD[k]) > std::fabs (medC[i] - medC[k]) + marginC)
            {
                std::fill (out.begin() + a, out.begin() + b, (uint8_t) 0);
                nDropped += b - a;
            }
            else
            {
                kept.push_back (i);
            }
        }
    }
    return out;
}

// mirrors plan.fill_gaps
std::vector<double> fillGaps (const std::vector<double>& shift, const Mask& valid, double holdGapS, double rampS,
                              double stepS)
{
    const size_t n = shift.size();
    std::vector<double> out (n);
    for (size_t i = 0; i < n; ++i)
        out[i] = valid[i] ? shift[i] : 0.0;
    Mask inv (n);
    for (size_t i = 0; i < n; ++i)
        inv[i] = valid[i] ? 0 : 1;
    for (const auto& [a, b] : trueRuns (inv.data(), n))
    {
        const bool hasL = a > 0, hasR = b < (int64_t) n;
        if (! (hasL || hasR))
            break;
        const double L = (double) (b - a) * stepS;
        const double left = hasL ? out[(size_t) a - 1] : 0.0;
        const double right = hasR ? out[(size_t) b] : 0.0;
        if (L < holdGapS)
        {
            if (hasL && hasR)
            {
                // left + (right - left) * (np.arange (1, b - a + 1) / (b - a + 1))
                const double den = (double) (b - a + 1);
                for (int64_t k = 1; k <= b - a; ++k)
                    out[(size_t) (a + k - 1)] = left + (right - left) * ((double) k / den);
            }
            else
            {
                std::fill (out.begin() + a, out.begin() + b, hasL ? left : right);
            }
            continue;
        }
        const double ramp = (hasL && hasR) ? pyMin (rampS, 0.5 * L) : pyMin (rampS, L);
        const double spanEnd = (double) (b - a + 1) * stepS;
        for (int64_t k = 1; k <= b - a; ++k)
        {
            const double tt = (double) k * stepS;           // np.arange (1, b - a + 1) * step_s
            double seg = 0.0;
            if (hasL && tt < ramp)
                seg = seg + left * 0.5 * (1.0 + std::cos (kPi * tt / ramp));
            if (hasR)
            {
                const double tr = spanEnd - tt;              // (b - a + 1) * step_s - tt
                if (tr < ramp)
                    seg = seg + right * 0.5 * (1.0 + std::cos (kPi * tr / ramp));
            }
            out[(size_t) (a + k - 1)] = seg;
        }
    }
    return out;
}

// mirrors plan.other_notes
Mask otherNotes (const Mask& ok, const Mask& far, const Mask& voiced, double stepS)
{
    const size_t n = ok.size();
    Mask out (n, 0), noOk (n);
    for (size_t k = 0; k < n; ++k)
        noOk[k] = (voiced[k] && ! ok[k]) ? 1 : 0;
    for (const auto& [a, b] : trueRuns (noOk.data(), n))
    {
        int64_t count = 0, first = -1, last = -1;
        for (int64_t k = a; k < b; ++k)
        {
            if (! far[(size_t) k])
                continue;
            if (first < 0)
                first = k;
            last = k;
            ++count;
        }
        if (first >= 0 && (double) count * stepS >= kOtherNoteS)
            std::fill (out.begin() + first, out.begin() + last + 1, (uint8_t) 1);
    }
    return out;
}

// mirrors plan.hold_voiced
std::vector<double> holdVoiced (const std::vector<double>& y, const Mask& ok, const Mask& voiced, double holdGapS,
                                double stepS, Mask& on)
{
    const int64_t N = (int64_t) y.size();
    std::vector<double> out ((size_t) N);
    on.resize ((size_t) N);
    for (size_t k = 0; k < (size_t) N; ++k)
    {
        on[k] = ok[k] ? 1 : 0;
        out[k] = ok[k] ? y[k] : 0.0;
    }
    const int64_t nMin = iround (kHoldMinS / stepS);
    // held (x0, n, run): put (j, value) for the points j = 0 .. n - 1 counted from the ok run outwards
    auto held = [&] (double x0, int64_t n, int64_t run, auto&& put)
    {
        const int64_t h = std::max (run, nMin);
        const int64_t flat = std::min (n, h);
        for (int64_t j = 0; j < flat; ++j)
            put (j, x0);
        if (n <= h)
            return;
        const double length = pyMax (1.0, std::fabs (x0) / (kHoldReleaseCPerMs * stepS * 1e3));
        for (int64_t j = h; j < n; ++j)
        {
            const double x = (double) (j - h + 1) / length;
            // from x = 1 on: cos (pi) = -1, a zero with x0's sign
            put (j, x < 1.0 ? x0 * 0.5 * (1.0 + std::cos (kPi * x)) : x0 * 0.5 * 0.0);
        }
    };
    for (const auto& [a, b] : trueRuns (voiced.data(), (size_t) N))
    {
        int64_t p = -1, p1 = -1, q0 = -1, q = -1;                        // the first ok run [p, p1), the last [q0, q)
        for (int64_t i = a; i < b;)
        {
            if (! ok[(size_t) i])
            {
                ++i;
                continue;
            }
            const int64_t v = i;
            while (i < b && ok[(size_t) i])
                ++i;
            if (q < 0)
            {
                p = v;
                p1 = i;
            }
            else
            {
                // one movement over the gap [q, v)
                const double left = out[(size_t) q - 1], right = out[(size_t) v], den = (double) (v - q + 1);
                const bool cosine = (double) (v - q) * stepS >= holdGapS;
                for (int64_t j = 1; j <= v - q; ++j)
                {
                    double x = (double) j / den;
                    if (cosine)
                        x = 0.5 * (1.0 - std::cos (kPi * x));
                    out[(size_t) (q + j - 1)] = left + (right - left) * x;
                }
            }
            q0 = v;
            q = i;
        }
        if (p < 0)
            continue;
        double* o = out.data();
        held (out[(size_t) p], p - a, p1 - p, [o, p = p] (int64_t j, double v) { o[p - 1 - j] = v; });
        held (out[(size_t) q - 1], b - q, q - q0, [o, q = q] (int64_t j, double v) { o[q + j] = v; });
        std::fill (on.begin() + a, on.begin() + b, (uint8_t) 1);
    }
    Mask off ((size_t) N);
    for (size_t k = 0; k < (size_t) N; ++k)
        off[k] = on[k] ? 0 : 1;
    for (const auto& [a, b] : trueRuns (off.data(), (size_t) N))
        if (a == 0 || b == N || (double) (b - a) * stepS >= holdGapS)
            for (int64_t k = a; k < b; ++k)
                on[(size_t) k] = voiced[(size_t) k] ? 1 : 0;
    return out;
}

// mirrors plan.onset_hold
int64_t onsetHold (std::vector<double>& out, const Mask& voiced, int64_t nHold)
{
    if (nHold <= 0)
        return 0;
    int64_t n = 0;
    for (const auto& [a, b] : trueRuns (voiced.data(), voiced.size()))
    {
        const int64_t h = std::min (a + nHold, b - 1);
        if (h > a)
        {
            const double v = out[(size_t) h];
            std::fill (out.begin() + a, out.begin() + h, v);
            ++n;
        }
    }
    return n;
}

// mirrors plan._octave_err_flags (numba): the window of point i holds the ok points i + p * stride, p = -Q .. Q
// (Q = half // stride; numba walks j = i - Q stride .. i + half in steps of stride, whose last value is i + Q stride)
Mask octaveErrFlags (const std::vector<double>& e, const Mask& ok, int64_t half, int64_t stride, double thr)
{
    const int64_t n = (int64_t) e.size();
    Mask out ((size_t) n, 0);
    if (n == 0 || stride <= 0)
        return out;
    const int64_t Q = dsp::floorDiv (half, stride);
    SortedWindow win;
    win.reserve ((size_t) std::min<int64_t> (2 * std::max<int64_t> (Q, 0) + 3, n + 3));
    auto inWin = [&] (int64_t j) { return j >= 0 && j < n && ok[(size_t) j]; };
    for (int64_t r = 0; r < stride && r < n; ++r)
    {
        win.clear();
        // window of i = r (0 <= r < stride: the positions r + p stride with p < 0 lie before the array)
        const int64_t pHi = std::min (Q, (n - 1 - r) / stride);
        for (int64_t p = 0; p <= pHi; ++p)
        {
            const int64_t j = r + p * stride;
            if (inWin (j))
                win.insert (e[(size_t) j]);
        }
        for (int64_t i = r; i < n; i += stride)
        {
            if (i > r)
            {
                // shift the window from i - stride to i: drop i - stride - Q stride, add i + Q stride
                const int64_t jOut = i - stride - Q * stride;
                const int64_t jIn = i + Q * stride;
                if (inWin (jOut))
                    win.erase (e[(size_t) jOut]);
                if (inWin (jIn))
                    win.insert (e[(size_t) jIn]);
            }
            if (! ok[(size_t) i])
                continue;
            if (win.size() < 3)
                continue;
            const double med = win.median();
            if (std::fabs (e[(size_t) i] - med) > thr)
                out[(size_t) i] = 1;
        }
    }
    return out;
}

// build_plan's grow: grown = zeros (N + 1); add.at (grown, clip (k - gw, 0, N), 1);
// add.at (grown, clip (k + gw + 1, 0, N), -1); (cumsum (grown)[:N] > 0) & within
Mask growMask (const Mask& flags, int64_t gw, const Mask& within)
{
    const int64_t N = (int64_t) flags.size();
    std::vector<int64_t> grown ((size_t) N + 1, 0);
    for (int64_t k = 0; k < N; ++k)
    {
        if (! flags[(size_t) k])
            continue;
        // k + gw + 1 in int64 as numpy adds it (two's complement wrap for a growth near 2^63: the index then clips to 0)
        const int64_t up = (int64_t) ((uint64_t) k + (uint64_t) gw + (uint64_t) 1);
        grown[(size_t) std::min (std::max<int64_t> (k - gw, 0), N)] += 1;
        grown[(size_t) std::min (std::max<int64_t> (up, 0), N)] -= 1;
    }
    Mask out ((size_t) N, 0);
    int64_t run = 0;
    for (int64_t k = 0; k < N; ++k)
    {
        run += grown[(size_t) k];
        out[(size_t) k] = (run > 0 && within[(size_t) k]) ? 1 : 0;
    }
    return out;
}

//==============================================================================
// timing

// mirrors plan.phrases_from_classes (= align._phrases)
Runs phrasesFromClasses (const int8_t* classes, size_t n, double hopS, double mergeGapS, double minS)
{
    Mask snd (n);
    for (size_t i = 0; i < n; ++i)
        snd[i] = classes[i] != dsp::kClsSilence ? 1 : 0;
    Runs out;
    const int64_t gap = iround (mergeGapS / hopS);
    for (const auto& [a, b] : trueRuns (snd.data(), n))
    {
        if (! out.empty() && a - out.back().second < gap)
            out.back().second = b;
        else
            out.emplace_back (a, b);
    }
    const int64_t mn = iround (minS / hopS);
    Runs kept;
    for (const auto& r : out)
        if (r.second - r.first >= mn)
            kept.push_back (r);
    return kept;
}

// plan.timing_weights' ref_events, sorted and merged
ExtentUnion ExtentUnion::make (const std::vector<ExtentSpan>& spans)
{
    std::vector<std::pair<double, double>> v;
    v.reserve (spans.size());
    for (const ExtentSpan& s : spans)
        if (s.t0 <= s.t1)                                 // false for a NaN bound: such a span holds no time
            v.emplace_back (s.t0, s.t1);
    std::sort (v.begin(), v.end());
    ExtentUnion u;
    for (const auto& [a, b] : v)
    {
        if (! u.lo.empty() && a <= u.hi.back())           // overlapping or touching (closed spans): one span
            u.hi.back() = std::max (u.hi.back(), b);
        else
        {
            u.lo.push_back (a);
            u.hi.push_back (b);
        }
    }
    return u;
}

bool ExtentUnion::contains (double t) const noexcept
{
    // the last span that starts at or before t (the spans are disjoint and increasing)
    const size_t i = (size_t) (std::upper_bound (lo.begin(), lo.end(), t) - lo.begin());
    return i > 0 && t <= hi[i - 1];
}

// mirrors plan.timing_weights
void timingWeights (const std::vector<double>& conf, const int8_t* classes, size_t numFrames, double featHopS,
                    const PlanConfig& cfg, bool hasExtent, double extentLo, double extentHi, double stepS,
                    std::vector<double>& W, std::vector<PlanPhrase>& phrases, double& share, int64_t& nSound,
                    int64_t& nCovered, const ExtentUnion* spans)
{
    const int64_t N = (int64_t) conf.size();
    const int64_t R = iround (featHopS / dsp::kMapStepS);
    const Runs ph = phrasesFromClasses (classes, numFrames, featHopS, cfg.phraseMergeGapS, cfg.phraseMinS);
    phrases.clear();
    for (const auto& [a, b] : ph)
    {
        const int64_t g0 = std::max<int64_t> (0, a * R - dsp::floorDiv (R, 2));
        const int64_t g1 = std::min<int64_t> (N, (b - 1) * R + dsp::floorDiv (R, 2) + 1);
        if (g1 <= g0)
            continue;
        PlanPhrase p;
        p.g0 = g0;
        p.g1 = g1;
        p.conf = dsp::npMax (conf.data() + g0, (size_t) (g1 - g0));
        int64_t snd = 0, cov = 0;
        for (int64_t k = a; k < b; ++k)
        {
            if (classes[k] == dsp::kClsSilence)
                continue;
            ++snd;
            if (spans != nullptr)
            {
                if (spans->contains ((double) k * featHopS))
                    ++cov;
            }
            else if (hasExtent)
            {
                const double tk = (double) k * featHopS;  // sk * feat_hop_s
                if (tk >= extentLo && tk <= extentHi)
                    ++cov;
            }
        }
        p.soundFrames = snd;
        p.coveredFrames = (hasExtent || spans != nullptr) ? cov : snd;
        p.weight = confWeight (p.conf, cfg.confLo, cfg.confHi);
        p.t0 = (double) g0 * stepS;
        p.t1 = (double) (g1 - 1) * stepS;
        p.soundS = (double) snd * featHopS;
        p.coveredS = (double) p.coveredFrames * featHopS;
        phrases.push_back (p);
    }
    W.assign ((size_t) N, 0.0);
    share = 0.0;
    nSound = nCovered = 0;
    if (phrases.empty())
        return;
    std::vector<double> xs, ys;
    Mask gaps ((size_t) N, 1);
    for (const auto& p : phrases)
    {
        std::fill (W.begin() + p.g0, W.begin() + p.g1, p.weight);
        xs.push_back ((double) p.g0);
        xs.push_back ((double) (p.g1 - 1));
        ys.push_back (p.weight);
        ys.push_back (p.weight);
        std::fill (gaps.begin() + p.g0, gaps.begin() + p.g1, (uint8_t) 0);
    }
    for (int64_t k = 0; k < N; ++k)
        if (gaps[(size_t) k])
            W[(size_t) k] = dsp::npInterp ((double) k, xs.data(), ys.data(), xs.size());
    double num = 0.0;                                     // Python's sum (): sequential (CPython 3.11)
    for (const auto& p : phrases)
    {
        nSound += p.soundFrames;
        nCovered += p.coveredFrames;
        num = num + p.weight * (double) p.coveredFrames;
    }
    share = nCovered > 0 ? num / (double) nCovered : 0.0;
}

// mirrors plan.weighted_displacement
void weightedDisplacement (const std::vector<double>& d, const std::vector<double>& W, double stepS, double minSlope,
                           const std::vector<PlanPhrase>& phrases, double fadeS, std::vector<double>& out,
                           std::vector<double>& dRig, int64_t& nFlat)
{
    const int64_t N = (int64_t) d.size();
    Mask untrusted ((size_t) N);
    for (int64_t k = 0; k < N; ++k)
        untrusted[(size_t) k] = W[(size_t) k] >= 1.0 - 1e-12 ? 0 : 1;
    dRig = d;
    out = d;
    nFlat = 0;
    std::vector<double> xs, ys, tmp;
    for (const auto& [a, b] : trueRuns (untrusted.data(), (size_t) N))
    {
        const bool hasL = a > 0, hasR = b < N;
        const double am1 = (double) (a - 1);
        xs.clear();                                       // d_rig is linear between these points, held beyond them
        ys.clear();
        if (hasL)
        {
            xs.push_back (am1);
            ys.push_back (d[(size_t) a - 1]);
        }
        for (const auto& p : phrases)
        {
            const int64_t p0 = std::max (p.g0, a), p1 = std::min (p.g1, b);
            if (p1 - p0 < 2)
                continue;
            const double mid = 0.5 * (double) (p0 + p1 - 1);
            const double rl = hasL ? pyMax (0.0, 1.0 - (mid - am1) * stepS / fadeS) : 0.0;
            const double rr = hasR ? pyMax (0.0, 1.0 - ((double) b - mid) * stepS / fadeS) : 0.0;
            const double v = ((hasL ? rl * d[(size_t) a - 1] : 0.0) + (hasR ? rr * d[(size_t) b] : 0.0))
                           / pyMax (1.0, rl + rr);
            xs.push_back ((double) p0);
            xs.push_back ((double) (p1 - 1));
            ys.push_back (v);
            ys.push_back (v);
        }
        if (hasR)
        {
            xs.push_back ((double) b);
            ys.push_back (d[(size_t) b]);
        }
        for (int64_t k = a; k < b; ++k)
            dRig[(size_t) k] = xs.empty() ? 0.0 : dsp::npInterp ((double) k, xs.data(), ys.data(), xs.size());
        // seg = w * d[a:b] + (1.0 - w) * d_rig[a:b]
        const int64_t L = b - a;
        std::vector<double> seg ((size_t) L);
        for (int64_t k = 0; k < L; ++k)
        {
            const double w = W[(size_t) (a + k)];
            seg[(size_t) k] = w * d[(size_t) (a + k)] + (1.0 - w) * dRig[(size_t) (a + k)];
        }
        // w.min () / w.max () (np.min / np.max: NaN wins; W has no NaN)
        const double wmin = dsp::npMin (W.data() + a, (size_t) L);
        const double wmax = dsp::npMax (W.data() + a, (size_t) L);
        // tmp = out[lo:hi] with seg in place; flatten if min (diff (tmp) / step) < -(1 - min_slope) and w varies
        const int64_t lo = a > 0 ? a - 1 : a;
        const int64_t hi = b < N ? b + 1 : b;
        tmp.assign (out.begin() + lo, out.begin() + hi);
        std::copy (seg.begin(), seg.end(), tmp.begin() + (a - lo));
        if (tmp.size() > 1)
        {
            std::vector<double> dq (tmp.size() - 1);
            for (size_t i = 0; i + 1 < tmp.size(); ++i)
                dq[i] = (tmp[i + 1] - tmp[i]) / stepS;   // np.diff (tmp) / step
            const double mn = dsp::npMin (dq.data(), dq.size());
            if (mn < -(1.0 - minSlope) && wmax > wmin)
            {
                const double wm = wmin;
                for (int64_t k = 0; k < L; ++k)
                    seg[(size_t) k] = wm * d[(size_t) (a + k)] + (1.0 - wm) * dRig[(size_t) (a + k)];
                ++nFlat;
            }
        }
        std::copy (seg.begin(), seg.end(), out.begin() + a);
    }
}

namespace
{
    // mirrors plan._edge_kappa (called as _edge_kappa (None, d0, rho_slope, max_dec, max_inc))
    double edgeKappa (double d0, const std::vector<double>& rhoSlope, const std::vector<double>& maxDec,
                      const std::vector<double>& maxInc)
    {
        if (d0 == 0.0)
            return 1.0;
        double kap = 1.0;
        bool anyNeg = false, anyPos = false;
        double minNeg = 0.0, minPos = 0.0;       // np.min over the selected quotients (NaN wins)
        for (size_t j = 0; j < rhoSlope.size(); ++j)
        {
            const double ch = rhoSlope[j] * d0;
            if (ch < 0.0)
            {
                const double v = maxDec[j] / -ch;
                if (! anyNeg)
                    minNeg = v;
                else if (! std::isnan (minNeg) && (std::isnan (v) || v < minNeg))
                    minNeg = v;
                anyNeg = true;
            }
            else if (ch > 0.0)
            {
                const double v = maxInc[j] / ch;
                if (! anyPos)
                    minPos = v;
                else if (! std::isnan (minPos) && (std::isnan (v) || v < minPos))
                    minPos = v;
                anyPos = true;
            }
        }
        if (anyNeg)
            kap = pyMin (kap, minNeg);
        if (anyPos)
            kap = pyMin (kap, minPos);
        return pyMin (pyMax (kap, 0.0), 1.0);
    }
}

// mirrors plan.pin_edges
bool pinEdges (std::vector<double>& out, const int8_t* classes, size_t numFrames, double featHopS, double stepS,
               const PlanConfig& cfg, EdgeReport& head, EdgeReport& tail)
{
    const int64_t N = (int64_t) out.size();
    const int64_t R = iround (featHopS / dsp::kMapStepS);
    int64_t firstSnd = -1, lastSnd = -1;
    for (size_t i = 0; i < numFrames; ++i)
    {
        if (classes[i] != dsp::kClsSilence)
        {
            if (firstSnd < 0)
                firstSnd = (int64_t) i;
            lastSnd = (int64_t) i;
        }
    }
    const bool anySound = firstSnd >= 0;
    const double T = (double) (N - 1) * stepS;
    for (int side = 0; side < 2; ++side)
    {
        const bool isHead = side == 0;
        EdgeReport e;
        e.dispBeforeMs = (isHead ? out[0] : out[(size_t) N - 1]) * 1e3;
        if (! anySound)
        {
            e.silenceS = T;
            e.kappa = 1.0;
            e.inSound = false;
        }
        else
        {
            double L;
            if (isHead)
            {
                const int64_t first = firstSnd * R - dsp::floorDiv (R, 2);
                L = (double) first * stepS - cfg.edgeGuardS;
            }
            else
            {
                const int64_t last = lastSnd * R + dsp::floorDiv (R, 2);
                L = (double) (N - 1 - last) * stepS - cfg.edgeGuardS;
            }
            e.silenceS = pyMax (0.0, L + cfg.edgeGuardS);
            e.inSound = L < cfg.edgeMinRampS;
        }
        const double dEdge = isHead ? out[0] : out[(size_t) N - 1];
        if (dEdge == 0.0 || e.inSound || ! cfg.edgePin)
        {
            e.kappa = (dEdge == 0.0) ? 1.0 : 0.0;
        }
        else
        {
            const double L = anySound ? e.silenceS - cfg.edgeGuardS : T;
            const int64_t nL = std::max<int64_t> (1, std::min<int64_t> (N - 1, iround (L / stepS)));
            if (nL > N - 1)
                return false;                             // the Python raises IndexError (np.diff (seg)[-1] of 1 point)
            std::vector<double> rho ((size_t) nL + 1), drho ((size_t) nL + 1);
            const double denom = (double) nL * stepS;     // nL * step
            for (int64_t j = 0; j <= nL; ++j)
            {
                const double x = (double) j / (double) nL;
                rho[(size_t) j] = 0.5 - 0.5 * std::cos (kPi * x);
                drho[(size_t) j] = 0.5 * kPi * std::sin (kPi * x) / denom;
            }
            std::vector<double> slope ((size_t) nL + 1), maxDec ((size_t) nL + 1), maxInc ((size_t) nL + 1);
            double kap;
            if (isHead)
            {
                const double* seg = out.data();
                for (int64_t j = 0; j < nL; ++j)
                    slope[(size_t) j] = (seg[j + 1] - seg[j]) / stepS + 1.0;
                slope[(size_t) nL] = (seg[nL] - seg[nL - 1]) / stepS + 1.0;
                for (int64_t j = 0; j <= nL; ++j)
                {
                    maxDec[(size_t) j] = npMaximum (slope[(size_t) j] - cfg.edgeMinSlope, 0.0);
                    maxInc[(size_t) j] = npMaximum (cfg.edgeMaxSlope - slope[(size_t) j], 0.0);
                }
                kap = edgeKappa (dEdge, drho, maxDec, maxInc);
                for (int64_t j = 0; j <= nL; ++j)
                    out[(size_t) j] = out[(size_t) j] - (1.0 - rho[(size_t) j]) * kap * dEdge;
            }
            else
            {
                // seg[j] = out[N - 1 - j] (from the end inwards); fwd = out[N - 1 - nL :]
                const double* fwd = out.data() + (N - 1 - nL);
                // slope (distance j from the end) = diff (fwd)[nL - j] / step + 1 (j >= 1), slope[0] = slope[1]
                slope[0] = 0.0 + 1.0;
                for (int64_t j = 1; j <= nL; ++j)
                    slope[(size_t) j] = (fwd[nL - j + 1] - fwd[nL - j]) / stepS + 1.0;
                slope[0] = nL > 0 ? slope[1] : slope[0];
                for (int64_t j = 0; j <= nL; ++j)
                {
                    maxDec[(size_t) j] = npMaximum (slope[(size_t) j] - cfg.edgeMinSlope, 0.0);
                    maxInc[(size_t) j] = npMaximum (cfg.edgeMaxSlope - slope[(size_t) j], 0.0);
                }
                kap = edgeKappa (-dEdge, drho, maxDec, maxInc);
                for (int64_t j = 0; j <= nL; ++j)
                {
                    const size_t idx = (size_t) (N - 1 - j);
                    out[idx] = out[idx] - (1.0 - rho[(size_t) j]) * kap * dEdge;
                }
            }
            e.kappa = kap;
        }
        const double dAfter = isHead ? out[0] : out[(size_t) N - 1];
        e.dispAfterMs = dAfter * 1e3;
        if (isHead)
        {
            e.gapS = pyMax (0.0, dAfter);
            e.lostS = pyMax (0.0, -dAfter);
            head = e;
        }
        else
        {
            e.gapS = pyMax (0.0, -dAfter);
            e.lostS = pyMax (0.0, dAfter);
            tail = e;
        }
    }
    return true;
}

// mirrors plan.silent_steps
Mask silentSteps (const int8_t* classes, size_t numFrames, double featHopS, size_t n)
{
    Mask silent (n > 0 ? n - 1 : 0, 1);
    if (numFrames == 0)
        return silent;
    NearestFrame frame (featHopS, numFrames);
    for (size_t g = 0; g < silent.size(); ++g)
        silent[g] = classes[frame.at ((int64_t) g)] == dsp::kClsSilence ? 1 : 0;
    return silent;
}

// mirrors plan.slope_bounds
void slopeBounds (const double* tau, size_t n, const Mask& rigid, const int8_t* classes, size_t numFrames,
                  double featHopS, double stepS, double voicedLo, double voicedHi, double silenceLo, double silenceHi,
                  std::vector<double>& lo, std::vector<double>& hi)
{
    const Mask silent = silentSteps (classes, numFrames, featHopS, n);
    const size_t m = silent.size();
    lo.assign (m, 0.0);
    hi.assign (m, 0.0);
    for (size_t g = 0; g < m; ++g)
    {
        const double sTau = (tau[g + 1] - tau[g]) / stepS;
        double l = silent[g] ? silenceLo : voicedLo;
        double h = silent[g] ? silenceHi : voicedHi;
        if (rigid[g] && std::fabs (sTau - 1.0) <= 1e-9)
        {
            l = 1.0;
            h = 1.0;
        }
        lo[g] = npMinimum (l, sTau);
        hi[g] = npMaximum (h, sTau);
    }
}

// mirrors plan.slope_clamp and plan._slope_clamp_fb (numba)
int64_t slopeClamp (std::vector<double>& u, const std::vector<double>& loIn, const std::vector<double>& hiIn,
                    double stepS)
{
    const size_t n = u.size();
    if (n < 2)
        return 0;
    std::vector<double> lo (n - 1), hi (n - 1);
    for (size_t k = 0; k + 1 < n; ++k)
    {
        lo[k] = loIn[k] - 1e-9;
        hi[k] = hiIn[k] + 1e-9;
    }
    bool inside = true;
    for (size_t k = 0; k + 1 < n && inside; ++k)
    {
        const double du = u[k + 1] - u[k];
        inside = (du >= lo[k] * stepS) && (du <= hi[k] * stepS);
    }
    if (inside)
        return 0;
    std::vector<double> uf = u, ub = u;
    for (size_t k = 0; k + 1 < n; ++k)
    {
        const double a = uf[k] + lo[k] * stepS;
        const double b = uf[k] + hi[k] * stepS;
        double v = u[k + 1];
        if (v < a)
            v = a;
        else if (v > b)
            v = b;
        uf[k + 1] = v;
    }
    for (int64_t k = (int64_t) n - 2; k >= 0; --k)
    {
        const double a = ub[(size_t) k + 1] - hi[(size_t) k] * stepS;
        const double b = ub[(size_t) k + 1] - lo[(size_t) k] * stepS;
        double v = u[(size_t) k];
        if (v < a)
            v = a;
        else if (v > b)
            v = b;
        ub[(size_t) k] = v;
    }
    int64_t changed = 0;
    for (size_t i = 0; i < n; ++i)
    {
        const double v = 0.5 * (uf[i] + ub[i]);
        if (v != u[i])
            ++changed;
        u[i] = v;
    }
    return changed;
}

// mirrors plan.hold_sound
void holdSound (std::vector<double>& u, const std::vector<double>& lo, const Mask& silent, double stepS, bool atHead,
                bool atTail, double soundSlope, double& head, double& tail)
{
    const size_t n = u.size(), m = n - 1;
    const double T = (double) m * stepS;
    head = atHead ? pyMax (0.0, 0.0 - u[0]) : 0.0;
    tail = atTail ? pyMax (0.0, u[n - 1] - T) : 0.0;
    if (! (head > 0.0 || tail > 0.0))
        return;
    std::vector<double> s (m);                            // the lowest slope each step takes while it catches up, * step
    for (size_t k = 0; k < m; ++k)
        s[k] = npMinimum (u[k + 1] - u[k], (silent[k] ? lo[k] : npMaximum (lo[k], soundSlope)) * stepS);
    if (head > 0.0)                                       // sums run from the edge inwards
    {
        double run = 0.0;
        u[0] = npMaximum (u[0], 0.0);
        for (size_t k = 0; k < m; ++k)
        {
            run = k == 0 ? s[k] : run + s[k];             // np.cumsum: the first element is s[0] itself
            u[k + 1] = npMaximum (u[k + 1], run);
        }
    }
    if (tail > 0.0)
    {
        double run = 0.0;
        u[m] = npMinimum (u[m], T - 0.0);
        for (size_t k = m; k-- > 0;)
        {
            run = k == m - 1 ? s[k] : run + s[k];
            u[k] = npMinimum (u[k], T - run);
        }
    }
}

// mirrors build_plan between g_full's snap and disp, and edit._unit_g_full
bool fullDisplacement (std::vector<double>& g, const std::vector<double>& t, const std::vector<double>& lo,
                       const std::vector<double>& hi, const int8_t* classes, size_t numFrames, double featHopS,
                       double stepS, const PlanConfig& cfg, bool holdHead, bool holdTail, FullDisplacement& info)
{
    info = FullDisplacement();
    if (! pinEdges (g, classes, numFrames, featHopS, stepS, cfg, info.head, info.tail))
        return false;
    const size_t n = g.size();
    for (size_t k = 0; k < n; ++k)
        if (std::fabs (g[k]) < cfg.snapTimeS)
            g[k] = 0.0;
    std::vector<double> u (n);
    auto fromG = [&] { for (size_t k = 0; k < n; ++k) u[k] = t[k] + g[k]; };
    auto toG = [&] { for (size_t k = 0; k < n; ++k) g[k] = u[k] - t[k]; };
    fromG();
    if (cfg.slopeClamp)
    {
        info.nClamp = slopeClamp (u, lo, hi, stepS);
        if (info.nClamp)
        {
            toG();
            fromG();                                      // t + (u - t) again, as the Python adds it
        }
    }
    if (holdHead || holdTail)
    {
        holdSound (u, lo, silentSteps (classes, numFrames, featHopS, n), stepS, holdHead, holdTail, cfg.holdSlope,
                   info.heldHead, info.heldTail);
        if (info.heldHead > 0.0 || info.heldTail > 0.0)
            toG();
    }
    return true;
}

// mirrors plan.monotone_repair
int64_t monotoneRepair (std::vector<double>& u, double stepS, double minSlope)
{
    const int64_t n = (int64_t) u.size();
    if (n < 2)
        return 0;
    const double thr = (minSlope - 1e-8) * stepS;
    bool allOk = true;
    for (int64_t k = 0; k + 1 < n && allOk; ++k)
        allOk = (u[(size_t) k + 1] - u[(size_t) k]) >= thr;
    if (allOk)
        return 0;
    int64_t changed = 0;
    int64_t k = 0;
    while (k < n - 1)
    {
        if (u[(size_t) k + 1] - u[(size_t) k] >= thr)
        {
            ++k;
            continue;
        }
        int64_t a = k, b = k + 1;
        while (true)
        {
            const bool ok = (u[(size_t) b] - u[(size_t) a]) >= thr * (double) (b - a);
            if (ok && (b >= n - 1 || u[(size_t) b + 1] - u[(size_t) b] >= thr))
                break;
            if (b < n - 1)
                ++b;
            else if (a > 0)
                --a;
            else
                break;
        }
        const double ua = u[(size_t) a], ubv = u[(size_t) b];
        if (ubv - ua < thr * (double) (b - a))
        {
            for (int64_t j = 0; j <= b - a; ++j)
                u[(size_t) (a + j)] = ua + thr * (double) j;
        }
        else
        {
            const double den = (double) (b - a);
            for (int64_t j = 0; j <= b - a; ++j)
                u[(size_t) (a + j)] = ua + (ubv - ua) * (double) j / den;
        }
        changed += b - a - 1;
        k = b;
    }
    return changed;
}

//==============================================================================
// pitch

// mirrors plan._cents_at (common.F0Track.cents_at, NaN outside [0, last frame time])
double centsAt (const F0Input& f0, double t) noexcept
{
    const int64_t L = (int64_t) f0.size;
    const double last = (double) (L - 1) * f0.hopS;
    if (L == 0 || ! (t >= 0.0 && t <= last + 1e-12))
        return kNaN;                                     // np.where ((t >= 0) & (t <= last + 1e-12), v, nan)
    const double pos = t / f0.hopS;
    int64_t i0 = (int64_t) std::floor (pos);             // np.floor (pos).astype (np.int64)
    i0 = std::min (std::max<int64_t> (i0, 0), L - 1);
    const int64_t i1 = std::min (std::max<int64_t> (i0 + 1, 0), L - 1);
    const double w = npClip (pos - (double) i0, 0.0, 1.0);
    return (1.0 - w) * f0.f0Cents[i0] + w * f0.f0Cents[i1];
}

std::vector<OctaveStretch> foldStretches (const std::vector<double>& change, const Mask& used, const Mask& compared)
{
    std::vector<OctaveStretch> out;
    const size_t n = change.size();
    auto octaves = [&] (size_t k) { return std::isfinite (change[k]) ? std::floor (change[k] / 1200.0 + 0.5) : 0.0; };
    for (size_t a = 0, b = 0; a < n; a = b)
    {
        const double oct = octaves (a);
        bool on = true, asked = false;
        for (b = a; b < n && octaves (b) == oct; ++b)
            if (compared[b] && ! asked)
            {
                on = used[b] != 0;
                asked = true;
            }
        if (oct == 0.0)
            continue;
        for (size_t k = a; k < b; ++k)
        {
            if (compared[k])
                on = used[k] != 0;
            if (! on)
                continue;
            if (! out.empty() && out.back().g1 == (int64_t) k && out.back().cents == 1200.0 * oct)
                ++out.back().g1;
            else
                out.push_back ({ (int64_t) k, (int64_t) k + 1, 1200.0 * oct });
        }
    }
    return out;
}

// mirrors plan.fold_octave_spans
int64_t foldOctaveSpans (std::vector<double>& out, const std::vector<double>& tt, const std::vector<OctaveSpan>& spans)
{
    int64_t nf = 0;
    for (const auto& s : spans)
    {
        const double P = s.periodS, f = s.foldCents;
        if (! (P > 0.0) || f == 0.0)
            continue;
        const double pt = 6900.0 + 1200.0 * std::log2 (1.0 / (P * 440.0));   // math.log2
        const double lo = s.t0 - P, hi = s.t1 + P;
        for (size_t i = 0; i < out.size(); ++i)
        {
            const double v = out[i];
            if (tt[i] >= lo && tt[i] <= hi && std::isfinite (v))
            {
                if (std::fabs (v + f - pt) < std::fabs (v - pt))
                {
                    out[i] = v + f;
                    ++nf;
                }
            }
        }
    }
    return nf;
}

// mirrors plan._grid_rigid
Mask gridRigid (const AlignmentInput& al, const TakeInput& tgt, size_t n, std::string& source)
{
    Mask r (n, 0);
    const size_t need = n > 0 ? n - 1 : 0;
    if (al.hasRigidCells && al.numRigidCells >= need && (need == 0 || al.rigidCells != nullptr))
    {
        for (size_t k = 0; k < need; ++k)
            r[k] = al.rigidCells[k] ? 1 : 0;
        if (n >= 2)
            r[n - 1] = al.rigidCells[n - 2] ? 1 : 0;
        source = "alignment rigid cells";
        return r;
    }
    if (tgt.numFrames == 0)
    {
        source = "target without frames";
        return r;
    }
    NearestFrame frame (tgt.featureHopS, tgt.numFrames);
    for (size_t g = 0; g < n; ++g)
    {
        const int8_t cls = tgt.classes[frame.at ((int64_t) g)];
        r[g] = (cls == dsp::kClsConsonant || cls == dsp::kClsBreath) ? 1 : 0;
    }
    source = "target frame classes";
    return r;
}

} // namespace nazori::planner::detail
