// F0 / voicing tracker: port of proto/nazori/f0.py (see F0.h). One C++ function per Python function where practical;
// each names its Python twin. Operation order follows the Python expression (MSVC /fp:precise, no FMA), so the
// numba kernels are reproduced bit for bit; numpy vector code uses the dsp:: helpers that mirror numpy's semantics.
//
// Rounding at each call site is the one the Python line uses: int(np.floor(x)) -> ifloor, int(np.ceil(x)) -> iceil,
// int(np.floor(x + 0.5)) -> ifloor (x + 0.5), Python round() -> dsp::iroundHalfEven, int(x) -> truncation.
// Python-level float powers (2.0 ** (25 / 1200) ...) use std::pow; numba's 2.0 ** x is not used in this file.
#include "F0.h"

#include "../dsp/Numeric.h"
#include "../dsp/Resample.h"
#include "../dsp/Simd2.h"    // SSE2 pairs of lags / partials (the intrinsics on x86, a scalar stand-in with the same bits)

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <thread>

namespace nazori::analysis
{

namespace
{
    constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
    constexpr double kInf = std::numeric_limits<double>::infinity();
    constexpr double kPi = 3.141592653589793;         // np.pi
    constexpr double kGolden = 0.6180339887498949;    // the golden-section constant in f0._refine / _chirp_refine
    constexpr double kTinyVar = 1e-14;                // f0._TINY_VAR
    constexpr double kRelVar = 1e-9;                  // f0._REL_VAR
    constexpr int64_t kFirBlock = 256;                // outputs per block in firSame

    inline int64_t ifloor (double x) noexcept { return (int64_t) std::floor (x); }   // int(np.floor(x))
    inline int64_t iceil (double x) noexcept { return (int64_t) std::ceil (x); }     // int(np.ceil(x))
    inline int64_t floorDiv2 (int64_t a) noexcept { return dsp::floorDiv (a, 2); }   // Python a // 2

    /** np.clip (v, 0, 1) for one value (minimum (maximum (v, 0), 1); NaN passes through). */
    inline double clip01 (double v) noexcept
    {
        if (std::isnan (v))
            return v;
        return v < 0.0 ? 0.0 : (v > 1.0 ? 1.0 : v);
    }

    //==============================================================================
    // mirrors f0._pearson: Pearson correlation from raw sums over W samples (0 if a window is silent / constant)
    inline double pearson (double sAB, double sA, double sAA, double sB, double sBB, int64_t W) noexcept
    {
        const double Wd = (double) W;
        const double vA = sAA - sA * sA / Wd;
        const double vB = sBB - sB * sB / Wd;
        if (vA <= kTinyVar * Wd || vB <= kTinyVar * Wd || vA <= kRelVar * sAA || vB <= kRelVar * sBB)
            return 0.0;
        return (sAB - sA * sB / Wd) / std::sqrt (vA * vB);
    }

    // mirrors f0._r_near
    double rNear (const double* r, double jc, int64_t nL) noexcept
    {
        const int64_t j0 = ifloor (jc * 0.97);
        const int64_t j1 = iceil (jc * 1.03);
        if (j1 > nL - 1 || j0 < 0)
            return 1.0;
        double best = -1.0;
        for (int64_t j = j0; j <= j1; ++j)
            if (r[j] > best)
                best = r[j];
        return best;
    }

    // mirrors f0._r_multiples
    double rMultiples (const double* r, double Lc, int64_t base, int64_t nL, double maxLag) noexcept
    {
        const double r2 = rNear (r, 2.0 * Lc - (double) base, nL);
        double acc = 0.0;
        int64_t m = 0;
        int64_t k = 2;
        while ((double) k * Lc <= maxLag + 1e-9)
        {
            acc += rNear (r, (double) k * Lc - (double) base, nL);
            ++m;
            ++k;
        }
        if (m >= 2 && acc / (double) m < r2)
            return acc / (double) m;
        return r2;
    }

    // mirrors f0._subharm (Iteration 2b: resid, rp = the candidate's own peak correlation)
    double subharm (const double* r, double jh, int64_t nL, double rr, double ratio, double cost, int64_t jmin,
                    double resid, double rp) noexcept
    {
        const int64_t j0 = ifloor (jh * 0.97);
        const int64_t j1 = iceil (jh * 1.03);
        if (j0 < jmin || j1 > nL - 1)
            return 0.0;
        double best = -1.0;
        for (int64_t j = j0; j <= j1; ++j)
            if (r[j] > best)
                best = r[j];
        if (! (best >= ratio * rr && best > 0.0))
            return 0.0;
        if (resid > 0.0 && 1.0 - best > resid * (1.0 - rp))
            return 0.0;
        return cost;
    }

    // np.log2 (3.0) as f0._harm uses it: Python's repr 1.584962500721156, the double 0x3FF95C01A39FBD68 (numpy's
    // np.log2 (3.0) and math.log2 (3.0) on this machine; a constant, so no libm can change it)
    constexpr double kLog2Of3 = 1.584962500721156;

    // mirrors f0._harm (Iteration 2b): candidate lag Lc (samples; base = the lag of index 0) with peak correlation rp
    // loses cost x log2 (m) when a multiple m Lc (m = 2, then 3; the largest r within +-3 %, only where that range lies
    // inside the computed lags) is a clean, clearly better period
    double harm (const double* r, double Lc, int64_t base, int64_t nL, double rp, double resid, double gain, double cost,
                 double rmin) noexcept
    {
        if (resid <= 0.0)
            return 0.0;
        for (const double m : { 2.0, 3.0 })
        {
            const double jc = m * Lc - (double) base;
            const int64_t j0 = ifloor (jc * 0.97);
            const int64_t j1 = iceil (jc * 1.03);
            if (j0 < 0 || j1 > nL - 1)
                continue;
            double best = -1.0;
            for (int64_t j = j0; j <= j1; ++j)
                if (r[j] > best)
                    best = r[j];
            if (best >= rp + gain && best >= rmin && 1.0 - best <= resid * (1.0 - rp))
                return cost * (m == 2.0 ? 1.0 : kLog2Of3);      // np.log2 (2.0) = 1 exactly
        }
        return 0.0;
    }

    //==============================================================================
    // Stage 1 (mirrors f0._stage1, one frame per call)
    struct Stage1Params
    {
        int64_t W = 0, tdet = 0, tlo = 0, thi = 0, maxc = 0;
        double sr = 0, octCost = 0, fRef = 0, fLo = 0, fHi = 0, subRatio = 0, subCost = 0, multLag = 0;
        double subResid = 0, harmResid = 0, harmGain = 0, harmCost = 0, harmMin = 0;     // Iteration 2b
        int nPeaks = 0, nParents = 0;
    };

    struct Stage1Scratch
    {
        std::vector<double> P1, P2, r, topF, topR, topD;
    };

    void stage1Frame (const double* y, int64_t c, const Stage1Params& p, Stage1Scratch& s, double* candF,
                      double* candR, int64_t& candN, double& frameRms, double& aboveR, double& inBest)
    {
        const int64_t W = p.W, tdet = p.tdet, thi = p.thi;
        const int64_t nL = thi - tdet + 1;
        const int64_t jmin = p.tlo - tdet;                       // first in-range lag index
        const int64_t s0 = c - floorDiv2 (W + thi);
        const int64_t span = W + thi + 2;
        s.P1.assign ((size_t) span + 1, 0.0);
        s.P2.assign ((size_t) span + 1, 0.0);
        double* P1 = s.P1.data();
        double* P2 = s.P2.data();
        for (int64_t i = 0; i < span; ++i)
        {
            const double v = y[s0 + i];
            P1[i + 1] = P1[i] + v;
            P2[i + 1] = P2[i] + v * v;
        }
        // AC RMS of the W samples centred on c (level gate)
        {
            const int64_t ia = c - floorDiv2 (W) - s0;
            const double sA = P1[ia + W] - P1[ia];
            const double sAA = P2[ia + W] - P2[ia];
            const double var = sAA - sA * sA / (double) W;
            frameRms = var > 0.0 ? std::sqrt (var / (double) W) : 0.0;
        }
        // NCCF over lags tdet .. thi. Four lags share one pass over n (each with its own accumulator, summed in the
        // Python's order n = 0 .. W-1), which only changes the speed.
        s.r.resize ((size_t) nL);
        double* r = s.r.data();
        auto finish = [&] (int64_t j, double sAB)
        {
            const int64_t L = tdet + j;
            const int64_t a = c - floorDiv2 (W + L);
            const int64_t b = a + L;
            const int64_t ia = a - s0, ib = b - s0;
            const double sA = P1[ia + W] - P1[ia];
            const double sAA = P2[ia + W] - P2[ia];
            const double sB = P1[ib + W] - P1[ib];
            const double sBB = P2[ib + W] - P2[ib];
            r[j] = pearson (sAB, sA, sAA, sB, sBB, W);
        };
        // Eight lags L .. L+7 per pass, two per SSE2 register (lane arithmetic = the scalar operation, so each sum is
        // the Python's bit for bit; products are commutative). For consecutive lags (L', L'+1) either the window
        // start a = c - (W+L')//2 is shared ((W+L') even: A broadcast, B pair contiguous) or the later window
        // b = a + L' is shared ((W+L') odd: A pair contiguous in reversed lag order, B broadcast).
        int64_t j = 0;
        for (; j + 8 <= nL; j += 8)
        {
            const int64_t L = tdet + j;
            const int64_t a0 = c - floorDiv2 (W + L);
            __m128d acc[4] = { _mm_setzero_pd(), _mm_setzero_pd(), _mm_setzero_pd(), _mm_setzero_pd() };
            double lane[8];
            if (((W + L) & 1) == 0)
            {
                // pair i = lags (L+2i, L+2i+1): a = a0 - i, b = a0 + L + i (+1)
                const double* A0 = y + a0;
                const double* B0 = y + a0 + L;
                for (int64_t n = 0; n < W; ++n)
                {
                    acc[0] = _mm_add_pd (acc[0], _mm_mul_pd (_mm_set1_pd (A0[n]), _mm_loadu_pd (B0 + n)));
                    acc[1] = _mm_add_pd (acc[1], _mm_mul_pd (_mm_set1_pd (A0[n - 1]), _mm_loadu_pd (B0 + 1 + n)));
                    acc[2] = _mm_add_pd (acc[2], _mm_mul_pd (_mm_set1_pd (A0[n - 2]), _mm_loadu_pd (B0 + 2 + n)));
                    acc[3] = _mm_add_pd (acc[3], _mm_mul_pd (_mm_set1_pd (A0[n - 3]), _mm_loadu_pd (B0 + 3 + n)));
                }
                for (int i = 0; i < 4; ++i)
                    _mm_storeu_pd (lane + 2 * i, acc[i]);       // lane 0 = lag L+2i, lane 1 = lag L+2i+1
            }
            else
            {
                // pair i: lag L+2i has a = a0 - i, lag L+2i+1 has a = a0 - 1 - i, both b = a0 + L + i
                const double* A0 = y + a0 - 1;
                const double* B0 = y + a0 + L;
                for (int64_t n = 0; n < W; ++n)
                {
                    acc[0] = _mm_add_pd (acc[0], _mm_mul_pd (_mm_loadu_pd (A0 + n), _mm_set1_pd (B0[n])));
                    acc[1] = _mm_add_pd (acc[1], _mm_mul_pd (_mm_loadu_pd (A0 - 1 + n), _mm_set1_pd (B0[1 + n])));
                    acc[2] = _mm_add_pd (acc[2], _mm_mul_pd (_mm_loadu_pd (A0 - 2 + n), _mm_set1_pd (B0[2 + n])));
                    acc[3] = _mm_add_pd (acc[3], _mm_mul_pd (_mm_loadu_pd (A0 - 3 + n), _mm_set1_pd (B0[3 + n])));
                }
                for (int i = 0; i < 4; ++i)
                {
                    double t[2];
                    _mm_storeu_pd (t, acc[i]);                  // lane 0 = lag L+2i+1, lane 1 = lag L+2i
                    lane[2 * i] = t[1];
                    lane[2 * i + 1] = t[0];
                }
            }
            for (int q = 0; q < 8; ++q)
                finish (j + q, lane[q]);
        }
        for (; j < nL; ++j)
        {
            const int64_t L = tdet + j;
            const int64_t a = c - floorDiv2 (W + L);
            const double* pa = y + a;
            const double* pb = y + a + L;
            double acc = 0.0;
            for (int64_t n = 0; n < W; ++n)
                acc += pa[n] * pb[n];
            finish (j, acc);
        }
        // local maxima -> top n_peaks by strength (insertion into a sorted list)
        const int nPeaks = p.nPeaks;
        s.topF.assign ((size_t) nPeaks, 0.0);
        s.topR.assign ((size_t) nPeaks, 0.0);
        s.topD.assign ((size_t) nPeaks, -1e30);
        double* topF = s.topF.data();
        double* topR = s.topR.data();
        double* topD = s.topD.data();
        int ntop = 0;
        double abR = 0.0, abL = 0.0;           // strongest above-range peak: min(r(L), r(2L)) and its lag
        double inR = -1.0, inL = 0.0;          // strongest in-range min(r(L), r(2L)) (no costs) and its lag
        const double sr = p.sr;
        for (int64_t jj = 1; jj < nL - 1; ++jj)
        {
            if (! (r[jj] > r[jj - 1] && r[jj] >= r[jj + 1] && r[jj] > 0.0))
                continue;
            const double y0 = r[jj - 1], y1 = r[jj], y2 = r[jj + 1];
            const double den = y0 - 2.0 * y1 + y2;
            const double off = den < 0.0 ? 0.5 * (y0 - y2) / den : 0.0;
            double rr = y1 - 0.25 * (y0 - y2) * off;
            if (rr > 1.0)
                rr = 1.0;
            const double lag = (double) (tdet + jj) + off;
            const double f = sr / lag;
            if (f > p.fHi)
            {
                // above the F0 range: detector only
                const double ra = std::min (rr, rMultiples (r, lag, tdet, nL, p.multLag));
                if (ra > abR)
                {
                    abR = ra;
                    abL = lag;
                }
                continue;
            }
            if (f < p.fLo || jj < jmin)
                continue;
            const double rp = rr;                   // the candidate's own peak correlation (harmonic check)
            rr = std::min (rr, rMultiples (r, lag, tdet, nL, p.multLag));
            if (rr > inR)
            {
                inR = rr;
                inL = lag;
            }
            rr -= subharm (r, 0.5 * lag - (double) tdet, nL, rr, p.subRatio, p.subCost, jmin, p.subResid, rp);
            rr -= harm (r, lag, tdet, nL, rp, p.harmResid, p.harmGain, p.harmCost, p.harmMin);
            const double d = rr + p.octCost * std::log2 (f / p.fRef);
            if (ntop < nPeaks || d > topD[ntop - 1])
            {
                int pos = ntop < nPeaks ? ntop : nPeaks - 1;
                while (pos > 0 && topD[pos - 1] < d)
                {
                    if (pos < nPeaks)
                    {
                        topD[pos] = topD[pos - 1];
                        topF[pos] = topF[pos - 1];
                        topR[pos] = topR[pos - 1];
                    }
                    --pos;
                }
                topD[pos] = d;
                topF[pos] = f;
                topR[pos] = rr;
                if (ntop < nPeaks)
                    ++ntop;
            }
        }
        // above-range detector: only when the best in-range lag is a whole multiple of the short one
        aboveR = 0.0;
        inBest = inR > 0.0 ? inR : 0.0;
        if (abR > 0.0 && inR > 0.0)
        {
            const double m = inL / abL;
            const double mi = std::floor (m + 0.5);
            if (mi >= 2.0 && std::fabs (m - mi) <= 0.03 * mi)
                aboveR = abR;
        }
        int64_t nc = 0;
        for (int i = 0; i < ntop; ++i)
        {
            candF[nc] = topF[i];
            candR[nc] = topR[i];
            ++nc;
        }
        // octave alternatives of the strongest parents
        const int npar = ntop < p.nParents ? ntop : p.nParents;
        for (int i = 0; i < npar; ++i)
        {
            for (const double fac : { 0.5, 2.0 })
            {
                const double target = (sr / topF[i]) * fac;
                int64_t j0 = ifloor (target * 0.97) - tdet;
                int64_t j1 = iceil (target * 1.03) - tdet;
                if (j0 < jmin + 1)
                    j0 = jmin + 1;
                if (j1 > nL - 2)
                    j1 = nL - 2;
                if (j1 < j0)
                    continue;
                int64_t jb = j0;
                for (int64_t jj = j0 + 1; jj <= j1; ++jj)
                    if (r[jj] > r[jb])
                        jb = jj;
                const double y0 = r[jb - 1], y1 = r[jb], y2 = r[jb + 1];
                const double den = y0 - 2.0 * y1 + y2;
                double off = 0.0;
                double rr = y1;
                if (y1 >= y0 && y1 >= y2 && den < 0.0)
                {
                    off = 0.5 * (y0 - y2) / den;
                    rr = y1 - 0.25 * (y0 - y2) * off;
                }
                if (rr > 1.0)
                    rr = 1.0;
                const double lag = (double) (tdet + jb) + off;
                const double f = sr / lag;
                if (f < p.fLo || f > p.fHi)
                    continue;
                const double rp = rr;
                rr = std::min (rr, rMultiples (r, lag, tdet, nL, p.multLag));
                rr -= subharm (r, 0.5 * lag - (double) tdet, nL, rr, p.subRatio, p.subCost, jmin, p.subResid, rp);
                rr -= harm (r, lag, tdet, nL, rp, p.harmResid, p.harmGain, p.harmCost, p.harmMin);
                bool dup = false;
                for (int64_t q = 0; q < nc; ++q)
                {
                    if (std::fabs (std::log2 (f / candF[q])) < 0.0426)   // within 3 %
                    {
                        dup = true;
                        break;
                    }
                }
                if (! dup && nc < p.maxc)
                {
                    candF[nc] = f;
                    candR[nc] = rr;
                    ++nc;
                }
            }
        }
        candN = nc;
    }

