// Region rendering helpers (see RenderRegion.h; docs/port_render.md section 11).
#include "RenderRegion.h"
#include "RenderInternal.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <new>
#include <numeric>

namespace nazori::render
{

using namespace detail;

namespace
{
    constexpr double kClassHopS = 0.010;        // the features' class / energy grid (FEAT_HOP_S), as render () reads it

    bool sameBits (double a, double b) noexcept
    {
        uint64_t x = 0, y = 0;
        std::memcpy (&x, &a, sizeof x);
        std::memcpy (&y, &b, sizeof y);
        return x == y;
    }

    bool integral (double v, double tol = 1e-6) noexcept
    {
        return std::isfinite (v) && std::abs (v - std::floor (v + 0.5)) <= tol;
    }

    int64_t lcm64 (int64_t a, int64_t b) noexcept
    {
        if (a <= 0 || b <= 0)
            return std::max<int64_t> (a, b);
        const int64_t g = std::gcd (a, b);
        const int64_t q = a / g;
        if (q > std::numeric_limits<int64_t>::max() / b)
            return std::numeric_limits<int64_t>::max();
        return q * b;
    }

    void setError (std::string* error, const char* text) noexcept
    {
        if (error == nullptr)
            return;
        try
        {
            error->assign (text);
        }
        catch (...)
        {
            error->clear();
        }
    }

    //==========================================================================
    /** The plan's time map as render.TimeMap.from_plan builds it (knots k * step * sr -> out_time * sr, slope-1
        extrapolation), evaluated without the arrays; for the region's decisions (not bit-identical to the
        renderer's np.interp, which nothing here needs). */
    struct PlanMap
    {
        const double* ot = nullptr;
        int64_t K = 0;
        double dp = 0.0;                         // input samples per grid step
        double sr = 0.0;

        PlanMap (const PlanArrays& p, double sampleRate) noexcept
            : ot (p.outTime), K (p.size), dp (p.stepS * sampleRate), sr (sampleRate) {}

        double q (int64_t k) const noexcept { return ot[k] * sr; }

        /** Output sample of input sample p. */
        double fwd (double p) const noexcept
        {
            if (K == 1 || p <= 0.0)
                return q (0) + p;
            const double last = (double) (K - 1) * dp;
            if (p >= last)
                return q (K - 1) + (p - last);
            const int64_t k = std::min<int64_t> (K - 2, (int64_t) std::floor (p / dp));
            const double f = (p - (double) k * dp) / dp;
            return q (k) + f * (q (k + 1) - q (k));
        }

        /** Input sample of output sample v (the first, where the map is flat). */
        double inv (double v) const noexcept
        {
            if (K == 1 || v <= q (0))
                return v - q (0);
            if (v >= q (K - 1))
                return (double) (K - 1) * dp + (v - q (K - 1));
            int64_t lo = 0, hi = K - 1;                         // q (lo) < v <= q (hi)
            while (hi - lo > 1)
            {
                const int64_t mid = lo + (hi - lo) / 2;
                if (q (mid) < v)
                    lo = mid;
                else
                    hi = mid;
            }
            const double d = q (hi) - q (lo);
            const double f = d > 0.0 ? (v - q (lo)) / d : 1.0;
            return ((double) lo + f) * dp;
        }
    };

    //==========================================================================
    /** A voiced unit: a voiced interval of the published render, a run of pitch marks or of voiced F0 frames, padded by
        what its processing reads around it. Take samples. isBreak: the renderer certainly processes something in it as a
        voiced span (or copies it rigidly), so a WSOLA chain of the N layer restarts there. */
    struct Unit
    {
        double a = 0.0, b = 0.0;
        bool isBreak = false;
    };

