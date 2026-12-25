// Marks past a span's end: extend_spans of render.py and its kernels (see RenderInternal.h).
#include "RenderInternal.h"

#include <algorithm>
#include <cmath>

namespace nazori::render::detail
{

namespace
{
    /** The mono high band as the kernels here read it: x[p - x0] at the take position p, x0 <= p < x0 + N (the Python's x
        starts at 0). */
    struct Wave
    {
        const double* x;
        int64_t x0, N;
        int64_t end() const noexcept { return x0 + N; }
    };

    /** windowPower at the take position a. */
    inline void powerAt (const Wave& w, int64_t a, int64_t n, double& e, double& d) noexcept
    {
        windowPower (w.x, w.N, a - w.x0, n, e, d);
    }

    struct RepeatWork
    {
        std::vector<double> r, en;
    };

    // mirrors render._repeat_lag: the lag; r receives its correlation
    double repeatLag (const Wave& x, double m, int64_t w, int64_t lo, int64_t hi, double tol, double& rOut, RepeatWork& work)
    {
        const int64_t c = (int64_t) std::floor (m + 0.5);
        hi = std::min (hi, x.end() - w - c);
        if (c - x.x0 - w < 0 || hi < lo)
        {
            rOut = -1.0;
            return 0.0;
        }
        const int64_t K = hi - lo + 1;
        if ((int64_t) work.r.size() < K)
        {
            work.r.resize ((size_t) K);
            work.en.resize ((size_t) K);
        }
        double* const r = work.r.data();
        const double* const ref = x.x + (c - x.x0 - w);
        double ea = 0.0;
        for (int64_t i = 0; i < 2 * w; ++i)
            ea += ref[i] * ref[i];
        lagSums (ref, ref + lo, 2 * w, K, r, work.en.data());
        int64_t b = 0;
        for (int64_t k = 0; k < K; ++k)
        {
            const double eb = work.en[(size_t) k];
            r[k] = ea > 0.0 && eb > 0.0 ? r[k] / std::sqrt (ea * eb) : -1.0;
            if (r[k] > r[b])
                b = k;
        }
        if (tol > 0.0)
            for (int64_t k = 1; k < K - 1; ++k)
                if (r[k] >= r[b] - tol && r[k] >= r[k - 1] && r[k] >= r[k + 1])
                {
                    b = k;
                    break;
                }
        double f = 0.0;
        if (0 < b && b < K - 1)
        {
            const double q = r[b - 1] - 2.0 * r[b] + r[b + 1];
            if (q < 0.0)
                f = pyMax (-0.5, pyMin (0.5, 0.5 * (r[b - 1] - r[b + 1]) / q));
        }
        rOut = r[b];
        return (double) (lo + b) + f;
    }

    // mirrors render._is_attack
    bool isAttack (const Wave& x, double c, double P, double ratio) noexcept
    {
        const int64_t a = (int64_t) std::floor (c - 2.0 * P + 0.5);
        const int64_t b = (int64_t) std::floor (c + 0.5);
        const int64_t e = (int64_t) std::floor (c + 2.0 * P + 0.5);
        double e0, d0, e1, d1;
        powerAt (x, a, b - a, e0, d0);
        powerAt (x, b, e - b, e1, d1);
        return e1 * (double) (b - a) > ratio * e0 * (double) (e - b) || d1 * (double) (b - a) > ratio * d0 * (double) (e - b);
    }

    // mirrors render._is_new_burst
    bool isNewBurst (const Wave& x, double b, double P, double ratio) noexcept
    {
        const int64_t lo = (int64_t) std::floor (b - 0.5 * P + 0.5);
        const int64_t hi = (int64_t) std::floor (b + 0.5 * P + 0.5);
        const int64_t a = (int64_t) std::floor (b - 2.5 * P + 0.5);
        double e, d0, d1;
        powerAt (x, lo, hi - lo, e, d1);
        powerAt (x, a, lo - a, e, d0);
        return d1 * (double) (lo - a) > ratio * d0 * (double) (hi - lo);
    }

    // the inner function power (m, P) of render._continue_marks
    double periodPower (const Wave& x, double m, double P) noexcept
    {
        const int64_t lo = std::max (x.x0, (int64_t) std::floor (m - 0.5 * P + 0.5));
        const int64_t hi = std::min (x.end(), (int64_t) std::floor (m + 0.5 * P + 0.5));
        double s = 0.0;
        for (int64_t i = lo; i < hi; ++i)
            s += x.x[i - x.x0] * x.x[i - x.x0];
        return s / (double) std::max<int64_t> (1, hi - lo);
    }

