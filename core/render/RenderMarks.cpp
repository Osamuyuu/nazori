// Marks: preparation, gap repair, spans, refinement and the mark check of render.py (see RenderInternal.h).
#include "RenderInternal.h"

#include <algorithm>
#include <cmath>

namespace nazori::render::detail
{

// mirrors render._local_median_gap
std::vector<double> localMedianGap (const std::vector<double>& g, double lim)
{
    const int64_t G = (int64_t) g.size();
    std::vector<double> med ((size_t) G, kNaN);
    auto padv = [&] (int64_t i) -> double      // pad[i + 2] of the Python: g[i] if g[i] <= lim, else NaN
    {
        if (i < 0 || i >= G)
            return kNaN;
        const double v = g[(size_t) i];
        return v <= lim ? v : kNaN;
    };
    for (int64_t i = 0; i < G; ++i)
    {
        const double nb[4] = { padv (i - 2), padv (i - 1), padv (i + 1), padv (i + 2) };
        double s[4];
        int c = 0;
        for (double v : nb)
            if (std::isfinite (v))
                s[c++] = v;
        if (c < 2)
            continue;
        std::sort (s, s + c);                   // np.sort (axis 0), NaN last: the finite values come first
        const double lo = s[(c - 1) / 2];
        const double hi = s[c / 2];
        med[(size_t) i] = 0.5 * (lo + hi);
    }
    return med;
}

// mirrors render.split_spans
std::vector<std::pair<int64_t, int64_t>> splitSpans (const std::vector<double>& m, double sr, double maxPeriodS,
                                                     double splitRatio)
{
    std::vector<std::pair<int64_t, int64_t>> spans;
    const int64_t n = (int64_t) m.size();
    if (n < 3)
        return spans;
    std::vector<double> g ((size_t) n - 1);
    for (int64_t i = 0; i + 1 < n; ++i)
        g[(size_t) i] = m[(size_t) i + 1] - m[(size_t) i];
    const double lim = maxPeriodS * sr;
    const std::vector<double> med = localMedianGap (g, lim);
    int64_t i0 = 0;
    for (int64_t i = 0; i + 1 < n; ++i)
    {
        const double md = med[(size_t) i];
        const bool brk = (g[(size_t) i] > lim) || (std::isfinite (md) && (g[(size_t) i] > splitRatio * md));
        if (! brk)
            continue;
        if (i - i0 + 1 >= 3)
            spans.emplace_back (i0, i);
        i0 = i + 1;
    }
    if (n - i0 >= 3)
        spans.emplace_back (i0, n - 1);
    return spans;
}

// the voiced_frac closure of render() / octave_spans()
double VoicedFrac::operator() (double lo, double hi) const noexcept
{
    auto clampK = [this] (int64_t k) { return std::min (nvf - 1, std::max<int64_t> (0, k)); };
    int64_t k0 = clampK ((int64_t) std::ceil (lo / hopSmp));
    int64_t k1 = clampK ((int64_t) std::floor (hi / hopSmp));
    if (k1 < k0)
    {
        k0 = clampK (rhu (0.5 * (lo + hi) / hopSmp));
        k1 = k0;
    }
    int64_t cnt = 0;
    for (int64_t k = k0; k <= k1; ++k)
        cnt += vf[k] ? 1 : 0;
    return (double) cnt / (double) (k1 - k0 + 1);       // np.mean of a bool slice
}

// mirrors render.repair_mark_gaps
int64_t repairMarkGaps (std::vector<double>& m, double sr, const RenderOptions& opts, const VoicedFrac& vfrac,
                        bool integer)
{
    const int64_t n = (int64_t) m.size();
    if (n < 4)
        return 0;
    const int64_t G = n - 1;
    std::vector<double> g ((size_t) G);
    for (int64_t i = 0; i < G; ++i)
        g[(size_t) i] = m[(size_t) i + 1] - m[(size_t) i];
    const double lim = opts.maxPeriodS * sr;
    const std::vector<double> med = localMedianGap (g, lim);
    auto padv = [&] (int64_t i) -> double
    {
        if (i < 0 || i >= G)
            return kNaN;
        const double v = g[(size_t) i];
        return v <= lim ? v : kNaN;
    };
    std::vector<double> ins;
    for (int64_t i = 0; i < G; ++i)
    {
        const double md = med[(size_t) i];
        const double ratio = g[(size_t) i] / md;
        const double k = rhuD (std::isfinite (ratio) ? ratio : 0.0);
        const double nb[4] = { padv (i - 2), padv (i - 1), padv (i + 1), padv (i + 2) };
        const bool bothSides = (std::isfinite (nb[0]) || std::isfinite (nb[1])) && (std::isfinite (nb[2]) || std::isfinite (nb[3]));
        bool regular = bothSides;
        for (int t = 0; t < 4 && regular; ++t)
        {
            const double dev = std::abs (nb[t] / md - 1.0);
            if (std::isfinite (dev) && ! (dev <= 0.2))
                regular = false;
        }
        const double kk1 = std::max (k, 1.0);                   // np.maximum (k, 1.0)
        const bool cand = std::isfinite (ratio) && (ratio > opts.splitRatio) && (k >= 2.0) && (k <= 3.0) && regular
                          && (std::abs (ratio / kk1 - 1.0) <= opts.gapRepairTol) && (g[(size_t) i] / kk1 <= lim);
        if (! cand)
            continue;
        if (vfrac.valid() && vfrac (m[(size_t) i], m[(size_t) i + 1]) < 0.5)
            continue;
        const int64_t kk = (int64_t) k;
        for (int64_t j = 1; j < kk; ++j)
        {
            const double v = m[(size_t) i] + (double) j * g[(size_t) i] / (double) kk;
            ins.push_back (integer ? rhuD (v) : v);
        }
    }
    if (ins.empty())
        return 0;
    const int64_t nIns = (int64_t) ins.size();
    m.insert (m.end(), ins.begin(), ins.end());
    std::sort (m.begin(), m.end());
    return nIns;
}

// mirrors render._flag_runs
std::vector<std::pair<int64_t, int64_t>> flagRuns (const std::vector<uint8_t>& flag, const std::vector<uint8_t>& valid,
                                                   int64_t minLen, int64_t w)
{
    const int64_t n = (int64_t) flag.size();
    std::vector<int64_t> cf ((size_t) n + 1, 0), cv ((size_t) n + 1, 0);
    for (int64_t i = 0; i < n; ++i)
    {
        cf[(size_t) i + 1] = cf[(size_t) i] + ((flag[(size_t) i] && valid[(size_t) i]) ? 1 : 0);
        cv[(size_t) i + 1] = cv[(size_t) i] + (valid[(size_t) i] ? 1 : 0);
    }
    std::vector<std::pair<int64_t, int64_t>> runs;
    int64_t start = -1;
    for (int64_t i = 0; i <= n; ++i)
    {
        bool sm = false;
        if (i < n)
        {
            const int64_t a = std::max<int64_t> (0, i - w);
            const int64_t b = std::min<int64_t> (n, i + w + 1);
            const int64_t nv = cv[(size_t) b] - cv[(size_t) a];
            sm = (nv >= 3) && (2 * (cf[(size_t) b] - cf[(size_t) a]) >= nv);
        }
        if (sm && start < 0)
            start = i;
        else if (! sm && start >= 0)
        {
            if (i - start >= minLen)
                runs.emplace_back (start, i);
            start = -1;
        }
    }
    return runs;
}

// mirrors render._half_runs
std::vector<HalfRun> halfRuns (const double* a, int64_t K1, const std::vector<uint8_t>& fh,
                               const std::vector<uint8_t>& valid, const RenderOptions& opts)
{
    std::vector<double> g ((size_t) std::max<int64_t> (K1 - 1, 0));
    for (int64_t i = 0; i + 1 < K1; ++i)
        g[(size_t) i] = a[i + 1] - a[i];
    std::vector<HalfRun> out;
    for (auto [b0, b1] : flagRuns (fh, valid, opts.checkMinRun))
    {
        const int64_t e = std::min (std::max (b0 + 1, b1 - 1), (int64_t) g.size());   // the slice, clipped as Python's
        const double med = dsp::npMedian (g.data() + b0, (size_t) std::max<int64_t> (e - b0, 0));
        while (b0 > 0 && g[(size_t) b0 - 1] < 1.5 * med)
            --b0;
        while (b1 < K1 && g[(size_t) b1 - 1] < 1.5 * med)
            ++b1;
        int64_t nv = 0, nf = 0;
        for (int64_t i = b0; i < b1; ++i)
        {
            nv += valid[(size_t) i] ? 1 : 0;
            nf += (fh[(size_t) i] && valid[(size_t) i]) ? 1 : 0;
        }
        if (opts.halfExtMinShare > 0.0 && nv > 0 && (double) nf < opts.halfExtMinShare * (double) nv)
            continue;
        bool dup = false;
        for (const HalfRun& r : out)
            if (b0 == r.b0 && b1 == r.b1)
                dup = true;
        if (! dup)
            out.push_back ({ b0, b1, med });
    }
    return out;
}

// the per-mark rules of render.check_span_marks
void markFlags (const std::vector<double>& r1, const std::vector<double>& r2, const std::vector<double>& rh,
                const RenderOptions& opts, std::vector<uint8_t>& valid, std::vector<uint8_t>& fh,
                std::vector<uint8_t>& fd, std::vector<uint8_t>* fx)
{
    const size_t n = r1.size();
    valid.assign (n, 0);
    fh.assign (n, 0);
    fd.assign (n, 0);
    if (fx != nullptr)
        fx->assign (n, 0);
    for (size_t i = 0; i < n; ++i)
    {
        const bool v = std::isfinite (r1[i]) && std::isfinite (r2[i]);
        valid[i] = v ? 1 : 0;
        if (! v)
            continue;
        fh[i] = (r1[i] < opts.halfR1Max) && (r2[i] > opts.halfR2Min) && ((1.0 - r2[i]) < opts.halfRatio * (1.0 - r1[i]));
        fd[i] = std::isfinite (rh[i]) && (rh[i] > opts.dblRhMin) && ((1.0 - rh[i]) <= opts.dblRatio * (1.0 - r1[i]));
        if (fx != nullptr)
            (*fx)[i] = (r1[i] < opts.noperMax) && (r2[i] < opts.noperMax);
    }
}

// mirrors render.check_span_marks
MarkStatus checkSpanMarks (const double* xm, int64_t N, const double* a, int64_t K1, const RenderOptions& opts,
                           std::vector<uint8_t>& keep, std::string& reason)
{
    keep.assign ((size_t) K1, 1);
    reason.clear();
    if (K1 < opts.checkMinMarks)
        return MarkStatus::ok;
    std::vector<double> r1, r2, rh;
    markPeriodicity (xm, N, a, K1, r1, r2, rh);
    std::vector<uint8_t> valid, fh, fd, fx;
    markFlags (r1, r2, rh, opts, valid, fh, fd, &fx);
    if (! flagRuns (fd, valid, opts.checkMinRun).empty())
    {
        reason = "double-period marks";
        return MarkStatus::suspect;
    }
    if (opts.noperCheck && ! flagRuns (fx, valid, std::max (8, opts.checkMinRun)).empty())
    {
        reason = "no periodicity at the mark spacing";
        return MarkStatus::suspect;
    }
    const std::vector<HalfRun> hr = halfRuns (a, K1, fh, valid, opts);
    if (hr.empty())
        return MarkStatus::ok;
    std::vector<std::pair<double, double>> regions;
    std::vector<double> sq;
    for (const HalfRun& run : hr)
    {
        regions.emplace_back (a[run.b0] - 8.0 * run.med, a[run.b1 - 1] + 8.0 * run.med);
        const int64_t w = std::max<int64_t> (1, rhu (0.25 * run.med));
        double en[2] = { 0.0, 0.0 };
        for (int64_t i = run.b0; i < run.b1; ++i)
        {
            const int64_t c = rhu (a[i]);
            const int64_t s0 = std::max<int64_t> (0, c - w);
            const int64_t s1 = std::min<int64_t> (N, c + w + 1);
            double e = 0.0;
            if (s1 > s0)
            {
                sq.resize ((size_t) (s1 - s0));
                for (int64_t k = s0; k < s1; ++k)
                    sq[(size_t) (k - s0)] = xm[k] * xm[k];
                e = dsp::npSum (sq.data(), sq.size());
            }
            en[(i - run.b0) % 2] += e;
        }
        const int par = en[0] >= en[1] ? 0 : 1;
        for (int64_t i = run.b0; i < run.b1; ++i)
            if ((i - run.b0) % 2 != par)
                keep[(size_t) i] = 0;
    }
    std::vector<double> an;
    for (int64_t i = 0; i < K1; ++i)
        if (keep[(size_t) i])
            an.push_back (a[i]);
    auto suspectAll = [&] (const char* why)
    {
        keep.assign ((size_t) K1, 1);
        reason = why;
        return MarkStatus::suspect;
    };
    if (an.size() < 4)
        return suspectAll ("half-period marks, too few left");
    const int64_t ng = (int64_t) an.size() - 1;
    std::vector<double> gn ((size_t) ng);
    for (int64_t i = 0; i < ng; ++i)
        gn[(size_t) i] = an[(size_t) i + 1] - an[(size_t) i];
    std::vector<double> nb;
    for (int64_t i = 0; i < ng; ++i)
    {
        bool inRegion = false;
        for (const auto& [lo, hi] : regions)
            if ((lo <= an[(size_t) i] && an[(size_t) i] <= hi) || (lo <= an[(size_t) i + 1] && an[(size_t) i + 1] <= hi))
            {
                inRegion = true;
                break;
            }
        if (! inRegion)
            continue;
        nb.clear();
        for (int64_t k = std::max<int64_t> (0, i - 3); k < i; ++k)
            nb.push_back (gn[(size_t) k]);
        for (int64_t k = i + 1; k < std::min<int64_t> (ng, i + 4); ++k)
            nb.push_back (gn[(size_t) k]);
        if (nb.size() >= 2)
        {
            const double m = dsp::npMedian (nb.data(), nb.size());
            if (! (0.7 * m <= gn[(size_t) i] && gn[(size_t) i] <= 1.4 * m))
                return suspectAll ("half-period marks, irregular after repair");
        }
    }
    std::vector<double> r1n, r2n, rhn;
    markPeriodicity (xm, N, an.data(), (int64_t) an.size(), r1n, r2n, rhn);
    std::vector<uint8_t> vn, fhn, fdn;
    markFlags (r1n, r2n, rhn, opts, vn, fhn, fdn, nullptr);
    if (! flagRuns (fhn, vn, opts.checkMinRun).empty() || ! flagRuns (fdn, vn, opts.checkMinRun).empty())
        return suspectAll ("half-period marks, repair did not validate");
    reason = "half-period marks";
    return MarkStatus::fixed;
}

// the marks and spans as render() and octave_spans() prepare them
bool prepareMarks (const RenderInput& in, const double* xm, int64_t n, double sr, const RenderOptions& opts,
                   const VoicedFrac& vfrac, PreparedMarks& pm, const analysis::RunOptions& run)
{
    const bool fracIn = in.fractionalMarks;
    // a region render (RenderInput::TakeAxes): the refined marks and the F0 frame of a mark as the take's full render
    // computes them (the refinement itself reads xm at this input's samples)
    const double shift = in.takeAxes.outTime != nullptr ? (double) in.takeAxes.sampleStart : 0.0;
    const int64_t frame0 = shift > 0.0 && vfrac.valid() ? rhu (shift / vfrac.hopSmp) : 0;
    std::vector<double> mk;
    mk.reserve ((size_t) std::max<int64_t> (in.numMarks, 0));
    for (int64_t i = 0; i < in.numMarks; ++i)
        if (std::isfinite (in.marks[i]))
            mk.push_back (in.marks[i]);
    std::sort (mk.begin(), mk.end());
    mk.erase (std::unique (mk.begin(), mk.end()), mk.end());                  // np.unique
    mk.erase (std::remove_if (mk.begin(), mk.end(), [n] (double v) { return ! (v >= 0.0 && v < (double) n); }),
              mk.end());
    if (! fracIn)
    {
        for (double& v : mk)
            v = std::floor (v);
        mk.erase (std::unique (mk.begin(), mk.end()), mk.end());              // np.unique (np.floor (mk))
    }
    pm.nInserted = repairMarkGaps (mk, sr, opts, vfrac, ! fracIn);
    std::vector<std::pair<int64_t, int64_t>> spans = splitSpans (mk, sr, opts.maxPeriodS, opts.splitRatio);
    if (vfrac.valid())
    {
        std::vector<std::pair<int64_t, int64_t>> ok;
        for (const auto& sp : spans)
        {
            int64_t cnt = 0;
            for (int64_t i = sp.first; i <= sp.second; ++i)
            {
                int64_t fi = (int64_t) rhuD ((mk[(size_t) i] + shift) / sr / in.f0.hopS) - frame0;
                fi = std::min (vfrac.nvf - 1, std::max<int64_t> (0, fi));
                cnt += vfrac.vf[fi] ? 1 : 0;
            }
            if ((double) cnt / (double) (sp.second - sp.first + 1) >= 0.5)
                ok.push_back (sp);
        }
        spans.swap (ok);
    }
    const bool doRefine = opts.refineMarks && (! fracIn || opts.refineFloatMarks);
    pm.mf = mk;
    if (shift != 0.0)
        for (double& v : pm.mf)
            v += shift;
    bool ok = true;
    if (doRefine)
    {
        // a span whose refinement did not run (cancelled, or a worker out of memory) would keep its unrefined marks:
        // the caller must not go on with them
        ok = analysis::f0detail::parallelFor ((int64_t) spans.size(), 1, run.numThreads, run.cancel,
            [&] (int64_t b, int64_t e)
            {
                for (int64_t s = b; s < e; ++s)
                {
                    const auto [i0, i1] = spans[(size_t) s];
                    if (i1 - i0 < 1)
                        continue;
                    refineSpan (xm, n, mk.data() + i0, i1 - i0 + 1, opts.refineReg, opts.refineMaxDev,
                                pm.mf.data() + i0, shift);
                }
            });
    }
    pm.mk.swap (mk);
    pm.spans.swap (spans);
    return ok;
}

} // namespace nazori::render::detail