    //==============================================================================
    // mirrors f0._viterbi: best path, chosen F0 per frame (Hz, 0 = unvoiced); ties to the lowest state index.
    // C++ only: polls run.cancel every 1024 frames; returns false (out untouched) when it reads true.
    bool viterbi (const std::vector<double>& candF, const std::vector<double>& candD, const std::vector<int64_t>& candN,
                  const std::vector<double>& uvD, int64_t nF, int64_t maxc, double jumpCost, double vuvCost,
                  const RunOptions& run, std::vector<double>& out)
    {
        const int64_t S = maxc + 1;
        std::vector<int16_t> back ((size_t) (nF * S), 0);
        std::vector<double> prev ((size_t) S, -1e300), cur ((size_t) S, -1e300);
        prev[0] = uvD[0];
        for (int64_t j = 0; j < candN[0]; ++j)
            prev[(size_t) (j + 1)] = candD[(size_t) j];
        for (int64_t k = 1; k < nF; ++k)
        {
            if ((k & 1023) == 0 && run.isCancelled())
                return false;
            const int64_t np_ = candN[(size_t) (k - 1)];
            const double* fk = candF.data() + k * maxc;
            const double* fp = candF.data() + (k - 1) * maxc;
            for (int64_t s = 0; s < candN[(size_t) k] + 1; ++s)
            {
                double best = -1e300;
                int64_t arg = 0;
                for (int64_t p = 0; p < np_ + 1; ++p)
                {
                    double cost;
                    if (s == 0 && p == 0)
                        cost = 0.0;
                    else if (s == 0 || p == 0)
                        cost = vuvCost;
                    else
                        cost = jumpCost * std::fabs (std::log2 (fk[s - 1] / fp[p - 1]));
                    const double v = prev[(size_t) p] - cost;
                    if (v > best)
                    {
                        best = v;
                        arg = p;
                    }
                }
                cur[(size_t) s] = best + (s == 0 ? uvD[(size_t) k] : candD[(size_t) (k * maxc + s - 1)]);
                back[(size_t) (k * S + s)] = (int16_t) arg;
            }
            for (int64_t s = candN[(size_t) k] + 1; s < S; ++s)
                cur[(size_t) s] = -1e300;
            prev = cur;
        }
        out.assign ((size_t) nF, 0.0);
        int64_t s = 0;
        double best = -1e300;
        for (int64_t q = 0; q < candN[(size_t) (nF - 1)] + 1; ++q)
        {
            if (prev[(size_t) q] > best)
            {
                best = prev[(size_t) q];
                s = q;
            }
        }
        for (int64_t k = nF - 1; k >= 0; --k)
        {
            out[(size_t) k] = s == 0 ? 0.0 : candF[(size_t) (k * maxc + s - 1)];
            s = back[(size_t) (k * S + s)];
        }
        return true;
    }

    // mirrors f0._hypotheses: pitch hypotheses per frame (Hz, 0 = none) from the Viterbi path
    std::vector<double> hypotheses (const std::vector<double>& pathF, const std::vector<int>& offsets, double minRatioLog2,
                                    int64_t extendFrames, int64_t maxh)
    {
        const int64_t nF = (int64_t) pathF.size();
        std::vector<double> hyp ((size_t) (nF * maxh), 0.0);
        std::vector<int64_t> left ((size_t) nF, -1), right ((size_t) nF, -1);
        int64_t last = -1;
        for (int64_t k = 0; k < nF; ++k)
        {
            if (pathF[(size_t) k] > 0.0)
                last = k;
            left[(size_t) k] = last;
        }
        last = -1;
        for (int64_t k = nF - 1; k >= 0; --k)
        {
            if (pathF[(size_t) k] > 0.0)
                last = k;
            right[(size_t) k] = last;
        }
        for (int64_t k = 0; k < nF; ++k)
        {
            double* h = hyp.data() + k * maxh;
            int64_t n = 0;
            auto addIfNew = [&] (double f)
            {
                for (int64_t q = 0; q < n; ++q)
                    if (std::fabs (std::log2 (f / h[q])) < minRatioLog2)
                        return;
                h[n] = f;
                ++n;
            };
            if (pathF[(size_t) k] > 0.0)
            {
                h[0] = pathF[(size_t) k];
                n = 1;
                for (const int d : offsets)
                {
                    for (const int64_t kk : { k - d, k + d })
                    {
                        if (kk < 0 || kk >= nF || pathF[(size_t) kk] <= 0.0 || n >= maxh)
                            continue;
                        addIfNew (pathF[(size_t) kk]);
                    }
                }
            }
            else
            {
                for (const int64_t kk : { left[(size_t) k], right[(size_t) k] })
                {
                    if (kk < 0 || std::abs (kk - k) > extendFrames || n >= maxh)
                        continue;
                    addIfNew (pathF[(size_t) kk]);
                }
            }
        }
        return hyp;
    }

    //==============================================================================
    // mirrors f0._kernel: weights w[0 .. 2H-1] of the interpolator at real position t; returns m = floor (t)
    int64_t kernelWeights (double t, int H, double alpha, double* w) noexcept
    {
        const int64_t m = ifloor (t);
        const double fr = t - (double) m;
        const double sfr = std::sin (kPi * fr);
        double wsum = 0.0;
        for (int j = 0; j < 2 * H; ++j)
        {
            const int64_t i = m - H + 1 + j;
            const double d = t - (double) i;
            double s;
            if (std::fabs (d) < 1e-12)
            {
                s = 1.0;
            }
            else
            {
                // sin(pi*d) = sin(pi*fr) * (-1)^(m-i)
                s = sfr / (kPi * d);
                if ((m - i) % 2 != 0)
                    s = -s;
            }
            const double wj = s * std::exp (-alpha * d * d);
            w[j] = wj;
            wsum += wj;
        }
        for (int j = 0; j < 2 * H; ++j)
            w[j] /= wsum;
        return m;
    }

    /** f0._lag_sums for 'count' consecutive lags L0 .. L0+count-1 (count <= 8): sum(A*B), sum(B), sum(B^2) with
        A = x[a:a+W], B = x[a+L:a+L+W]. Each lag has its own accumulators, summed in the Python's order (n ascending,
        from 0.0); SSE2 holds two lags per register, and a vector multiply / add rounds each lane exactly as the
        scalar operation does, so the sums are the Python's bit for bit. */
    void lagSumsBatch (const double* x, int64_t a, int64_t W, int64_t L0, int count, double* s1, double* s2, double* s3)
        noexcept
    {
        const double* A = x + a;
        const double* B = x + a + L0;
        if (count == 8 || count == 4)
        {
            const int nv = count / 2;               // registers of two lags
            __m128d p[4], b[4], q[4];
            for (int i = 0; i < 4; ++i)
                p[i] = b[i] = q[i] = _mm_setzero_pd();
            if (nv == 4)
            {
                for (int64_t n = 0; n < W; ++n)
                {
                    const __m128d u = _mm_set1_pd (A[n]);
                    const __m128d v0 = _mm_loadu_pd (B + n), v1 = _mm_loadu_pd (B + n + 2),
                                  v2 = _mm_loadu_pd (B + n + 4), v3 = _mm_loadu_pd (B + n + 6);
                    p[0] = _mm_add_pd (p[0], _mm_mul_pd (u, v0));
                    p[1] = _mm_add_pd (p[1], _mm_mul_pd (u, v1));
                    p[2] = _mm_add_pd (p[2], _mm_mul_pd (u, v2));
                    p[3] = _mm_add_pd (p[3], _mm_mul_pd (u, v3));
                    b[0] = _mm_add_pd (b[0], v0);
                    b[1] = _mm_add_pd (b[1], v1);
                    b[2] = _mm_add_pd (b[2], v2);
                    b[3] = _mm_add_pd (b[3], v3);
                    q[0] = _mm_add_pd (q[0], _mm_mul_pd (v0, v0));
                    q[1] = _mm_add_pd (q[1], _mm_mul_pd (v1, v1));
                    q[2] = _mm_add_pd (q[2], _mm_mul_pd (v2, v2));
                    q[3] = _mm_add_pd (q[3], _mm_mul_pd (v3, v3));
                }
            }
            else
            {
                for (int64_t n = 0; n < W; ++n)
                {
                    const __m128d u = _mm_set1_pd (A[n]);
                    const __m128d v0 = _mm_loadu_pd (B + n), v1 = _mm_loadu_pd (B + n + 2);
                    p[0] = _mm_add_pd (p[0], _mm_mul_pd (u, v0));
                    p[1] = _mm_add_pd (p[1], _mm_mul_pd (u, v1));
                    b[0] = _mm_add_pd (b[0], v0);
                    b[1] = _mm_add_pd (b[1], v1);
                    q[0] = _mm_add_pd (q[0], _mm_mul_pd (v0, v0));
                    q[1] = _mm_add_pd (q[1], _mm_mul_pd (v1, v1));
                }
            }
            for (int i = 0; i < nv; ++i)
            {
                _mm_storeu_pd (s1 + 2 * i, p[i]);
                _mm_storeu_pd (s2 + 2 * i, b[i]);
                _mm_storeu_pd (s3 + 2 * i, q[i]);
            }
            return;
        }
        for (int q = 0; q < count; ++q)
        {
            const double* Bq = B + q;
            double p = 0.0, b = 0.0, sq = 0.0;
            for (int64_t n = 0; n < W; ++n)
            {
                const double v = Bq[n];
                p += A[n] * v;
                b += v;
                sq += v * v;
            }
            s1[q] = p;
            s2[q] = b;
            s3[q] = sq;
        }
    }