    /** The scalar arguments of _continue_marks that are the same for every span. */
    struct ContinueRule
    {
        double maxLen = 0.0;
        int64_t maxPeriod = 0;
        double rMin = 0.0, search = 0.0, wide = 0.0, floorRatio = 0.0, burstRatio = 0.0;
    };

    // mirrors render._continue_marks: the marks after m0 into out; P becomes the last period
    void continueMarks (const Wave& x, double m0, double& P, double stop, const std::vector<double>& bursts,
                        const ContinueRule& o, std::vector<double>& out, RepeatWork& work)
    {
        out.clear();
        const size_t room = (size_t) std::max<int64_t> (0, numbaInt (o.maxLen / 4.0)) + 2;
        const double floorPower = periodPower (x, m0, P) * o.floorRatio;
        size_t z = 0;
        while (z < bursts.size() && bursts[z] <= m0)
            ++z;
        double m = m0;
        while (m - m0 < o.maxLen && out.size() < room)
        {
            double r, r2;
            double L = repeatLag (x, m, std::max<int64_t> (8, rhu (0.6 * P)),
                                  std::max<int64_t> (4, numbaInt ((1.0 - o.search) * P)),
                                  numbaInt (std::ceil ((1.0 + o.search) * P)), 0.0, r, work);
            const double L2 = repeatLag (x, m, std::max<int64_t> (8, rhu (0.9 * P)),
                                         std::max<int64_t> (4, numbaInt (0.6 * P)),
                                         std::min (numbaInt (std::ceil (o.wide * P)), o.maxPeriod), 0.08, r2, work);
            if ((r < o.rMin && r2 >= o.rMin) || r2 > r + 0.2)
            {
                L = L2;
                r = r2;
            }
            const double q = m + L;
            if (r < o.rMin || q + L > stop || periodPower (x, q, P) < floorPower)
                break;
            while (z < bursts.size() && bursts[z] < q + L && ! isNewBurst (x, bursts[z], P, o.burstRatio))
                ++z;
            if (z < bursts.size() && bursts[z] < q + L)
                break;
            out.push_back (q);
            m = q;
            P = 0.5 * P + 0.5 * L;
        }
    }