    std::vector<Unit> voicedUnits (const RenderInput& t, const RenderOptions& o, const TakeRefs* refs, const PlanMap& map)
    {
        const double sr = t.sampleRate;
        const int64_t n = t.x.numSamples;
        const double P = o.maxPeriodS * sr;
        std::vector<Unit> units;
        // the published render's voiced intervals: exact. One of at least two periods of output has the two synthesis marks
        // that make it a processed span
        const bool known = refs != nullptr && refs->haveBursts;
        if (known)
            for (const auto& v : refs->voiced)
                units.push_back ({ v.first - P, v.second + P, map.fwd (v.second) - map.fwd (v.first) >= 2.0 * P });
        // without them a run's marks may go on past its last one (render.extend_spans): as far as they can, a hole that is
        // filled between two runs included
        const double after = P + (known || ! o.extendMarks ? 0.0 : o.extMaxS * sr + std::max (0.0, o.extJoinPeriods - 1.0) * P);
        const std::vector<uint8_t> vf = voicingFrames (t);        // empty unless a track is present (as render ())
        const double hopSmp = t.f0.hopS * sr;
        // pitch-mark runs: render.split_spans breaks at gaps > max_period (and the ratio rule inside); repair_mark_gaps
        // can bridge a gap of up to three periods, so runs are cut only at gaps beyond 3 max_period
        std::vector<double> mk;
        mk.reserve ((size_t) std::max<int64_t> (t.numMarks, 0));
        for (int64_t i = 0; i < t.numMarks; ++i)
        {
            const double v = t.marks[i];
            if (std::isfinite (v) && v >= 0.0 && v < (double) n)
                mk.push_back (t.fractionalMarks ? v : std::floor (v));
        }
        std::sort (mk.begin(), mk.end());
        mk.erase (std::unique (mk.begin(), mk.end()), mk.end());
        size_t i0 = 0;
        for (size_t i = 0; i < mk.size(); ++i)
        {
            if (i + 1 < mk.size() && mk[i + 1] - mk[i] <= 3.0 * P)
                continue;
            const size_t cnt = i - i0 + 1;
            bool voiced = true;
            if (! vf.empty() && hopSmp > 0.0)
            {
                size_t v = 0;
                for (size_t j = i0; j <= i; ++j)
                {
                    const int64_t fi = std::min<int64_t> ((int64_t) vf.size() - 1,
                                                          std::max<int64_t> (0, rhu (mk[j] / hopSmp)));
                    v += vf[(size_t) fi] ? 1 : 0;
                }
                voiced = 2 * v >= cnt;
            }
            units.push_back ({ mk[i0] - P, mk[i] + after, ! known && cnt >= 3 && voiced });
            i0 = i + 1;
        }
        // voiced F0 runs (the mark-tolerant path renders those without marks, frame by frame)
        if (! vf.empty() && hopSmp > 0.0)
        {
            const double Hs = o.spliceHopS * sr;
            int64_t ra = -1;
            for (int64_t k = 0; k <= (int64_t) vf.size(); ++k)
            {
                const bool v = k < (int64_t) vf.size() && vf[(size_t) k] != 0;
                if (v && ra < 0)
                    ra = k;
                else if (! v && ra >= 0)
                {
                    const double pa = (double) ra * hopSmp - 0.5 * hopSmp;
                    const double pb = (double) (k - 1) * hopSmp + 0.5 * hopSmp;
                    const bool brk = ! known && o.spliceUnmarked && pb - pa >= o.spliceMinS * sr;
                    units.push_back ({ pa - Hs, pb + Hs, brk });
                    ra = -1;
                }
            }
        }
        std::sort (units.begin(), units.end(), [] (const Unit& x, const Unit& y) { return x.a < y.a; });
        std::vector<Unit> merged;
        for (const Unit& u : units)
        {
            if (! merged.empty() && u.a <= merged.back().b)
            {
                merged.back().b = std::max (merged.back().b, u.b);
                merged.back().isBreak = merged.back().isBreak || u.isBreak;
            }
            else
                merged.push_back (u);
        }
        return merged;
    }

    /** Stretches where the plan is rigid (slope 1 within 1e-7) for at least two WSOLA hops of output and that no
        voiced unit or its absorb ramp and no ramp of a burst island beside them or of a first mark behind them (render's
        firsts) touches: a WSOLA frame centre inside is rigid, so a chain restarts there. (start, end) in take samples. */
    std::vector<std::pair<double, double>> rigidBreaks (const PlanArrays& p, double sr, const std::vector<Unit>& units,
                                                        const RenderOptions& o, const TakeRefs* refs)
    {
        std::vector<std::pair<double, double>> out;
        const double dp = p.stepS * sr;
        const double H = (double) std::max<int64_t> (2, rhu (o.wsolaHopS * sr));
        const double guard = (o.absorbS + 1.5 * o.wsolaHopS) * sr;
        const double isl = islandReachSeconds (o) * sr;
        const double lead = leadReachSeconds (o) * sr;
        std::vector<double> firsts;                             // where a voiced interval starts, in order
        if (refs != nullptr && lead > 0.0)
            for (const auto& v : refs->voiced)
                firsts.push_back (v.first);
        std::sort (firsts.begin(), firsts.end());
        int64_t ka = -1;
        for (int64_t k = 0; k < p.size; ++k)
        {
            const bool rigid = k + 1 < p.size
                               && std::abs ((p.outTime[k + 1] - p.outTime[k]) - p.stepS) <= 1e-7 * p.stepS;
            if (rigid && ka < 0)
                ka = k;
            else if (! rigid && ka >= 0)
            {
                double a = (double) ka * dp, b = (double) k * dp;
                if (refs != nullptr)
                    for (int64_t v : refs->bursts)              // (an island inside the stretch has the stretch's offset)
                    {
                        if ((double) v < (double) ka * dp)
                            a = std::max (a, (double) v + isl);
                        else if ((double) v > (double) k * dp)
                        {
                            b = std::min (b, (double) v - isl);
                            break;
                        }
                    }
                const auto f = std::upper_bound (firsts.begin(), firsts.end(), (double) k * dp);
                if (f != firsts.end())                          // (one inside the stretch has the stretch's offset, too)
                    b = std::min (b, *f - lead);
                if (b - a >= 2.0 * H + 2.0)
                {
                    // cut out what voiced units (and their absorb ramps) cover
                    double lo = a;
                    for (const Unit& u : units)
                    {
                        if (u.b + guard <= lo || u.a >= b)
                            continue;
                        if (u.a - lo >= 2.0 * H + 2.0)
                            out.emplace_back (lo, u.a);
                        lo = std::max (lo, u.b + guard);
                    }
                    if (b - lo >= 2.0 * H + 2.0)
                        out.emplace_back (lo, b);
                }
                ka = -1;
            }
        }
        return out;
    }

