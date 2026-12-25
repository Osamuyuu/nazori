// Pitch marks: port of proto/nazori/marks.py (see Marks.h). Each function names its Python twin; operation order as
// in the Python (MSVC /fp:precise, no FMA). numba's `2.0 ** x` (in _period_at) is ported with std::pow (2.0, x):
// numba lowers it to the OS runtime's exp2, which agrees with this build's pow to <= 1 ulp (docs/port.md); the same
// power in the plain Python of _contour_corr is the OS runtime's pow (integer lags are made from it).
#include "Marks.h"

#include "../dsp/Numeric.h"
#include "../dsp/Simd2.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <utility>

namespace nazori::analysis
{

namespace
{
    constexpr double kPi = 3.141592653589793;     // np.pi

    constexpr double kJumpCents = 400.0;          // JUMP_CENTS: adjacent frames of the track further apart: a jump
    constexpr double kJumpRatio = 1.26;           // JUMP_RATIO: ... as a ratio of two periods

    inline int64_t ifloor (double x) noexcept { return (int64_t) std::floor (x); }
    inline int64_t iceil (double x) noexcept { return (int64_t) std::ceil (x); }

    /** The span's cents contour (frames k0 ..) and the constants _period_at needs. */
    struct Contour
    {
        const double* cents = nullptr;
        int64_t n = 0, k0 = 0;
        double hopSmp = 0.0, sr = 0.0;
        double (*exp2Fn) (double) = nullptr;     // MarksDebug::exp2Override (parity only)
    };

    // mirrors marks._period_at: local period (samples) at sample position p from the span's cents contour,
    // interpolated between two frames; across a jump the nearer frame's
    double periodAt (double p, const Contour& ct) noexcept
    {
        const double u = p / ct.hopSmp - (double) ct.k0;
        double c;
        if (u <= 0.0)
        {
            c = ct.cents[0];
        }
        else if (u >= (double) (ct.n - 1))
        {
            c = ct.cents[ct.n - 1];
        }
        else
        {
            const int64_t i = ifloor (u);
            const double w = u - (double) i;
            if (std::fabs (ct.cents[i + 1] - ct.cents[i]) > kJumpCents)
                c = w < 0.5 ? ct.cents[i] : ct.cents[i + 1];
            else
                c = (1.0 - w) * ct.cents[i] + w * ct.cents[i + 1];
        }
        const double e = (c - 6900.0) / 1200.0;
        return ct.sr / (440.0 * (ct.exp2Fn != nullptr ? ct.exp2Fn (e) : std::pow (2.0, e)));
    }

    // mirrors marks._neg_extremum: sub-sample position of the most negative sample in x[lo:hi] (parabolic), or -1
    double negExtremum (const double* x, int64_t lo, int64_t hi) noexcept
    {
        if (hi - lo < 3)
            return -1.0;
        int64_t j = lo;
        for (int64_t i = lo + 1; i < hi; ++i)
            if (x[i] < x[j])
                j = i;
        if (j == lo || j == hi - 1)
            return (double) j;
        const double y0 = x[j - 1], y1 = x[j], y2 = x[j + 1];
        const double den = y0 - 2.0 * y1 + y2;
        if (den <= 0.0)
            return (double) j;
        return (double) j + 0.5 * (y0 - y2) / den;
    }

    /** The running phase of a span on padded sample indices: phi[q] for q = n - base, valid for -slack <= q < len +
        slack. q in [0, len) is exactly marks._span_marks' array; the slack (continued forwards and backwards with the
        same increments) is read only where the numba code would read outside its array. */
    struct Phase
    {
        std::vector<double> phiBuf, cosBuf, sinBuf;
        int64_t base = 0, len = 0, slack = 0;
        const double* phi() const noexcept { return phiBuf.data() + slack; }
        const double* cphi() const noexcept { return cosBuf.data() + slack; }
        const double* sphi() const noexcept { return sinBuf.data() + slack; }
    };

    struct PhaseResult
    {
        double phase = 0.0, share = 0.0;
    };

    // mirrors marks._fund_phase: phase of the fundamental at real (padded) position t and its energy share
    PhaseResult fundPhase (const double* x, double t, double T, const Phase& ph) noexcept
    {
        int64_t lo = iceil (t - T);
        int64_t hi = ifloor (t + T);
        // memory guard (never active for a track the Python handles: the slack covers every reachable index)
        lo = std::max (lo, ph.base - ph.slack);
        hi = std::min (hi, ph.base + ph.len + ph.slack - 1);
        const double* cphi = ph.cphi();
        const double* sphi = ph.sphi();
        double zr = 0.0, zi = 0.0, E = 0.0, sw = 0.0, sw2 = 0.0;
        for (int64_t n = lo; n <= hi; ++n)
        {
            const double w = 0.5 + 0.5 * std::cos (kPi * ((double) n - t) / T);
            const double v = x[n] * w;
            const int64_t q = n - ph.base;
            zr += v * cphi[q];
            zi -= v * sphi[q];
            E += v * v;
            sw += w;
            sw2 += w * w;
        }
        const double u = t - (double) ph.base;
        int64_t i = ifloor (u);
        i = std::min (std::max (i, -ph.slack), ph.len + ph.slack - 2);     // memory guard, as above
        const double fr = u - (double) i;
        const double* phi = ph.phi();
        const double phv = (1.0 - fr) * phi[i] + fr * phi[i + 1];
        const double den = E * sw * sw / (2.0 * sw2);
        const double share = den > 0.0 ? (zr * zr + zi * zi) / den : 0.0;
        return { phv + std::atan2 (zi, zr), share };
    }

    // mirrors marks._phase_target: solve fundamental phase(t) = target by Newton steps from t0 (padded positions)
    PhaseResult phaseTarget (const double* x, double t0, double target, const Contour& ct, const Phase& ph,
                             int64_t pad) noexcept
    {
        double t = t0;
        double share = 0.0;
        for (int it = 0; it < 6; ++it)
        {
            const double T = periodAt (t - (double) pad, ct);
            const auto fp = fundPhase (x, t, T, ph);
            share = fp.share;
            double d = target - fp.phase;
            d -= 2.0 * kPi * std::floor (d / (2.0 * kPi) + 0.5);     // nearest solution (arg z wraps at +-pi)
            const double dt = d / (2.0 * kPi) * T;
            t += dt;
            if (std::fabs (dt) < 1e-4)
                break;
        }
        return { t, share };
    }

    struct StepParams
    {
        double ppw = 0, search = 0, minCorr = 0, alpha = 0;
        int H = 0, iters = 0;
    };