    /** np.median (np.diff (v[0 .. n - 1])). */
    double medianGap (const double* v, size_t n)
    {
        double g[3];
        for (size_t i = 0; i + 1 < n; ++i)
            g[i] = v[i + 1] - v[i];
        return dsp::npMedian (g, n - 1);
    }
} // namespace

// mirrors render.extend_spans
bool extendSpans (const double* xm, int64_t x0, int64_t N, std::vector<double>& mf,
                  std::vector<std::pair<int64_t, int64_t>>& spans, const std::vector<std::pair<double, double>>& stops,
                  const std::vector<int64_t>& bursts, double sr, const RenderOptions& opts, const PowFn& pw,
                  std::vector<Hold>& holds, int64_t& joined, int64_t& added, const analysis::RunOptions& run)
{
    const Wave x { xm, x0, N };
    std::vector<double> bf;
    for (int64_t b : bursts)
        bf.push_back ((double) b);
    const size_t S = spans.size();
    ContinueRule rule;
    rule.maxLen = opts.extMaxS * sr;
    rule.maxPeriod = numbaInt (opts.maxPeriodS * sr);
    rule.rMin = opts.extRMin;
    rule.search = opts.extSearch;
    rule.wide = opts.extWide;
    rule.floorRatio = pw (10.0, opts.extFloorDb / 10.0);
    rule.burstRatio = pw (10.0, 0.1 * opts.extBurstDb);
    const double attackRatio = pw (10.0, 0.1 * opts.extAttackDb);
    std::vector<double> firstP (S), ends (S), periods (S);      // ends: last mark as tracked, periods: after the extension
    std::vector<uint8_t> attack (S);
    std::vector<std::vector<double>> add (S);
    // the spans are independent: each one reads the marks as they came and the next span's first one
    bool ok = analysis::f0detail::parallelFor ((int64_t) S, 16, run.numThreads, run.cancel, [&] (int64_t b, int64_t e)
    {
        for (int64_t k = b; k < e; ++k)
        {
            const auto [i0, i1] = spans[(size_t) k];
            const double* sg = mf.data() + i0;
            const double Pn = medianGap (sg, (size_t) std::min<int64_t> (4, i1 - i0 + 1));
            firstP[(size_t) k] = Pn;
            attack[(size_t) k] = isAttack (x, sg[0] - 0.5 * Pn, Pn, attackRatio) ? 1 : 0;
            ends[(size_t) k] = mf[(size_t) i1];
        }
    });
    ok = ok && analysis::f0detail::parallelFor ((int64_t) S, 4, run.numThreads, run.cancel, [&] (int64_t b, int64_t e)
    {
        RepeatWork work;
        for (int64_t kk = b; kk < e; ++kk)
        {
            const size_t k = (size_t) kk;
            const auto [i0, i1] = spans[k];
            const size_t n = (size_t) std::min<int64_t> (4, i1 - i0 + 1);
            double P = medianGap (mf.data() + i1 + 1 - (int64_t) n, n);
            double stop;
            if (k + 1 == S)
                stop = (double) (x0 + N) - 1.0 + 0.4 * P;
            else                            // up to the next span's first mark, or to its first grain
                stop = mf[(size_t) spans[k + 1].first] + (attack[k + 1] ? -firstP[k + 1] : 0.4 * P);
            for (const auto& [lo, hi] : stops)
                if (hi > ends[k])
                    stop = pyMin (stop, lo);
            continueMarks (x, ends[k], P, stop, bf, rule, add[k], work);
            periods[k] = P;
        }
    });
    if (! ok)
        return false;
    std::vector<double> marks;
    std::vector<std::pair<int64_t, int64_t>> out;
    marks.reserve (mf.size());
    holds.clear();
    joined = 0;
    added = 0;
    int64_t first = 0;
    for (size_t k = 0; k < S; ++k)
    {
        const auto [i0, i1] = spans[k];
        const double P = periods[k];
        size_t nAdd = add[k].size();
        double last = nAdd > 0 ? add[k][nAdd - 1] : ends[k];
        added += (int64_t) nAdd;                                    // (every added mark lies after ends[k])
        bool fill = false;
        double nxt = 0.0;
        int64_t nGap = 1;
        if (k + 1 < S && ! attack[k + 1])
        {
            nxt = mf[(size_t) spans[k + 1].first];
            const double Pj = 0.5 * (P + firstP[k + 1]);
            fill = (nxt - last) / Pj <= opts.extJoinPeriods;
            for (size_t i = 0; fill && i < stops.size(); ++i)
                fill = ! (stops[i].second > last && stops[i].first < nxt);
            for (auto b = std::upper_bound (bf.begin(), bf.end(), last); fill && b != bf.end() && *b < nxt; ++b)
                fill = ! isNewBurst (x, *b, Pj, rule.burstRatio);
            if (fill)
            {
                if (nxt - last < 0.6 * Pj && (size_t) (i1 - i0 + 1) + nAdd > 3 && last > ends[k])
                {
                    --nAdd;                                         // the last added mark came too close to the next span
                    last = nAdd > 0 ? add[k][nAdd - 1] : ends[k];
                    --added;
                }
                nGap = std::max<int64_t> (1, rhu ((nxt - last) / Pj));
            }
        }
        marks.insert (marks.end(), mf.begin() + i0, mf.begin() + i1 + 1);
        marks.insert (marks.end(), add[k].begin(), add[k].begin() + (std::ptrdiff_t) nAdd);
        if (fill)
        {
            for (int64_t i = 1; i < nGap; ++i)
                marks.push_back (last + (nxt - last) * (double) i / (double) nGap);
            added += nGap - 1;
            ++joined;
            holds.push_back ({ ends[k], nxt, ends[k], nxt });
            continue;
        }
        if (last > ends[k])
        {
            const double u1 = k + 1 < S ? pyMin (last + P, mf[(size_t) spans[k + 1].first]) : last + P;
            holds.push_back ({ ends[k], u1, ends[k], ends[k] });
        }
        const int64_t total = (int64_t) marks.size();
        out.emplace_back (first, total - 1);
        first = total;
    }
    mf.swap (marks);
    spans.swap (out);
    return true;
}

} // namespace nazori::render::detail