    /** Sums of lags [L0, L1] (inclusive) into the scratch arrays at q = L - i0, in batches of 8 / 4 / 1. */
    void lagSumsRange (const double* x, int64_t a, int64_t W, int64_t L0, int64_t L1, int64_t i0,
                       f0detail::RefineScratch& sc) noexcept
    {
        for (int64_t L = L0; L <= L1;)
        {
            const int64_t left = L1 - L + 1;
            const int cnt = left >= 8 ? 8 : (left >= 4 ? 4 : 1);
            const int64_t q = L - i0;
            lagSumsBatch (x, a, W, L, cnt, sc.sAB.data() + q, sc.sB.data() + q, sc.sBB.data() + q);
            for (int i = 0; i < cnt; ++i)
                sc.done[(size_t) (q + i)] = 1;
            L += cnt;
        }
    }

    //==============================================================================
    // Stage 2 (mirrors f0._stage2, one frame per call)
    struct Stage2Params
    {
        double sr = 0, ppw = 0, minWin = 0, ratio = 0, ratio2 = 0, alpha = 0, hypMargin = 0, longPpw = 0, longMin = 0,
               longMax = 0;
        int H = 0, iters = 0;
        int64_t maxh = 0;
    };

    struct Stage2Out
    {
        double T = 0, p1 = 0, p2 = 0, pl = 0, s1 = 0, s2 = 0, TL = 0, pL1 = 0;
    };

    Stage2Out stage2Frame (const double* x, int64_t c, const double* hyp, const Stage2Params& p,
                           f0detail::RefineScratch& sc)
    {
        using f0detail::refine;
        double bestT = 0.0, bestp = -2.0, sym1 = 0.0;
        int64_t nh = 0;
        int64_t Wc = 0;
        for (int64_t h = 0; h < p.maxh; ++h)
        {
            const double f = hyp[h];
            if (f <= 0.0)
                break;
            ++nh;
            const int64_t Wh = ifloor (std::max (p.ppw * p.sr / f, p.minWin * p.sr) + 0.5);
            if (Wh > Wc)
                Wc = Wh;
        }
        if (nh == 1)
        {
            const auto r = refine (x, c, p.sr / hyp[0], Wc, p.ratio, p.H, p.alpha, p.iters, 2, -1, sc);
            bestT = r.lag;
            bestp = r.r;
            sym1 = r.sym;
        }
        else if (nh > 1)
        {
            // compare all hypotheses over the same (longest) window; the first one (the frame's own path value) is
            // kept unless another is clearly better
            int64_t hb = -1;
            for (int64_t h = 0; h < nh; ++h)
            {
                const auto r = refine (x, c, p.sr / hyp[h], Wc, p.ratio, p.H, p.alpha, p.iters, 2, -1, sc);
                if (hb < 0 || r.r > bestp + (hb == 0 ? p.hypMargin : 0.0))
                {
                    hb = h;
                    bestp = r.r;
                    bestT = r.lag;
                    sym1 = r.sym;
                }
            }
            const int64_t Wb = ifloor (std::max (p.ppw * bestT, p.minWin * p.sr) + 0.5);
            if (Wb != Wc)
            {
                const auto r = refine (x, c, bestT, Wb, p.ratio, p.H, p.alpha, p.iters, 2, -1, sc);
                bestT = r.lag;
                bestp = r.r;
                sym1 = r.sym;
            }
        }
        Stage2Out o;
        if (bestT > 0.0)
        {
            const int64_t Ti = ifloor (bestT + 0.5);
            o.p1 = bestp;
            o.s1 = sym1;
            // short window at twice the period, same span (W + T)
            const int64_t W = ifloor (std::max (p.ppw * bestT, p.minWin * p.sr) + 0.5);
            const int64_t W2 = std::max (W - Ti, Ti);
            const auto r2 = refine (x, c, 2.0 * bestT, W2, p.ratio2, p.H, p.alpha, p.iters, 0, -1, sc);
            o.p2 = r2.r;
            o.s2 = r2.sym;
            // long window
            const int64_t WL = ifloor (std::min (std::max (p.longPpw * bestT, p.longMin * p.sr), p.longMax * p.sr) + 0.5);
            const auto rl = refine (x, c, bestT, WL, p.ratio2, p.H, p.alpha, p.iters, 0, -1, sc);
            const auto rl2 = refine (x, c, 2.0 * rl.lag, std::max (WL - Ti, Ti), p.ratio2, p.H, p.alpha, p.iters, 0, -1, sc);
            o.pl = std::min (rl.r, rl2.r);
            o.T = bestT;
            o.TL = rl.lag;
            o.pL1 = rl.r;
        }
        return o;      // all zero where the frame has no hypothesis
    }

    //==============================================================================
    // mirrors f0._cubic_at: Catmull-Rom (Keys a = -0.5) cubic interpolation of x at real position t
    inline double cubicAt (const double* x, double t) noexcept
    {
        const int64_t i = ifloor (t);
        const double f = t - (double) i;
        const double xm1 = x[i - 1], x0 = x[i], x1 = x[i + 1], x2 = x[i + 2];
        return x0 + 0.5 * f * (x1 - xm1 + f * (2.0 * xm1 - 5.0 * x0 + 4.0 * x1 - x2
                                              + f * (3.0 * (x0 - x1) + x2 - xm1)));
    }

    // mirrors f0._chirp_r_a: correlation between A = x[a:a+W] and the window kper periods later, warped for a linearly
    // changing period (slope s, samples per sample)
    double chirpRA (const double* x, int64_t c, double T, double s, int64_t W, double kper, int64_t a) noexcept
    {
        const double K = kper * T;
        double sA = 0.0, sAA = 0.0, sB = 0.0, sBB = 0.0, sAB = 0.0;
        for (int64_t n = 0; n < W; ++n)
        {
            const int64_t p = a + n;
            const double u = x[p];
            const double v = cubicAt (x, (double) p + K + s * (kper * (double) (p - c) + 0.5 * kper * K));
            sA += u;
            sAA += u * u;
            sB += v;
            sBB += v * v;
            sAB += u * v;
        }
        return pearson (sAB, sA, sAA, sB, sBB, W);
    }

    // mirrors f0._chirp_r: window start a = c - (W + round(kper*T))//2 as in _refine
    double chirpR (const double* x, int64_t c, double T, double s, int64_t W, double kper) noexcept
    {
        return chirpRA (x, c, T, s, W, kper, c - floorDiv2 (W + ifloor (kper * T + 0.5)));
    }

    struct LagCorr
    {
        double T = 0.0, r = 0.0;
    };

    // mirrors f0._chirp_refine: period at frame centre c maximising the chirp-warped correlation (slope s fixed)
    LagCorr chirpRefine (const double* x, int64_t c, double Tp, double s, int64_t W, double ratio, int iters) noexcept
    {
        const int64_t a = c - floorDiv2 (W + ifloor (Tp + 0.5));
        int64_t Llo = ifloor (Tp / ratio);
        const int64_t Lhi = iceil (Tp * ratio);
        if (Llo < 2)
            Llo = 2;
        int64_t bL = Llo;
        double br = -2.0;
        for (int64_t L = Llo; L <= Lhi; ++L)
        {
            const double r = chirpRA (x, c, (double) L, s, W, 1.0, a);
            if (r > br)
            {
                br = r;
                bL = L;
            }
        }
        double lo = (double) bL - 1.0;
        double hi = (double) bL + 1.0;
        double x0 = hi - kGolden * (hi - lo);
        double x1 = lo + kGolden * (hi - lo);
        double f0 = chirpRA (x, c, x0, s, W, 1.0, a);
        double f1 = chirpRA (x, c, x1, s, W, 1.0, a);
        for (int it = 0; it < iters; ++it)
        {
            if (f0 >= f1)
            {
                hi = x1;
                x1 = x0;
                f1 = f0;
                x0 = hi - kGolden * (hi - lo);
                f0 = chirpRA (x, c, x0, s, W, 1.0, a);
            }
            else
            {
                lo = x0;
                x0 = x1;
                f0 = f1;
                x1 = lo + kGolden * (hi - lo);
                f1 = chirpRA (x, c, x1, s, W, 1.0, a);
            }
        }
        if (f0 >= f1)
            return { x0, f0 };
        return { x1, f1 };
    }

    struct GapParams
    {
        double sr = 0, ppw = 0, minWin = 0, alpha = 0, ratioTrk = 0, pTrust = 0, pKeep = 0, hopSmp = 0, Tmin = 0,
               Tmax = 0;
        int H = 0, iters = 0;
        int64_t maxLen = 0;
    };

    /** State of a gap chain before a frame (f0._gap_chain's prevT, prev2T, run). */
    struct ChainState
    {
        double prevT = 0.0, prev2T = 0.0;
        int64_t run = 0;
    };

    /** f0._gap_chain's test for a frame that (re-)seeds the chain. */
    inline bool chainTrusted (const double* T0, const double* p0, const double* pathF, int64_t k, double pTrust) noexcept
    {
        return pathF[k] > 0.0 && T0[k] > 0.0 && p0[k] >= pTrust;
    }

    // mirrors f0._gap_chain: frame-to-frame tracking through frames where the path is unvoiced or its refined
    // correlation is below p_trust (one direction), for the chain positions i in [i0, i1) (frame k = i, or nF-1-i
    // backwards) starting from 'st'. The caller has set outT = 0 / outP = -2 everywhere first (as the Python does).
    // After two consecutive trusted frames the state is (T0 of the last, T0 of the one before, 0) whatever came
    // earlier, so a chain split there into segments (each started with that state) gives the Python's result exactly.
    // C++ only: polls cancel every 256 positions and stops early (incomplete outputs; the caller checks the flag).
    void gapChainSegment (const double* x, const int64_t* centres, const double* T0, const double* p0,
                          const double* pathF, int64_t nF, const GapParams& p, bool backward, int64_t i0, int64_t i1,
                          ChainState st, double* outT, double* outP, f0detail::RefineScratch& sc,
                          const std::atomic<bool>* cancel)
    {
        double prevT = st.prevT, prev2T = st.prev2T;
        int64_t run = st.run;
        for (int64_t i = i0; i < i1; ++i)
        {
            if (((i - i0) & 255) == 255 && cancel != nullptr && cancel->load (std::memory_order_relaxed))
                return;
            const int64_t k = backward ? nF - 1 - i : i;
            if (chainTrusted (T0, p0, pathF, k, p.pTrust))
            {
                prev2T = prevT;
                prevT = T0[k];
                run = 0;
                continue;
            }
            if (prevT <= 0.0 || run >= p.maxLen)
            {
                prevT = 0.0;
                prev2T = 0.0;
                continue;
            }
            double Tp = prevT;
            double sp = 0.0;                     // predicted dT/dt (samples per sample of time)
            const double ext = 2.0 * prevT - prev2T;
            if (prev2T > 0.0 && std::fabs (prevT - prev2T) < 0.1 * prevT && p.Tmin <= ext && ext <= p.Tmax)
            {
                Tp = prevT + (prevT - prev2T);
                sp = (prevT - prev2T) / p.hopSmp;
                if (backward)
                    sp = -sp;
            }
            const int64_t W = ifloor (std::max (p.ppw * Tp, p.minWin * p.sr) + 0.5);
            double Tn, pe;
            if (std::fabs (sp) * 0.5 * ((double) W + Tp) >= 0.5)
            {
                // fast movement: the fixed-lag estimate is biased by the period change inside the window
                const auto cr = chirpRefine (x, centres[k], Tp, sp, W, p.ratioTrk, 20);
                Tn = cr.T;
                pe = cr.r;
            }
            else
            {
                const auto rf = f0detail::refine (x, centres[k], Tp, W, p.ratioTrk, p.H, p.alpha, p.iters, 2, -1, sc);
                Tn = rf.lag;
                // chirp-compensated correlation with the slope of this step (dT per sample of time)
                double s = (Tn - prevT) / p.hopSmp;
                if (backward)
                    s = -s;
                const double pc = std::fabs (s) * 0.5 * ((double) W + Tn) >= 0.05 ? chirpR (x, centres[k], Tn, s, W, 1.0)
                                                                                   : -2.0;
                pe = std::max (rf.r, pc);
            }
            if (pe < p.pKeep || Tn < p.Tmin || Tn > p.Tmax)
            {
                prevT = 0.0;
                prev2T = 0.0;
                continue;
            }
            outT[k] = Tn;
            outP[k] = pe;
            prev2T = prevT;
            prevT = Tn;
            ++run;
        }
    }