    // mirrors marks._step: cc step, next mark after m (positions in samples of x)
    double step (const double* x, double m, double T, const StepParams& p, f0detail::RefineScratch& sc)
    {
        int64_t W = ifloor (p.ppw * T + 0.5);
        if (W < 4)
            W = 4;
        const int64_t a = ifloor (m - 0.5 * (double) W + 0.5);
        const auto r = f0detail::refine (x, 0, T, W, 1.0 + p.search, p.H, p.alpha, p.iters, 0, a, sc);
        double L = r.lag;
        if (r.r < p.minCorr || L < T / (1.0 + 2.0 * p.search) || L > T * (1.0 + 2.0 * p.search))
            L = T;
        return m + L;
    }

    // mirrors marks._step_jump: step where the track jumps from the period T to T2 within the next period: the lag
    // near the shorter or near the longer of the two, whichever the waveform repeats at better (the longer one only if
    // it is better by 0.05: two short periods repeat as well as one); neither: T
    double stepJump (const double* x, double m, double T, double T2, const StepParams& p, f0detail::RefineScratch& sc)
    {
        double L = T;
        double rb = -1.0;
        for (int q = 0; q < 2; ++q)
        {
            const double P = q == 0 ? std::min (T, T2) : std::max (T, T2);
            const int64_t W = std::max<int64_t> (4, ifloor (p.ppw * P + 0.5));
            const int64_t a = ifloor (m - 0.5 * (double) W + 0.5);
            const auto r = f0detail::refine (x, 0, P, W, 1.0 + p.search, p.H, p.alpha, p.iters, 0, a, sc);
            if (r.r < p.minCorr || r.lag < P / (1.0 + 2.0 * p.search) || r.lag > P * (1.0 + 2.0 * p.search))
                continue;
            if (rb < p.minCorr || r.r > rb + 0.05)
            {
                L = r.lag;
                rb = r.r;
            }
        }
        return m + L;
    }

    // mirrors marks._share_weight: 0 below lo, 1 above hi, linear in between (lo >= hi: always 1)
    double shareWeight (double sh, double lo, double hi) noexcept
    {
        if (hi <= lo)
            return 1.0;
        if (sh <= lo)
            return 0.0;
        if (sh >= hi)
            return 1.0;
        return (sh - lo) / (hi - lo);
    }

    struct SpanJob
    {
        const double* x = nullptr;     // padded low-passed signal (index = Python's xp index)
        const double* xr = nullptr;    // its reversed copy (Python's xr)
        int64_t pad = 0, n = 0;
        int64_t N = 0;                 // xp.size of the Python (n + 2 pad): _ncc_peak's bound
        double hopSmp = 0, sr = 0, maxT = 0;
        double cFloor = 0;             // c_floor = hz_to_cents (sr / max_T): re-marked periods stay within the padding
        StepParams sp;
        double beta = 0, shLo = 0, shHi = 0;
        const double* periodicity = nullptr;    // the track's periodicity (the anchor score)
        double (*exp2Fn) (double) = nullptr;    // MarksDebug::exp2Override (parity only)
        double (*powFn) (double, double) = nullptr;    // MarksDebug::powOverride (parity only)
        const RunOptions* run = nullptr;     // C++ only: cancel flag, polled every 16 marks
    };

    //==============================================================================
    // Jumps of the track inside a span

    // mirrors marks._ncc_lag: largest normalised correlation of x[c-h : c+h) with x[c-h+l : c+h+l) over the integer lags
    // l = lo..hi; -1: none. Two lags at once (each lane sums in the scalar order).
    double nccLag (const double* x, int64_t N, int64_t c, int64_t h, int64_t lo, int64_t hi) noexcept
    {
        double best = -1.0;
        if (c - h < 0 || lo < 1)
            return best;
        const double* xa = x + (c - h);
        const int64_t len = 2 * h;
        double ea = 0.0;
        for (int64_t i = 0; i < len; ++i)
            ea += xa[i] * xa[i];
        auto take = [&best, ea] (double s, double eb)
        {
            if (ea > 0.0 && eb > 0.0)
            {
                const double r = s / std::sqrt (ea * eb);
                if (r > best)                                  // numba's max (best, r)
                    best = r;
            }
        };
        int64_t l = lo;
        for (; l + 1 <= hi && c + h + l + 1 <= N; l += 2)
        {
            const double* xb = xa + l;
            __m128d s = _mm_setzero_pd();
            __m128d eb = _mm_setzero_pd();
            for (int64_t i = 0; i < len; ++i)
            {
                const __m128d v = _mm_loadu_pd (xb + i);
                s = _mm_add_pd (s, _mm_mul_pd (_mm_set1_pd (xa[i]), v));
                eb = _mm_add_pd (eb, _mm_mul_pd (v, v));
            }
            double ss[2], ee[2];
            _mm_storeu_pd (ss, s);
            _mm_storeu_pd (ee, eb);
            take (ss[0], ee[0]);
            take (ss[1], ee[1]);
        }
        if (l <= hi && c + h + l <= N)
        {
            const double* xb = xa + l;
            double s = 0.0, eb = 0.0;
            for (int64_t i = 0; i < len; ++i)
            {
                const double v = xb[i];
                s += xa[i] * v;
                eb += v * v;
            }
            take (s, eb);
        }
        return best;
    }

    // mirrors marks._contour_corr: mean over the frames a, a + 1, ... of the span (first frame k0) of the waveform's
    // correlation with itself one period later, for the periods cents[0 .. ln) (lags within 4 %, windows of 0.6 period
    // to both sides, centred on the frame)
    double contourCorr (const SpanJob& J, int64_t k0, int64_t a, const double* cents, int64_t ln) noexcept
    {
        double s = 0.0;
        for (int64_t i = 0; i < ln; ++i)
        {
            const double e = (cents[i] - 6900.0) / 1200.0;
            const double T = J.sr / (440.0 * (J.powFn != nullptr ? J.powFn (2.0, e) : std::pow (2.0, e)));
            const int64_t c = ifloor ((double) (k0 + a + i) * J.hopSmp - 0.5 * T + 0.5) + J.pad;
            s += nccLag (J.x, J.N, c, std::max<int64_t> (4, (int64_t) (0.6 * T)),
                         std::max<int64_t> (1, ifloor (0.96 * T)), iceil (1.04 * T));
        }
        return s / (double) ln;
    }