    //==========================================================================
    /** The sub-take's cut grid (samples): the smallest multiple of 10 ms that is a whole number of samples, plan steps
        and F0 frames (up to maxGridSeconds), aligned also to the burst detector's 1 ms frames and the WSOLA hop where
        that stays within maxAlignSeconds. */
    struct CutGrid
    {
        int64_t samples = 0;
        bool burstAligned = false, hopAligned = false;
    };

    bool cutGrid (const RenderInput& t, double stepS, const RenderOptions& o, const RegionOptions& ro, CutGrid& g)
    {
        const double sr = t.sampleRate;
        const int mMax = std::max (1, (int) std::floor (ro.maxGridSeconds / kClassHopS + 1e-9));
        int64_t base = 0;
        for (int m = 1; m <= mMax && base == 0; ++m)
        {
            const double T = (double) m * kClassHopS;
            if (! integral (T * sr) || ! integral (T / stepS))
                continue;
            if (t.f0.present() && ! integral (T / t.f0.hopS))
                continue;
            base = rhu (T * sr);
        }
        if (base <= 0)
            return false;
        const int64_t lim = (int64_t) std::floor (ro.maxAlignSeconds * sr);
        int64_t G = base;
        if (ro.alignBursts)
        {
            const int64_t L = lcm64 (G, std::max<int64_t> (1, rhu (0.001 * sr)));
            if (L <= lim)
            {
                G = L;
                g.burstAligned = true;
            }
        }
        const int64_t H = std::max<int64_t> (2, rhu (o.wsolaHopS * sr));
        const int64_t L = lcm64 (G, H);
        if (L <= lim)
        {
            G = L;
            g.hopAligned = true;
        }
        g.samples = G;
        return true;
    }
} // namespace

//==============================================================================
double islandReachSeconds (const RenderOptions& o) noexcept
{
    return std::max (o.islandPreS, o.islandPostS) + 8.0 * o.islandRampS;
}

double leadReachSeconds (const RenderOptions& o) noexcept
{
    return o.leadPeriods > 0.0 ? o.leadPeriods * o.maxPeriodS + o.wsolaHopS + 8.0 * o.islandRampS : 0.0;
}

double reachSeconds (const RenderOptions& o) noexcept
{
    const double island = std::max (2.0 * islandReachSeconds (o), leadReachSeconds (o));
    const double grain = 2.0 * o.maxPeriodS;
    const double frame = 1.5 * o.wsolaHopS + std::max (o.wsolaTolS, o.noiseJumpS + o.noiseJumpSearchS);
    const double band = o.lfSplitHz > 0.0 ? 3.0 / (2.0 * o.lfSplitHz) : 0.0;   // >= bandSupportSamples / sr
    return dsp::kMapStepS + island + grain + frame + o.absorbS + band;
}

double outputReachSeconds (const RenderOptions& o) noexcept
{
    return 1.5 * o.wsolaHopS + std::max (o.spliceHopS, o.maxPeriodS) + o.absorbS;
}

int64_t bandSupportSamples (const RenderOptions& o, double sr) noexcept
{
    if (! (o.lfSplitHz > 0.0) || ! (sr > 0.0) || ! std::isfinite (sr))
        return 0;
    const double h = std::floor (sr / (2.0 * o.lfSplitHz));
    return h >= 1.0 && h < 1e15 ? 3 * (int64_t) h : 0;
}

//==============================================================================
namespace
{
    /** Why two plans cannot be compared, or null. */
    const char* incomparable (const PlanArrays& a, const PlanArrays& b) noexcept
    {
        if (a.size < 1 || a.size != b.size || a.outTime == nullptr || a.shiftCents == nullptr || b.outTime == nullptr
            || b.shiftCents == nullptr)
            return "the plans differ in size or lack out_time / shift_cents";
        if (! sameBits (a.stepS, b.stepS) || ! (a.stepS > 0.0) || ! std::isfinite (a.stepS))
            return "the plans have other steps";
        if (! sameBits (a.edgeFadeS, b.edgeFadeS))
            return "the plans have other edge fades";
        return nullptr;
    }