    /** A piece of one gap chain: positions [i0, i1) in chain order, started from 'state'. */
    struct ChainSegment
    {
        bool backward = false;
        int64_t i0 = 0, i1 = 0;
        ChainState state;
    };

    /** Splits the chain of one direction at positions preceded by two trusted frames (see gapChainSegment), merging
        pieces until each spans at least minLen positions. */
    void splitChain (const double* T0, const double* p0, const double* pathF, int64_t nF, double pTrust, bool backward,
                     int64_t minLen, std::vector<ChainSegment>& out)
    {
        auto frameAt = [&] (int64_t i) { return backward ? nF - 1 - i : i; };
        ChainSegment cur;
        cur.backward = backward;
        cur.i0 = 0;
        for (int64_t i = 2; i < nF; ++i)
        {
            const int64_t ka = frameAt (i - 1), kb = frameAt (i - 2);
            if (i - cur.i0 >= minLen && chainTrusted (T0, p0, pathF, ka, pTrust) && chainTrusted (T0, p0, pathF, kb, pTrust))
            {
                cur.i1 = i;
                out.push_back (cur);
                cur.i0 = i;
                cur.state.prevT = T0[ka];
                cur.state.prev2T = T0[kb];
                cur.state.run = 0;
            }
        }
        cur.i1 = nF;
        out.push_back (cur);
    }

    struct ChirpParams
    {
        double sr = 0, ppw = 0, minWin = 0, hopSmp = 0, minShift = 0, maxRate = 0, linTol = 0;
    };

    // mirrors f0._chirp_pass (one frame): chirp-compensated p1 / p2, -2 where not computed
    void chirpPassFrame (const double* x, const int64_t* centres, const double* T, int64_t nF, int64_t k,
                         const ChirpParams& p, double& outP1c, double& outP2c) noexcept
    {
        outP1c = -2.0;
        outP2c = -2.0;
        const double Tk = T[k];
        if (Tk <= 0.0)
            return;
        // points (d, T) with d in hops: d = 0 and valid neighbours
        double sd = 0.0, sdd = 0.0, sT = Tk, sdT = 0.0;
        int64_t m = 1;
        constexpr int kOffsets[4] = { -2, -1, 1, 2 };
        for (const int d : kOffsets)
        {
            const int64_t q = k + d;
            if (q < 0 || q >= nF || T[q] <= 0.0 || std::fabs (std::log2 (T[q] / Tk)) >= 0.3)
                continue;
            sd += (double) d;
            sdd += (double) (d * d);
            sT += T[q];
            sdT += (double) d * T[q];
            ++m;
        }
        if (m < 3)
            return;
        const double md = (double) m;
        const double den = md * sdd - sd * sd;
        if (den <= 0.0)
            return;
        const double b1 = (md * sdT - sd * sT) / den;          // samples of period per hop
        const double b0 = (sT - b1 * sd) / md;
        bool ok = std::fabs (Tk - b0) <= p.linTol * Tk;
        for (const int d : kOffsets)
        {
            const int64_t q = k + d;
            if (q < 0 || q >= nF || T[q] <= 0.0 || std::fabs (std::log2 (T[q] / Tk)) >= 0.3)
                continue;
            if (std::fabs (T[q] - (b0 + b1 * (double) d)) > p.linTol * Tk)
                ok = false;
        }
        if (! ok)
            return;
        const double s = b1 / p.hopSmp;                        // samples of period per sample of time
        const double rate = std::fabs (s) / Tk * 1200.0 / std::log (2.0) * p.sr / 1000.0;     // cents per ms
        if (rate > p.maxRate)
            return;
        const int64_t W = ifloor (std::max (p.ppw * Tk, p.minWin * p.sr) + 0.5);
        const int64_t Ti = ifloor (Tk + 0.5);
        if (std::fabs (s) * 0.5 * ((double) W + Tk) < p.minShift)
            return;
        outP1c = chirpR (x, centres[k], Tk, s, W, 1.0);
        outP2c = chirpR (x, centres[k], Tk, s, std::max (W - Ti, Ti), 2.0);
    }

    //==============================================================================
    // Stage 3 helpers

    // mirrors f0._reject_runs: unvoice whole runs whose median long-window periodicity is below run_min
    void rejectRuns (std::vector<uint8_t>& voiced, const std::vector<double>& pl, double runMin)
    {
        const int64_t n = (int64_t) voiced.size();
        int64_t k = 0;
        while (k < n)
        {
            if (! voiced[(size_t) k])
            {
                ++k;
                continue;
            }
            const int64_t s = k;
            while (k < n && voiced[(size_t) k])
                ++k;
            if (dsp::npMedian (pl.data() + s, (size_t) (k - s)) < runMin)
                for (int64_t q = s; q < k; ++q)
                    voiced[(size_t) q] = 0;
        }
    }

    // mirrors f0._smooth_noisy: local quadratic least-squares fit for frames with p1 < trig
    std::vector<double> smoothNoisy (const std::vector<double>& cents, const std::vector<double>& p1, double trig,
                                     double full, int64_t maxHalf, double maxMove)
    {
        const int64_t n = (int64_t) cents.size();
        std::vector<double> out = cents;
        for (int64_t k = 0; k < n; ++k)
        {
            if (! std::isfinite (cents[(size_t) k]) || p1[(size_t) k] >= trig)
                continue;
            double u = (trig - p1[(size_t) k]) / (trig - full);
            if (u > 1.0)
                u = 1.0;
            const int64_t M = ifloor (u * (double) maxHalf + 0.5);
            if (M < 2)
                continue;
            int64_t lo = k;
            while (lo > 0 && k - lo < M && std::isfinite (cents[(size_t) (lo - 1)]))
                --lo;
            int64_t hi = k;
            while (hi < n - 1 && hi - k < M && std::isfinite (cents[(size_t) (hi + 1)]))
                ++hi;
            if (hi - lo < 4)
                continue;
            // normal equations for c0 + c1 t + c2 t^2, t = frame offset from k
            double S0 = 0.0, S1 = 0.0, S2 = 0.0, S3 = 0.0, S4 = 0.0, Y0 = 0.0, Y1 = 0.0, Y2 = 0.0;
            for (int64_t q = lo; q <= hi; ++q)
            {
                const double t = (double) (q - k);
                const double y = cents[(size_t) q];
                const double t2 = t * t;
                S0 += 1.0;
                S1 += t;
                S2 += t2;
                S3 += t2 * t;
                S4 += t2 * t2;
                Y0 += y;
                Y1 += y * t;
                Y2 += y * t2;
            }
            // Cramer's rule for c0 (the value at t = 0)
            const double det = S0 * (S2 * S4 - S3 * S3) - S1 * (S1 * S4 - S3 * S2) + S2 * (S1 * S3 - S2 * S2);
            if (std::fabs (det) < 1e-12)
                continue;
            const double d0 = Y0 * (S2 * S4 - S3 * S3) - S1 * (Y1 * S4 - S3 * Y2) + S2 * (Y1 * S3 - S2 * Y2);
            const double v = d0 / det;
            if (std::fabs (v - dsp::npMedian (cents.data() + lo, (size_t) (hi - lo + 1))) <= maxMove)
                out[(size_t) k] = v;
        }
        return out;
    }

    // mirrors f0._running_max: max(v[k-half : k+half+1]) per k (edges clipped)
    std::vector<double> runningMax (const std::vector<double>& v, int64_t half)
    {
        const int64_t n = (int64_t) v.size();
        std::vector<double> out ((size_t) n);
        for (int64_t k = 0; k < n; ++k)
        {
            const int64_t lo = std::max<int64_t> (0, k - half);
            const int64_t hi = std::min<int64_t> (n, k + half + 1);
            double m = v[(size_t) lo];
            for (int64_t q = lo + 1; q < hi; ++q)
                if (v[(size_t) q] > m)
                    m = v[(size_t) q];
            out[(size_t) k] = m;
        }
        return out;
    }

    // mirrors f0._segment: double-threshold segmentation
    std::vector<uint8_t> segment (const std::vector<double>& prob, double on, double off, int64_t minLen)
    {
        const int64_t n = (int64_t) prob.size();
        std::vector<uint8_t> voiced ((size_t) n, 0);
        int64_t k = 0;
        while (k < n)
        {
            if (prob[(size_t) k] < off)
            {
                ++k;
                continue;
            }
            int64_t s = k;
            while (k < n && prob[(size_t) k] >= off)
                ++k;
            int64_t e = k;                                   // region [s, e)
            bool hasOn = false;
            for (int64_t q = s; q < e; ++q)
            {
                if (prob[(size_t) q] >= on)
                {
                    hasOn = true;
                    break;
                }
            }
            if (! hasOn)
                continue;
            // trim ends to the 0.5 crossing (unbiased boundaries)
            while (s < e && prob[(size_t) s] < 0.5)
                ++s;
            while (e > s && prob[(size_t) (e - 1)] < 0.5)
                --e;
            if (e - s >= minLen)
                for (int64_t q = s; q < e; ++q)
                    voiced[(size_t) q] = 1;
        }
        return voiced;
    }

    // mirrors f0._bridge: fill short unvoiced holes inside a note (voiced and cents updated in place)
    int64_t bridge (std::vector<uint8_t>& voicedIo, std::vector<double>& centsIo, const std::vector<double>& p1e,
                    const std::vector<double>& gate0, int64_t maxGap, double sideCents, double lineCents, double p1Mean,
                    int64_t minRun)
    {
        const std::vector<uint8_t> voiced = voicedIo;
        const std::vector<double> cents = centsIo;
        std::vector<uint8_t>& out = voicedIo;
        std::vector<double>& oc = centsIo;
        const int64_t n = (int64_t) voiced.size();
        int64_t prevEnd = -1;
        int64_t k = 0;
        while (k < n)
        {
            if (! voiced[(size_t) k])
            {
                ++k;
                continue;
            }
            const int64_t s = k;
            while (k < n && voiced[(size_t) k])
                ++k;
            if (k - s < minRun)
                continue;                       // fragment: part of a gap
            if (prevEnd >= 0)
            {
                const int64_t gap = s - prevEnd - 1;
                if (0 < gap && gap <= maxGap)
                {
                    const double ca = cents[(size_t) prevEnd];
                    const double cb = cents[(size_t) s];
                    if (std::isfinite (ca) && std::isfinite (cb) && std::fabs (ca - cb) <= sideCents)
                    {
                        bool ok = true;
                        double pm = 0.0;
                        for (int64_t q = prevEnd + 1; q < s; ++q)
                        {
                            if (gate0[(size_t) q] <= 0.0)
                                ok = false;
                            pm += p1e[(size_t) q];
                        }
                        if (ok && pm / (double) gap >= p1Mean)
                        {
                            for (int64_t q = prevEnd + 1; q < s; ++q)
                            {
                                const double w = (double) (q - prevEnd) / (double) (s - prevEnd);
                                const double ci = ca + w * (cb - ca);
                                out[(size_t) q] = 1;
                                if (! (std::isfinite (cents[(size_t) q]) && std::fabs (cents[(size_t) q] - ci) <= lineCents))
                                    oc[(size_t) q] = ci;
                            }
                        }
                    }
                }
            }
            prevEnd = k - 1;
        }
        int64_t added = 0;
        for (int64_t q = 0; q < n; ++q)
            if (out[(size_t) q] && ! voiced[(size_t) q])
                ++added;
        return added;
    }

    // mirrors f0._drop_short: unvoice runs shorter than min_len frames
    void dropShort (std::vector<uint8_t>& voiced, int64_t minLen)
    {
        const int64_t n = (int64_t) voiced.size();
        int64_t k = 0;
        while (k < n)
        {
            if (! voiced[(size_t) k])
            {
                ++k;
                continue;
            }
            const int64_t s = k;
            while (k < n && voiced[(size_t) k])
                ++k;
            if (k - s < minLen)
                for (int64_t q = s; q < k; ++q)
                    voiced[(size_t) q] = 0;
        }
    }

    // mirrors f0._decay_depth: depth below a peak-hold envelope released at release_db per frame
    std::vector<double> decayDepth (const std::vector<double>& lv, double releaseDb)
    {
        const size_t n = lv.size();
        std::vector<double> out (n, 0.0);
        if (n == 0)
            return out;
        double e = lv[0];
        for (size_t k = 0; k < n; ++k)
        {
            e = std::max (lv[k], e - releaseDb);
            out[k] = e - lv[k];
        }
        return out;
    }

    // mirrors f0._order_stat: the element at index floor(q * (n - 1)) of the sorted values
    double orderStat (std::vector<double> v, double q)
    {
        dsp::npSort (v.data(), v.size());
        return v[(size_t) ifloor (q * (double) (v.size() - 1))];
    }

    /** The nth largest value of v (nth >= 1, <= v.size ()): np.sort (v)[v.size - nth]. */
    double nthLargest (std::vector<double>& v, int64_t nth)
    {
        const auto at = v.begin() + ((ptrdiff_t) v.size() - (ptrdiff_t) nth);
        std::nth_element (v.begin(), at, v.end());
        return *at;
    }

    /** Lanes of partialEnergies: 2 K + 1 energies with K <= 24, rounded up to whole passes of 8. */
    constexpr int64_t kPartialLanes = 56;