    // mirrors marks._continuous_contour: the span's contour (c: the track's on entry, frames k0 ..) without the jumps
    // the waveform does not need. A stretch between two jumps (or between a jump and the span's end), at most
    // jump_seg_s long, takes the line between its neighbours, if these are on one level, else the better one of the two
    // neighbours' values, wherever the waveform repeats at that period (correlation >= 0.5) at most jump_margin less
    // well than at the tracked one; a spike of up to jump_spike frames between neighbours on one level already with a
    // correlation of min_corr. The shortest stretch first (then the first in time); every stretch is tried once. C++
    // only: returns early (c incomplete) when J.run's cancel flag reads true. Returns the stretches it replaced.
    int64_t continuousContour (const SpanJob& J, int64_t k0, const MarkConfig& cfg, std::vector<double>& c)
    {
        const auto n = (int64_t) c.size();
        int64_t bridged = 0;
        const double seg = cfg.jumpSegS * J.sr / J.hopSmp + 1e-6;
        const int64_t nMax = std::max<int64_t> (cfg.jumpSpike, seg < 9.0e18 ? (int64_t) seg
                                                                            : std::numeric_limits<int64_t>::max());
        std::set<std::pair<int64_t, int64_t>> tried;
        std::vector<std::pair<int64_t, int64_t>> segs;         // (length, start) of the stretches between the jumps
        std::vector<double> cand[2];
        for (;;)
        {
            segs.clear();
            int64_t start = 0;
            for (int64_t i = 1; i < n; ++i)
                if (std::fabs (c[(size_t) i] - c[(size_t) i - 1]) > kJumpCents)
                {
                    segs.emplace_back (i - start, start);
                    start = i;
                }
            if (segs.empty())
                return bridged;
            segs.emplace_back (n - start, start);
            std::sort (segs.begin(), segs.end());
            bool changed = false;
            for (const auto& [ln, a] : segs)
            {
                if (ln > nMax || J.run->isCancelled())
                    return bridged;
                if (! tried.emplace (ln, a).second)
                    continue;
                const bool hasL = a > 0, hasR = a + ln < n;
                const double left = hasL ? c[(size_t) a - 1] : 0.0;
                const double right = hasR ? c[(size_t) (a + ln)] : 0.0;
                const bool level = hasL && hasR && std::fabs (left - right) <= kJumpCents;
                int nc = 0;
                if (level)
                {
                    cand[0].resize ((size_t) ln);
                    for (int64_t i = 0; i < ln; ++i)
                        cand[0][(size_t) i] = left + (right - left) * (double) (i + 1) / ((double) ln + 1.0);
                    nc = 1;
                }
                else
                {
                    if (hasL)
                        cand[nc++].assign ((size_t) ln, left);
                    if (hasR)
                        cand[nc++].assign ((size_t) ln, right);
                }
                double r[2] = { 0.0, 0.0 };
                for (int k = 0; k < nc; ++k)
                    r[k] = contourCorr (J, k0, a, cand[k].data(), ln);
                const int k = nc == 2 && r[1] > r[0] ? 1 : 0;
                const double own = contourCorr (J, k0, a, c.data() + a, ln);
                if (r[k] >= std::max (0.5, own - cfg.jumpMargin)
                    || (level && ln <= cfg.jumpSpike && r[k] >= cfg.minCorr))
                {
                    std::copy (cand[k].begin(), cand[k].end(), c.begin() + (ptrdiff_t) a);
                    ++bridged;
                    changed = true;
                    break;
                }
            }
            if (! changed)
                return bridged;
        }
    }

    // mirrors marks._span_marks: marks of one voiced span [s0, s1] (unpadded), anchored near frame kA. Over a jump of the
    // track (JUMP_RATIO): stepJump, no pull at this mark and the next, and the fundamental's phase at that next one is
    // the new reference. C++ only: stops early (incomplete marks) when J.run's cancel flag reads true; the caller then
    // returns AnalysisStatus::cancelled.
    double spanMarks (const SpanJob& J, double s0, double s1, const Contour& ct, int64_t kA, Phase& ph,
                      f0detail::RefineScratch& sc, std::vector<double>& out)
    {
        const double sr = J.sr;
        const int64_t pad = J.pad;
        // running phase over the span (+ margin) from the F0 contour, on padded indices [base, base + len)
        const int64_t margin = (int64_t) (3.0 * J.maxT) + 8;
        ph.base = ifloor (s0) - margin + pad;
        ph.len = iceil (s1) + margin + pad - ph.base + 2;
        ph.slack = (int64_t) (3.0 * J.maxT) + 64;
        const size_t total = (size_t) (ph.len + 2 * ph.slack);
        ph.phiBuf.resize (total);
        ph.cosBuf.resize (total);
        ph.sinBuf.resize (total);
        {
            double* phi = ph.phiBuf.data() + ph.slack;
            double* cphi = ph.cosBuf.data() + ph.slack;
            double* sphi = ph.sinBuf.data() + ph.slack;
            double acc = 0.0;
            for (int64_t q = 0; q < ph.len + ph.slack; ++q)
            {
                const int64_t p = ph.base + q - pad;
                const double f = sr / periodAt ((double) p, ct);
                phi[q] = acc;
                acc += 2.0 * kPi * f / sr;
                cphi[q] = std::cos (phi[q]);
                sphi[q] = std::sin (phi[q]);
            }
            acc = 0.0;
            for (int64_t q = -1; q >= -ph.slack; --q)        // slack before base (outside the Python's array)
            {
                const int64_t p = ph.base + q - pad;
                const double f = sr / periodAt ((double) p, ct);
                acc -= 2.0 * kPi * f / sr;
                phi[q] = acc;
                cphi[q] = std::cos (phi[q]);
                sphi[q] = std::sin (phi[q]);
            }
        }
        const double* x = J.x;
        // a cap on the marks per direction that the algorithm cannot reach (every step is >= 0.5 T >= 2 samples);
        // it only rules out an endless loop on absurd input
        const int64_t cap = (int64_t) (s1 - s0) + 16;
        // anchor: most negative sample within one period around the frame centre
        const double cA = (double) kA * J.hopSmp;
        double T = periodAt (cA, ct);
        const int64_t lo = ifloor (cA - 0.5 * T) + pad;
        const int64_t hi = iceil (cA + 0.5 * T) + 1 + pad;
        double m0 = negExtremum (x, lo, hi) - (double) pad;
        if (m0 < s0 || m0 > s1)
            m0 = std::min (std::max (cA, s0), s1);
        out.push_back (m0);
        const double phA = fundPhase (x, m0 + (double) pad, T, ph).phase;
        // right
        double m = m0;
        int64_t kk = 0;
        double ph0 = phA;
        int hold = 0;                           // marks left without pull after a jump
        for (int64_t count = 0; count < cap; ++count)
        {
            if ((count & 15) == 15 && J.run->isCancelled())
                return m0;
            T = periodAt (m, ct);
            const double T2 = periodAt (m + T, ct);
            double nxt;
            if (std::max (T, T2) > kJumpRatio * std::min (T, T2))
            {
                nxt = stepJump (x, m + (double) pad, T, T2, J.sp, sc) - (double) pad;
                hold = 2;
            }
            else
                nxt = step (x, m + (double) pad, T, J.sp, sc) - (double) pad;
            ++kk;
            if (hold > 0)
            {
                --hold;
                if (hold == 0 && nxt <= s1)
                    ph0 = fundPhase (x, nxt + (double) pad, periodAt (nxt, ct), ph).phase - 2.0 * kPi * (double) kk;
            }
            else if (J.beta > 0.0)
            {
                const auto pt = phaseTarget (x, nxt + (double) pad, ph0 + 2.0 * kPi * (double) kk, ct, ph, pad);
                const double tp = pt.phase - (double) pad;
                const double b = J.beta * shareWeight (pt.share, J.shLo, J.shHi);
                if (std::fabs (tp - nxt) < 0.5 * T && b > 0.0)
                    nxt = (1.0 - b) * nxt + b * tp;
            }
            if (nxt > s1 || nxt <= m)
                break;
            out.push_back (nxt);
            m = nxt;
        }
        // left (cc on the reversed signal: position p -> n - 1 - p in the unpadded frame)
        m = m0;
        const double N = (double) (J.n - 1);
        kk = 0;
        ph0 = phA;
        hold = 0;
        for (int64_t count = 0; count < cap; ++count)
        {
            if ((count & 15) == 15 && J.run->isCancelled())
                return m0;
            T = periodAt (m, ct);
            const double T2 = periodAt (m - T, ct);
            const double mr = (N - m) + (double) pad;
            double nr;
            if (std::max (T, T2) > kJumpRatio * std::min (T, T2))
            {
                nr = stepJump (J.xr, mr, T, T2, J.sp, sc) - (double) pad;
                hold = 2;
            }
            else
                nr = step (J.xr, mr, T, J.sp, sc) - (double) pad;
            double nxt = N - nr;
            --kk;
            if (hold > 0)
            {
                --hold;
                if (hold == 0 && nxt >= s0)
                    ph0 = fundPhase (x, nxt + (double) pad, periodAt (nxt, ct), ph).phase - 2.0 * kPi * (double) kk;
            }
            else if (J.beta > 0.0)
            {
                const auto pt = phaseTarget (x, nxt + (double) pad, ph0 + 2.0 * kPi * (double) kk, ct, ph, pad);
                const double tp = pt.phase - (double) pad;
                const double b = J.beta * shareWeight (pt.share, J.shLo, J.shHi);
                if (std::fabs (tp - nxt) < 0.5 * T && b > 0.0)
                    nxt = (1.0 - b) * nxt + b * tp;
            }
            if (nxt < s0 || nxt >= m)
                break;
            out.push_back (nxt);
            m = nxt;
        }
        return m0;
    }