    /** changedRanges of two comparable plans. Only bad_alloc may leave it. */
    void compare (const PlanArrays& a, const PlanArrays& b, std::vector<GridRange>& out, double mergeGapS)
    {
        const double step = a.stepS;
        // an absent optional curve compares as zeros (a plan without a formant curve renders as one with 0). The
        // optional curves compare by value (+0 and -0 equal; NaN equal to the same NaN): the renderer reads the formant
        // curve only through "!= 0" and pow (2, x / 1200) of interpolated values, the gain is not the renderer's, and a
        // composer that scales a ramp by negative cents writes -0 wherever the ramp is 0
        auto at = [] (const double* v, int64_t k) noexcept { return v != nullptr ? v[k] : 0.0; };
        auto sameValue = [] (double x, double y) noexcept { return x == y || sameBits (x, y); };
        const bool gains = a.gainDb != nullptr || b.gainDb != nullptr;
        const bool formants = a.formantCents != nullptr || b.formantCents != nullptr;
        for (int64_t k = 0; k < a.size; ++k)
        {
            bool d = ! sameBits (a.outTime[k], b.outTime[k]) || ! sameBits (a.shiftCents[k], b.shiftCents[k]);
            if (! d && gains)
                d = ! sameValue (at (a.gainDb, k), at (b.gainDb, k));
            if (! d && formants)
                d = ! sameValue (at (a.formantCents, k), at (b.formantCents, k));
            if (! d)
                continue;
            if (! out.empty() && (double) (k - out.back().k1) * step < mergeGapS)
                out.back().k1 = k;
            else
                out.push_back ({ k, k });
        }
    }
} // namespace

bool changedRanges (const PlanArrays& a, const PlanArrays& b, std::vector<GridRange>& out, double mergeGapS,
                    std::string* error) noexcept
{
    out.clear();
    if (const char* e = incomparable (a, b))
    {
        setError (error, e);
        return false;
    }
    try
    {
        compare (a, b, out, mergeGapS);
        return true;
    }
    catch (...)
    {
        out.clear();
        setError (error, "out of memory");
        return false;
    }
}

//==============================================================================
bool regionFor (const PlanArrays& oldPlan, const PlanArrays& newPlan, const RegionTake& rt, RegionChoice& out,
                const RenderOptions& o, const RegionOptions& ro, std::string* error) noexcept
{
    try
    {
        out = RegionChoice();
        if (rt.take == nullptr)
        {
            setError (error, "no take");
            return false;
        }
        const RenderInput& t = *rt.take;
        const double sr = t.sampleRate;
        const int64_t n = t.x.numSamples;
        if (! (std::isfinite (sr) && sr > 0.0) || n < 0)
        {
            setError (error, "the take's sample rate or length is invalid");
            return false;
        }
        if (const char* e = o.check())
        {
            setError (error, e);
            return false;
        }
        if (const char* e = checkArrays (t, true))
        {
            setError (error, e);
            return false;
        }
        if (rt.numEnergy > 0 && rt.energy == nullptr)
        {
            setError (error, "energy is null but numEnergy is not 0");
            return false;
        }
        auto full = [&out] (const std::string& why)
        {
            out.regions.clear();
            out.fullRenderNeeded = true;
            out.reason = why;
            return true;
        };
        if (const char* e = incomparable (oldPlan, newPlan))
            return full (std::string ("the plans cannot be compared: ") + e);
        compare (oldPlan, newPlan, out.changed, ro.mergeGapSeconds);
        if (out.changed.empty())
            return true;
        if (n == 0)
            return full ("the take is empty");
        if (t.classes == nullptr || t.numClasses <= 0 || rt.energy == nullptr || rt.numEnergy <= 0)
            return full ("the take has no frame classes / energy");
        if (ro.requireRefs && (rt.refs == nullptr || ! rt.refs->haveBursts))
            return full ("no take-wide references of a full render (the published render is the identity copy or its "
                         "RenderInfo was not kept): render in full once");
        const double step = newPlan.stepS;
        if (! integral (kClassHopS / step, 1e-9))
            return full ("the plan step does not divide the 10 ms frame grid");
        const int64_t kpf = rhu (kClassHopS / step);
        CutGrid grid;
        if (! cutGrid (t, step, o, ro, grid))
            return full ("no sub-take grid of at most " + std::to_string (ro.maxGridSeconds) + " s at this sample rate");
        const int64_t K = newPlan.size;
        const int64_t nFrames = std::min (t.numClasses, rt.numEnergy);
        const PlanMap map (newPlan, sr);
        const std::vector<Unit> units = voicedUnits (t, o, rt.refs, map);
        const std::vector<std::pair<double, double>> rigid = rigidBreaks (newPlan, sr, units, o, rt.refs);
        const double rin = reachSeconds (o) * sr;
        const double rout = outputReachSeconds (o) * sr;
        const int64_t band = bandSupportSamples (o, sr);
        const int64_t H = std::max<int64_t> (2, rhu (o.wsolaHopS * sr));
        const int64_t pub0 = t.outStart;
        const int64_t pub1 = t.outStart + (t.outLen < 0 ? n : t.outLen);
        const int64_t halfIdent = (int64_t) std::ceil (0.5 * ro.cutIdenticalSeconds / step - 1e-9);
        const double frameSmp = kClassHopS * sr;

        auto insideUnit = [&units] (double p)
        {
            auto it = std::upper_bound (units.begin(), units.end(), p, [] (double v, const Unit& u) { return v < u.a; });
            return it != units.begin() && p <= std::prev (it)->b;
        };
        auto touchesChange = [&out] (int64_t k0, int64_t k1)
        {
            for (const GridRange& g : out.changed)
                if (g.k0 <= k1 && k0 <= g.k1)
                    return true;
            return false;
        };
        auto isCut = [&] (int64_t j)
        {
            const int64_t k = j * kpf;
            if (j < 0 || j >= nFrames || k >= K)
                return false;
            const int8_t c = t.classes[j];
            if (c != dsp::kClsSilence && c != dsp::kClsBreath)
                return false;
            if (! (rt.energy[j] < ro.cutMaxEnergy))
                return false;
            if (insideUnit ((double) j * frameSmp))
                return false;
            return ! touchesChange (k - halfIdent, k + halfIdent);
        };

        std::vector<Region> regs;
        for (const GridRange& g : out.changed)
        {
            // the affected extent: the changed points (the map interpolates to the neighbours) and every voiced unit
            // that reads them (a changed span changes to its end; its end offset moves the LF layer from its middle)
            double e0 = (double) (g.k0 - 1) * step * sr;
            double e1 = (double) (g.k1 + 1) * step * sr;
            const double touch = std::max (step, o.spliceHopS) * sr + 1.0;
            for (bool grown = true; grown;)
            {
                grown = false;
                for (const Unit& u : units)
                {
                    if (u.b < e0 - touch || u.a > e1 + touch)
                        continue;
                    if (u.a < e0 || u.b > e1)
                    {
                        e0 = std::min (e0, u.a);
                        e1 = std::max (e1, u.b);
                        grown = true;
                    }
                }
            }
            e0 = std::max (e0, 0.0);
            e1 = std::min (e1, (double) n);
            // the reach, on both axes
            const double lo = std::min (e0 - rin, map.inv (map.fwd (e0) - rout));
            double hi = std::max (e1 + rin, map.inv (map.fwd (e1) + rout));
            // a WSOLA chain carries a change through a stretched gap until it restarts: B lies after the first break
            if (ro.breakAfterEnd)
            {
                double brk = std::numeric_limits<double>::infinity();
                for (const Unit& u : units)
                    if (u.isBreak && u.a > e1)
                    {
                        brk = u.b;
                        break;
                    }
                for (const auto& r : rigid)
                    if (r.first > e1)
                    {
                        brk = std::min (brk, r.first + 2.0 * (double) H + 2.0);
                        break;
                    }
                hi = std::max (hi, brk);
            }
            Region r;
            r.changed = g;
            r.affectedStartS = e0 / sr;
            r.affectedEndS = e1 / sr;
            // cut points: the nearest on each side
            int64_t jA = (int64_t) std::floor (lo / frameSmp);
            while (jA >= 0 && ! isCut (jA))
                --jA;
            r.atHead = jA <= 0;
            r.kA = r.atHead ? 0 : jA * kpf;
            r.atTail = true;
            r.kB = K - 1;
            if (std::isfinite (hi))
            {
                for (int64_t jB = std::max<int64_t> (0, (int64_t) std::ceil (hi / frameSmp)); jB < nFrames; ++jB)
                    if (isCut (jB))
                    {
                        r.atTail = false;
                        r.kB = jB * kpf;
                        break;
                    }
            }
            regs.push_back (r);
        }
        // overlapping regions merge
        std::sort (regs.begin(), regs.end(), [] (const Region& x, const Region& y) { return x.kA < y.kA; });
        std::vector<Region> merged;
        for (const Region& r : regs)
        {
            if (! merged.empty() && (merged.back().atTail || r.kA <= merged.back().kB))
            {
                Region& m = merged.back();
                if (r.atTail || r.kB > m.kB)
                {
                    m.kB = r.kB;
                    m.atTail = r.atTail;
                }
                m.changed.k0 = std::min (m.changed.k0, r.changed.k0);
                m.changed.k1 = std::max (m.changed.k1, r.changed.k1);
                m.affectedStartS = std::min (m.affectedStartS, r.affectedStartS);
                m.affectedEndS = std::max (m.affectedEndS, r.affectedEndS);
            }
            else
                merged.push_back (r);
        }
        const int64_t fadeSmp = std::max<int64_t> (0, rhu (ro.fadeSeconds * sr));
        const double M = std::max ({ rin, ro.minMarginSeconds * sr, (double) band });
        for (Region& r : merged)
        {
            const double aS = r.atHead ? 0.0 : (double) r.kA * step;
            const double bS = r.atTail ? (double) n / sr : (double) r.kB * step;
            if (r.atHead && r.atTail)
                return full ("the region covers the whole take");
            if (bS - aS > ro.maxRegionSeconds)
                return full ("a region of " + std::to_string (bS - aS) + " s is longer than maxRegionSeconds");
            // the window [u(A), u(B)) on the published render's axis
            r.outStart = r.atHead ? pub0 : std::min (pub1, std::max (pub0, rhu (newPlan.outTime[r.kA] * sr)));
            r.outEnd = r.atTail ? pub1 : std::min (pub1, std::max (pub0, rhu (newPlan.outTime[r.kB] * sr)));
            r.outEnd = std::max (r.outEnd, r.outStart);
            const int64_t len = r.outEnd - r.outStart;
            r.fadeIn = r.atHead ? 0 : std::min (fadeSmp, len / 2);
            r.fadeOut = r.atTail ? 0 : std::min (fadeSmp, len - r.fadeIn);
            // the sub-take [A - M, B + M], started M before the last chain break that precedes A (none: at the take's
            // start) and ended behind a voiced unit that starts in its last M
            const double Asmp = aS * sr, Bsmp = bS * sr;
            double s0t = r.atHead ? 0.0 : Asmp - M, s1t = r.atTail ? (double) n : Bsmp + M;
            if (! r.atHead && ro.breakBeforeStart)
            {
                double brk = 0.0;
                for (const Unit& u : units)
                    if (u.isBreak && u.b <= Asmp)
                        brk = std::max (brk, u.a);
                for (const auto& rb : rigid)
                    if (rb.first + 2.0 * (double) H + 2.0 <= Asmp)
                        brk = std::max (brk, rb.first);
                s0t = std::min (s0t, brk - M);
            }
            if (! r.atTail && ro.wholeUnits)
                for (const Unit& u : units)
                    if (u.a < Bsmp + M)                     // (+ what the marks past its end are looked for in)
                        s1t = std::max (s1t, u.b + 2.0 * o.maxPeriodS * sr);
            int64_t s0 = s0t <= 0.0 ? 0 : (int64_t) std::floor (s0t / (double) grid.samples) * grid.samples;
            int64_t s1 = std::min<int64_t> (n, (int64_t) std::ceil (s1t));
            // a window that reaches into a fade of Plan.edge_fade_s (at the take's own first / last sample, or where its
            // source starts / ends inside the take): the sub-take has that edge too
            if (newPlan.edgeFadeS > 0.0)
            {
                const double F = newPlan.edgeFadeS * sr + rout;
                if ((double) r.outStart < std::max (0.0, map.fwd (-(double) std::max<int64_t> (0, t.contextPre.numSamples))) + F)
                    s0 = 0;
                if ((double) r.outEnd > std::min ((double) n, map.fwd ((double) (n + std::max<int64_t> (0, t.contextPost.numSamples)))) - F)
                    s1 = n;
            }
            // contexts: the band filter's support, or the take's own context at its edges
            if (s0 - band < 0)
                s0 = 0;
            if (s1 + band > n)
                s1 = n;
            r.s0 = s0;
            r.s1 = s1;
            r.outShift = grid.hopAligned ? s0 : s0 - s0 % H;
            r.contextPre = s0 == 0 ? -1 : band;
            r.contextPost = s1 == n ? -1 : band;
        }
        out.regions = std::move (merged);
        return true;
    }
    catch (...)
    {
        out = RegionChoice();
        setError (error, "out of memory");
        return false;
    }
}

//==============================================================================
bool cutSubTake (const RegionTake& rt, const PlanArrays& plan, const Region& r, SubTake& out,
                 std::string* error) noexcept
{
    const TakeRefs noRefs;
    const TakeRefs& refs = rt.refs != nullptr ? *rt.refs : noRefs;
    try
    {
        out = SubTake();
        if (rt.take == nullptr)
        {
            setError (error, "no take");
            return false;
        }
        const RenderInput& t = *rt.take;
        const double sr = t.sampleRate;
        const int64_t n = t.x.numSamples;
        const int C = t.x.numChannels;
        if (! (std::isfinite (sr) && sr > 0.0) || C < 1 || n < 1 || ! t.x.hasData())
        {
            setError (error, "the take is invalid");
            return false;
        }
        if (plan.size < 1 || plan.outTime == nullptr || plan.shiftCents == nullptr || ! (plan.stepS > 0.0))
        {
            setError (error, "the plan is invalid");
            return false;
        }
        if (r.s0 < 0 || r.s1 > n || r.s1 <= r.s0 || r.outEnd < r.outStart)
        {
            setError (error, "the region does not fit the take");
            return false;
        }
        const int64_t s0 = r.s0, s1 = r.s1, ns = s1 - s0;
        // every grid this cut keeps must be whole at s0: plan steps, F0 frames, class frames
        const double kSd = (double) s0 / sr / plan.stepS;
        if (! integral (kSd) || (t.f0.present() && ! integral ((double) s0 / sr / t.f0.hopS))
            || ! integral ((double) s0 / sr / kClassHopS))
        {
            setError (error, "the sub-take start is not on the plan / F0 / class grid");
            return false;
        }
        const int64_t kS = rhu (kSd);
        if (kS >= plan.size)
        {
            setError (error, "the sub-take starts beyond the plan");
            return false;
        }
        if (r.contextPre > 0 && s0 - r.contextPre < 0)
        {
            setError (error, "the context before the sub-take does not fit the take");
            return false;
        }
        if (r.contextPost > 0 && s1 + r.contextPost > n)
        {
            setError (error, "the context after the sub-take does not fit the take");
            return false;
        }
        out.s0 = s0;
        out.s1 = s1;
        out.outShift = r.outShift;
        out.outStart = r.outStart;
        out.outEnd = r.outEnd;
        RenderInput& in = out.in;
        in.sampleRate = sr;
        // the audio and the contexts: pointers into the take (context = the take's own samples, or its own context at
        // its edges)
        auto view = [&] (int64_t first, int64_t count, std::vector<const double*>& d, std::vector<const float*>& f)
        {
            AudioView v;
            v.numChannels = C;
            v.numSamples = count;
            if (t.x.channels != nullptr)
            {
                d.resize ((size_t) C);
                for (int c = 0; c < C; ++c)
                    d[(size_t) c] = t.x.channels[c] + first;
                v.channels = d.data();
            }
            else
            {
                f.resize ((size_t) C);
                for (int c = 0; c < C; ++c)
                    f[(size_t) c] = t.x.channelsF[c] + first;
                v.channelsF = f.data();
            }
            return v;
        };
        in.x = view (s0, ns, out.chD, out.chF);
        int64_t nPost = 0;
        if (r.contextPre < 0)
            in.contextPre = s0 == 0 ? t.contextPre : AudioView();
        else if (r.contextPre > 0)
            in.contextPre = view (s0 - r.contextPre, r.contextPre, out.preD, out.preF);
        if (r.contextPost < 0)
        {
            in.contextPost = s1 == n ? t.contextPost : AudioView();
            nPost = s1 == n ? std::max<int64_t> (0, t.contextPost.numSamples) : 0;
        }
        else if (r.contextPost > 0)
        {
            in.contextPost = view (s1, r.contextPost, out.postD, out.postF);
            nPost = r.contextPost;
        }
        // marks in [s0, s1), rebased (exact: an integer is subtracted)
        for (int64_t i = 0; i < t.numMarks; ++i)
        {
            const double v = t.marks[i];
            if (std::isfinite (v) && v >= (double) s0 && v < (double) s1)
                out.marks.push_back (v - (double) s0);
        }
        in.marks = out.marks.data();
        in.numMarks = (int64_t) out.marks.size();
        in.fractionalMarks = t.fractionalMarks;
        // F0 frames (and explicit voicing frames) and classes at matching frame indices
        if (t.f0.present())
        {
            const int64_t off = rhu ((double) s0 / sr / t.f0.hopS);
            const int64_t want = (int64_t) std::floor ((double) ns / sr / t.f0.hopS + 1e-9) + 1;
            in.f0.hopS = t.f0.hopS;
            in.f0.given = true;
            if (t.f0.size > off)
            {
                in.f0.f0Cents = t.f0.f0Cents + off;
                in.f0.voicingProb = t.f0.voicingProb + off;
                in.f0.size = std::min (want, t.f0.size - off);
            }
            if (t.voicingFrames != nullptr)
            {
                in.voicingFrames = t.numVoicingFrames > off ? t.voicingFrames + off : t.voicingFrames;
                in.numVoicingFrames = t.numVoicingFrames > off ? std::min (want, t.numVoicingFrames - off) : 0;
            }
        }
        if (t.classes != nullptr && t.numClasses > 0)
        {
            const int64_t off = rhu ((double) s0 / sr / kClassHopS);
            const int64_t want = (int64_t) std::floor ((double) ns / sr / kClassHopS + 1e-9) + 1;
            if (t.numClasses > off)
            {
                in.classes = t.classes + off;
                in.numClasses = std::min (want, t.numClasses - off);
            }
        }
        // the plan, rebased: grid index k - kS (input), output time - outShift / sr; it covers the sub-take and its
        // context after it (the renderer maps that context with the plan, as the full render maps the take there).
        // The time OFFSET is carried over, not the absolute time: out_time[j] = j step + (out_time[kS + j] - (kS + j)
        // step), so where the plan is the identity (offset exactly 0) the sub-take's is the identity bit for bit too
        // (render's identity test, all this copy is used for besides the plan check). The time map and every position are
        // made on the take's own axes (takeAxes below; port_render 11.2)
        const double dp = plan.stepS * sr;
        const int64_t J = std::min<int64_t> (plan.size - kS, (int64_t) std::ceil ((double) (ns + nPost) / dp) + 2);
        out.outTime.resize ((size_t) J);
        const double residual = (double) (s0 - r.outShift) / sr;   // 0 when the grid is aligned to the WSOLA hop
        for (int64_t j = 0; j < J; ++j)
        {
            const double offset = plan.outTime[kS + j] - (double) (kS + j) * plan.stepS;
            out.outTime[(size_t) j] = residual == 0.0 ? (double) j * plan.stepS + offset
                                                      : ((double) j * plan.stepS + offset) + residual;
        }
        in.plan.stepS = plan.stepS;
        in.plan.outTime = out.outTime.data();
        in.plan.shiftCents = plan.shiftCents + kS;
        in.plan.size = J;
        in.plan.edgeFadeS = plan.edgeFadeS;
        in.plan.formantCents = plan.formantCents != nullptr ? plan.formantCents + kS : nullptr;
        // every position on the take's axes, and its edges: a published window that reaches beyond one has no fade there
        in.takeAxes = { plan.outTime + kS, kS, s0, r.outShift, n, t.outStart >= 0, t.outStart + (t.outLen < 0 ? n : t.outLen) <= n };
        in.outStart = r.outStart - r.outShift;
        in.outLen = r.outEnd - r.outStart;
        in.burstLevelRefDb = std::isinf (refs.burstLevelDb) ? kNaN : refs.burstLevelDb;
        in.widestFrameHalfRef = std::max<int64_t> (0, refs.widestFrameHalf);
        if (refs.haveBursts)
        {
            // the full render's bursts inside the sub-take, rebased (an empty list is still a list: none there)
            for (int64_t b : refs.bursts)
                if (b >= s0 && b < s1)
                    out.bursts.push_back (b - s0);
            in.bursts = out.bursts.data();
            in.numBursts = (int64_t) out.bursts.size();
            static const int64_t kNone[1] = { 0 };
            if (in.bursts == nullptr)
                in.bursts = kNone;                      // non-null with 0 entries: "given, none"
        }
        return true;
    }
    catch (...)
    {
        out = SubTake();
        setError (error, "out of memory");
        return false;
    }
}

//==============================================================================
RenderStatus takeBurstLevelDb (const RenderInput& take, double& levelDb, const RenderOptions& o,
                               const analysis::RunOptions& run, std::string* error) noexcept
{
    levelDb = kNaN;
    try
    {
        if (const char* e = o.check())
        {
            setError (error, e);
            return RenderStatus::invalidArgument;
        }
        std::vector<std::vector<double>> pre, post;
        const std::string err = prepareAudio (take, pre, post);
        if (! err.empty())
        {
            setError (error, err.c_str());
            return RenderStatus::invalidArgument;
        }
        const double sr = take.sampleRate;
        if (! (std::isfinite (sr) && sr > 0.0))
        {
            setError (error, "sr must be finite and > 0");
            return RenderStatus::invalidArgument;
        }
        const int64_t n = take.x.numSamples;
        if (n == 0)
            return RenderStatus::ok;
        std::vector<std::vector<double>> hiE;
        std::vector<double> xmStore;
        int64_t nBad = 0;
        if (! splitBands (take.x, pre, post, sr, o, hiE, nullptr, xmStore, nBad, run) || run.isCancelled())
        {
            const bool c = run.isCancelled();
            setError (error, c ? "cancelled" : "out of memory (band split)");
            return c ? RenderStatus::cancelled : RenderStatus::outOfMemory;
        }
        const double* xm = xmStore.empty() ? hiE[0].data() + (int64_t) pre[0].size() : xmStore.data();
        double level = kNaN;
        const std::vector<std::pair<double, double>> none;
        detectBursts (xm, n, sr, none, nullptr, 0, kClassHopS, o, run.cancel, nullptr, kNaN, &level);
        if (run.isCancelled())
        {
            setError (error, "cancelled");
            return RenderStatus::cancelled;
        }
        levelDb = level;
        return RenderStatus::ok;
    }
    catch (...)
    {
        levelDb = kNaN;
        setError (error, "out of memory");
        return RenderStatus::outOfMemory;
    }
}

//==============================================================================
namespace
{
    template <typename T>
    void spliceImpl (T* pub, int64_t pubStart, int64_t pubLen, const double* patch, int64_t patchStart,
                     int64_t patchLen, int64_t fadeIn, int64_t fadeOut) noexcept
    {
        if (pub == nullptr || patch == nullptr || patchLen <= 0 || pubLen <= 0)
            return;
        fadeIn = std::min (std::max<int64_t> (fadeIn, 0), patchLen);
        fadeOut = std::min (std::max<int64_t> (fadeOut, 0), patchLen - fadeIn);
        const int64_t a = std::max (patchStart, pubStart);
        const int64_t b = std::min (patchStart + patchLen, pubStart + pubLen);
        for (int64_t qq = a; qq < b; ++qq)
        {
            const int64_t i = qq - patchStart;
            double w = 1.0;
            if (i < fadeIn)
                w = 0.5 - 0.5 * std::cos (kPi * ((double) i + 0.5) / (double) fadeIn);
            else if (i >= patchLen - fadeOut)
                w = 0.5 - 0.5 * std::cos (kPi * ((double) (patchLen - i) - 0.5) / (double) fadeOut);
            T& o = pub[qq - pubStart];
            o = w == 1.0 ? (T) patch[i] : (T) ((1.0 - w) * (double) o + w * patch[i]);
        }
    }
} // namespace

void splice (double* published, int64_t publishedStart, int64_t publishedLen, const double* patch, int64_t patchStart,
             int64_t patchLen, int64_t fadeIn, int64_t fadeOut) noexcept
{
    spliceImpl (published, publishedStart, publishedLen, patch, patchStart, patchLen, fadeIn, fadeOut);
}

void splice (float* published, int64_t publishedStart, int64_t publishedLen, const double* patch, int64_t patchStart,
             int64_t patchLen, int64_t fadeIn, int64_t fadeOut) noexcept
{
    spliceImpl (published, publishedStart, publishedLen, patch, patchStart, patchLen, fadeIn, fadeOut);
}

} // namespace nazori::render