    // The energies e[j] of f0._lower_partials_db at j f0 / 2 (Goertzel's recursion over v; c[j] = 2 cos (pi j f0 / sr)),
    // j = 0 .. count - 1. Every j has its own recursion in the Python's order; eight run side by side in four SSE2
    // registers, each lane rounded as the scalar operation rounds it, so the energies are the Python's bit for bit.
    // c and e hold kPartialLanes values (the lanes above count are computed and not used)
    void partialEnergies (const std::vector<double>& v, const double* c, int64_t count, double* e) noexcept
    {
        const int64_t m = (int64_t) v.size();
        for (int64_t j = 0; j < count; j += 8)
        {
            __m128d w[4], a[4], b[4];
            for (int i = 0; i < 4; ++i)
            {
                w[i] = _mm_loadu_pd (c + j + 2 * i);
                a[i] = b[i] = _mm_setzero_pd();
            }
            for (int64_t q = 0; q < m; ++q)
            {
                const __m128d x = _mm_set1_pd (v[(size_t) q]);
                const __m128d s0 = _mm_sub_pd (_mm_add_pd (x, _mm_mul_pd (w[0], a[0])), b[0]);
                const __m128d s1 = _mm_sub_pd (_mm_add_pd (x, _mm_mul_pd (w[1], a[1])), b[1]);
                const __m128d s2 = _mm_sub_pd (_mm_add_pd (x, _mm_mul_pd (w[2], a[2])), b[2]);
                const __m128d s3 = _mm_sub_pd (_mm_add_pd (x, _mm_mul_pd (w[3], a[3])), b[3]);
                b[0] = a[0];
                b[1] = a[1];
                b[2] = a[2];
                b[3] = a[3];
                a[0] = s0;
                a[1] = s1;
                a[2] = s2;
                a[3] = s3;
            }
            for (int i = 0; i < 4; ++i)
            {
                const __m128d sum = _mm_add_pd (_mm_mul_pd (a[i], a[i]), _mm_mul_pd (b[i], b[i]));
                _mm_storeu_pd (e + j + 2 * i, _mm_sub_pd (sum, _mm_mul_pd (_mm_mul_pd (w[i], a[i]), b[i])));
            }
        }
    }

    // mirrors f0._lower_partials_db: is f0 the pitch, or read off a voice above the range? Level (dB) of the partials
    // k f0 that a voice at h f0 / 2 does not have against that voice's, breath noise taken off, the lowest over the h
    // that put h f0 / 2 between fHi and 2 fHi (200: no such h). y: the padded 16 kHz signal of ySize samples
    double lowerPartialsDb (const double* y, int64_t ySize, int64_t centre, double f0, double sr, double fHi,
                            std::vector<double>& v)
    {
        const int64_t n = ifloor (12.0 * sr / f0 + 0.5);
        const int64_t a = centre - floorDiv2 (n);
        const int64_t first = std::max<int64_t> (0, -a);
        v.resize ((size_t) std::max<int64_t> (0, std::min (n, ySize - a) - first));
        for (int64_t q = 0; q < (int64_t) v.size(); ++q)
            v[(size_t) q] = y[a + first + q]
                            * (0.5 - 0.5 * std::cos (2.0 * kPi * (double) (first + q + 1) / (double) (n + 1)));
        const int64_t K = (int64_t) std::min (24.0, std::floor (5000.0 / f0));
        double c[kPartialLanes] = {}, e[kPartialLanes] = {};
        for (int64_t j = 1; j < 2 * K + 2; ++j)
            c[j] = 2.0 * std::cos (kPi * (double) j * f0 / sr);
        partialEnergies (v, c, 2 * K + 2, e);
        e[0] = 0.0;                                             // the Python leaves it at 0
        double best = 200.0;
        const int64_t h1 = std::min (2 * K, ifloor (4.08 * fHi / f0));
        for (int64_t h = std::max<int64_t> (3, iceil (1.96 * fHi / f0)); h <= h1; ++h)
        {
            double lo = 0.0, hi = 0.0, noise = 0.0;
            for (int64_t j = 1; j <= 2 * K; ++j)
            {
                if (j % h == 0)
                {
                    hi += e[j];
                }
                else if (j % 2 == 0)
                {
                    lo += e[j];
                    noise += 0.5 * (e[j - 1] + e[j + 1]);
                }
            }
            if (hi > 0.0)
                best = std::min (best, 10.0 * std::log10 (std::max (lo - 3.0 * noise, 0.0) / hi + 1e-20));
        }
        return best;
    }

    // mirrors f0._tonal_floor_gate: gate (0..1 per frame) against a tonal noise floor such as mains hum
    std::vector<double> tonalFloorGate (const std::vector<double>& levelDb, const std::vector<double>& prob,
                                        const std::vector<double>& cents, const F0Config& cfg, bool& tonal,
                                        double& floorDb, double& floorHz)
    {
        const size_t n = levelDb.size();
        std::vector<double> gate (n, 1.0);
        tonal = false;
        floorDb = kNaN;
        floorHz = kNaN;
        std::vector<double> okLevels;
        okLevels.reserve (n);
        for (size_t k = 0; k < n; ++k)
            if (levelDb[k] > -399.0)
                okLevels.push_back (levelDb[k]);
        if (cfg.floorBandDb <= 0.0 || (int64_t) okLevels.size() < (int64_t) cfg.floorMinFrames)
            return gate;
        const double fl = orderStat (okLevels, cfg.floorQ);
        const double loud = orderStat (okLevels, 0.95);
        floorDb = fl;
        if (loud - fl < cfg.floorSpanDb)
            return gate;
        std::vector<double> cb;
        for (size_t k = 0; k < n; ++k)
            if (levelDb[k] > -399.0 && levelDb[k] <= fl + cfg.floorBandDb && prob[k] >= 0.5 && std::isfinite (cents[k]))
                cb.push_back (cents[k]);
        if ((int64_t) cb.size() < (int64_t) cfg.floorMinFrames)
            return gate;
        const double med = dsp::npMedian (cb.data(), cb.size());
        int64_t near = 0;
        for (const double c : cb)
            if (std::fabs (c - med) <= cfg.floorCents)
                ++near;
        if ((double) near / (double) cb.size() < cfg.floorShare)       // np.mean of a bool array: count / n
            return gate;
        tonal = true;
        floorHz = dsp::centsToHz (med);
        for (size_t k = 0; k < n; ++k)
            gate[k] = clip01 ((levelDb[k] - fl - cfg.floorGateLoDb) / (cfg.floorGateHiDb - cfg.floorGateLoDb));
        return gate;
    }

    // mirrors f0._n_frames: frames centred at k*hop for 0 <= k*hop <= duration (sr >= 1 and nSamples within the
    // memory checkTrackArgs / monoChecked let through, so the value fits int64)
    int64_t numFrames (int64_t nSamples, double sr) noexcept
    {
        const double dur = (double) nSamples / sr;
        return ifloor (dur / dsp::kF0HopS + 1e-9) + 1;
    }