    struct SpanScratch
    {
        f0detail::RefineScratch sc;
        Phase ph;
        std::vector<double> score, seg;
    };

    // mirrors marks._mark_span: the marks (unsorted, in _span_marks' order) of the voiced span of frames k0..k1 with
    // the span's contour cents[0 .. k1 - k0] (_continuous_contour's, or the lowered copy of the period check); the
    // anchor frame and mark through kA / m0. The anchor-score window, at most T / 2 + 1 samples around a frame centre <= n (+ 1e-9
    // hop) with T <= max_T (the track's longest period; a lowered contour stays above c_floor), lies inside the
    // padded signal, as in the Python (every voiced frame lies inside the audio: checkMarksArgs).
    void markSpan (const SpanJob& J, int64_t k0, int64_t k1, const double* cents, SpanScratch& s,
                   std::vector<double>& out, int64_t& kA, double& m0)
    {
        const double hopSmp = J.hopSmp, srF = J.sr;
        const int64_t pad = J.pad;
        const double s0 = std::max (0.0, ((double) k0 - 0.5) * hopSmp);
        const double s1 = std::min ((double) J.n - 1.0, ((double) k1 + 0.5) * hopSmp);
        Contour ct;
        ct.cents = cents;
        ct.n = k1 - k0 + 1;
        ct.k0 = k0;
        ct.hopSmp = hopSmp;
        ct.sr = srF;
        ct.exp2Fn = J.exp2Fn;
        // anchor frame: highest periodicity * RMS (one period around the frame centre)
        s.score.assign ((size_t) ct.n, 0.0);
        for (int64_t i = 0; i < ct.n; ++i)
        {
            const int64_t k = k0 + i;
            const double T = srF / dsp::centsToHz (ct.cents[i]);
            const int64_t c = dsp::iroundHalfEven ((double) k * hopSmp) + pad;     // Python round()
            const int64_t hT = (int64_t) dsp::pyFloorDiv (T, 2.0);               // int(T // 2)
            const double* sp = J.x + (c - hT);
            const size_t len = (size_t) (2 * hT + 1);
            const double mean = dsp::npMean (sp, len);
            s.seg.resize (len);
            for (size_t q = 0; q < len; ++q)
            {
                const double d = sp[q] - mean;
                s.seg[q] = d * d;
            }
            s.score[(size_t) i] = J.periodicity[(size_t) k] * std::sqrt (dsp::npMean (s.seg.data(), len));
        }
        kA = k0 + (int64_t) dsp::npArgmax (s.score.data(), s.score.size());
        out.clear();
        m0 = spanMarks (J, s0, s1, ct, kA, s.ph, s.sc, out);
    }

    //==============================================================================
    // Period check (Iteration 2b)

    /** 1200 log2 (k) as numpy gives it for an integer k: log2 is bit for bit with numpy (docs/port.md); 3 is pinned to
        the constant f0._harm uses. */
    double centsOfMultiple (int64_t k) noexcept
    {
        return 1200.0 * (k == 3 ? 1.584962500721156 : std::log2 ((double) k));
    }