    /** Body of trackF0 (arguments checked by checkTrackArgs; may throw std::bad_alloc, trackF0 catches it). */
    AnalysisStatus trackImpl (const double* const* channels, int numChannels, int64_t numSamples, double srIn,
                              F0Track& trk, const F0Config& cfg, double fmin, double fmax, F0Debug* dbg,
                              const RunOptions& run)
    {
        using namespace f0detail;
        double msLap[9] = {};                                   // stage times for F0Debug (wall clock)
        auto t0 = std::chrono::steady_clock::now();
        auto lap = [&t0] (double& slot)
        {
            const auto t1 = std::chrono::steady_clock::now();
            slot = std::chrono::duration<double, std::milli> (t1 - t0).count();
            t0 = t1;
        };
        // a parallel stage that did not complete was cancelled, or a worker could not allocate its scratch
        auto halted = [&run]() { return run.isCancelled() ? AnalysisStatus::cancelled : AnalysisStatus::outOfMemory; };
        const int threads = resolveThreads (run.numThreads);
        const std::atomic<bool>* const cancel = run.cancel;
        const int64_t sr = dsp::iroundHalfEven (srIn);         // sr = int(round(sr))
        const double srF = (double) sr;
        std::vector<double> xm;
        if (! monoChecked (channels, numChannels, numSamples, xm))
            return AnalysisStatus::badLayout;
        if (run.isCancelled())
            return AnalysisStatus::cancelled;
        normalisePeak (xm);
        const int64_t n = (int64_t) xm.size();
        const int64_t nF = numFrames (n, srF);
        const double hop = dsp::kF0HopS;
        lap (msLap[8]);
        if (run.isCancelled())
            return AnalysisStatus::cancelled;

        // ---------------- stage 1 at 16 kHz
        std::vector<double> y;
        if (dbg != nullptr && dbg->overrideY16 != nullptr)
            y = *dbg->overrideY16;
        else if (n > 0)
            y = dsp::resample (xm.data(), n, sr, dsp::kAnalysisSr);
        lap (msLap[0]);
        if (run.isCancelled())
            return AnalysisStatus::cancelled;
        const int64_t srA = dsp::kAnalysisSr;
        const double srAF = (double) srA;
        const int64_t W1 = dsp::iroundHalfEven (srAF / fmin);
        const int64_t tlo = std::max<int64_t> (2, ifloor (srAF / fmax) - 1);
        int64_t tdet = cfg.aboveRange ? std::max<int64_t> (3, ifloor (srAF / (2.0 * fmax))) : tlo;
        tdet = std::min (tdet, tlo);
        const int64_t thi = iceil (srAF / fmin) + 1;
        const int64_t hopA = dsp::iroundHalfEven (hop * srAF);     // 40 samples
        const int64_t padA = W1 + thi + 8;
        PaddedSignal yp;
        yp.assign (y.data(), (int64_t) y.size(), padA, 16);
        const int64_t maxc = (int64_t) cfg.nPeaks + 2 * (int64_t) cfg.nOctaveParents;
        std::vector<double> candF ((size_t) (nF * maxc), 0.0), candR ((size_t) (nF * maxc), 0.0);
        std::vector<int64_t> candN ((size_t) nF, 0);
        std::vector<double> frameRms ((size_t) nF, 0.0), aboveR ((size_t) nF, 0.0), inBest ((size_t) nF, 0.0);
        const double fRef = std::sqrt (fmin * fmax);
        const double tol = std::pow (2.0, 25.0 / 1200.0);       // accept candidates up to 25 cents outside the range
        Stage1Params p1;
        p1.W = W1;
        p1.tdet = tdet;
        p1.tlo = tlo;
        p1.thi = thi;
        p1.maxc = maxc;
        p1.sr = srAF;
        p1.nPeaks = cfg.nPeaks;
        p1.nParents = cfg.nOctaveParents;
        p1.octCost = cfg.octaveCost;
        p1.fRef = fRef;
        p1.fLo = fmin / tol;
        p1.fHi = fmax * tol;
        p1.subRatio = cfg.subharmRatio;
        p1.subCost = cfg.subharmCost;
        p1.subResid = cfg.subharmResid;
        p1.harmResid = cfg.harmResid;
        p1.harmGain = cfg.harmGain;
        p1.harmCost = cfg.harmCost;
        p1.harmMin = cfg.harmMin;
        p1.multLag = cfg.multiCheckS * srAF;
        {
            const double* yd = yp.data();
            // parity probes: frame -> row of probeR (the NCCF of a frame is kept for the parity script)
            const int64_t nL = thi - tdet + 1;
            std::vector<int64_t> probeRow;
            if (dbg != nullptr && ! dbg->probeFrames.empty())
            {
                probeRow.assign ((size_t) nF, -1);
                for (size_t i = 0; i < dbg->probeFrames.size(); ++i)
                    if (dbg->probeFrames[i] >= 0 && dbg->probeFrames[i] < nF)
                        probeRow[(size_t) dbg->probeFrames[i]] = (int64_t) i;
                dbg->probeR.assign (dbg->probeFrames.size() * (size_t) nL, 0.0);
            }
            if (! parallelFor (nF, 32, threads, cancel, [&] (int64_t b, int64_t e)
                {
                    Stage1Scratch s;
                    for (int64_t k = b; k < e; ++k)
                    {
                        stage1Frame (yd, k * hopA + padA, p1, s, candF.data() + k * maxc, candR.data() + k * maxc,
                                     candN[(size_t) k], frameRms[(size_t) k], aboveR[(size_t) k], inBest[(size_t) k]);
                        if (! probeRow.empty() && probeRow[(size_t) k] >= 0)
                            std::copy (s.r.begin(), s.r.begin() + nL, dbg->probeR.begin() + probeRow[(size_t) k] * nL);
                    }
                }))
                return halted();
        }

        lap (msLap[1]);
        // strengths
        std::vector<double> candD ((size_t) (nF * maxc), -1e30);
        for (int64_t k = 0; k < nF; ++k)
            for (int64_t j = 0; j < candN[(size_t) k]; ++j)
            {
                const size_t i = (size_t) (k * maxc + j);
                candD[i] = candR[i] + cfg.octaveCost * std::log2 (candF[i] / fRef);
            }
        std::vector<uint8_t> pitched ((size_t) nF, 0);          // frames with a clear candidate, for the level reference
        for (int64_t k = 0; k < nF; ++k)
            for (int64_t j = 0; j < candN[(size_t) k] && ! pitched[(size_t) k]; ++j)
                pitched[(size_t) k] = candR[(size_t) (k * maxc + j)] >= cfg.refPitchR
                                      && candF[(size_t) (k * maxc + j)] >= cfg.refPitchHz;
        const double rmsRef = levelReference (frameRms, pitched, cfg);
        std::vector<double> rel ((size_t) nF, 0.0), levelDb ((size_t) nF, -kInf);
        if (rmsRef > 0.0)
        {
            for (int64_t k = 0; k < nF; ++k)
            {
                rel[(size_t) k] = frameRms[(size_t) k] / rmsRef;
                levelDb[(size_t) k] = 20.0 * std::log10 (std::max (rel[(size_t) k], 1e-300));
            }
        }
        const double sil = std::pow (10.0, cfg.silenceDb / 20.0);
        std::vector<double> uvD ((size_t) nF);
        for (int64_t k = 0; k < nF; ++k)
            uvD[(size_t) k] = cfg.voicingThreshold
                              + std::max (0.0, 2.0 - rel[(size_t) k] / (sil / (1.0 + cfg.voicingThreshold)));
        const double tsc = 0.01 / hop;
        std::vector<double> pathF;
        if (! viterbi (candF, candD, candN, uvD, nF, maxc, cfg.octaveJumpCost * tsc, cfg.voicedUnvoicedCost * tsc, run,
                       pathF))
            return AnalysisStatus::cancelled;
        lap (msLap[2]);

        // ---------------- stage 2 at the source rate
        const int64_t maxh = 1 + 2 * (int64_t) cfg.neighbourFrames.size();
        const std::vector<double> hyp = hypotheses (pathF, cfg.neighbourFrames, cfg.neighbourMinCents / 1200.0,
                                                    dsp::iroundHalfEven (cfg.extendS / hop), maxh);
        const double maxT = srF / fmin * std::pow (2.0, 200.0 / 1200.0);
        const int64_t Wmax = (int64_t) std::max (cfg.periodsPerWindow * maxT, cfg.minWindowS * srF) + 2;
        const int64_t pad = Wmax + 3 * (int64_t) maxT + 2 * (int64_t) cfg.sincHalfWidth + 16;
        const std::vector<double> h = lowpassFir (srF, cfg.lpPassHz, cfg.lpStopHz, cfg.lpAttenDb);
        std::vector<double> xl ((size_t) n, 0.0);
        if (n > 0 && ! firSame (xm.data(), n, h.data(), (int64_t) h.size(), xl.data(), threads, cancel))
            return halted();
        lap (msLap[3]);
        PaddedSignal xp;
        xp.assign (xl.data(), n, pad, 64);
        const double* xpd = xp.data();
        std::vector<int64_t> centres ((size_t) nF);
        for (int64_t k = 0; k < nF; ++k)
            centres[(size_t) k] = ifloor ((double) k * hop * srF + 0.5) + pad;
        std::vector<double> outT ((size_t) nF, 0.0), outP1 ((size_t) nF, 0.0), outP2 ((size_t) nF, 0.0),
            outPl ((size_t) nF, 0.0), outS1 ((size_t) nF, 0.0), outS2 ((size_t) nF, 0.0), outTL ((size_t) nF, 0.0),
            outPL1 ((size_t) nF, 0.0);
        const double ratio = std::pow (2.0, cfg.searchCents / 1200.0);
        const double ratio2 = std::pow (2.0, 25.0 / 1200.0);
        const double alpha = std::pow (cfg.sincGauss / (double) cfg.sincHalfWidth, 2.0);
        Stage2Params p2;
        p2.sr = srF;
        p2.ppw = cfg.periodsPerWindow;
        p2.minWin = cfg.minWindowS;
        p2.ratio = ratio;
        p2.ratio2 = ratio2;
        p2.alpha = alpha;
        p2.hypMargin = cfg.hypMargin;
        p2.longPpw = cfg.longPeriods;
        p2.longMin = cfg.longMinS;
        p2.longMax = cfg.longMaxS;
        p2.H = cfg.sincHalfWidth;
        p2.iters = cfg.goldenIters;
        p2.maxh = maxh;
        auto storeStage2 = [&] (int64_t k, const Stage2Out& o)
        {
            outT[(size_t) k] = o.T;
            outP1[(size_t) k] = o.p1;
            outP2[(size_t) k] = o.p2;
            outPl[(size_t) k] = o.pl;
            outS1[(size_t) k] = o.s1;
            outS2[(size_t) k] = o.s2;
            outTL[(size_t) k] = o.TL;
            outPL1[(size_t) k] = o.pL1;
        };
        if (! parallelFor (nF, 16, threads, cancel, [&] (int64_t b, int64_t e)
            {
                RefineScratch sc;
                for (int64_t k = b; k < e; ++k)
                    storeStage2 (k, stage2Frame (xpd, centres[(size_t) k], hyp.data() + k * maxh, p2, sc));
            }))
            return halted();
        lap (msLap[4]);
        // periods outside the F0 range (+- the refinement search) are never used
        const double rngTol = std::pow (2.0, cfg.searchCents / 1200.0);
        const double Tlo = srF / (fmax * rngTol);
        const double Thi = srF / (fmin / rngTol);
        // gap tracking: chain the refinement through frames where the Viterbi path is unvoiced
        int64_t nGap = 0;
        std::vector<double> chainP ((size_t) nF, -2.0);
        std::vector<double> fT ((size_t) nF, 0.0), fP ((size_t) nF, -2.0), bT ((size_t) nF, 0.0), bP ((size_t) nF, -2.0);
        const double gapRatio = std::pow (2.0, cfg.gapSearchCents / 1200.0);
        if (cfg.gapTrackS > 0.0 && nF > 0)
        {
            GapParams gp;
            gp.sr = srF;
            gp.ppw = cfg.periodsPerWindow;
            gp.minWin = cfg.minWindowS;
            gp.alpha = std::pow (cfg.sincGauss / (double) cfg.sincHalfWidth, 2.0);
            gp.ratioTrk = gapRatio;
            gp.pTrust = cfg.gapTrust;
            gp.pKeep = cfg.gapKeep;
            gp.hopSmp = hop * srF;
            gp.Tmin = Tlo;
            gp.Tmax = Thi;
            gp.H = cfg.sincHalfWidth;
            gp.iters = cfg.goldenIters;
            gp.maxLen = dsp::iroundHalfEven (cfg.gapTrackS / hop);
            // both directions, each split into independent segments (gapChainSegment), one task per segment
            std::vector<ChainSegment> segs;
            splitChain (outT.data(), outP1.data(), pathF.data(), nF, gp.pTrust, false, 400, segs);
            splitChain (outT.data(), outP1.data(), pathF.data(), nF, gp.pTrust, true, 400, segs);
            if (! parallelFor ((int64_t) segs.size(), 1, threads, cancel, [&] (int64_t b, int64_t e)
                {
                    RefineScratch sc;
                    for (int64_t si = b; si < e; ++si)
                    {
                        const ChainSegment& g = segs[(size_t) si];
                        gapChainSegment (xpd, centres.data(), outT.data(), outP1.data(), pathF.data(), nF, gp,
                                         g.backward, g.i0, g.i1, g.state, g.backward ? bT.data() : fT.data(),
                                         g.backward ? bP.data() : fP.data(), sc, cancel);
                    }
                }))
                return halted();
            if (run.isCancelled())
                return AnalysisStatus::cancelled;     // a segment may have stopped early
            // per frame: the hypothesis (stage 2's own, forward chain, backward chain) with the best correlation
            // (np.argmax over the three: the first maximum); a chain value replaces the frame's own only if better
            // by gap_margin
            std::vector<int64_t> idx;
            std::vector<int8_t> which;
            for (int64_t k = 0; k < nF; ++k)
            {
                const double own = outT[(size_t) k] > 0.0 ? outP1[(size_t) k] + cfg.gapMargin : -2.0;
                const double v[3] = { own, fP[(size_t) k], bP[(size_t) k] };
                const size_t best = dsp::npArgmax (v, 3);
                if (best > 0)
                {
                    idx.push_back (k);
                    which.push_back ((int8_t) best);
                }
            }
            nGap = (int64_t) idx.size();
            if (! idx.empty())
            {
                const int64_t ni = (int64_t) idx.size();
                std::vector<double> Tsel ((size_t) ni), hypS ((size_t) (ni * maxh), 0.0);
                for (int64_t i = 0; i < ni; ++i)
                {
                    const size_t k = (size_t) idx[(size_t) i];
                    Tsel[(size_t) i] = which[(size_t) i] == 1 ? fT[k] : bT[k];
                    hypS[(size_t) (i * maxh)] = srF / Tsel[(size_t) i];
                }
                std::vector<Stage2Out> sub ((size_t) ni);
                if (! parallelFor (ni, 8, threads, cancel, [&] (int64_t b, int64_t e)
                    {
                        RefineScratch sc;
                        for (int64_t i = b; i < e; ++i)
                            sub[(size_t) i] = stage2Frame (xpd, centres[(size_t) idx[(size_t) i]],
                                                           hypS.data() + i * maxh, p2, sc);
                    }))
                    return halted();
                for (int64_t i = 0; i < ni; ++i)
                {
                    const int64_t k = idx[(size_t) i];
                    storeStage2 (k, sub[(size_t) i]);
                    // keep the chain's own (chirp-aware) period and correlation
                    outT[(size_t) k] = Tsel[(size_t) i];
                    chainP[(size_t) k] = which[(size_t) i] == 1 ? fP[(size_t) k] : bP[(size_t) k];
                }
            }
        }
        lap (msLap[5]);
        // chirp-compensated correlations (voicing only): p1e / p2e = max(fixed-lag, warped)
        std::vector<double> outP1c ((size_t) nF, -2.0), outP2c ((size_t) nF, -2.0);
        if (cfg.chirp)
        {
            ChirpParams cp;
            cp.sr = srF;
            cp.ppw = cfg.periodsPerWindow;
            cp.minWin = cfg.minWindowS;
            cp.hopSmp = hop * srF;
            cp.minShift = cfg.chirpMinShift;
            cp.maxRate = cfg.chirpMaxRate;
            cp.linTol = cfg.chirpLinTol;
            if (! parallelFor (nF, 64, threads, cancel, [&] (int64_t b, int64_t e)
                {
                    for (int64_t k = b; k < e; ++k)
                        chirpPassFrame (xpd, centres.data(), outT.data(), nF, k, cp, outP1c[(size_t) k],
                                        outP2c[(size_t) k]);
                }))
                return halted();
        }
        lap (msLap[6]);
        if (run.isCancelled())
            return AnalysisStatus::cancelled;
        std::vector<double> p1e ((size_t) nF), p2e ((size_t) nF);
        for (size_t k = 0; k < (size_t) nF; ++k)
        {
            p1e[k] = std::max (std::max (outP1[k], outP1c[k]), chainP[k]);     // np.maximum (no NaN here)
            p2e[k] = std::max (outP2[k], outP2c[k]);
        }
        // period: the long window's where the short window is noisy and the long one keeps its correlation
        const std::vector<double>& pNoise = cfg.longUseChirp ? p1e : outP1;
        std::vector<uint8_t> useLong ((size_t) nF);
        std::vector<double> Tfin ((size_t) nF), centsRaw ((size_t) nF);
        for (size_t k = 0; k < (size_t) nF; ++k)
        {
            useLong[k] = outT[k] > 0.0 && pNoise[k] < cfg.longTrigger && outPL1[k] >= pNoise[k] - cfg.longDrop;
            double t = useLong[k] ? outTL[k] : outT[k];
            if (! (t >= Tlo && t <= Thi))
                t = 0.0;
            Tfin[k] = t;
            centsRaw[k] = dsp::hzToCents (t > 0.0 ? srF / t : 0.0);
        }

        // ---------------- stage 3: voicing
        std::vector<double> score ((size_t) nF), probRaw ((size_t) nF), gate0 ((size_t) nF), lv ((size_t) nF);
        for (size_t k = 0; k < (size_t) nF; ++k)
        {
            double f1 = 1.0, f2 = 1.0;
            if (cfg.symMode == 1)                 // penalise decay (B weaker than A) only
            {
                f1 = outS1[k] >= 0.0 ? outS1[k] : 1.0;
                f2 = outS2[k] >= 0.0 ? outS2[k] : 1.0;
            }
            else if (cfg.symMode != 0)            // penalise any level change
            {
                f1 = std::fabs (outS1[k]);
                f2 = std::fabs (outS2[k]);
            }
            score[k] = std::min (p1e[k] * f1, p2e[k] * f2);
            probRaw[k] = 1.0 / (1.0 + std::exp (-(score[k] - cfg.scoreMid) / cfg.scoreWidth));
            gate0[k] = clip01 ((levelDb[k] - cfg.gateLoDb) / (cfg.gateHiDb - cfg.gateLoDb));
            // -inf (digital silence) -> finite, gate stays 0 there; a frame above the reference counts as the reference
            lv[k] = std::min (std::max (levelDb[k], -400.0), 0.0);
        }
        // local level gate: relative to the loudest frame within +-local_s
        const std::vector<double> rmax = runningMax (lv, dsp::iroundHalfEven (cfg.localS / hop));
        std::vector<double> gLocal ((size_t) nF), depth ((size_t) nF, 0.0), gDecay ((size_t) nF, 1.0);
        for (size_t k = 0; k < (size_t) nF; ++k)
            gLocal[k] = clip01 ((lv[k] - rmax[k] - cfg.localLoDb) / (cfg.localHiDb - cfg.localLoDb));
        // free-decay gate: depth below a peak-hold envelope released at decay_rate_db_s
        if (cfg.decayRateDbS > 0.0)
        {
            depth = decayDepth (lv, cfg.decayRateDbS * hop);
            for (size_t k = 0; k < (size_t) nF; ++k)
                gDecay[k] = clip01 ((cfg.decayHiDb - depth[k]) / (cfg.decayHiDb - cfg.decayLoDb));
        }
        // above the F0 range: periodic at a lag shorter than 1/fmax -> unvoiced (>= 3 of the 5 frames around), unless
        // the partials are there that only the in-range pitch has
        std::vector<uint8_t> above ((size_t) nF, 0);
        std::vector<double> partsDb;
        if (dbg != nullptr)
            partsDb.assign ((size_t) nF, kNaN);
        if (cfg.aboveRange)
        {
            std::vector<uint8_t> a1 ((size_t) nF, 0);
            std::vector<int64_t> ask;                           // np.flatnonzero (a1 & (T_fin > 0))
            for (size_t k = 0; k < (size_t) nF; ++k)
            {
                a1[k] = aboveR[k] >= cfg.aboveMin && aboveR[k] >= inBest[k] - cfg.aboveMargin;
                if (a1[k] && Tfin[k] > 0.0 && cfg.abovePartDb < 0.0)
                    ask.push_back ((int64_t) k);
            }
            if (! parallelFor ((int64_t) ask.size(), 8, threads, cancel, [&] (int64_t b, int64_t e)
                {
                    std::vector<double> v;
                    for (int64_t i = b; i < e; ++i)
                    {
                        const size_t k = (size_t) ask[(size_t) i];
                        const double db = lowerPartialsDb (yp.data(), yp.size, (int64_t) k * hopA + padA, srF / Tfin[k],
                                                           srAF, fmax, v);
                        a1[k] = db < cfg.abovePartDb;
                        if (! partsDb.empty())
                            partsDb[k] = db;
                    }
                }))
                return halted();
            std::vector<int64_t> c1 ((size_t) nF + 1, 0);
            for (size_t k = 0; k < (size_t) nF; ++k)
                c1[k + 1] = c1[k] + a1[k];
            for (int64_t k = 0; k < nF; ++k)
                above[(size_t) k] = (c1[(size_t) std::min (k + 3, nF)] - c1[(size_t) std::max<int64_t> (k - 2, 0)]) >= 3;
        }
        for (size_t k = 0; k < (size_t) nF; ++k)
        {
            const double gate = gate0[k] * gLocal[k] * gDecay[k];
            probRaw[k] = (Tfin[k] > 0.0 && ! above[k]) ? probRaw[k] * gate : 0.0;
        }
        // tonal noise floor (mains hum, buzz): decided on the preliminary voicing
        bool tonal = false;
        double floorDb = kNaN, floorHz = kNaN;
        const std::vector<double> gFloor = tonalFloorGate (lv, probRaw, centsRaw, cfg, tonal, floorDb, floorHz);
        for (size_t k = 0; k < (size_t) nF; ++k)
            probRaw[k] = probRaw[k] * gFloor[k];
        if (run.isCancelled())
            return AnalysisStatus::cancelled;
        std::vector<uint8_t> voiced = segment (probRaw, cfg.hystOn, cfg.hystOff, 1);
        std::vector<double> cents = centsRaw;
        int64_t nBridge = 0;
        const int64_t minRun = dsp::iroundHalfEven (cfg.minVoicedS / hop);
        if (cfg.bridgeMaxS > 0.0)
        {
            std::vector<double> gBridge ((size_t) nF);
            for (size_t k = 0; k < (size_t) nF; ++k)
                gBridge[k] = gate0[k] * gFloor[k] * (above[k] ? 0.0 : 1.0);
            nBridge = bridge (voiced, cents, p1e, gBridge, dsp::iroundHalfEven (cfg.bridgeMaxS / hop),
                              cfg.bridgeSideCents, cfg.bridgeCents, cfg.bridgeP1, minRun);
        }
        int64_t nHold = 0;
        if (cfg.holdMaxS > 0.0)
        {
            std::vector<uint8_t> open ((size_t) nF);
            for (size_t k = 0; k < (size_t) nF; ++k)
                open[k] = gate0[k] * gFloor[k] > 0.0 && ! above[k];
            nHold = holdTracked (voiced, cents, outPl, open, dsp::iroundHalfEven (cfg.holdMaxS / hop), cfg.holdStepCents,
                                 cfg.holdSideCents, cfg.holdPl, cfg.holdPlMin, minRun);
        }
        dropShort (voiced, minRun);
        rejectRuns (voiced, outPl, cfg.runMinLong);
        std::vector<double> f0c ((size_t) nF);
        for (size_t k = 0; k < (size_t) nF; ++k)
            f0c[k] = (voiced[k] && std::isfinite (cents[k])) ? cents[k] : kNaN;
        if (run.isCancelled())
            return AnalysisStatus::cancelled;
        if (cfg.smoothMaxS > 0.0)
            f0c = smoothNoisy (f0c, cfg.smoothUseChirp ? p1e : outP1, cfg.smoothTrigger, cfg.smoothFull,
                               dsp::iroundHalfEven (cfg.smoothMaxS / hop), cfg.smoothMaxMoveCents);
        trk.hopS = hop;
        trk.voicingProb.assign ((size_t) nF, 0.0);
        trk.periodicity.assign ((size_t) nF, 0.0);
        for (size_t k = 0; k < (size_t) nF; ++k)
        {
            const bool v = std::isfinite (f0c[k]);
            trk.voicingProb[k] = v ? std::max (probRaw[k], 0.5) : std::min (probRaw[k], 0.4999);
            // periodicity = correlation at the period that was used (long window's where it supplied it)
            const double per = useLong[k] ? outPL1[k] : p1e[k];
            trk.periodicity[k] = v ? std::min (std::max (per, 0.001), 1.0) : 0.0;
        }
        trk.f0Cents = std::move (f0c);
        lap (msLap[7]);

        if (dbg != nullptr)
        {
            dbg->sr = sr;
            dbg->maxCandidates = maxc;
            dbg->maxHypotheses = maxh;
            dbg->pathF = pathF;
            dbg->candF = std::move (candF);
            dbg->candR = std::move (candR);
            dbg->candN = std::move (candN);
            dbg->candD = std::move (candD);
            dbg->frameRms = std::move (frameRms);
            dbg->uvD = std::move (uvD);
            dbg->rmsRef = rmsRef;
            dbg->levelDb = levelDb;
            dbg->hyp = hyp;
            dbg->T = outT;
            dbg->TL = outTL;
            dbg->pL1 = outPL1;
            dbg->useLong = useLong;
            dbg->Tfin = Tfin;
            dbg->p1 = outP1;
            dbg->p2 = outP2;
            dbg->p1c = outP1c;
            dbg->p2c = outP2c;
            dbg->p1e = p1e;
            dbg->p2e = p2e;
            dbg->pl = outPl;
            dbg->s1 = outS1;
            dbg->s2 = outS2;
            dbg->fT = std::move (fT);
            dbg->fP = std::move (fP);
            dbg->bT = std::move (bT);
            dbg->bP = std::move (bP);
            dbg->chainP = std::move (chainP);
            dbg->centsRaw = std::move (centsRaw);
            dbg->score = std::move (score);
            dbg->aboveR = std::move (aboveR);
            dbg->inBest = std::move (inBest);
            dbg->above = std::move (above);
            dbg->partsDb = std::move (partsDb);
            dbg->depth = std::move (depth);
            dbg->gDecay = std::move (gDecay);
            dbg->gFloor = gFloor;
            dbg->gLocal = std::move (gLocal);
            dbg->gate0 = std::move (gate0);
            dbg->probRaw = std::move (probRaw);
            dbg->nGap = nGap;
            dbg->nBridge = nBridge;
            dbg->nHold = nHold;
            dbg->tonalFloor = tonal;
            dbg->floorDb = floorDb;
            dbg->floorHz = floorHz;
            dbg->cTol = tol;
            dbg->cRatio = ratio;
            dbg->cRatio2 = ratio2;
            dbg->cGapRatio = gapRatio;
            dbg->cAlpha = alpha;
            dbg->cSil = sil;
            dbg->cMaxT = maxT;
            dbg->cW1 = W1;
            dbg->cTlo = tlo;
            dbg->cTdet = tdet;
            dbg->cThi = thi;
            dbg->cPadA = padA;
            dbg->cPad = pad;
            dbg->cFirTaps = (int64_t) h.size();
            dbg->msResample = msLap[0];
            dbg->msStage1 = msLap[1];
            dbg->msViterbi = msLap[2];
            dbg->msFir = msLap[3];
            dbg->msStage2 = msLap[4];
            dbg->msGap = msLap[5];
            dbg->msChirp = msLap[6];
            dbg->msVoicing = msLap[7];
            dbg->msPrepare = msLap[8];
            if (dbg->keepSignals)
            {
                dbg->y16 = std::move (y);
                dbg->xl = std::move (xl);
            }
        }
        return AnalysisStatus::ok;
    }
} // namespace

//==============================================================================
namespace f0detail
{
    bool monoChecked (const double* const* channels, int numChannels, int64_t numSamples, std::vector<double>& out)
    {
        // mirrors f0.mono_checked: (channels, n) with more than 16 rows and more rows than columns is rejected
        if (numChannels > 16 && (int64_t) numChannels > numSamples)
            return false;
        if (numSamples <= 0)
        {
            out.clear();
            return true;
        }
        if (numChannels <= 0)
        {
            out.assign ((size_t) numSamples, 0.0);   // x.mean (axis=0) of a (0, n) array is NaN -> 0
            return true;
        }
        out = dsp::monoMix (channels, numChannels, numSamples);
        for (auto& v : out)
            if (! std::isfinite (v))
                v = 0.0;
        return true;
    }

    void normalisePeak (std::vector<double>& x) noexcept
    {
        // mirrors f0.normalise_peak (x is finite here: mono_checked zeroed the rest)
        double pk = 0.0;
        for (const double v : x)
            pk = std::max (pk, std::fabs (v));
        if (! (pk > 0.0) || ! std::isfinite (pk))
            return;
        const int e = (int) std::ceil (std::log2 (pk));
        if (e >= -1021 && e <= 1021)
        {
            // multiplying by the normal number 2^-e rounds exactly as np.ldexp (v, -e) does (the product is exact
            // unless it is subnormal, and both round to nearest even there); a call per sample is much slower
            const double scale = std::ldexp (1.0, -e);
            for (auto& v : x)
                v = v * scale;
        }
        else
        {
            for (auto& v : x)
                v = std::ldexp (v, -e);
        }
    }

    std::vector<double> lowpassFir (double sr, double passHz, double stopHz, double attenDb)
    {
        // mirrors f0.lowpass_fir
        const double fp = std::min (passHz, 0.30 * sr);
        const double fs = std::min (stopHz, 0.42 * sr);
        const double dw = 2.0 * kPi * (fs - fp) / sr;
        const int64_t M = iceil ((attenDb - 8.0) / (2.285 * dw) / 2.0);
        const double beta = 0.1102 * (attenDb - 8.7);
        const double fc = 0.5 * (fp + fs) / sr;                     // cycles per sample
        const double i0beta = dsp::besselI0 (beta);
        std::vector<double> h ((size_t) (2 * M + 1));
        for (int64_t i = 0; i <= 2 * M; ++i)
        {
            const double k = (double) (i - M);
            const double q = k / (double) M;
            const double win = dsp::besselI0 (beta * std::sqrt (std::max (0.0, 1.0 - q * q))) / i0beta;
            h[(size_t) i] = 2.0 * fc * dsp::npSinc (2.0 * fc * k) * win;
        }
        const double sum = dsp::npSum (h.data(), h.size());
        for (auto& v : h)
            v = v / sum;                                            // unit DC gain
        return h;
    }

    bool firSame (const double* x, int64_t n, const double* h, int64_t taps, double* y, int numThreads,
                  const std::atomic<bool>* cancel) noexcept
    {
        // mirrors f0._fir_same. Outputs whose taps all lie inside x are computed in blocks: for each tap k the block's
        // accumulators add h[k] * x[i + M - k] (each output still sums k = 0 .. L-1 in order, as the Python does);
        // outputs near the ends skip the terms outside x exactly as the Python does.
        const int64_t L = taps;
        const int64_t M = (L - 1) / 2;
        auto edge = [&] (int64_t i)
        {
            double acc = 0.0;
            for (int64_t k = 0; k < L; ++k)
            {
                const int64_t j = i + M - k;
                if (0 <= j && j < n)
                    acc += h[k] * x[j];
            }
            y[i] = acc;
        };
        return parallelFor (n, 4096, numThreads, cancel, [&] (int64_t b, int64_t e)
        {
            double acc[kFirBlock];
            int64_t i = b;
            while (i < e)
            {
                // interior: i - (L - 1 - M) >= 0 and i + M < n
                if (i < L - 1 - M || i + M >= n)
                {
                    edge (i);
                    ++i;
                    continue;
                }
                int64_t cnt = std::min<int64_t> (kFirBlock, e - i);
                cnt = std::min<int64_t> (cnt, n - M - i);
                for (int64_t q = 0; q < cnt; ++q)
                    acc[q] = 0.0;
                for (int64_t k = 0; k < L; ++k)
                {
                    const double hk = h[k];
                    const double* xs = x + i + M - k;
                    for (int64_t q = 0; q < cnt; ++q)
                        acc[q] += hk * xs[q];
                }
                for (int64_t q = 0; q < cnt; ++q)
                    y[i + q] = acc[q];
                i += cnt;
            }
        });
    }