    // mirrors marks._ncc_peak (render._ncc_peak's measure): the largest normalised uncentred correlation of
    // x[m0 - h, m0 + h) with the same window shifted by each integer lag in [max (1, floor (lag) - 1), ceil (lag) + 1]
    // whose window ends inside x[0, N) and has energy, with a parabolic peak value; -2 where nothing is computable.
    // ea: the sum of squares of x[m0 - h, m0 + h) (the same for every lag; the caller computes it once per mark, in the
    // Python's order, after the same bounds check).
    double nccPeak (const double* x, int64_t N, int64_t m0, int64_t h, double lag, double ea) noexcept
    {
        int64_t lo = (int64_t) std::floor (lag) - 1;
        const int64_t hi = (int64_t) std::ceil (lag) + 1;
        if (lo < 1)
            lo = 1;
        if (hi < lo || m0 - h < 0 || m0 + h > N)
            return -2.0;
        const int64_t nl = hi - lo + 1;          // 4 at most (ceil - floor <= 1)
        double r[4] = { -2.0, -2.0, -2.0, -2.0 };
        const double* xa = x + (m0 - h);
        const int64_t len = 2 * h;
        for (int64_t li = 0; li < nl && li < 4; ++li)
        {
            const int64_t lg = lo + li;
            if (m0 + lg + h > N)
                continue;
            const double* xb = x + (m0 + lg - h);
            double num = 0.0, eb = 0.0;
            for (int64_t m = 0; m < len; ++m)
            {
                const double v = xb[m];
                num += xa[m] * v;
                eb += v * v;
            }
            if (ea > 0.0 && eb > 0.0)
                r[li] = num / std::sqrt (ea * eb);
        }
        int64_t k = 0;
        for (int64_t i = 1; i < nl && i < 4; ++i)
            if (r[i] > r[k])
                k = i;
        double best = r[k];
        if (best <= -2.0)
            return -2.0;
        if (0 < k && k < nl - 1 && r[k - 1] > -2.0 && r[k + 1] > -2.0)
        {
            const double den = r[k - 1] - 2.0 * r[k] + r[k + 1];
            if (den < 0.0)
            {
                double fr = 0.5 * (r[k - 1] - r[k + 1]) / den;
                if (fr > 0.5)
                    fr = 0.5;
                if (fr < -0.5)
                    fr = -0.5;
                best = r[k] - 0.25 * (r[k - 1] - r[k + 1]) * fr;
            }
        }
        return 1.0 < best ? 1.0 : best;           // min (best, 1.0)
    }

    // mirrors marks._period_flags: per mark i of one span (a = the sorted marks + pad, na of them): does the
    // waveform repeat at k mark gaps but at no shorter number of gaps? (flag, valid) per mark; the last k marks are not
    // valid. False when cancelled (the arrays are then incomplete).
    bool periodFlags (const SpanJob& J, const double* a, int64_t na, int64_t k, double rMin, double ratio, double r1Max,
                      std::vector<uint8_t>& flag, std::vector<uint8_t>& valid)
    {
        flag.assign ((size_t) std::max<int64_t> (na, 0), 0);
        valid.assign ((size_t) std::max<int64_t> (na, 0), 0);
        std::vector<double> rj ((size_t) k + 1, 0.0);
        const double* x = J.x;
        for (int64_t i = 0; i < na - k; ++i)
        {
            if ((i & 63) == 63 && J.run->isCancelled())
                return false;
            const int64_t h = (int64_t) std::floor (0.5 * (a[i + k] - a[i]) + 0.5);
            if (h < 2)
                continue;
            const int64_t m0 = (int64_t) std::floor (a[i] + 0.5);
            if (m0 - h < 0 || m0 + h > J.N)
                continue;                          // every r_j would be -2: not valid
            double ea = 0.0;
            for (int64_t m = -h; m < h; ++m)
                ea += x[m0 + m] * x[m0 + m];
            bool ok = true;
            for (int64_t j = 1; j <= k; ++j)
            {
                rj[(size_t) j] = nccPeak (x, J.N, m0, h, a[i + j] - a[i], ea);
                if (rj[(size_t) j] <= -2.0)
                {
                    ok = false;                    // the Python computes the other r_j too; none is used then
                    break;
                }
            }
            if (! ok)
                continue;
            valid[(size_t) i] = 1;
            if (rj[(size_t) k] < rMin || rj[1] >= r1Max)
                continue;
            bool f = true;
            for (int64_t j = 1; j < k; ++j)
                if (! (1.0 - rj[(size_t) k] < ratio * (1.0 - rj[(size_t) j])))
                    f = false;
            flag[(size_t) i] = f ? 1 : 0;
        }
        return true;
    }

    // mirrors marks._flag_runs: the majority-smoothed flag (share of flagged among the valid marks within +-w >= 0.5,
    // at least 3 valid) and its runs [p, q) of >= minLen marks
    void flagRuns (const std::vector<uint8_t>& flag, const std::vector<uint8_t>& valid, int64_t minLen, int64_t w,
                   std::vector<std::pair<int64_t, int64_t>>& runs)
    {
        runs.clear();
        const auto n = (int64_t) flag.size();
        std::vector<int64_t> cf ((size_t) n + 1, 0), cv ((size_t) n + 1, 0);
        for (int64_t i = 0; i < n; ++i)
        {
            cf[(size_t) i + 1] = cf[(size_t) i] + ((flag[(size_t) i] != 0 && valid[(size_t) i] != 0) ? 1 : 0);
            cv[(size_t) i + 1] = cv[(size_t) i] + (valid[(size_t) i] != 0 ? 1 : 0);
        }
        bool prev = false;
        int64_t start = 0;
        for (int64_t i = 0; i <= n; ++i)
        {
            bool sm = false;
            if (i < n)
            {
                const int64_t lo = std::max<int64_t> (0, i - w), hi = std::min<int64_t> (n, i + w + 1);
                const int64_t nv = cv[(size_t) hi] - cv[(size_t) lo];
                sm = nv >= 3 && 2 * (cf[(size_t) hi] - cf[(size_t) lo]) >= nv;
            }
            if (sm && ! prev)
                start = i;
            else if (! sm && prev && i - start >= minLen)
                runs.emplace_back (start, i);
            prev = sm;
        }
    }

    struct PcRun
    {
        int64_t b0 = 0, b1 = 0, k = 0;     // marks [b0, b1) of the sorted span marks follow 1/k of the period
    };

    struct PcFlags
    {
        int64_t k = 0;
        std::vector<uint8_t> flag, valid;
    };

    // mirrors marks._period_runs: the runs [(b0, b1, k)] of the sorted span marks ms (unpadded) that follow 1/k of the
    // waveform's period (>= pc_min_run marks and >= pc_min_run_s long), k in pc_ks order, and the per-mark (flag,
    // valid) arrays per k (the Python's dict: the last entry of a k wins). False when cancelled.
    bool periodRuns (const SpanJob& J, const std::vector<double>& ms, const MarkConfig& cfg, std::vector<PcRun>& out,
                     std::vector<PcFlags>* flags)
    {
        out.clear();
        if (flags != nullptr)
            flags->clear();
        const auto na = (int64_t) ms.size();
        std::vector<double> a ((size_t) na);
        for (int64_t i = 0; i < na; ++i)
            a[(size_t) i] = ms[(size_t) i] + (double) J.pad;          // ms + pad
        std::vector<std::pair<int64_t, int64_t>> runs;
        PcFlags f;
        for (const int kk : cfg.pcKs)
        {
            const auto k = (int64_t) kk;
            if (k < 1 || na < (int64_t) cfg.pcMinRun + k)
                continue;
            f.k = k;
            if (! periodFlags (J, a.data(), na, k, cfg.pcRMin, cfg.pcRatio, cfg.pcR1Max, f.flag, f.valid))
                return false;
            flagRuns (f.flag, f.valid, (int64_t) cfg.pcMinRun, 3, runs);
            for (const auto& [b0, b1] : runs)
                if (ms[(size_t) b1 - 1] - ms[(size_t) b0] >= cfg.pcMinRunS * J.sr)
                    out.push_back ({ b0, b1, k });
            if (flags != nullptr)
                flags->push_back (f);
        }
        return true;
    }

    /** Per-span results of the period check. */
    struct PcSpan
    {
        bool checked = false, kept = false;
        int64_t runs = 0, stretches = 0;
        std::vector<PeriodFix> fixes;
    };

    // mirrors marks._period_fix_span: the period check of one span. m: the span's marks (_mark_span's order); on
    // return the sorted marks the span keeps (the second marking if it validated). cents: the span's contour. False
    // when cancelled.
    bool periodFixSpan (const SpanJob& J, int64_t k0, int64_t k1, const double* cents, const MarkConfig& cfg,
                        SpanScratch& s, std::vector<double>& m, PcSpan& res)
    {
        std::vector<double> ms = m;
        dsp::npSort (ms.data(), ms.size());                           // np.sort (m)
        m = ms;                                                       // rejected: the sorted marks (as the Python)
        std::vector<PcRun> runs;
        std::vector<PcFlags> flags;
        if (! periodRuns (J, ms, cfg, runs, &flags))
            return false;
        res.runs = (int64_t) runs.size();
        if (runs.empty())
            return true;
        const int64_t nF = k1 - k0 + 1;
        const double hopSmp = J.hopSmp;
        std::vector<double> c2 (cents, cents + nF);
        struct Stretch { int64_t fLo, fHi, k; };
        std::vector<Stretch> stretches;
        std::vector<double> tmp;
        for (const auto& run : runs)
        {
            const int64_t k = run.k;
            int64_t fLo = std::min (nF - 1, std::max<int64_t> (0, (int64_t) std::floor (ms[(size_t) run.b0] / hopSmp) - k0));
            int64_t fHi = std::min (nF - 1, std::max<int64_t> (0, (int64_t) std::ceil (ms[(size_t) run.b1 - 1] / hopSmp) - k0));
            const double cm = fHi >= fLo ? dsp::npMedian (cents + fLo, (size_t) (fHi - fLo + 1))
                                         : std::numeric_limits<double>::quiet_NaN();   // empty slice: NaN
            while (fLo > 0 && std::fabs (cents[fLo - 1] - cm) <= cfg.pcPlateauCents)
                --fLo;
            while (fHi < nF - 1 && std::fabs (cents[fHi + 1] - cm) <= cfg.pcPlateauCents)
                ++fHi;
            const double dc = centsOfMultiple (k);
            if (! (fHi >= fLo))
                continue;                                             // np.min of an empty slice raises: never here
            if (dsp::npMin (cents + fLo, (size_t) (fHi - fLo + 1)) - dc < J.cFloor)
                continue;                                             // the corrected period would exceed the padding
            bool overlaps = false;
            for (const auto& q : stretches)
                if (fLo <= q.fHi && fHi >= q.fLo)
                    overlaps = true;
            if (overlaps)
                continue;                                             // a second run on the same plateau
            const PcFlags* fk = nullptr;
            for (const auto& f : flags)
                if (f.k == k)
                    fk = &f;                                          // flags[k]: the last computation of this k
            if (fk == nullptr)
                continue;                                             // cannot happen: a run of k has its flags
            const double tLo = (double) (k0 + fLo) * hopSmp, tHi = (double) (k0 + fHi) * hopSmp;
            int64_t nSel = 0, nFlagSel = 0;
            for (size_t i = 0; i < ms.size(); ++i)
                if (fk->valid[i] != 0 && ms[i] >= tLo && ms[i] <= tHi)
                {
                    ++nSel;
                    if (fk->flag[i] != 0)
                        ++nFlagSel;
                }
            if ((double) nFlagSel < cfg.pcExtMinShare * (double) nSel)
                continue;                                             // most of the plateau is not flagged
            for (int64_t q = fLo; q <= fHi; ++q)
                c2[(size_t) q] = cents[q] - dc;
            stretches.push_back ({ fLo, fHi, k });
        }
        res.stretches = (int64_t) stretches.size();
        if (stretches.empty())
            return true;
        std::vector<double> m2;
        int64_t kA2 = 0;
        double m02 = 0.0;
        markSpan (J, k0, k1, c2.data(), s, m2, kA2, m02);
        if (J.run->isCancelled())
            return false;
        dsp::npSort (m2.data(), m2.size());
        for (const auto& st : stretches)
        {
            const double t0 = (double) (k0 + st.fLo) * hopSmp, t1 = (double) (k0 + st.fHi) * hopSmp;
            int64_t nOld = 0, nNew = 0;
            for (const double v : ms)
                nOld += (v >= t0 && v <= t1) ? 1 : 0;
            for (const double v : m2)
                nNew += (v >= t0 && v <= t1) ? 1 : 0;
            if (nOld == 0 || std::fabs ((double) (nNew * st.k) / (double) nOld - 1.0) > 0.25)
                return true;                                          // keeps the old marks
        }
        std::vector<PcRun> runs2;
        if (! periodRuns (J, m2, cfg, runs2, nullptr))
            return false;
        for (const auto& run : runs2)
            for (const auto& st : stretches)
                if (m2[(size_t) run.b0] <= (double) (k0 + st.fHi) * hopSmp
                    && m2[(size_t) run.b1 - 1] >= (double) (k0 + st.fLo) * hopSmp)
                    return true;                                      // still a flagged run there: keep the old marks
        m = std::move (m2);
        res.kept = true;
        for (const auto& st : stretches)
            res.fixes.push_back ({ (double) (k0 + st.fLo) * hopSmp / J.sr, (double) (k0 + st.fHi) * hopSmp / J.sr,
                                   st.k });
        return true;
    }