    RefineResult refine (const double* x, int64_t c, double Lc, int64_t W, double ratio, int H, double alpha, int iters,
                         int maxMoves, int64_t aFixed, RefineScratch& sc)
    {
        // mirrors f0._refine
        int64_t bestL = 0, a = 0, i0 = 0;
        double sA = 0.0, sAA = 0.0;
        for (int move = 0; move <= maxMoves; ++move)
        {
            int64_t Llo = ifloor (Lc / ratio);
            int64_t Lhi = iceil (Lc * ratio);
            if (Llo < 2)
                Llo = 2;
            if (Lhi < Llo)
                Lhi = Llo;
            a = aFixed < 0 ? c - floorDiv2 (W + ifloor (Lc + 0.5)) : aFixed;
            sA = 0.0;
            sAA = 0.0;
            for (int64_t n = 0; n < W; ++n)
            {
                const double u = x[a + n];
                sA += u;
                sAA += u * u;
            }
            i0 = Llo - H - 2;
            const int64_t nl = Lhi + H + 2 - i0 + 1;
            if ((int64_t) sc.sAB.size() < nl)
            {
                sc.sAB.resize ((size_t) nl);
                sc.sB.resize ((size_t) nl);
                sc.sBB.resize ((size_t) nl);
            }
            sc.done.assign ((size_t) nl, 0);
            lagSumsRange (x, a, W, Llo, Lhi, i0, sc);
            double bestR = -2.0;
            bestL = Llo;
            for (int64_t L = Llo; L <= Lhi; ++L)
            {
                const size_t q = (size_t) (L - i0);
                const double rr = pearson (sc.sAB[q], sA, sAA, sc.sB[q], sc.sBB[q], W);
                if (rr > bestR)
                {
                    bestR = rr;
                    bestL = L;
                }
            }
            if ((bestL == Llo || bestL == Lhi) && move < maxMoves)
            {
                Lc = (double) bestL;
                continue;
            }
            break;
        }
        // sums needed by the interpolator around the integer maximum (two runs at most: below and above the scan)
        {
            int64_t L = bestL - H - 2;
            const int64_t Lend = bestL + H + 2;
            while (L <= Lend)
            {
                if (sc.done[(size_t) (L - i0)])
                {
                    ++L;
                    continue;
                }
                int64_t L1 = L;
                while (L1 + 1 <= Lend && ! sc.done[(size_t) (L1 + 1 - i0)])
                    ++L1;
                lagSumsRange (x, a, W, L, L1, i0, sc);
                L = L1 + 1;
            }
        }
        // golden-section maximisation in [best_L - 1, best_L + 1]
        sc.w.resize ((size_t) (2 * H));
        double* w = sc.w.data();
        const double* sAB = sc.sAB.data();
        const double* sB = sc.sB.data();
        const double* sBB = sc.sBB.data();
        auto evalAt = [&] (double t)
        {
            const int64_t m = kernelWeights (t, H, alpha, w);
            double v1 = 0.0, v2 = 0.0, v3 = 0.0;
            for (int j = 0; j < 2 * H; ++j)
            {
                const int64_t q = m - H + 1 + j - i0;
                v1 += w[j] * sAB[q];
                v2 += w[j] * sB[q];
                v3 += w[j] * sBB[q];
            }
            return pearson (v1, sA, sAA, v2, v3, W);
        };
        double lo = (double) bestL - 1.0;
        double hi = (double) bestL + 1.0;
        double xs[2], fs[2];
        xs[0] = hi - kGolden * (hi - lo);
        xs[1] = lo + kGolden * (hi - lo);
        fs[0] = evalAt (xs[0]);
        fs[1] = evalAt (xs[1]);
        for (int it = 0; it < iters; ++it)
        {
            int e;
            if (fs[0] >= fs[1])
            {
                hi = xs[1];
                xs[1] = xs[0];
                fs[1] = fs[0];
                xs[0] = hi - kGolden * (hi - lo);
                e = 0;
            }
            else
            {
                lo = xs[0];
                xs[0] = xs[1];
                fs[0] = fs[1];
                xs[1] = lo + kGolden * (hi - lo);
                e = 1;
            }
            fs[e] = evalAt (xs[e]);
        }
        const int e = fs[0] >= fs[1] ? 0 : 1;
        // energy-symmetry factor at the optimum: 2 sqrt(vA vB) / (vA + vB) (1 for equal-level windows)
        const int64_t m = kernelWeights (xs[e], H, alpha, w);
        double v2 = 0.0, v3 = 0.0;
        for (int j = 0; j < 2 * H; ++j)
        {
            const int64_t q = m - H + 1 + j - i0;
            v2 += w[j] * sB[q];
            v3 += w[j] * sBB[q];
        }
        const double Wd = (double) W;
        const double vA = sAA - sA * sA / Wd;
        const double vB = v3 - v2 * v2 / Wd;
        double sym = (vA > 0.0 && vB > 0.0) ? 2.0 * std::sqrt (vA * vB) / (vA + vB) : 0.0;
        if (vB > vA)
            sym = -sym;          // sign marks growth (B louder than A); the caller decides what to penalise
        return { xs[e], fs[e], sym };
    }

    int resolveThreads (int numThreads) noexcept
    {
        if (numThreads > 0)
            return std::min (numThreads, 64);
        const unsigned hw = std::thread::hardware_concurrency();
        return hw > 0 ? (int) std::min (hw, 64u) : 1;
    }

    // x86 / x64, MXCSR: bits 0-5 are the sticky exception flags (left to each thread), bits 6-15 the control state:
    // DAZ (6), exception masks (7-12), rounding (13-14), FTZ (15). The value copied is one the caller's CPU already
    // holds, so writing it cannot fault (DAZ is never set on a CPU without it).
    // AArch64, FPCR: the whole register is control state (FZ bit 24, rounding 22-23, trap enables, AHP / DN); the
    // status flags live in FPSR and stay per thread. Not built or run on this machine (docs/engine.md 10).
    FpControl captureFpControl() noexcept
    {
        FpControl c;
#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
        c.bits = _mm_getcsr() & 0xFFC0u;
        c.valid = true;
#elif defined(__aarch64__)
        uint64_t fpcr = 0;
        asm volatile ("mrs %0, fpcr" : "=r" (fpcr));
        c.bits = fpcr;
        c.valid = true;
#endif
        return c;
    }

    void applyFpControl (const FpControl& c) noexcept
    {
#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
        if (c.valid)
            _mm_setcsr ((unsigned int) c.bits | (_mm_getcsr() & 0x3Fu));
#elif defined(__aarch64__)
        if (c.valid)
            asm volatile ("msr fpcr, %0" : : "r" (c.bits));
#else
        (void) c;
#endif
    }

    void PaddedSignal::assign (const double* x, int64_t n, int64_t pad, int64_t slackSamples)
    {
        slack = slackSamples;
        size = n + 2 * pad;
        buffer.assign ((size_t) (size + 2 * slack), 0.0);
        if (n > 0)
            std::copy (x, x + n, buffer.begin() + (ptrdiff_t) (slack + pad));
    }

    double levelReference (const std::vector<double>& frameRms, const std::vector<uint8_t>& pitched, const F0Config& cfg)
    {
        // mirrors f0._level_reference
        const double ref = frameRms.empty() ? 0.0 : dsp::npMax (frameRms.data(), frameRms.size());
        const int64_t n = (int64_t) frameRms.size();
        const int64_t nHeld = dsp::iroundHalfEven (cfg.refHeldS / dsp::kF0HopS);
        const int64_t nPitch = dsp::iroundHalfEven (cfg.refPitchS / dsp::kF0HopS);
        if (! (cfg.refOverDb > 0.0) || n < nHeld || nHeld < 1 || nPitch < 1)
            return ref;
        const int64_t nFall = std::max<int64_t> (0, dsp::iroundHalfEven (cfg.refFallS / dsp::kF0HopS));
        const double fall = std::pow (10.0, -cfg.refFallDb / 20.0);
        std::vector<double> a, p;                               // levels of the steady and of the steady pitched frames
        a.reserve ((size_t) n);
        p.reserve ((size_t) n);
        for (int64_t k = 0; k < n; ++k)
        {
            const double v = frameRms[(size_t) k];
            if (k >= nFall && ! (v >= frameRms[(size_t) (k - nFall)] * fall))
                continue;
            a.push_back (v);
            if (pitched[(size_t) k])
                p.push_back (v);
        }
        if ((int64_t) a.size() < nHeld || (int64_t) p.size() < nPitch)
            return ref;
        const double held = std::max (nthLargest (a, nHeld), nthLargest (p, nPitch));
        return std::min (ref, held * std::pow (10.0, cfg.refOverDb / 20.0));
    }

    int64_t holdTracked (std::vector<uint8_t>& voicedIo, const std::vector<double>& cents, const std::vector<double>& pl,
                         const std::vector<uint8_t>& open, int64_t maxGap, double stepC, double sideC, double plMean,
                         double plMin, int64_t minRun)
    {
        // mirrors f0._hold_tracked
        const std::vector<uint8_t> voiced = voicedIo;
        const int64_t n = (int64_t) voiced.size();
        int64_t prevEnd = -1;
        int64_t k = 0;
        int64_t added = 0;
        while (k < n)
        {
            if (! voiced[(size_t) k])
            {
                ++k;
                continue;
            }
            const int64_t s = k;
            while (k < n && voiced[(size_t) k])
                ++k;
            if (k - s < minRun)
                continue;
            const int64_t gap = s - prevEnd - 1;
            if (prevEnd >= 0 && 0 < gap && gap <= maxGap
                && std::fabs (cents[(size_t) prevEnd] - cents[(size_t) s]) <= sideC)
            {
                bool ok = true;
                double total = 0.0;
                for (int64_t q = prevEnd + 1; q <= s; ++q)
                {
                    if (! (std::fabs (cents[(size_t) q] - cents[(size_t) (q - 1)]) <= stepC))   // NaN fails as well
                    {
                        ok = false;
                        break;
                    }
                    if (q < s)
                    {
                        if (! open[(size_t) q] || pl[(size_t) q] < plMin)
                        {
                            ok = false;
                            break;
                        }
                        total += pl[(size_t) q];
                    }
                }
                if (ok && total >= plMean * (double) gap)
                    for (int64_t q = prevEnd + 1; q < s; ++q)
                    {
                        added += voiced[(size_t) q] ? 0 : 1;
                        voicedIo[(size_t) q] = 1;
                    }
            }
            prevEnd = k - 1;
        }
        return added;
    }
} // namespace f0detail

//==============================================================================
const char* toString (AnalysisStatus s) noexcept
{
    switch (s)
    {
        case AnalysisStatus::ok: return "ok";
        case AnalysisStatus::badLayout:
            return "audio must be (channels, n): more than 16 channels and more channels than samples";
        case AnalysisStatus::outOfMemory: return "out of memory";
        case AnalysisStatus::invalidArgument: return "invalid argument";
        case AnalysisStatus::cancelled: return "cancelled";
    }
    return "?";
}

const char* checkTrackArgs (const double* const* channels, int numChannels, int64_t numSamples, double sr, double fmin,
                            double fmax) noexcept
{
    // The Python raises for most of these (ZeroDivisionError for round (sr) == 0 or fmin == 0, ValueError for NaN or
    // a negative rate, OverflowError for an infinite one, numba's SystemError for fmin > fmax); the C++ refuses all of
    // them before any work, whatever the audio (docs/port_f0.md section 1 lists where the Python does not raise).
    if (numSamples < 0)
        return "numSamples < 0";
    if (numChannels < 0)
        return "numChannels < 0";
    if (numSamples > 0 && numChannels > 0)
    {
        if (channels == nullptr)
            return "channels is null";
        for (int c = 0; c < numChannels; ++c)
            if (channels[c] == nullptr)
                return "a channel pointer is null";
    }
    // round (sr) in [1, kMaxSampleRate]: sr > 0.5 (Python's round (0.5) is 0) and sr <= kMaxSampleRate
    if (! std::isfinite (sr) || ! (sr > 0.5) || sr > kMaxSampleRate)
        return "sr must be finite and round to 1 .. 2^31 - 1 Hz";
    if (! std::isfinite (fmin) || ! std::isfinite (fmax))
        return "fmin and fmax must be finite";
    if (! (fmin >= kMinFminHz))
        return "fmin must be >= 1 Hz";
    if (! (fmin <= fmax))
        return "fmin must be <= fmax";
    return nullptr;
}

AnalysisStatus trackF0 (const double* const* channels, int numChannels, int64_t numSamples, double sr, F0Track& out,
                        const F0Config& config, double fmin, double fmax, F0Debug* debug, const RunOptions& run) noexcept
{
    AnalysisStatus st;
    if (checkTrackArgs (channels, numChannels, numSamples, sr, fmin, fmax) != nullptr)
    {
        st = AnalysisStatus::invalidArgument;
    }
    else
    {
        try
        {
            st = trackImpl (channels, numChannels, numSamples, sr, out, config, fmin, fmax, debug, run);
        }
        catch (...)
        {
            st = AnalysisStatus::outOfMemory;
        }
    }
    if (st != AnalysisStatus::ok)
    {
        out.f0Cents.clear();
        out.voicingProb.clear();
        out.periodicity.clear();
    }
    return st;
}

} // namespace nazori::analysis