    /** Body of pitchMarksFrac (arguments checked by checkMarksArgs; may throw std::bad_alloc, the caller catches it). */
    AnalysisStatus marksImpl (const double* const* channels, int numChannels, int64_t numSamples, double srIn,
                              const F0Track& track, std::vector<double>& marks, const MarkConfig& config,
                              const RunOptions& run, MarksDebug* dbg, MarksInfo* info)
    {
        using namespace f0detail;
        marks.clear();
        auto halted = [&run]() { return run.isCancelled() ? AnalysisStatus::cancelled : AnalysisStatus::outOfMemory; };
        const int64_t sr = dsp::iroundHalfEven (srIn);
        const double srF = (double) sr;
        std::vector<double> xm;
        if (! monoChecked (channels, numChannels, numSamples, xm))
            return AnalysisStatus::badLayout;
        if (run.isCancelled())
            return AnalysisStatus::cancelled;
        normalisePeak (xm);
        const int64_t n = (int64_t) xm.size();
        const std::vector<VoicedSpan> spans = voicedSpans (track);
        if (n == 0 || spans.empty())
            return AnalysisStatus::ok;
        if (run.isCancelled())
            return AnalysisStatus::cancelled;
        const int threads = resolveThreads (run.numThreads);
        const F0Config f0cfg;                                  // f0.DEFAULT_CONFIG (_F0CFG)
        const std::vector<double> h = lowpassFir (srF, f0cfg.lpPassHz, f0cfg.lpStopHz, f0cfg.lpAttenDb);
        std::vector<double> xl ((size_t) n);
        if (! firSame (xm.data(), n, h.data(), (int64_t) h.size(), xl.data(), threads, run.cancel))
            return halted();
        const double cLo = dsp::hzToCents (20.0);
        const double cHi = dsp::hzToCents (srF / 4.0);
        const size_t nF = track.size();
        std::vector<double> centsAll (nF);
        double cMin = std::numeric_limits<double>::infinity();
        for (size_t k = 0; k < nF; ++k)
        {
            const double c = track.f0Cents[k];
            centsAll[k] = std::isnan (c) ? c : std::min (std::max (c, cLo), cHi);     // np.clip
            if (track.voiced (k) && centsAll[k] < cMin)
                cMin = centsAll[k];
        }
        const double fMin = std::max (20.0, dsp::centsToHz (cMin));
        const double maxT = srF / std::min (40.0, fMin);      // longest period in the track (at least 1/40 s)
        const int64_t pad = (int64_t) (4.0 * maxT) + 64;
        PaddedSignal xp, xr;
        const int64_t xSlack = (int64_t) (2.0 * maxT) + 64;
        xp.assign (xl.data(), n, pad, xSlack);
        if (run.isCancelled())
            return AnalysisStatus::cancelled;
        xr.buffer.assign (xp.buffer.rbegin(), xp.buffer.rend());   // xp[::-1] (the slack is symmetric)
        xr.slack = xp.slack;
        xr.size = xp.size;
        if (run.isCancelled())
            return AnalysisStatus::cancelled;
        const double hopSmp = track.hopS * srF;
        SpanJob J;
        J.x = xp.data();
        J.xr = xr.data();
        J.pad = pad;
        J.n = n;
        J.N = n + 2 * pad;                                     // xp.size
        J.hopSmp = hopSmp;
        J.sr = srF;
        J.maxT = maxT;
        J.cFloor = dsp::hzToCents (srF / maxT);                // c_floor = hz_to_cents (sr / max_T)
        J.sp.ppw = config.periodsPerWindow;
        J.sp.search = config.search;
        J.sp.minCorr = config.minCorr;
        J.sp.H = f0cfg.sincHalfWidth;
        J.sp.alpha = std::pow (f0cfg.sincGauss / (double) f0cfg.sincHalfWidth, 2.0);
        J.sp.iters = f0cfg.goldenIters;
        J.beta = config.phaseLock;
        J.shLo = config.shareLo;
        J.shHi = config.shareHi;
        J.periodicity = track.periodicity.data();
        J.exp2Fn = dbg != nullptr ? dbg->exp2Override : nullptr;
        J.powFn = dbg != nullptr ? dbg->powOverride : nullptr;
        J.run = &run;
        const int64_t nSpans = (int64_t) spans.size();
        std::vector<std::vector<double>> perSpan ((size_t) nSpans);
        std::vector<int64_t> anchorK ((size_t) nSpans, 0);
        std::vector<double> anchorM ((size_t) nSpans, 0.0);
        std::vector<int64_t> bridged ((size_t) nSpans, 0);
        std::vector<PcSpan> pc ((size_t) nSpans);
        // per span (in parallel; each span alone, in the Python's order): _continuous_contour, _mark_span, then the
        // period check
        const bool ok = parallelFor (nSpans, 1, threads, run.cancel, [&] (int64_t b, int64_t e)
        {
            SpanScratch s;
            std::vector<double> cents;
            for (int64_t si = b; si < e; ++si)
            {
                const int64_t k0 = spans[(size_t) si].k0, k1 = spans[(size_t) si].k1;
                auto& m = perSpan[(size_t) si];
                cents.assign (centsAll.begin() + (ptrdiff_t) k0, centsAll.begin() + (ptrdiff_t) (k1 + 1));
                bridged[(size_t) si] = continuousContour (J, k0, config, cents);
                if (run.isCancelled())
                    return;
                markSpan (J, k0, k1, cents.data(), s, m, anchorK[(size_t) si], anchorM[(size_t) si]);
                if (run.isCancelled())
                    return;
                if (config.periodCheck && (int64_t) m.size() >= (int64_t) config.pcMinRun + 4)
                {
                    pc[(size_t) si].checked = true;
                    if (! periodFixSpan (J, k0, k1, cents.data(), config, s, m, pc[(size_t) si]))
                        return;                                    // cancelled
                }
            }
        });
        if (! ok || run.isCancelled())
            return halted();
        if (dbg != nullptr)
        {
            for (int64_t si = 0; si < nSpans; ++si)
            {
                const auto& p = pc[(size_t) si];
                dbg->spanK0.push_back (spans[(size_t) si].k0);
                dbg->spanK1.push_back (spans[(size_t) si].k1);
                dbg->spanCount.push_back ((int64_t) perSpan[(size_t) si].size());
                dbg->pcChecked.push_back (p.checked ? 1 : 0);
                dbg->pcRuns.push_back (p.runs);
                dbg->pcStretches.push_back (p.stretches);
                dbg->pcKept.push_back (p.kept ? 1 : 0);
            }
            dbg->anchorK = anchorK;
            dbg->anchorM = anchorM;
            dbg->bridged = bridged;
        }
        if (info != nullptr)                                       // info['period_fixes'], span by span
            for (const auto& p : pc)
                info->periodFixes.insert (info->periodFixes.end(), p.fixes.begin(), p.fixes.end());
        size_t total = 0;
        for (const auto& v : perSpan)
            total += v.size();
        marks.reserve (total);
        for (const auto& v : perSpan)
            marks.insert (marks.end(), v.begin(), v.end());
        dsp::npSort (marks.data(), marks.size());
        return AnalysisStatus::ok;
    }
} // namespace

//==============================================================================
std::vector<VoicedSpan> voicedSpans (const F0Track& track)
{
    // mirrors marks.voiced_spans
    std::vector<VoicedSpan> spans;
    const int64_t n = (int64_t) track.size();
    int64_t k = 0;
    while (k < n)
    {
        if (! track.voiced ((size_t) k))
        {
            ++k;
            continue;
        }
        const int64_t s = k;
        while (k < n && track.voiced ((size_t) k))
            ++k;
        spans.push_back ({ s, k - 1 });
    }
    return spans;
}

std::vector<int64_t> roundMarks (const std::vector<double>& marksFrac)
{
    // mirrors marks.pitch_marks: np.unique (np.floor (m + 0.5).astype (np.int64)) (the input is sorted)
    std::vector<int64_t> out;
    out.reserve (marksFrac.size());
    for (const double m : marksFrac)
        out.push_back ((int64_t) std::floor (m + 0.5));
    std::sort (out.begin(), out.end());
    out.erase (std::unique (out.begin(), out.end()), out.end());
    return out;
}

const char* checkMarksArgs (const double* const* channels, int numChannels, int64_t numSamples, double sr,
                            const F0Track& track) noexcept
{
    // the audio and the rate as for trackF0 (fmin / fmax are not used by the marks: pass the defaults)
    if (const char* why = checkTrackArgs (channels, numChannels, numSamples, sr, dsp::kF0MinHz, dsp::kF0MaxHz))
        return why;
    const size_t nF = track.f0Cents.size();
    if (track.voicingProb.size() != nF || track.periodicity.size() != nF)
        return "the track's f0Cents, voicingProb and periodicity differ in length";
    const double srR = (double) dsp::iroundHalfEven (sr);
    if (! std::isfinite (track.hopS) || ! (track.hopS > 0.0) || ! std::isfinite (track.hopS * srR))
        return "the track's hopS must be finite and > 0";
    if (numSamples <= 0)
        return nullptr;                       // the Python returns no marks before it looks at the track
    // last voiced frame against the audio's last frame centre (f0._n_frames with the track's hop, in double so that
    // no conversion can overflow)
    size_t kv = nF;
    for (size_t k = nF; k-- > 0;)
        if (track.voiced (k))
        {
            kv = k;
            break;
        }
    if (kv == nF)
        return nullptr;                       // no voiced frame: no marks
    const double kLast = std::floor ((double) numSamples / srR / track.hopS + 1e-9);
    if ((double) kv > kLast)
        return "the track does not fit the audio: a voiced frame lies past the audio's end";
    return nullptr;
}

AnalysisStatus pitchMarksFrac (const double* const* channels, int numChannels, int64_t numSamples, double sr,
                               const F0Track& track, std::vector<double>& marks, const MarkConfig& config,
                               const RunOptions& run, MarksDebug* debug, MarksInfo* info) noexcept
{
    marks.clear();
    if (info != nullptr)
        info->periodFixes.clear();           // info['period_fixes'] = [] (no allocation)
    if (debug != nullptr)
    {
        const auto e2 = debug->exp2Override;
        const auto pw = debug->powOverride;
        *debug = MarksDebug();               // empty vectors: no allocation, cannot throw
        debug->exp2Override = e2;
        debug->powOverride = pw;
    }
    if (checkMarksArgs (channels, numChannels, numSamples, sr, track) != nullptr)
        return AnalysisStatus::invalidArgument;
    AnalysisStatus st;
    try
    {
        st = marksImpl (channels, numChannels, numSamples, sr, track, marks, config, run, debug, info);
    }
    catch (...)
    {
        st = AnalysisStatus::outOfMemory;
    }
    if (st != AnalysisStatus::ok)
    {
        marks.clear();
        if (info != nullptr)
            info->periodFixes.clear();
    }
    return st;
}

void foldPeriodFixes (F0Track& track, const std::vector<PeriodFix>& fixes) noexcept
{
    // mirrors marks.fold_period_fixes
    const auto n = (int64_t) track.f0Cents.size();
    if (fixes.empty() || n == 0 || ! (track.hopS > 0.0))
        return;
    for (const auto& f : fixes)
    {
        const double fa = std::floor (f.t0 / track.hopS + 0.5), fb = std::floor (f.t1 / track.hopS + 0.5);
        if (! std::isfinite (fa) || ! std::isfinite (fb) || f.k < 1)
            continue;                                           // never made by the marks (guards the conversions)
        const int64_t a = fa <= 0.0 ? 0 : (fa >= (double) n ? n : (int64_t) fa);                    // max (0, ...)
        const int64_t b = fb >= (double) (n - 1) ? n - 1 : (fb < -1.0 ? -1 : (int64_t) fb);         // min (n - 1, ...)
        if (b < a)
            continue;
        const double dc = centsOfMultiple (f.k);                // 1200 np.log2 (k)
        for (int64_t i = a; i <= b; ++i)
            track.f0Cents[(size_t) i] = track.f0Cents[(size_t) i] - dc;    // NaN (unvoiced) stays NaN
    }
}

AnalysisStatus pitchMarks (const double* const* channels, int numChannels, int64_t numSamples, double sr,
                           const F0Track& track, std::vector<int64_t>& marks, const MarkConfig& config,
                           const RunOptions& run, MarksInfo* info) noexcept
{
    marks.clear();
    if (info != nullptr)
        info->periodFixes.clear();
    if (checkMarksArgs (channels, numChannels, numSamples, sr, track) != nullptr)
        return AnalysisStatus::invalidArgument;
    try
    {
        std::vector<double> frac;
        const auto st = marksImpl (channels, numChannels, numSamples, sr, track, frac, config, run, nullptr, info);
        if (st == AnalysisStatus::ok)
            marks = roundMarks (frac);
        else if (info != nullptr)
            info->periodFixes.clear();
        return st;
    }
    catch (...)
    {
        marks.clear();
        if (info != nullptr)
            info->periodFixes.clear();
        return AnalysisStatus::outOfMemory;
    }
}

} // namespace nazori::analysis
