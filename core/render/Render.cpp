// render.render, render.octave_spans, render.output_window, render.check_plan (see Render.h). The steps follow
// render() line by line; each block names the Python lines it mirrors.
#include "RenderInternal.h"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <new>
#include <tuple>

namespace nazori::render
{

using namespace detail;

//==============================================================================
const char* toString (RenderStatus s) noexcept
{
    switch (s)
    {
        case RenderStatus::ok: return "ok";
        case RenderStatus::invalidArgument: return "invalid argument";
        case RenderStatus::outOfMemory: return "out of memory";
        case RenderStatus::cancelled: return "cancelled";
    }
    return "?";
}

//==============================================================================
// RenderOptions by Python name
namespace
{
    template <typename Fn>
    void forEachField (RenderOptions& o, Fn&& fn)
    {
        fn ("refine_marks", &o.refineMarks);
        fn ("refine_reg", &o.refineReg);
        fn ("refine_max_dev", &o.refineMaxDev);
        fn ("refine_float_marks", &o.refineFloatMarks);
        fn ("hysteresis", &o.hysteresis);
        fn ("hyst_ramp_marks", &o.hystRampMarks);
        fn ("fd_half", &o.fdHalf);
        fn ("fd_beta", &o.fdBeta);
        fn ("fd_half_low", &o.fdHalfLow);
        fn ("wsola_hop_s", &o.wsolaHopS);
        fn ("wsola_tol_s", &o.wsolaTolS);
        fn ("noise_slow", &o.noiseSlow);
        fn ("noise_jump_s", &o.noiseJumpS);
        fn ("noise_jump_search_s", &o.noiseJumpSearchS);
        fn ("noise_steady_db", &o.noiseSteadyDb);
        fn ("island_pre_s", &o.islandPreS);
        fn ("island_post_s", &o.islandPostS);
        fn ("island_ramp_s", &o.islandRampS);
        fn ("lead_periods", &o.leadPeriods);
        fn ("lead_r_min", &o.leadRMin);
        fn ("absorb_s", &o.absorbS);
        fn ("max_period_s", &o.maxPeriodS);
        fn ("split_ratio", &o.splitRatio);
        fn ("gap_repair_tol", &o.gapRepairTol);
        fn ("lf_split_hz", &o.lfSplitHz);
        fn ("burst_rise_db", &o.burstRiseDb);
        fn ("burst_rise_db_consonant", &o.burstRiseDbConsonant);
        fn ("burst_rel_db", &o.burstRelDb);
        fn ("min_burst_gap_s", &o.minBurstGapS);
        fn ("grain_rule", &o.grainRule);
        fn ("level_match", &o.levelMatch);
        fn ("check_marks", &o.checkMarks);
        fn ("check_min_marks", &o.checkMinMarks);
        fn ("check_min_run", &o.checkMinRun);
        fn ("half_ext_min_share", &o.halfExtMinShare);
        fn ("half_r1_max", &o.halfR1Max);
        fn ("half_r2_min", &o.halfR2Min);
        fn ("half_ratio", &o.halfRatio);
        fn ("dbl_rh_min", &o.dblRhMin);
        fn ("dbl_ratio", &o.dblRatio);
        fn ("noper_check", &o.noperCheck);
        fn ("noper_max", &o.noperMax);
        fn ("extend_marks", &o.extendMarks);
        fn ("ext_r_min", &o.extRMin);
        fn ("ext_search", &o.extSearch);
        fn ("ext_wide", &o.extWide);
        fn ("ext_max_s", &o.extMaxS);
        fn ("ext_floor_db", &o.extFloorDb);
        fn ("ext_burst_db", &o.extBurstDb);
        fn ("ext_attack_db", &o.extAttackDb);
        fn ("ext_join_periods", &o.extJoinPeriods);
        fn ("lock_jump", &o.lockJump);
        fn ("lock_cents", &o.lockCents);
        fn ("lock_max_cents", &o.lockMaxCents);
        fn ("hf_split_hz", &o.hfSplitHz);
        fn ("hf_fir_s", &o.hfFirS);
        fn ("hf_pos", &o.hfPos);
        fn ("hf_fade_s", &o.hfFadeS);
        fn ("hf_fade_rel", &o.hfFadeRel);
        fn ("hf_fresh_s", &o.hfFreshS);
        fn ("hf_fresh_db", &o.hfFreshDb);
        fn ("harm_fix", &o.harmFix);
        fn ("harm_fmax_hz", &o.harmFmaxHz);
        fn ("harm_avg_s", &o.harmAvgS);
        fn ("harm_gate", &o.harmGate);
        fn ("harm_step_db", &o.harmStepDb);
        fn ("harm_ref_s", &o.harmRefS);
        fn ("harm_dip_db", &o.harmDipDb);
        fn ("harm_power_reach", &o.harmPowerReach);
        fn ("harm_max_db", &o.harmMaxDb);
        fn ("start_xf_s", &o.startXfS);
        fn ("edge_on_db", &o.edgeOnDb);
        fn ("splice_unmarked", &o.spliceUnmarked);
        fn ("splice_min_s", &o.spliceMinS);
        fn ("splice_hop_s", &o.spliceHopS);
        fn ("splice_search_s", &o.spliceSearchS);
        fn ("splice_tol", &o.spliceTol);
        fn ("sinc_q", &o.sincQ);
        fn ("splice_f0_min_hz", &o.spliceF0MinHz);
        fn ("grain_scale", &o.grainScale);
        fn ("grain_scale_f0_hz", &o.grainScaleF0Hz);
        fn ("grain_scale_max_cents", &o.grainScaleMaxCents);
    }

    struct FieldSetter
    {
        const std::string& name;
        double value;
        bool found = false, ok = false;
        void operator() (const char* n, double* p) { if (name == n) { found = true; ok = std::isfinite (value); if (ok) *p = value; } }
        void operator() (const char* n, int* p)
        {
            if (name != n)
                return;
            found = true;
            ok = std::isfinite (value) && value == std::floor (value) && std::abs (value) <= 1e9;
            if (ok)
                *p = (int) value;
        }
        void operator() (const char* n, bool* p)
        {
            if (name != n)
                return;
            found = true;
            ok = value == 0.0 || value == 1.0;
            if (ok)
                *p = value != 0.0;
        }
        void operator() (const char* n, RenderOptions::GrainRule* p)
        {
            if (name != n)
                return;
            found = true;
            ok = value == 0.0 || value == 1.0 || value == 2.0;
            if (ok)
                *p = (RenderOptions::GrainRule) (int) value;
        }
    };

    struct FieldLister
    {
        std::vector<std::pair<std::string, double>>& out;
        void operator() (const char* n, double* p) { out.emplace_back (n, *p); }
        void operator() (const char* n, int* p) { out.emplace_back (n, (double) *p); }
        void operator() (const char* n, bool* p) { out.emplace_back (n, *p ? 1.0 : 0.0); }
        void operator() (const char* n, RenderOptions::GrainRule* p) { out.emplace_back (n, (double) (int) *p); }
    };
} // namespace

bool RenderOptions::set (const std::string& pythonName, double value) noexcept
{
    FieldSetter s { pythonName, value };
    forEachField (*this, s);
    return s.found && s.ok;
}

std::vector<std::pair<std::string, double>> RenderOptions::fields() const
{
    std::vector<std::pair<std::string, double>> out;
    RenderOptions copy = *this;
    FieldLister l { out };
    forEachField (copy, l);
    return out;
}

const char* RenderOptions::check() const noexcept
{
    for (double v : { refineReg, refineMaxDev, hysteresis, fdBeta, wsolaHopS, wsolaTolS, noiseSlow, noiseJumpS,
                      noiseJumpSearchS, noiseSteadyDb, islandPreS, islandPostS, islandRampS, leadPeriods, leadRMin,
                      absorbS, maxPeriodS, splitRatio, gapRepairTol, lfSplitHz, burstRiseDb, burstRiseDbConsonant, burstRelDb, minBurstGapS,
                      halfExtMinShare, halfR1Max, halfR2Min, halfRatio, dblRhMin, dblRatio, noperMax, extRMin, extSearch,
                      extWide, extMaxS, extFloorDb, extBurstDb, extAttackDb, extJoinPeriods, lockJump, lockCents,
                      lockMaxCents, hfSplitHz, hfFirS, hfPos, hfFadeS, hfFadeRel, hfFreshS, hfFreshDb, harmFmaxHz, harmAvgS,
                      harmGate, harmStepDb, harmRefS, harmDipDb, harmPowerReach, harmMaxDb, startXfS, edgeOnDb, spliceMinS,
                      spliceHopS, spliceSearchS, spliceTol, spliceF0MinHz, grainScale, grainScaleF0Hz, grainScaleMaxCents })
        if (! std::isfinite (v))
            return "a RenderOptions value is not finite";
    if (fdHalf < 1 || fdHalf > 4096 || fdHalfLow < 1 || fdHalfLow > 4096)
        return "fd_half / fd_half_low must be in [1, 4096]";
    if (sincQ < 1 || sincQ > 1 << 16)
        return "sinc_q must be in [1, 65536]";
    for (int v : { hystRampMarks, checkMinMarks, checkMinRun })
        if (v < 0 || v > 1000000)
            return "an integer RenderOptions value is outside [0, 1e6]";
    if (! (wsolaHopS > 0.0 && spliceHopS > 0.0 && maxPeriodS > 0.0))
        return "wsola_hop_s, splice_hop_s and max_period_s must be > 0";
    if (! (harmFmaxHz > 0.0 && harmGate > 0.0 && harmRefS > 0.0 && harmPowerReach > 0.0))
        return "harm_fmax_hz, harm_gate, harm_ref_s and harm_power_reach must be > 0";
    if (! (hfPos >= 0.0 && hfPos <= 1.0 && hfFadeRel >= 0.0))
        return "hf_pos must be in [0, 1] and hf_fade_rel >= 0";
    for (double v : { wsolaTolS, noiseJumpS, noiseJumpSearchS, islandPreS, islandPostS, islandRampS, absorbS, extMaxS,
                      hfFirS, hfFadeS, hfFreshS, harmAvgS, startXfS, spliceMinS, spliceSearchS, minBurstGapS, lfSplitHz,
                      refineMaxDev })
        if (v < 0.0)
            return "a RenderOptions duration is negative";
    for (double v : { noiseJumpS, noiseJumpSearchS, extMaxS, hfFirS, hfFadeS, hfFreshS, harmAvgS, harmRefS, startXfS })
        if (v > 1.0e6)
            return "a RenderOptions duration is longer than 1e6 s";
    return nullptr;
}

//==============================================================================
// mirrors render.check_plan
std::string checkPlan (const PlanView& plan)
{
    if (plan.size < 1 || plan.outTime == nullptr || plan.shiftCents == nullptr)
        return "plan.out_time and plan.shift_cents must be 1-D, equal length >= 1";
    if (! (std::isfinite (plan.stepS) && plan.stepS > 0.0))
        return "plan.step_s must be finite and > 0";
    for (int which = 0; which < 2; ++which)
    {
        const double* v = which == 0 ? plan.outTime : plan.shiftCents;
        int64_t bad = 0, first = -1;
        for (int64_t k = 0; k < plan.size; ++k)
            if (! std::isfinite (v[k]))
            {
                if (first < 0)
                    first = k;
                ++bad;
            }
        if (bad > 0)
        {
            char buf[200];
            std::snprintf (buf, sizeof buf, "plan.%s is not finite at grid index %lld (input time %.4f s); %lld "
                           "non-finite value(s)", which == 0 ? "out_time" : "shift_cents", (long long) first,
                           (double) first * plan.stepS, (long long) bad);
            return buf;
        }
    }
    for (int64_t k = 0; k + 1 < plan.size; ++k)
    {
        const double d = plan.outTime[k + 1] - plan.outTime[k];
        if (d < -1e-6)
        {
            char buf[200];
            std::snprintf (buf, sizeof buf, "plan.out_time decreases by %.3e s at grid index %lld (input time %.4f s); "
                           "it must be strictly increasing (common.Plan)", -d, (long long) k, (double) k * plan.stepS);
            return buf;
        }
    }
    return {};
}

bool outputWindow (const PlanView& plan, double sampleRate, int64_t n, int64_t& outStart, int64_t& outLen,
                   double marginS, std::string* error) noexcept
{
    try
    {
        const std::string e = checkPlan (plan);
        if (! e.empty() || ! (std::isfinite (sampleRate) && sampleRate > 0.0))
        {
            if (error != nullptr)
                *error = e.empty() ? "sr must be finite and > 0" : e;
            return false;
        }
        const TimeMap tm = timeMapFromPlan (plan, sampleRate);
        const double m = marginS * sampleRate;
        const int64_t start = (int64_t) std::floor (std::min (0.0, tm.fwd (0.0)) - m);
        const int64_t end = (int64_t) std::ceil (std::max ((double) n, tm.fwd ((double) n)) + m);
        outStart = start;
        outLen = end - start;
        return true;
    }
    catch (...)
    {
        if (error != nullptr)
            *error = "out of memory";
        return false;
    }
}

//==============================================================================
namespace
{
    /** np.sum of a contiguous range of values that are already squared (v ** 2 made in place by the caller, so the
        lost-energy sums need no second array; numpy's pairwise order starts at the range's first element). */
    double sumOfSquared (const double* v2, int64_t n) noexcept
    {
        return n > 0 ? dsp::npSum (v2, (size_t) n) : 0.0;
    }

    /** The plan's grid of input time and the np.interp of _shift_cents_at. */
    struct PlanShift
    {
        std::vector<double> inTime;
        const double* tin = nullptr;                             // inTime, or the grid of another PlanShift
        const double* sh = nullptr;
        size_t n = 0;
        double sr = 0.0;
        PlanShift() = default;
        PlanShift (const PlanShift&) = delete;                   // tin may point into this object's inTime
        PlanShift& operator= (const PlanShift&) = delete;
        /** firstIndex: the grid index of the plan's first point (a plan cut out of a longer one: RenderInput::TakeAxes). */
        void init (const PlanView& plan, double sampleRate, int64_t firstIndex)
        {
            n = (size_t) plan.size;
            inTime.resize (n);
            for (size_t k = 0; k < n; ++k)
                inTime[k] = (double) (firstIndex + (int64_t) k) * plan.stepS;    // Plan.in_time
            tin = inTime.data();
            sh = plan.shiftCents;
            sr = sampleRate;
        }
        /** Another curve on the same plan grid (P2: render._formant_cents_at), sharing grid's in_time array: grid
            must outlive this. */
        void initCurve (const PlanShift& grid, const double* curve) noexcept
        {
            n = grid.n;
            tin = grid.tin;
            sh = curve;
            sr = grid.sr;
        }
        /** render._shift_cents_at (or _formant_cents_at) for one input sample position p. */
        double at (double p) const noexcept { return dsp::npInterp (p / sr, tin, sh, n); }
    };

    /** render._phase_in for one t. */
    double phaseIn (double t, const double* a, int64_t K1, const std::vector<double>& ar) noexcept
    {
        const int64_t K = K1 - 1;
        if (t < a[0])
            return (t - a[0]) / (a[1] - a[0]);
        if (t > a[K])
            return (double) K + (t - a[K]) / (a[K] - a[K - 1]);
        return dsp::npInterp (t, a, ar.data(), (size_t) K1);
    }

    /** render._disp_at: entries (qa, qb, sl, A, delta). */
    struct Disp { double qa, qb, sl, A, delta; };

    std::vector<double> dispAt (const std::vector<double>& qSorted, const std::vector<Disp>& disp)
    {
        std::vector<double> out (qSorted.size(), 0.0);
        for (const Disp& d : disp)
        {
            const size_t i0 = dsp::searchSortedLeft (qSorted.data(), qSorted.size(), d.qa);
            const size_t i1 = dsp::searchSortedRight (qSorted.data(), qSorted.size(), d.qb);
            for (size_t i = i0; i < i1; ++i)
            {
                const double qq = qSorted[i];
                double rr = 1.0;
                if (qq > d.sl)
                    rr = d.A > 0.0 ? raisedCosRamp ((qq - d.sl) / d.A) : 0.0;
                out[i] += d.delta * rr;
            }
        }
        return out;
    }

    /** render._hold_curve: a plan curve (cents on the plan's grid, whose first point is grid index gridStart) with the holds
        of extend_spans. at: the curve as np.interp reads it. */
    std::vector<double> holdCurve (const double* curve, const PlanShift& at, const std::vector<Hold>& holds, double stepS,
                                   int64_t gridStart)
    {
        const int64_t n = (int64_t) at.n;
        std::vector<double> c (curve, curve + n);
        const double gs = stepS * at.sr;
        for (const Hold& h : holds)
        {
            const double v0 = at.at (h.p0);
            const double v1 = at.at (h.p1);
            const int64_t k0 = std::max (gridStart, (int64_t) std::ceil (h.u0 / gs));
            const int64_t k1 = std::min (gridStart + n - 1, (int64_t) std::floor (h.u1 / gs));
            for (int64_t k = k0; k <= k1; ++k)
            {
                const double z = pyMin (1.0, pyMax (0.0, ((double) k * gs - h.u0) / pyMax (h.u1 - h.u0, 1e-9)));
                c[(size_t) (k - gridStart)] = v0 + (v1 - v0) * (0.5 - 0.5 * std::cos (kPi * z));
            }
        }
        return c;
    }

    /** render._phase_locks: phOut changed in place. */
    void phaseLocks (const std::vector<double>& a, const std::vector<double>& nodes, const std::vector<double>& U,
                     std::vector<double>& phOut, const RenderOptions& opts, const PowFn& pw)
    {
        const int64_t nP = (int64_t) a.size() - 1;
        std::vector<double> P ((size_t) nP);
        for (int64_t i = 0; i < nP; ++i)
            P[(size_t) i] = a[(size_t) i + 1] - a[(size_t) i];
        const double detune = pw (2.0, opts.lockCents / 1200.0) - 1.0;
        const double detuneMax = pw (2.0, opts.lockMaxCents / 1200.0) - 1.0;
        size_t kPrev = 0;
        for (int64_t j = 1; j < nP; ++j)
        {
            const double before = P[(size_t) j - 1], after = P[(size_t) j];
            if (! (std::max (after / before, before / after) > opts.lockJump) || j < 3 || nP - j < 3)
                continue;
            const int64_t b0 = std::max<int64_t> (0, j - 5);
            const double q = dsp::npMedian (P.data() + j, (size_t) std::min<int64_t> (5, nP - j))
                           / dsp::npMedian (P.data() + b0, (size_t) (j - b0));
            if (pyMax (q, 1.0 / q) <= opts.lockJump)
                continue;
            const size_t k = dsp::searchSortedLeft (nodes.data(), nodes.size(), a[(size_t) j]);
            const double run = U[k] - U[kPrev];
            const double rate = (phOut[k] - phOut[kPrev]) / run;            // output pulses per sample over the stretch
            const double e = std::floor (phOut[k] + 0.5) - phOut[k];
            const double X = pyMin (std::abs (e) / (rate * detune), run);
            if (X > 0.0)
            {
                const double cap = rate * X * detuneMax;
                const double by = pyMax (-cap, pyMin (cap, e));
                const double from = U[k] - X;
                // (up to 'from' the ramp is 0 and adds nothing)
                for (size_t i = dsp::searchSortedRight (U.data(), U.size(), from); i < U.size(); ++i)
                    phOut[i] = phOut[i] + by * std::min (std::max ((U[i] - from) / X, 0.0), 1.0);
            }
            kPrev = k;
        }
        for (size_t i = 1; i < phOut.size(); ++i)                           // np.maximum.accumulate
            if (! (phOut[i] >= phOut[i - 1]) && ! std::isnan (phOut[i]))
                phOut[i] = phOut[i - 1];
    }

    /** More synthesis marks than any call can hold (8 TiB per array): the Python's np.arange (J + 1) raises
        MemoryError long before. */
    constexpr double kMaxSynthesisMarks = 1099511627776.0;      // 2^40

    enum class SpanResult { ok, tooShort, refused };

    /** render._psola_span of the marks o.a into o.s, o.idx, o.L, o.R: tooShort if the span is too short (None); refused
        where the Python raises: the output phase is not finite (2^(cents / 1200) overflowed: int (math.floor (inf)) is an
        OverflowError, of NaN a ValueError) or asks for more than kMaxSynthesisMarks marks. */
    SpanResult psolaSpan (const TimeMap& tm, const PlanShift& ps, const std::vector<uint8_t>& prot,
                          const RenderOptions& opts, const PowFn& pw, VoicedSpan& o)
    {
        const std::vector<double>& a = o.a;
        const RenderOptions::GrainRule rule = opts.grainRule;
        const int64_t K1 = (int64_t) a.size();
        const int64_t K = K1 - 1;
        const double PK = a[(size_t) K] - a[(size_t) K - 1];
        const double tEnd = a[(size_t) K] + 0.5 * PK;
        const size_t kn0 = dsp::searchSortedRight (tm.p.data(), tm.p.size(), a[0]);
        const size_t kn1 = dsp::searchSortedLeft (tm.p.data(), tm.p.size(), tEnd);
        std::vector<double> nodes (a);
        for (size_t k = kn0; k < kn1; ++k)
            nodes.push_back (tm.p[k]);
        nodes.push_back (tEnd);
        std::sort (nodes.begin(), nodes.end());
        nodes.erase (std::unique (nodes.begin(), nodes.end()), nodes.end());     // np.unique
        std::vector<double> ar ((size_t) K1);
        for (int64_t k = 0; k < K1; ++k)
            ar[(size_t) k] = (double) k;
        const size_t nn = nodes.size();
        std::vector<double> phIn (nn), U (nn), r (nn);
        for (size_t k = 0; k < nn; ++k)
        {
            phIn[k] = phaseIn (nodes[k], a.data(), K1, ar);
            U[k] = tm.fwd (nodes[k]);
            r[k] = pw (2.0, ps.at (nodes[k]) / 1200.0);
        }
        std::vector<double> phOut (nn, 0.0);
        for (size_t k = 0; k + 1 < nn; ++k)
        {
            const double dphi = 0.5 * (r[k] + r[k + 1]) * (U[k + 1] - U[k]) * ((phIn[k + 1] - phIn[k]) / (nodes[k + 1] - nodes[k]));
            phOut[k + 1] = k == 0 ? dphi : phOut[k] + dphi;           // np.cumsum
        }
        if (opts.lockJump > 0.0)
            phaseLocks (a, nodes, U, phOut, opts, pw);
        const double jf = std::floor (phOut[nn - 1] + 1e-9);
        if (! std::isfinite (jf))
            return SpanResult::refused;
        if (jf < 2.0)
            return SpanResult::tooShort;
        if (jf > kMaxSynthesisMarks)
            return SpanResult::refused;
        const int64_t J = (int64_t) jf;
        std::vector<double> ts ((size_t) J + 1), want ((size_t) J + 1);
        o.s.resize ((size_t) J + 1);
        for (int64_t j = 0; j <= J; ++j)
            ts[(size_t) j] = dsp::npInterp ((double) j, phOut.data(), nodes.data(), nn);
        ts[0] = a[0];
        for (int64_t j = 0; j <= J; ++j)
        {
            o.s[(size_t) j] = tm.fwd (ts[(size_t) j]);
            want[(size_t) j] = phaseIn (ts[(size_t) j], a.data(), K1, ar);
        }
        o.idx = selectGrains (want, prot, opts.hysteresis, K, opts.hystRampMarks);
        const size_t Js = (size_t) J + 1;
        std::vector<double> SL (Js), SR (Js), PL ((size_t) K1), PR ((size_t) K1);
        for (size_t j = 0; j < Js; ++j)
        {
            SL[j] = j == 0 ? o.s[1] - o.s[0] : o.s[j] - o.s[j - 1];
            SR[j] = j + 1 < Js ? o.s[j + 1] - o.s[j] : o.s[Js - 1] - o.s[Js - 2];
        }
        for (int64_t i = 0; i < K1; ++i)
        {
            PL[(size_t) i] = i == 0 ? a[1] - a[0] : a[(size_t) i] - a[(size_t) i - 1];
            PR[(size_t) i] = i + 1 < K1 ? a[(size_t) i + 1] - a[(size_t) i] : a[(size_t) K] - a[(size_t) K - 1];
        }
        o.L.resize (Js);
        o.R.resize (Js);
        for (size_t j = 0; j < Js; ++j)
        {
            const double pl = PL[(size_t) o.idx[j]];
            const double pr = PR[(size_t) o.idx[j]];
            if (rule == RenderOptions::GrainRule::source)
            {
                o.L[j] = pl;
                o.R[j] = pr;
            }
            else if (rule == RenderOptions::GrainRule::max)
            {
                o.L[j] = std::isnan (pl) || std::isnan (SL[j]) ? kNaN : std::max (pl, SL[j]);
                o.R[j] = std::isnan (pr) || std::isnan (SR[j]) ? kNaN : std::max (pr, SR[j]);
            }
            else
            {
                o.L[j] = std::isnan (pl) || std::isnan (SL[j]) ? kNaN : std::min (pl, SL[j]);
                o.R[j] = std::isnan (pr) || std::isnan (SR[j]) ? kNaN : std::min (pr, SR[j]);
            }
        }
        return SpanResult::ok;
    }

    /** render._sounds_on for the edge e of the take (indices into xe, the high band with its context). */
    bool soundsOn (const Channels& xe, int64_t e, int64_t p, int64_t F, double db, const PowFn& pw) noexcept
    {
        if (e < F || e + F > xe.N)
            return false;
        double power[3] = { 0.0, 0.0, 0.0 };
        const int64_t at[3] = { e - F, e, p };
        for (int i = 0; i < 3; ++i)
            for (const double* ch : xe.in)
            {
                double pe, pd;
                windowPower (ch, xe.N, at[i], F, pe, pd);
                power[i] += pe;
            }
        return pyMin (power[0], power[1]) >= power[2] * pw (10.0, -0.1 * db);
    }

    struct SpliceIv { double pa, pb; int kind; };   // kind 0 'marks', 1 'unmarked'

    //==========================================================================
    /** *error = text without letting a failed allocation of the text itself escape (the text is then dropped). */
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

    RenderStatus fail (RenderStatus s, const std::string& why, std::string* error, std::vector<std::vector<double>>& y) noexcept
    {
        y.clear();
        setError (error, why.c_str());
        return s;
    }

    /** The status of a parallel stage that did not complete: cancelled only if the flag is set, else a worker ran
        out of memory (parallelFor reports both as false). */
    RenderStatus stageFailed (const analysis::RunOptions& run, const char* stage, std::string* error,
                              std::vector<std::vector<double>>& y) noexcept
    {
        y.clear();
        if (run.isCancelled())
        {
            setError (error, "cancelled");
            return RenderStatus::cancelled;
        }
        try
        {
            if (error != nullptr)
                *error = std::string ("out of memory (") + stage + ")";
        }
        catch (...)
        {
            setError (error, "out of memory");
        }
        return RenderStatus::outOfMemory;
    }

    /** Wall-clock laps of the stages (RenderDebug::stageMs). */
    struct StageClock
    {
        RenderDebug* dbg;
        std::chrono::steady_clock::time_point t = std::chrono::steady_clock::now();
        void lap (const char* name)
        {
            const auto now = std::chrono::steady_clock::now();
            if (dbg != nullptr)
                dbg->stageMs.emplace_back (name, std::chrono::duration<double, std::milli> (now - t).count());
            t = now;
        }
    };

    /** The threads a call uses: one per 2^18 samples of work, at most the requested number. */
    analysis::RunOptions effectiveRun (const analysis::RunOptions& run, int64_t samples) noexcept
    {
        analysis::RunOptions r = run;
        const int64_t req = analysis::f0detail::resolveThreads (run.numThreads);
        const int64_t byWork = samples / ((int64_t) 1 << 18);
        r.numThreads = (int) std::max<int64_t> (1, std::min<int64_t> (req, byWork));
        return r;
    }

    RenderStatus renderImpl (const RenderInput& in, std::vector<std::vector<double>>& y, RenderInfo* infoOut,
                             const RenderOptions& opts, const analysis::RunOptions& runIn, std::string* error,
                             RenderDebug* dbg)
    {
        StageClock clock { dbg };
        RenderInfo info;
        RenderInfo& I = infoOut != nullptr ? *infoOut : info;
        I = RenderInfo();
        if (const char* e = opts.check())
            return fail (RenderStatus::invalidArgument, e, error, y);
        if (const char* e = checkArrays (in, true))
            return fail (RenderStatus::invalidArgument, e, error, y);
        std::vector<std::vector<double>> pre, post;
        std::string err = prepareAudio (in, pre, post);
        if (! err.empty())
            return fail (RenderStatus::invalidArgument, err, error, y);
        const double sr = in.sampleRate;
        if (! (std::isfinite (sr) && sr > 0.0))
            return fail (RenderStatus::invalidArgument, "sr must be finite and > 0", error, y);
        err = checkPlan (in.plan);
        if (! err.empty())
            return fail (RenderStatus::invalidArgument, err, error, y);
        if (in.outLen < -1)
            return fail (RenderStatus::invalidArgument, "out_len must be >= 0", error, y);
        if (std::isinf (in.burstLevelRefDb))
            return fail (RenderStatus::invalidArgument, "burstLevelRefDb must be NaN (the take's own level) or finite",
                         error, y);
        if (in.widestFrameHalfRef < 0 || in.widestFrameHalfRef > ((int64_t) 1 << 30))
            return fail (RenderStatus::invalidArgument, "widestFrameHalfRef must be in [0, 2^30]", error, y);
        if (in.numBursts < 0 || (in.numBursts > 0 && in.bursts == nullptr))
            return fail (RenderStatus::invalidArgument, "bursts is null but numBursts is not 0 (or negative)", error, y);
        const RenderInput::TakeAxes& axes = in.takeAxes;
        if (axes.outTime != nullptr)                // a region render: the same plan on the take's own axes
        {
            PlanView onTake = in.plan;
            onTake.outTime = axes.outTime;
            err = checkPlan (onTake);
            if (err.empty() && (axes.gridStart < 0 || axes.sampleStart < 0 || std::abs (axes.outShift) > ((int64_t) 1 << 50)
                                || axes.gridStart > ((int64_t) 1 << 50) || axes.sampleStart > ((int64_t) 1 << 50)))
                err = "takeAxes is out of range";
            if (! err.empty())
                return fail (RenderStatus::invalidArgument, err, error, y);
        }
        // P2 formant curve (render.formant_curve): finite, within +-kFormantMaxCents; all zeros = none (bit for bit)
        bool formantOn = false;
        if (in.plan.formantCents != nullptr)
        {
            for (int64_t k = 0; k < in.plan.size; ++k)
            {
                const double v = in.plan.formantCents[k];
                if (! std::isfinite (v))
                    return fail (RenderStatus::invalidArgument, "plan.formant_cents is not finite", error, y);
                if (std::abs (v) > kFormantMaxCents)
                    return fail (RenderStatus::invalidArgument, "plan.formant_cents beyond +-2400 cents", error, y);
                if (v != 0.0)
                    formantOn = true;
            }
        }
        const PlanView& plan = in.plan;
        const int C = in.x.numChannels;
        const int64_t n = in.x.numSamples;
        int64_t o0 = in.outStart;                   // (a region render's: on the take's axis from the band split on)
        const int64_t M = in.outLen < 0 ? n : in.outLen;
        if (M > ((int64_t) 1 << 40) || std::abs (o0) > ((int64_t) 1 << 50))
            return fail (RenderStatus::invalidArgument, "output window too large", error, y);
        I.outStart = o0;
        I.outLen = M;
        const analysis::RunOptions run = effectiveRun (runIn, n + M);
        if (dbg != nullptr)
            dbg->threadsUsed = run.numThreads;
        const PowFn pw { dbg != nullptr ? dbg->powFn : nullptr };
        const bool keep = dbg != nullptr && dbg->keep;
        const int64_t nPre = (int64_t) pre[0].size();
        const int64_t nPost = (int64_t) post[0].size();

        // ---- identity: a bit-identical copy of the input (shifted into the window)
        bool identity = ! formantOn;                // a formant curve makes the plan no identity (DESIGN_edit 7.6)
        for (int64_t k = 0; k < plan.size && identity; ++k)
            if (! (plan.shiftCents[k] == 0.0 && plan.outTime[k] == (double) k * plan.stepS))
                identity = false;
        if (identity || n == 0)
        {
            I.identityPath = true;
            zeros (y, C, M);
            int64_t a = std::max<int64_t> (0, o0), b = std::min<int64_t> (n, o0 + M);
            if (b > a)
            {
                for (int c = 0; c < C; ++c)
                    for (int64_t i = a; i < b; ++i)
                        y[(size_t) c][(size_t) (i - o0)] = in.x.at (c, i);
                I.identitySamples = b - a;
            }
            a = std::max<int64_t> (-nPre, o0);
            b = std::min<int64_t> (0, o0 + M);
            if (b > a)
                for (int c = 0; c < C; ++c)
                    std::copy (pre[(size_t) c].begin() + (a + nPre), pre[(size_t) c].begin() + (b + nPre),
                               y[(size_t) c].begin() + (a - o0));
            a = std::max<int64_t> (n, o0);
            b = std::min<int64_t> (n + nPost, o0 + M);
            if (b > a)
                for (int c = 0; c < C; ++c)
                    std::copy (post[(size_t) c].begin() + (a - n), post[(size_t) c].begin() + (b - n),
                               y[(size_t) c].begin() + (a - o0));
            if (n > 0)
            {
                const int64_t h = std::max<int64_t> (0, std::min<int64_t> (n, o0));
                I.lostHeadS = (double) h / sr;
                I.lostTailS = (double) std::max<int64_t> (0, n - std::max<int64_t> (0, o0 + M)) / sr;
                // xm0 = np.nan_to_num (xc.mean (axis=0)) of the input as given (non-finite samples included)
                std::vector<double> xm0 ((size_t) n);
                for (int64_t i = 0; i < n; ++i)
                {
                    double acc = 0.0;
                    if (C == 1)
                        acc = in.x.at (0, i);
                    else
                    {
                        for (int c = 0; c < C; ++c)
                            acc += in.x.at (c, i);
                        acc = acc / (double) C;
                    }
                    xm0[(size_t) i] = std::isfinite (acc) ? acc : 0.0;
                }
                for (double& v : xm0)
                    v = v * v;                                  // xm0 ** 2
                const double e = sumOfSquared (xm0.data(), n);
                const int64_t t0 = std::max<int64_t> (0, o0 + M);
                const double lost = sumOfSquared (xm0.data(), h) + sumOfSquared (xm0.data() + std::min (t0, n), n - std::min (t0, n));
                I.lostEnergy = e > 0.0 ? lost / e : 0.0;
            }
            return RenderStatus::ok;
        }

        clock.lap ("prepare");
        // ---- band split (LF around PSOLA) and the region's mono high band. The take is not copied: xe is built
        // straight from in.x (non-finite samples as 0), and the identity zones / lost energy below read in.x again
        std::vector<std::vector<double>> hiE, lfE;
        std::vector<double> xmStore;
        int64_t nBad = 0;
        if (! splitBands (in.x, pre, post, sr, opts, hiE, &lfE, xmStore, nBad, run) || run.isCancelled())
            return stageFailed (run, "band split", error, y);
        if (nBad > 0)
            I.nNonfiniteInput = nBad;
        const double* xm = xmStore.empty() ? hiE[0].data() + nPre : xmStore.data();   // mono: the high band itself
        const bool haveLf = opts.lfSplitHz > 0.0;
        // ---- the axes of every position below. A region render (RenderInput::TakeAxes) computes them on the take's own
        // axes: the same operations on the same numbers as in the take's full render, so every rounding, tie and
        // comparison (ceil / floor of a position, an island that ends exactly on a voiced span's first mark, a frame that
        // lies half way between two samples) falls as it does there. Only where samples or frames of this input are read
        // the whole number inShift comes off again (exact: it is a multiple of the position's last bit and the result is
        // no larger). Any other render: both shifts are 0 and nothing changes.
        const bool fromTake = axes.outTime != nullptr;
        const int64_t inShift = fromTake ? axes.sampleStart : 0;        // the position of x[0]
        const int64_t outShift = fromTake ? axes.outShift : 0;          // the position of this render's output sample 0
        const double inShiftD = (double) inShift, outShiftD = (double) outShift;
        o0 += outShift;
        const double shIn = (double) (nPre - inShift);                  // position -> index into the arrays with context
        PlanView mapPlan = plan;
        if (fromTake)
            mapPlan.outTime = axes.outTime;
        const TimeMap tmPlan = timeMapFromPlan (mapPlan, sr, fromTake ? axes.gridStart : 0);
        I.nPlanRepairs = tmPlan.nRepaired;
        PlanShift ps;
        ps.init (plan, sr, fromTake ? axes.gridStart : 0);

        clock.lap ("bands");
        // ---- voiced spans from the marks, validated by the voicing frames
        const std::vector<uint8_t> vf = voicingFrames (in);     // empty unless a track is present (TrackView::present)
        VoicedFrac vfrac;
        if (! vf.empty())
        {
            vfrac.vf = vf.data();
            vfrac.nvf = (int64_t) vf.size();
            vfrac.hopSmp = in.f0.hopS * sr;
        }
        PreparedMarks pm;
        if (! prepareMarks (in, xm, n, sr, opts, vfrac, pm, run) || run.isCancelled())
            return stageFailed (run, "mark refinement", error, y);
        I.nMarksInserted = pm.nInserted;
        std::vector<double> mf = std::move (pm.mf);
        std::vector<double> mk = std::move (pm.mk);
        std::vector<std::pair<int64_t, int64_t>> spans = std::move (pm.spans);

        clock.lap ("marks");
        // ---- mark check: half-period marks repaired, suspect spans to the mark-tolerant path
        std::vector<SpliceIv> spliceIv;
        if (opts.checkMarks && ! spans.empty())
        {
            const size_t S = spans.size();
            std::vector<std::vector<uint8_t>> keeps (S);
            std::vector<MarkStatus> status (S);
            std::vector<std::string> why (S);
            std::vector<double> mfIn (fromTake ? mf : std::vector<double>());        // the marks as samples of x
            for (double& v : mfIn)
                v -= inShiftD;
            const double* mfX = fromTake ? mfIn.data() : mf.data();
            const bool checked = analysis::f0detail::parallelFor ((int64_t) S, 1, run.numThreads, run.cancel,
                                                                  [&] (int64_t b, int64_t e)
            {
                for (int64_t s = b; s < e; ++s)
                {
                    const auto [i0, i1] = spans[(size_t) s];
                    status[(size_t) s] = checkSpanMarks (xm, n, mfX + i0, i1 - i0 + 1, opts,
                                                         keeps[(size_t) s], why[(size_t) s]);
                }
            });
            if (! checked || run.isCancelled())
                return stageFailed (run, "mark check", error, y);
            std::vector<uint8_t> keepAll (mf.size(), 1);
            for (size_t s = 0; s < S; ++s)
            {
                const auto [i0, i1] = spans[s];
                I.markCheck.push_back ({ mf[(size_t) i0] / sr, mf[(size_t) i1] / sr, status[s], why[s] });
                if (status[s] == MarkStatus::fixed)
                    for (int64_t i = i0; i <= i1; ++i)
                        keepAll[(size_t) i] = keepAll[(size_t) i] && keeps[s][(size_t) (i - i0)];
            }
            int64_t dropped = 0;
            for (uint8_t k : keepAll)
                dropped += k ? 0 : 1;
            I.nMarksDropped = dropped;
            if (dropped > 0)
            {
                std::vector<int64_t> newIdx (mf.size());
                int64_t cnt = 0;
                for (size_t i = 0; i < mf.size(); ++i)
                {
                    cnt += keepAll[i] ? 1 : 0;
                    newIdx[i] = cnt - 1;
                }
                std::vector<std::pair<int64_t, int64_t>> sp2;
                for (const auto& [i0, i1] : spans)
                {
                    int64_t first = -1, last = -1;
                    for (int64_t i = i0; i <= i1; ++i)
                        if (keepAll[(size_t) i])
                        {
                            if (first < 0)
                                first = i;
                            last = i;
                        }
                    sp2.emplace_back (newIdx[(size_t) first], newIdx[(size_t) last]);
                }
                std::vector<double> mf2, mk2;
                for (size_t i = 0; i < mf.size(); ++i)
                    if (keepAll[i])
                    {
                        mf2.push_back (mf[i]);
                        mk2.push_back (mk[i]);
                    }
                mf.swap (mf2);
                mk.swap (mk2);
                spans.swap (sp2);
            }
            std::vector<std::pair<int64_t, int64_t>> kept;
            for (size_t s = 0; s < S; ++s)
            {
                const auto [i0, i1] = spans[s];
                if (status[s] == MarkStatus::suspect)
                {
                    spliceIv.push_back ({ mf[(size_t) i0], mf[(size_t) i1], 0 });
                    ++I.nSuspectSpans;
                }
                else
                    kept.push_back (spans[s]);
            }
            spans.swap (kept);
        }
        if (opts.spliceF0MinHz > 0.0 && ! spans.empty())
        {
            std::vector<std::pair<int64_t, int64_t>> keepSp;
            std::vector<double> g;
            for (const auto& [i0, i1] : spans)
            {
                g.clear();
                for (int64_t i = i0; i < i1; ++i)
                    g.push_back (mf[(size_t) i + 1] - mf[(size_t) i]);
                if (sr / dsp::npMedian (g.data(), g.size()) >= opts.spliceF0MinHz)
                    spliceIv.push_back ({ mf[(size_t) i0], mf[(size_t) i1], 0 });
                else
                    keepSp.emplace_back (i0, i1);
            }
            spans.swap (keepSp);
        }
        clock.lap ("mark check");
        // ---- bursts (outside voiced interiors)
        std::vector<std::pair<double, double>> exclude;
        for (const auto& [i0, i1] : spans)
            exclude.emplace_back (mf[(size_t) i0 + 1] - inShiftD, mf[(size_t) i1] - inShiftD);
        for (const SpliceIv& s : spliceIv)
            exclude.emplace_back (s.pa - inShiftD, s.pb - inShiftD);
        bool emptyClasses = false;
        std::vector<int64_t> givenBursts;
        if (in.bursts != nullptr)
        {
            // a region render's bursts: the take's full render found them (RenderInput::bursts); sorted and unique
            // inside the take, as detect_bursts returns them
            for (int64_t i = 0; i < in.numBursts; ++i)
                if (in.bursts[i] >= 0 && in.bursts[i] < n)
                    givenBursts.push_back (in.bursts[i]);
            std::sort (givenBursts.begin(), givenBursts.end());
            givenBursts.erase (std::unique (givenBursts.begin(), givenBursts.end()), givenBursts.end());
        }
        std::vector<int64_t> bursts = in.bursts != nullptr
            ? std::move (givenBursts)
            : detectBursts (xm, n, sr, exclude, in.classes, in.numClasses, 0.010, opts, run.cancel, &emptyClasses,
                            in.burstLevelRefDb, &I.burstLevelDb);
        if (run.isCancelled())
            return fail (RenderStatus::cancelled, "cancelled", error, y);
        if (emptyClasses)
            return fail (RenderStatus::invalidArgument, "classes is empty (the Python raises IndexError in "
                         "detect_bursts); pass no classes instead", error, y);
        for (int64_t& b : bursts)
            b += inShift;
        I.bursts = bursts;

        clock.lap ("bursts");
        // ---- marks past the span ends (they depend on the sound alone, not on the time map); the plan's curves are held
        // over them
        std::vector<double> shiftHeld, formantHeld;
        PlanShift pf;                                // P2: _formant_cents_at (on ps's grid: no copy of its own)
        if (formantOn)
            pf.initCurve (ps, plan.formantCents);
        if (opts.extendMarks && ! spans.empty())
        {
            std::vector<std::pair<double, double>> stops;
            for (const SpliceIv& s : spliceIv)
                stops.emplace_back (s.pa, s.pb);
            std::sort (stops.begin(), stops.end());
            std::vector<Hold> holds;
            if (! extendSpans (xm, inShift, n, mf, spans, stops, bursts, sr, opts, pw, holds, I.nSpansJoined,
                               I.nMarksExtended, run) || run.isCancelled())
                return stageFailed (run, "mark extension", error, y);
            const int64_t gridStart = fromTake ? axes.gridStart : 0;
            shiftHeld = holdCurve (plan.shiftCents, ps, holds, plan.stepS, gridStart);
            ps.sh = shiftHeld.data();
            if (formantOn)
            {
                formantHeld = holdCurve (plan.formantCents, pf, holds, plan.stepS, gridStart);
                pf.sh = formantHeld.data();
            }
        }
        I.marksF = mf;
        I.shiftUsed.assign (ps.sh, ps.sh + ps.n);

        // ---- voiced frames without marks (part D): runs of >= splice_min_s that no mark span's grains reach
        if (opts.spliceUnmarked && vfrac.valid())
        {
            const int64_t nvf = vfrac.nvf;
            const double hopSmp = vfrac.hopSmp;
            const int64_t frame0 = fromTake ? rhu (inShiftD / hopSmp) : 0;          // the take's index of vf[0]
            std::vector<double> tf ((size_t) nvf);
            for (int64_t k = 0; k < nvf; ++k)
                tf[(size_t) k] = (double) (frame0 + k) * hopSmp;
            std::vector<uint8_t> cov ((size_t) nvf, 0);
            auto mark = [&] (double lo, double hi, bool rightOpen)
            {
                const size_t a = dsp::searchSortedLeft (tf.data(), tf.size(), lo);
                const size_t b = dsp::searchSortedRight (tf.data(), tf.size(), hi);
                (void) rightOpen;
                for (size_t k = a; k < b; ++k)
                    cov[k] = 1;
            };
            for (const auto& [i0, i1] : spans)
            {
                const double lo = mf[(size_t) i0] - (mf[(size_t) i0 + 1] - mf[(size_t) i0]);
                const double hi = mf[(size_t) i1] + (mf[(size_t) i1] - mf[(size_t) i1 - 1]);
                mark (lo, hi, true);
            }
            for (const SpliceIv& s : spliceIv)
                mark (s.pa - 0.5 * hopSmp, s.pb + 0.5 * hopSmp, true);
            int64_t nUn = 0;
            int64_t ra = -1;
            for (int64_t k = 0; k <= nvf; ++k)
            {
                const bool un = k < nvf && vf[(size_t) k] && ! cov[(size_t) k];
                nUn += un ? 1 : 0;
                if (un && ra < 0)
                    ra = k;
                else if (! un && ra >= 0)
                {
                    const double pa = std::max (inShiftD, tf[(size_t) ra] - 0.5 * hopSmp);
                    const double pb = std::min ((double) (inShift + n), tf[(size_t) k - 1] + 0.5 * hopSmp);
                    if (pb - pa >= opts.spliceMinS * sr)
                        spliceIv.push_back ({ pa, pb, 1 });
                    ra = -1;
                }
            }
            I.unmarkedVoicedS = (double) nUn * in.f0.hopS;
        }

        if (! spliceIv.empty() && ! bursts.empty())
        {
            // unmarked runs are cut around bursts. The Python passes every burst over every piece of every run
            // (runs x bursts); the same pieces come out of this single pass per run, because the bursts are sorted:
            // - a burst whose zone [bl, bh] = [b - 5 ms, b + 30 ms] ends at or before the run's start (bh <= pa) or
            //   starts at or after its end (bl >= pb) leaves every piece as it is (pieces lie inside [pa, pb]), and
            //   bl, bh do not decrease with b, so the bursts that can cut form one contiguous range;
            // - a piece cut off on the left of a burst ends at that burst's bl, which no later burst's bl is below,
            //   so later bursts leave it as it is (bl >= v): only the last piece, the one that still ends at the
            //   run's end, can be cut again.
            const double zoneLo = 0.005 * sr, zoneHi = 0.030 * sr, minLen = opts.spliceMinS * sr;
            std::vector<SpliceIv> cut;
            for (const SpliceIv& s : spliceIv)
            {
                if (s.kind != 1)
                {
                    cut.push_back (s);
                    continue;
                }
                const double pa = s.pa;
                bool open = true;               // the piece (u, s.pb) is still there
                double u = pa;
                const double v = s.pb;
                // first burst with bh > pa (bh = b + 30 ms, non-decreasing in b)
                auto it = std::partition_point (bursts.begin(), bursts.end(), [zoneHi, pa] (int64_t b)
                {
                    return (double) b + zoneHi <= pa;
                });
                for (; open && it != bursts.end(); ++it)
                {
                    const double bl = (double) *it - zoneLo;
                    const double bh = (double) *it + zoneHi;
                    if (bl >= v)
                        break;                  // this burst and every later one start at or after the run's end
                    if (bh <= u)
                        continue;
                    if (bl - u >= minLen)
                        cut.push_back ({ u, bl, s.kind });
                    if (v - bh >= minLen)
                        u = bh;
                    else
                        open = false;
                }
                if (open)
                    cut.push_back ({ u, v, s.kind });
            }
            spliceIv.swap (cut);
        }
        std::sort (spliceIv.begin(), spliceIv.end(), [] (const SpliceIv& a, const SpliceIv& b)
        {
            return std::tie (a.pa, a.pb, a.kind) < std::tie (b.pa, b.pb, b.kind);
        });
        if (keep)
            for (const SpliceIv& s : spliceIv)
            {
                dbg->spliceIvA.push_back (s.pa);
                dbg->spliceIvB.push_back (s.pb);
                dbg->spliceIvKind.push_back (s.kind);
            }
        std::vector<std::pair<double, double>> voicedIv;
        for (const auto& [i0, i1] : spans)
            voicedIv.emplace_back (mf[(size_t) i0], mf[(size_t) i1] + 0.5 * (mf[(size_t) i1] - mf[(size_t) i1 - 1]));
        for (const SpliceIv& s : spliceIv)
            voicedIv.emplace_back (s.pa, s.pb);
        I.voicedIv = voicedIv;
        // the spans with a pulse of the voice in front of their first mark (render: firsts)
        std::vector<FirstMark> firsts;
        if (opts.leadPeriods > 0.0 && ! spans.empty())
        {
            std::vector<uint8_t> found (spans.size(), 0);
            const bool done = analysis::f0detail::parallelFor ((int64_t) spans.size(), 1, run.numThreads, run.cancel,
                                                               [&] (int64_t b, int64_t e)
            {
                for (int64_t s = b; s < e; ++s)
                {
                    const size_t i0 = (size_t) spans[(size_t) s].first;
                    found[(size_t) s] = pulseBefore (xm, n, rhu (mf[i0]) - inShift, mf[i0 + 1] - mf[i0], opts.leadRMin) ? 1 : 0;
                }
            });
            if (! done || run.isCancelled())
                return stageFailed (run, "first marks", error, y);
            for (size_t s = 0; s < spans.size(); ++s)
                if (found[s])
                {
                    const size_t i0 = (size_t) spans[s].first;
                    firsts.push_back ({ mf[i0], mf[i0 + 1] - mf[i0] });
                }
        }
        std::vector<IslandInfo> islands;
        int64_t nFix = 0;
        const TimeMap tm = rigidise (tmPlan, bursts, voicedIv, sr, opts, firsts, islands, nFix);
        std::vector<std::pair<double, double>> leadOut;     // the rigid stretches in front of first marks (output)
        for (const FirstMark& f : firsts)
        {
            const size_t k = dsp::searchSortedLeft (tm.p.data(), tm.p.size(), f.m - 1e-6);
            if (k > 0 && k < tm.p.size() && std::abs ((tm.q[k] - tm.q[k - 1]) - (tm.p[k] - tm.p[k - 1])) <= 1e-9
                && std::abs (tm.q[k - 1] - tmPlan.fwd (tm.p[k - 1])) > 1e-9)
                leadOut.emplace_back (tm.q[k - 1], tm.q[k]);
        }
        if (keep)
        {
            for (const FirstMark& f : firsts)
                dbg->firsts.push_back (f.m);
            for (const auto& [a, b] : leadOut)
                dbg->leadOut.insert (dbg->leadOut.end(), { a, b });
        }
        I.islands = islands;
        I.effMapP = tm.p;
        I.effMapQ = tm.q;
        I.nMonotoneFixes = nFix;
        const std::vector<double> slopes = tm.segSlopes();
        const int64_t nseg = (int64_t) slopes.size();
        const std::vector<double>& gp = tmPlan.p;
        std::vector<double> coreLo, coreHi, coreLoOut, coreHiOut;
        for (const IslandInfo& isl : islands)
        {
            coreLo.push_back (isl.lo);
            coreHi.push_back (isl.hi);
            coreLoOut.push_back (isl.lo + isl.offset);
            coreHiOut.push_back (isl.hi + isl.offset);
        }
        auto needsProcessing = [&] (double lo, double hi, bool withFormant)
        {
            const size_t j0 = dsp::searchSortedLeft (gp.data(), gp.size(), lo);
            const size_t j1 = dsp::searchSortedRight (gp.data(), gp.size(), hi);
            for (size_t j = j0; j < j1; ++j)
                if (ps.sh[j] != 0.0)
                    return true;
            if (ps.at (lo) != 0.0 || ps.at (hi) != 0.0)
                return true;
            if (withFormant && formantOn)
            {
                // a formant shift alone also needs PSOLA; the mark-tolerant path does not shift formants
                for (size_t j = j0; j < j1; ++j)
                    if (pf.sh[j] != 0.0)
                        return true;
                if (pf.at (lo) != 0.0 || pf.at (hi) != 0.0)
                    return true;
            }
            const int64_t k0 = std::max<int64_t> (0, (int64_t) dsp::searchSortedRight (tm.p.data(), tm.p.size(), lo) - 1);
            const int64_t k1 = std::min<int64_t> (nseg, (int64_t) dsp::searchSortedLeft (tm.p.data(), tm.p.size(), hi));
            for (int64_t k = k0; k < k1; ++k)
                if (std::abs (slopes[(size_t) k] - 1.0) > 1e-9)
                    return true;
            return false;
        };

        clock.lap ("extension + islands");
        // ---- voiced layer: PSOLA spans
        struct PsolaReg { double sf, Lf, sl, Rl, delta, mid; };
        std::vector<PsolaReg> psolaSpans;
        std::vector<VoicedSpan> voiced;
        std::vector<double> burstsF;
        for (int64_t b : bursts)
            burstsF.push_back ((double) b);
        for (const auto& [i0, i1] : spans)
        {
            VoicedSpan o;
            o.a.assign (mf.begin() + i0, mf.begin() + i1 + 1);
            const std::vector<double>& a = o.a;
            const int64_t K1 = (int64_t) a.size();
            const double P0 = a[1] - a[0];
            const double PK = a[(size_t) K1 - 1] - a[(size_t) K1 - 2];
            const double lo = a[0] - P0;
            const double hi = a[(size_t) K1 - 1] + PK;
            if (! needsProcessing (lo, hi, true))
            {
                I.spans.push_back ({ i0, i1, false });
                continue;
            }
            std::vector<uint8_t> prot ((size_t) K1, 0);
            const size_t b0 = dsp::searchSortedLeft (burstsF.data(), burstsF.size(), lo);
            const size_t b1 = dsp::searchSortedRight (burstsF.data(), burstsF.size(), hi);
            for (size_t bi = b0; bi < b1; ++bi)
            {
                const double b = burstsF[bi];
                for (int64_t k = 0; k < K1; ++k)
                {
                    const double left = k == 0 ? a[0] - P0 : a[(size_t) k - 1];
                    const double right = k + 1 < K1 ? a[(size_t) k + 1] : a[(size_t) K1 - 1] + PK;
                    if (left <= b && b <= right)
                        prot[(size_t) k] = 1;
                }
            }
            const SpanResult spanRes = psolaSpan (tm, ps, prot, opts, pw, o);
            if (spanRes == SpanResult::refused)
                return fail (RenderStatus::invalidArgument, "plan.shift_cents is too large: the pitch ratio 2^(cents / "
                             "1200) or the number of synthesis marks of a voiced span is not finite (the Python raises "
                             "OverflowError)", error, y);
            if (spanRes == SpanResult::tooShort)
            {
                I.spans.push_back ({ i0, i1, false });
                continue;
            }
            std::vector<double> diffs;
            if (opts.grainScale != 1.0)
            {
                for (int64_t i = 0; i + 1 < K1; ++i)
                    diffs.push_back (a[(size_t) i + 1] - a[(size_t) i]);
                if (sr / dsp::npMedian (diffs.data(), diffs.size()) >= opts.grainScaleF0Hz)
                    for (size_t j = 0; j < o.s.size(); ++j)
                        if (ps.at (a[(size_t) o.idx[j]]) <= opts.grainScaleMaxCents)
                        {
                            o.L[j] = o.L[j] * opts.grainScale;
                            o.R[j] = o.R[j] * opts.grainScale;
                        }
            }
            const size_t Js = o.s.size();
            // P2 formant shift: per grain rho = 2^(formant at its source mark / 1200); empty where the span has none
            if (formantOn)
            {
                std::vector<double> fphi (Js);
                bool any = false;
                for (size_t j = 0; j < Js; ++j)
                {
                    fphi[j] = pf.at (a[(size_t) o.idx[j]]);
                    any = any || fphi[j] != 0.0;
                }
                if (any)
                {
                    o.rho.resize (Js);
                    for (size_t j = 0; j < Js; ++j)
                    {
                        o.rho[j] = pw (2.0, fphi[j] / 1200.0);
                        I.nFormantGrains += o.rho[j] != 1.0 ? 1 : 0;
                    }
                }
            }
            if (opts.levelMatch)
                overlapGains (o);
            else
                o.gain.assign (Js, 1.0);
            // the first grain's rising half and the last one's falling half never reach into an island core (a resampled
            // grain spans L / rho of output for L of input); where that leaves the first grain no room to rise, the span
            // fades in after its first mark instead, and out before its last one
            if (! islands.empty())
            {
                const double af = a[(size_t) o.idx[0]];
                int64_t j = (int64_t) (std::upper_bound (coreHi.begin(), coreHi.end(), af) - coreHi.begin()) - 1;
                if (j >= 0)
                {
                    double room = o.s[0] - coreHiOut[(size_t) j];
                    if (! o.rho.empty())
                        room = o.rho[0] * room;
                    o.L[0] = std::max (0.0, std::min (std::min (o.L[0], af - coreHi[(size_t) j]), room));
                    const double xf = std::min (opts.startXfS * sr, 0.5 * (o.s[1] - o.s[0]));
                    if (o.L[0] < xf)
                    {
                        o.L[0] = 0.0;
                        o.fadeIn = xf;
                    }
                }
                const double al = a[(size_t) o.idx[Js - 1]];
                j = (int64_t) (std::lower_bound (coreLo.begin(), coreLo.end(), al) - coreLo.begin());
                if (j < (int64_t) coreLo.size())
                {
                    double room = coreLoOut[(size_t) j] - o.s[Js - 1];
                    if (! o.rho.empty())
                        room = o.rho[Js - 1] * room;
                    o.R[Js - 1] = std::max (0.0, std::min (std::min (o.R[Js - 1], coreLo[(size_t) j] - al), room));
                    const double xf = std::min (opts.startXfS * sr, 0.5 * (o.s[Js - 1] - o.s[Js - 2]));
                    if (o.R[Js - 1] < xf)
                    {
                        o.R[Js - 1] = 0.0;
                        o.fadeOut = xf;
                    }
                }
            }
            if (! (std::isfinite (o.first()) && std::isfinite (o.last())))
                return fail (RenderStatus::invalidArgument, "a voiced span's output range is not finite (grain "
                             "half-widths or plan times beyond the double range: the Python raises OverflowError)",
                             error, y);
            o.ratio.resize (Js);
            for (size_t j = 0; j < Js; ++j)
                o.ratio[j] = pw (2.0, ps.at (tm.inv (o.s[j])) / 1200.0);
            I.spans.push_back ({ i0, i1, true });
            I.synMarks.push_back (o.s);
            std::vector<int64_t> gi (o.idx);
            for (auto& v : gi)
                v += i0;
            I.grainIdx.push_back (gi);
            const double delta = o.s[Js - 1] - tm.fwd (a[(size_t) o.idx[Js - 1]]);
            I.endOffsets.push_back (delta);
            const double Lf = o.fadeIn > 0.0 ? o.fadeIn : o.outL (0);
            const double Rl = o.fadeOut > 0.0 ? o.fadeOut : o.outR (Js - 1);
            psolaSpans.push_back ({ o.s[0] + o.fadeIn, Lf, o.s[Js - 1] - o.fadeOut, Rl, delta, 0.5 * (o.s[0] + o.s[Js - 1]) });
            voiced.push_back (std::move (o));
        }
        clock.lap ("psola spans");
        Channels xHi;
        for (int c = 0; c < C; ++c)
            xHi.in.push_back (hiE[(size_t) c].data());
        xHi.N = nPre + n + nPost;
        xHi.x0 = inShift - nPre;
        zeros (y, C, M);                                                  // y starts as V
        std::vector<double*> yp ((size_t) C);
        for (int c = 0; c < C; ++c)
            yp[(size_t) c] = y[(size_t) c].data();
        if (! renderSpans (voiced, xHi, yp.data(), M, o0, sr, opts, pw, run, dbg) || run.isCancelled())
            return stageFailed (run, "voiced layer", error, y);
        voiced = std::vector<VoicedSpan>();         // psolaSpans and the RenderInfo hold what follows needs

        clock.lap ("voiced layer");
        // ---- mark-tolerant path (parts A and D): WSOLA on resampled frames, registered like a PSOLA span
        Grains gT, gR;                              // its frames read at rate 1, and the resampled ones
        if (! spliceIv.empty())
        {
            std::vector<std::pair<double, double>> ext;
            for (const PsolaReg& p : psolaSpans)
                ext.emplace_back (p.sf - p.Lf, p.sl + p.Rl);
            std::sort (ext.begin(), ext.end());
            std::vector<double> extLo, extHi;
            for (const auto& e : ext)
            {
                extLo.push_back (e.first);
                extHi.push_back (e.second);
            }
            std::sort (extHi.begin(), extHi.end());
            const double Hs = (double) std::max<int64_t> (2, rhu (opts.spliceHopS * sr));
            const int64_t Dsp = std::max<int64_t> (1, rhu (opts.spliceSearchS * sr));
            const double minFade = 0.002 * sr;
            for (const SpliceIv& iv : spliceIv)
            {
                const double pa = iv.pa, pb = iv.pb;
                if (! needsProcessing (pa - Hs, pb + Hs, false))
                {
                    I.splice.push_back ({ pa / sr, pb / sr, (SpliceKind) iv.kind, false });
                    continue;
                }
                const double qa = tm.fwd (pa), qb = tm.fwd (pb);
                const int64_t J = std::max<int64_t> (1, (int64_t) std::ceil ((qb - qa) / Hs - 1e-9));
                std::vector<double> cq ((size_t) J + 1), nNom ((size_t) J + 1), rate ((size_t) J + 1);
                for (int64_t k = 0; k <= J; ++k)
                {
                    cq[(size_t) k] = qa + (double) k * Hs;
                    nNom[(size_t) k] = tm.inv (cq[(size_t) k]);
                    rate[(size_t) k] = pw (2.0, ps.at (nNom[(size_t) k]) / 1200.0);
                    // an infinite read rate: _ola_rate's cut-off 1 / rate is 0 and half / 0 raises (numba's
                    // ZeroDivisionError), whatever the window
                    if (std::isinf (rate[(size_t) k]))
                        return fail (RenderStatus::invalidArgument, "plan.shift_cents is too large: the read rate "
                                     "2^(cents / 1200) of a mark-tolerant frame is not finite (the Python raises "
                                     "ZeroDivisionError)", error, y);
                }
                const std::vector<double> hopv ((size_t) J + 1, Hs);
                for (double& v : nNom)                          // (the search reads xm: samples of x)
                    v -= inShiftD;
                std::vector<double> pSrc = splicePositions (xm, n, nNom, rate, hopv, pa - inShiftD, Dsp, opts.spliceTol,
                                                            inShiftD);
                if (fromTake)
                    for (double& v : pSrc)
                        v += inShiftD;
                if (keep)
                    dbg->spliceP.insert (dbg->spliceP.end(), pSrc.begin(), pSrc.end());
                std::vector<double> lw ((size_t) J + 1, Hs), rw ((size_t) J + 1, Hs);
                int64_t j = (int64_t) (std::upper_bound (extHi.begin(), extHi.end(), cq[0]) - extHi.begin()) - 1;
                if (j >= 0)
                    lw[0] = std::min (lw[0], std::max (minFade, cq[0] - extHi[(size_t) j]));
                j = (int64_t) (std::lower_bound (extLo.begin(), extLo.end(), cq[(size_t) J]) - extLo.begin());
                if (j < (int64_t) extLo.size())
                    rw[(size_t) J] = std::min (rw[(size_t) J], std::max (minFade, extLo[(size_t) j] - cq[(size_t) J]));
                if (! islands.empty())
                {
                    j = (int64_t) (std::upper_bound (coreHi.begin(), coreHi.end(), pSrc[0]) - coreHi.begin()) - 1;
                    if (j >= 0)
                        lw[0] = std::max (0.0, std::min (std::min (lw[0], pSrc[0] - coreHi[(size_t) j]), cq[0] - coreHiOut[(size_t) j]));
                    j = (int64_t) (std::lower_bound (coreLo.begin(), coreLo.end(), pSrc[(size_t) J]) - coreLo.begin());
                    if (j < (int64_t) coreLo.size())
                        rw[(size_t) J] = std::max (0.0, std::min (std::min (rw[(size_t) J], coreLo[(size_t) j] - pSrc[(size_t) J]),
                                                                  coreLoOut[(size_t) j] - cq[(size_t) J]));
                }
                for (int64_t jj = 0; jj <= J; ++jj)
                {
                    Grains& dst = rate[(size_t) jj] == 1.0 ? gT : gR;
                    dst.src.push_back (pSrc[(size_t) jj]);
                    dst.dst.push_back (cq[(size_t) jj]);
                    dst.lw.push_back (lw[(size_t) jj]);
                    dst.rw.push_back (rw[(size_t) jj]);
                    if (rate[(size_t) jj] == 1.0)
                        dst.gain.push_back (1.0);
                    else
                        dst.rate.push_back (rate[(size_t) jj]);
                }
                const double delta = cq[(size_t) J] - tm.fwd (pSrc[(size_t) J]);
                I.splice.push_back ({ pa / sr, pb / sr, (SpliceKind) iv.kind, true });
                I.spliceS += (pb - pa) / sr;
                psolaSpans.push_back ({ cq[0], lw[0], cq[(size_t) J], rw[(size_t) J], delta, 0.5 * (cq[0] + cq[(size_t) J]) });
            }
        }
        if (keep)
        {
            dbg->tSrc = gT.src;
            dbg->tDst = gT.dst;
            dbg->tL = gT.lw;
            dbg->tR = gT.rw;
            dbg->rSrc = gR.src;
            dbg->rDst = gR.dst;
            dbg->rL = gR.lw;
            dbg->rR = gR.rw;
            dbg->rRate = gR.rate;
        }
        if (gT.size() > 0 && ! olaRun (OlaKind::fd, xHi, yp.data(), C, M, o0, gT, opts.fdHalf, opts.fdBeta, nullptr, 0, run))
            return stageFailed (run, "tolerant path", error, y);
        if (gR.size() > 0)
        {
            const std::vector<double> table = sincTable (opts.fdHalf, opts.fdBeta, opts.sincQ);
            for (double& v : gR.src)
                v = v + shIn;
            if (! olaRun (OlaKind::rate, xHi, yp.data(), C, M, o0, gR, opts.fdHalf, opts.fdBeta, &table, opts.sincQ, run))
                return stageFailed (run, "tolerant path", error, y);
        }
        gT = Grains();
        gR = Grains();

        clock.lap ("tolerant path");
        // ---- N / LF frame centres
        const int64_t H = std::max<int64_t> (2, rhu (opts.wsolaHopS * sr));
        const int64_t Dsearch = rhu (opts.wsolaTolS * sr);
        const double qc0 = std::min (outShiftD, tm.fwd (inShiftD));
        const double qc1 = std::max ((double) (outShift + n), tm.fwd ((double) (inShift + n)));
        const int64_t kLo = (int64_t) std::floor (std::min (qc0, (double) o0) / (double) H) - 2;
        const int64_t kHi = (int64_t) std::ceil (std::max (qc1, (double) (o0 + M)) / (double) H) + 2;
        std::vector<double> qk;
        qk.reserve ((size_t) (kHi - kLo + 1));
        for (int64_t k = kLo; k <= kHi; ++k)
            qk.push_back ((double) k * (double) H);
        {
            std::vector<double> edges;
            auto addEdges = [&edges] (double lo, double hi)
            {
                const double ea = std::ceil (lo);
                const double eb = std::floor (hi);
                if (eb >= ea)
                {
                    edges.push_back (ea);
                    edges.push_back (eb);
                }
            };
            for (size_t i = 0; i < coreLoOut.size(); ++i)
                addEdges (coreLoOut[i], coreHiOut[i]);
            for (const auto& [lo, hi] : leadOut)
                addEdges (lo, hi);
            if (! edges.empty())
            {
                std::sort (edges.begin(), edges.end());
                edges.erase (std::unique (edges.begin(), edges.end()), edges.end());
                std::vector<uint8_t> keepK (qk.size(), 1);
                for (double e : edges)
                {
                    const size_t a = dsp::searchSortedLeft (qk.data(), qk.size(), e - 0.5 * (double) H);
                    const size_t b = dsp::searchSortedRight (qk.data(), qk.size(), e + 0.5 * (double) H);
                    for (size_t k = a; k < b; ++k)
                        keepK[k] = 0;
                }
                std::vector<double> q2;
                for (size_t k = 0; k < qk.size(); ++k)
                    if (keepK[k])
                        q2.push_back (qk[k]);
                q2.insert (q2.end(), edges.begin(), edges.end());
                std::sort (q2.begin(), q2.end());
                q2.erase (std::unique (q2.begin(), q2.end()), q2.end());
                qk.swap (q2);
            }
        }
        const size_t NK = qk.size();
        std::vector<double> lwN (NK), rwN (NK);
        std::vector<int64_t> hopI (NK);
        double hmaxD = (double) H;
        for (size_t k = 0; k < NK; ++k)
        {
            lwN[k] = k == 0 ? (double) H : qk[k] - qk[k - 1];
            rwN[k] = k + 1 < NK ? qk[k + 1] - qk[k] : (double) H;
            hopI[k] = (int64_t) lwN[k];
            hmaxD = std::max (hmaxD, std::max (lwN[k], rwN[k]));
        }
        // Hm = int (math.ceil (max (H, lw.max (), rw.max ()))): the widest frame half of the whole take. A region
        // render passes the whole take's (RenderInput::widestFrameHalfRef, 0 = this one): it sets take-wide margins
        I.widestFrameHalf = (int64_t) std::ceil (hmaxD);
        const int64_t Hm = in.widestFrameHalfRef > 0 ? in.widestFrameHalfRef : I.widestFrameHalf;

        // ---- per-sample weights on an extended window
        const int64_t e0 = o0 - Hm - 2;
        const int64_t ME = M + 2 * Hm + 4;
        std::vector<double> wNe ((size_t) ME, 1.0);
        // int (v) + add - e0 as the Python's unbounded ints give it, saturated far outside the window (a span whose
        // edge halves were scaled beyond int64 covers the whole window; the plain cast would be undefined)
        auto spanIndex = [e0] (double v, int64_t add) noexcept -> int64_t
        {
            if (v >= 4.0e18)
                return std::numeric_limits<int64_t>::max() / 2;
            if (v <= -4.0e18)
                return std::numeric_limits<int64_t>::min() / 2;
            return (int64_t) v + add - e0;
        };
        for (const PsolaReg& p : psolaSpans)
        {
            const double edgeLo = std::ceil (p.sf - p.Lf), edgeHi = std::floor (p.sl + p.Rl);
            if (! (std::isfinite (edgeLo) && std::isfinite (edgeHi)))
                return fail (RenderStatus::invalidArgument, "a voiced span's output range is not finite (grain "
                             "half-widths or plan times beyond the double range: the Python raises OverflowError)",
                             error, y);
            const int64_t a0 = std::max<int64_t> (0, spanIndex (edgeLo, 0));
            const int64_t a1 = std::min<int64_t> (ME, spanIndex (edgeHi, 1));
            for (int64_t i = a0; i < a1; ++i)
            {
                const double qq = (double) e0 + (double) i;
                double ev = 1.0;
                if (qq < p.sf)
                    ev = p.Lf > 0.0 ? 0.5 * (1.0 + std::cos (kPi * (qq - p.sf) / p.Lf)) : 0.0;
                if (qq > p.sl)
                    ev = p.Rl > 0.0 ? 0.5 * (1.0 + std::cos (kPi * (qq - p.sl) / p.Rl)) : 0.0;
                wNe[(size_t) i] *= (1.0 - ev);
            }
        }

        // ---- N-layer map: the effective map, carrying each span's end offset and ramping it back to 0
        std::vector<double> startsOut;
        for (const PsolaReg& p : psolaSpans)
            startsOut.push_back (p.sf - p.Lf);
        for (const IslandInfo& isl : islands)
            startsOut.push_back (tm.fwd (isl.lo));
        std::sort (startsOut.begin(), startsOut.end());
        std::vector<Disp> disp;
        for (const PsolaReg& p : psolaSpans)
        {
            if (p.delta == 0.0)
                continue;
            const size_t j = (size_t) (std::upper_bound (startsOut.begin(), startsOut.end(), p.sl + 1e-9) - startsOut.begin());
            double A = j < startsOut.size() ? std::min (opts.absorbS * sr, startsOut[j] - p.sl) : opts.absorbS * sr;
            A = std::max (A, 0.0);
            const double qa = std::ceil (p.mid);
            const double qb = std::floor (p.sl + A);
            if (qb >= qa)
                disp.push_back ({ qa, qb, p.sl, A, p.delta });
        }
        // _disp_at (qe) on qe[i] = e0 + i: every qe value and every entry bound is an integer, so the entry's
        // searchsorted range is (qa - e0, qb - e0 + 1) clipped; entries are added in order as _disp_at adds them.
        // Dq_e is only read for the identity zones' clean samples (ok_e = w_N 1 and no displacement), so it is made
        // block by block (each sample still receives its entries in their order) and only the prefix counts of the
        // samples that are not clean are kept, mod 2^32 (a window's difference, at most 2 Hm + 1, is exact in
        // unsigned arithmetic)
        std::vector<uint32_t> bcs ((size_t) ME + 1, 0);
        {
            const int64_t BS = (int64_t) 1 << 16;
            const int64_t nBlocks = (ME + BS - 1) / BS;
            std::vector<std::pair<int64_t, int64_t>> rng (disp.size());
            std::vector<std::vector<uint32_t>> lists ((size_t) nBlocks);
            for (size_t k = 0; k < disp.size(); ++k)
            {
                const Disp& d = disp[k];
                const int64_t i0 = std::min<int64_t> (ME, std::max<int64_t> (0, (int64_t) d.qa - e0));
                const int64_t i1 = std::min<int64_t> (ME, std::max<int64_t> (0, (int64_t) d.qb - e0 + 1));
                rng[k] = { i0, i1 };
                if (i1 > i0)
                    for (int64_t b = i0 / BS; b <= (i1 - 1) / BS; ++b)
                        lists[(size_t) b].push_back ((uint32_t) k);
            }
            std::vector<double> dq ((size_t) std::min (BS, ME), 0.0);
            for (int64_t b = 0; b < nBlocks; ++b)
            {
                if ((b & 63) == 0 && run.isCancelled())
                    return fail (RenderStatus::cancelled, "cancelled", error, y);
                const int64_t lo = b * BS;
                const int64_t hi = std::min (ME, lo + BS);
                std::fill (dq.begin(), dq.begin() + (hi - lo), 0.0);
                for (uint32_t k : lists[(size_t) b])
                {
                    const Disp& d = disp[k];
                    const int64_t i0 = std::max (rng[k].first, lo);
                    const int64_t i1 = std::min (rng[k].second, hi);
                    for (int64_t i = i0; i < i1; ++i)
                    {
                        const double qq = (double) e0 + (double) i;
                        double rr = 1.0;
                        if (qq > d.sl)
                            rr = d.A > 0.0 ? raisedCosRamp ((qq - d.sl) / d.A) : 0.0;
                        dq[(size_t) (i - lo)] += d.delta * rr;
                    }
                }
                for (int64_t i = lo; i < hi; ++i)
                {
                    const bool okE = (wNe[(size_t) i] == 1.0) && (dq[(size_t) (i - lo)] == 0.0);
                    bcs[(size_t) i + 1] = bcs[(size_t) i] + (okE ? 0u : 1u);
                }
            }
        }
        if (run.isCancelled())
            return fail (RenderStatus::cancelled, "cancelled", error, y);
        auto TN = [&] (const std::vector<double>& qs)
        {
            const std::vector<double> d = dispAt (qs, disp);
            std::vector<double> out (qs.size());
            for (size_t i = 0; i < qs.size(); ++i)
                out[i] = tm.inv (qs[i] - d[i]);
            return out;
        };
        std::vector<double> pNom = TN (qk);
        std::vector<uint8_t> rigidC (NK), slow (NK);
        {
            std::vector<double> qp (NK), qm (NK);
            for (size_t k = 0; k < NK; ++k)
            {
                qp[k] = qk[k] + 1.0;
                qm[k] = qk[k] - 1.0;
            }
            const std::vector<double> tp = TN (qp), tmm = TN (qm);
            for (size_t k = 0; k < NK; ++k)
            {
                const double slc = 0.5 * (tp[k] - tmm[k]);
                rigidC[k] = std::abs (slc - 1.0) <= 1e-6;
                slow[k] = slc < opts.noiseSlow;
            }
        }
        std::vector<uint8_t> nearM (NK, 0);
        auto markIv = [&] (double u0, double u1)
        {
            const size_t a = dsp::searchSortedLeft (qk.data(), NK, u0);
            const size_t b = dsp::searchSortedRight (qk.data(), NK, u1);
            for (size_t k = a; k < b; ++k)
                nearM[k] = 1;
        };
        const double HmD = (double) Hm;
        for (const PsolaReg& p : psolaSpans)
        {
            markIv (p.sf - p.Lf - HmD, p.sf + HmD);
            markIv (p.sl - HmD, p.sl + p.Rl + HmD);
            markIv (p.sf + HmD, p.sl - HmD);
        }
        for (size_t i = 0; i < coreLoOut.size(); ++i)
            markIv (coreLoOut[i] - HmD, coreHiOut[i] + HmD);
        std::vector<uint8_t> searchable (NK);
        for (size_t k = 0; k < NK; ++k)
            searchable[k] = (! rigidC[k] && ! nearM[k]) ? 1 : 0;
        if (NK > 0)
            searchable[0] = 0;
        for (size_t k = 0; k < NK; ++k)       // snap positions that are integers up to rounding
        {
            const double rnd = rhuD (pNom[k]);
            if (std::abs (pNom[k] - rnd) < 1e-6)
                pNom[k] = rnd;
        }
        clock.lap ("N map");
        WsolaRule rule;
        rule.D = Dsearch;
        rule.dSlow = opts.noiseJumpS * sr;
        rule.sSlow = rhu (opts.noiseJumpSearchS * sr);
        rule.B = rhu (0.005 * sr);
        rule.tol = pw (10.0, 0.1 * opts.noiseSteadyDb);
        std::vector<double> pSrc, joinRho;
        if (! wsolaPositions (xm, inShift, n, pNom, searchable, slow, hopI, rule, pSrc, joinRho, run) || run.isCancelled())
            return stageFailed (run, "WSOLA search", error, y);
        xmStore = std::vector<double>();            // xm is not read from here on (one channel: it is hiE[0])
        clock.lap ("wsola");
        std::vector<uint8_t> inwin (NK);
        for (size_t k = 0; k < NK; ++k)
        {
            inwin[k] = (qk[k] + rwN[k] > (double) o0) && (qk[k] - lwN[k] < (double) (o0 + M - 1));
            I.nWsolaFrames += inwin[k];
            I.nSearchedFrames += (inwin[k] && pSrc[k] != pNom[k]) ? 1 : 0;
        }
        const double* wN = wNe.data() + (Hm + 2);
        std::vector<uint8_t> nsel (NK, 0);
        // the take's own first and last sample, where this input and its window have them (o0 >= 0, o0 + M <= n)
        const double F = plan.edgeFadeS * sr;
        const int64_t nTake = fromTake ? axes.takeSamples : n;
        const bool headEdge = inShift == 0 && (fromTake ? axes.headCut : o0 >= 0);
        const bool tailEdge = inShift + n == nTake && (fromTake ? axes.tailCut : o0 + M <= n);
        bool headCut = false, tailCut = false;
        if (M > 0)
        {
            // np.any (w_N[fa:fb] > 0) of the frame's samples (the Python reads it off a prefix count)
            auto anyWeight = [wN] (int64_t fa, int64_t fb) noexcept
            {
                for (int64_t i = fa; i < fb; ++i)
                    if (wN[i] > 0.0)
                        return true;
                return false;
            };
            Grains gN, gL;
            for (size_t k = 0; k < NK; ++k)
            {
                const int64_t fa = std::min<int64_t> (M, std::max<int64_t> (0, (int64_t) (qk[k] - lwN[k] - (double) o0) + 1));
                const int64_t fb = std::min<int64_t> (M, std::max<int64_t> (0, (int64_t) (qk[k] + rwN[k] - (double) o0)));
                nsel[k] = inwin[k] && anyWeight (fa, fb);
                if (nsel[k])
                {
                    gN.src.push_back (pSrc[k]);
                    gN.dst.push_back (qk[k]);
                    gN.lw.push_back (lwN[k]);
                    gN.rw.push_back (rwN[k]);
                    gN.gain.push_back (1.0);
                }
                if (inwin[k])
                {
                    gL.src.push_back (pNom[k] + shIn);
                    gL.dst.push_back (qk[k]);
                    gL.lw.push_back (lwN[k]);
                    gL.rw.push_back (rwN[k]);
                }
            }
            // y = V + w_N * N: the N layer of each output chunk goes into y as soon as the chunk is complete (every
            // sample of the window, also without any N frame: N is 0.0 there), then y += LF the same way; so neither
            // layer has a buffer of the window's length, and the high band can go before the LF layer is made
            OlaMix mixN;
            mixN.on = true;
            mixN.weight = wN;
            mixN.joinAt = &qk;
            mixN.joinRho = &joinRho;
            if (! olaRun (OlaKind::fd, xHi, yp.data(), C, M, o0, gN, opts.fdHalf, opts.fdBeta, nullptr, 0, run, mixN))
                return fail (run.isCancelled() ? RenderStatus::cancelled : RenderStatus::outOfMemory, "N layer", error, y);
            gN = Grains();
            // (the fades at the take's own edges, below, ask what the high band has there: the last use of it)
            if (F > 0.0)
            {
                const int64_t Fi = std::max<int64_t> (1, rhu (F));
                if (headEdge && tm.fwd (0.0) < -0.5)
                    headCut = ! soundsOn (xHi, nPre, nPre + rhu (tm.inv (0.0)), Fi, opts.edgeOnDb, pw);
                const double lastD = (double) (nTake - 1);
                if (tailEdge && tm.fwd (lastD) > (double) nTake - 0.5)
                    tailCut = ! soundsOn (xHi, nPre + n, nPre + rhu (tm.inv (lastD)) - inShift + 1 - Fi, Fi, opts.edgeOnDb, pw);
            }
            xHi = Channels();
            hiE = std::vector<std::vector<double>>();
            if (haveLf && gL.size() > 0)
            {
                Channels xLo;
                for (int c = 0; c < C; ++c)
                    xLo.in.push_back (lfE[(size_t) c].data());
                xLo.N = nPre + n + nPost;
                OlaMix mixL;
                mixL.on = true;
                if (! olaRun (OlaKind::lin, xLo, yp.data(), C, M, o0, gL, 0, 0.0, nullptr, 0, run, mixL))
                    return fail (run.isCancelled() ? RenderStatus::cancelled : RenderStatus::outOfMemory, "LF", error, y);
            }
        }
        hiE = std::vector<std::vector<double>>();
        lfE = std::vector<std::vector<double>>();
        if (keep)
        {
            dbg->qk = qk;
            dbg->pNom = pNom;
            dbg->pSrc = pSrc;
            dbg->lw = lwN;
            dbg->rw = rwN;
            dbg->joinRho = joinRho;
            dbg->searchable = searchable;
            dbg->slow = slow;
            dbg->nsel = nsel;
            dbg->inwin = inwin;
            dbg->wN.assign (wN, wN + M);
        }
        wNe = std::vector<double>();                // mixed in: the weights (wN points into them) are not read again

        clock.lap ("N + LF ola");
        // ---- identity zones: constant integer offset, no voiced processing, no displacement -> exact copy
        std::vector<std::tuple<double, double, int64_t>> merged;
        {
            const size_t nk = tm.p.size();
            std::vector<double> segOff (nk);
            for (size_t k = 0; k < nk; ++k)
                segOff[k] = tm.q[k] - tm.p[k];
            for (size_t k = 0; k + 1 < nk; ++k)
            {
                const double oa = segOff[k], ob = segOff[k + 1];
                if (! ((std::abs (oa - ob) <= 1e-6) && (std::abs (oa - rhuD (oa)) <= 1e-6)))
                    continue;
                const int64_t oInt = rhu (oa);
                const double u0 = tm.q[k], u1 = tm.q[k + 1];
                if (! merged.empty() && std::get<2> (merged.back()) == oInt && u0 <= std::get<1> (merged.back()) + 1e-9)
                    merged.back() = { std::get<0> (merged.back()), u1, oInt };
                else
                    merged.emplace_back (u0, u1, oInt);
            }
            if (std::abs (segOff[0] - (double) rhu (segOff[0])) <= 1e-6)
            {
                const int64_t oInt = rhu (segOff[0]);
                if (! merged.empty() && std::get<2> (merged.front()) == oInt && std::get<0> (merged.front()) <= tm.q[0] + 1e-9)
                    merged.front() = { -kInf, std::get<1> (merged.front()), oInt };
                else
                    merged.insert (merged.begin(), { -kInf, tm.q[0], oInt });
            }
            if (std::abs (segOff[nk - 1] - (double) rhu (segOff[nk - 1])) <= 1e-6)
            {
                const int64_t oInt = rhu (segOff[nk - 1]);
                if (! merged.empty() && std::get<2> (merged.back()) == oInt && std::get<1> (merged.back()) >= tm.q[nk - 1] - 1e-9)
                    merged.back() = { std::get<0> (merged.back()), kInf, oInt };
                else
                    merged.emplace_back (tm.q[nk - 1], kInf, oInt);
            }
        }

        // (the copies themselves are made after the mix below, range by range in this order: where ranges overlap
        // the later one wins, as copy_off's last assignment does in the Python)
        auto copyGood = [&] (int64_t zq) { const int64_t zi = zq - e0; return bcs[(size_t) (zi + Hm + 1)] - bcs[(size_t) (zi - Hm)] == 0u; };
        auto copyRange = [&] (double u0, double u1, int64_t& a0, int64_t& a1)
        {
            a0 = std::isfinite (u0) ? std::max<int64_t> (o0, (int64_t) std::ceil (u0 + HmD + 1.0)) : o0;
            a1 = std::isfinite (u1) ? std::min<int64_t> (o0 + M, (int64_t) std::floor (u1 - HmD - 1.0) + 1) : o0 + M;
        };

        if (run.isCancelled())
            return fail (RenderStatus::cancelled, "cancelled", error, y);
        clock.lap ("identity zones");
        // ---- the identity copies (y = V + w_N * N + LF was completed chunk by chunk above); the source is the take
        // as given (takeSample: xc's values) and the context copies
        std::vector<uint8_t> copyMask ((size_t) M, 0);
        for (const auto& [u0, u1, o] : merged)
        {
            int64_t a0, a1;
            copyRange (u0, u1, a0, a1);
            for (int64_t zq = a0; zq < a1; ++zq)
            {
                if (! copyGood (zq))
                    continue;
                const int64_t i = zq - o0;
                copyMask[(size_t) i] = 1;
                const int64_t src = i + o0 - o - inShift + nPre;
                const bool inside = src >= 0 && src < nPre + n + nPost;
                for (int c = 0; c < C; ++c)
                {
                    double v = 0.0;
                    if (inside)
                    {
                        if (src < nPre)
                            v = pre[(size_t) c][(size_t) src];
                        else if (src < nPre + n)
                            v = takeSample (in.x, c, src - nPre);
                        else
                            v = post[(size_t) c][(size_t) (src - nPre - n)];
                    }
                    y[(size_t) c][(size_t) i] = v;
                }
            }
        }
        int64_t ident = 0;
        for (uint8_t v : copyMask)
            ident += v;
        I.identitySamples = ident;
        if (keep)
            dbg->copyMask = copyMask;
        copyMask = std::vector<uint8_t>();          // the copies are made: the mask and the clean-sample counts go
        bcs = std::vector<uint32_t>();

        // ---- edges (Plan.edge_fade_s): fade where the source (region + context) runs out inside [0, n), and where the map
        // moves sound out over the take's own first / last sample
        if (F > 0.0 && M > 0)
        {
            const double qHead = tm.fwd ((double) (inShift - nPre));
            if (inShift == 0 && qHead > 0.5)
            {
                for (int64_t i = 0; i < M; ++i)
                {
                    const double qq = (double) o0 + (double) i;
                    const double g = qq < qHead ? 0.0 : raisedCosRamp (1.0 - (qq - qHead) / F);
                    for (int c = 0; c < C; ++c)
                        y[(size_t) c][(size_t) i] *= g;
                }
                I.edgeFades.push_back ({ true, qHead / sr, F / sr });
            }
            const double qTail = tm.fwd ((double) (inShift + n + nPost));
            if (inShift + n == nTake && qTail < (double) nTake - 0.5)
            {
                for (int64_t i = 0; i < M; ++i)
                {
                    const double qq = (double) o0 + (double) i;
                    const double g = qq > qTail ? 0.0 : raisedCosRamp (1.0 - (qTail - qq) / F);
                    for (int c = 0; c < C; ++c)
                        y[(size_t) c][(size_t) i] *= g;
                }
                I.edgeFades.push_back ({ false, qTail / sr, F / sr });
            }
            for (int which = 0; which < 2; ++which)
            {
                if (which == 0 ? ! headCut : ! tailCut)
                    continue;
                for (int64_t i = 0; i < M; ++i)
                {
                    const double qq = (double) o0 + (double) i;
                    const double g = raisedCosRamp (1.0 - (which == 0 ? qq : (double) (nTake - 1) - qq) / F);
                    for (int c = 0; c < C; ++c)
                        y[(size_t) c][(size_t) i] *= g;
                }
                I.edgeFades.push_back ({ which == 0, which == 0 ? 0.0 : (double) nTake / sr, F / sr, true });
            }
        }

        clock.lap ("mix + copy + edges");
        // ---- content mapped outside the window
        const double pHead = tm.inv ((double) o0) - inShiftD;
        const double pTail = M > 0 ? tm.inv ((double) (o0 + M - 1)) - inShiftD : -kInf;
        const int64_t nHead = std::min<int64_t> (n, std::max<int64_t> (0, (int64_t) std::ceil (pHead)));
        const int64_t nTail = M > 0 ? n - std::min<int64_t> (n, std::max<int64_t> (nHead, (int64_t) std::floor (pTail) + 1))
                                    : n - nHead;
        I.lostHeadS = (double) nHead / sr;
        I.lostTailS = (double) nTail / sr;
        if (nHead != 0 || nTail != 0)
        {
            std::vector<double> xmf ((size_t) n);
            for (int64_t i = 0; i < n; ++i)
            {
                if (C == 1)
                    xmf[(size_t) i] = takeSample (in.x, 0, i);
                else
                {
                    double acc = 0.0;
                    for (int c = 0; c < C; ++c)
                        acc += takeSample (in.x, c, i);
                    xmf[(size_t) i] = acc / (double) C;
                }
            }
            for (double& v : xmf)
                v = v * v;                                      // xm_full ** 2
            const double e = sumOfSquared (xmf.data(), n);
            const double lost = sumOfSquared (xmf.data(), nHead) + sumOfSquared (xmf.data() + (n - nTail), nTail);
            I.lostEnergy = e > 0.0 ? lost / e : 0.0;
        }
        clock.lap ("lost");
        (void) mk;
        return RenderStatus::ok;
    }
} // namespace

RenderStatus render (const RenderInput& in, std::vector<std::vector<double>>& y, RenderInfo* info,
                     const RenderOptions& options, const analysis::RunOptions& run, std::string* error,
                     RenderDebug* debug) noexcept
{
    RenderStatus st = RenderStatus::outOfMemory;
    try
    {
        st = renderImpl (in, y, info, options, run, error, debug);
    }
    catch (const std::bad_alloc&)
    {
        setError (error, "out of memory");
    }
    catch (...)
    {
        // std::length_error of a container asked for more elements than it can ever hold: also "does not fit"
        setError (error, "out of memory (a buffer larger than any allocation)");
    }
    if (st != RenderStatus::ok)
    {
        y.clear();                              // on anything but ok the output is empty and the info reset
        if (info != nullptr)
            *info = RenderInfo();
    }
    return st;
}

//==============================================================================
// mirrors render.octave_spans
RenderStatus octaveSpans (const RenderInput& in, std::vector<OctaveSpan>& out, const RenderOptions& opts,
                          const analysis::RunOptions& runIn, std::string* error, RenderDebug* debug) noexcept
{
    const analysis::RunOptions run = effectiveRun (runIn, 2 * std::max<int64_t> (in.x.numSamples, 0));
    out.clear();
    try
    {
        (void) debug;
        std::vector<std::vector<double>> noY;
        if (const char* e = opts.check())
            return fail (RenderStatus::invalidArgument, e, error, noY);
        if (const char* e = checkArrays (in, false))
            return fail (RenderStatus::invalidArgument, e, error, noY);
        if (! opts.checkMarks || ! in.f0.present())
            return RenderStatus::ok;
        std::vector<std::vector<double>> pre, post;
        const std::string err = prepareAudio (in, pre, post);
        if (! err.empty())
            return fail (RenderStatus::invalidArgument, err, error, noY);
        const double sr = in.sampleRate;
        const int64_t n = in.x.numSamples;
        if (n == 0 || ! (std::isfinite (sr) && sr > 0.0))
            return RenderStatus::ok;
        std::vector<std::vector<double>> hiE;
        std::vector<double> xmStore;
        int64_t nBad = 0;
        if (! splitBands (in.x, pre, post, sr, opts, hiE, nullptr, xmStore, nBad, run))
            return stageFailed (run, "band split", error, noY);
        if (! xmStore.empty())
            hiE.clear();                                      // several channels: their mean is xmStore
        const double* xm = xmStore.empty() ? hiE[0].data() + (int64_t) pre[0].size() : xmStore.data();
        const std::vector<uint8_t> vf = voicingFrames (in);
        VoicedFrac vfrac;
        if (! vf.empty())
        {
            vfrac.vf = vf.data();
            vfrac.nvf = (int64_t) vf.size();
            vfrac.hopSmp = in.f0.hopS * sr;
        }
        PreparedMarks pm;
        if (! prepareMarks (in, xm, n, sr, opts, vfrac, pm, run) || run.isCancelled())
            return stageFailed (run, "mark refinement", error, noY);
        const size_t S = pm.spans.size();
        std::vector<std::vector<OctaveSpan>> per (S);
        const bool checked = analysis::f0detail::parallelFor ((int64_t) S, 1, run.numThreads, run.cancel,
                                                              [&] (int64_t b, int64_t e)
        {
            std::vector<uint8_t> keep;
            std::string why;
            for (int64_t s = b; s < e; ++s)
            {
                const auto [i0, i1] = pm.spans[(size_t) s];
                const double* a = pm.mf.data() + i0;
                const int64_t K1 = i1 - i0 + 1;
                const MarkStatus st = checkSpanMarks (xm, n, a, K1, opts, keep, why);
                if (st == MarkStatus::ok)
                    continue;
                std::vector<double> r1, r2, rh;
                markPeriodicity (xm, n, a, K1, r1, r2, rh);
                std::vector<uint8_t> valid, fh, fd;
                markFlags (r1, r2, rh, opts, valid, fh, fd, nullptr);
                std::vector<double> g ((size_t) (K1 - 1));
                for (int64_t i = 0; i + 1 < K1; ++i)
                    g[(size_t) i] = a[i + 1] - a[i];
                std::vector<HalfRun> dbl;
                for (auto [b0, b1] : flagRuns (fd, valid, opts.checkMinRun))
                {
                    const int64_t eI = std::min (std::max (b0 + 1, b1 - 1), (int64_t) g.size());
                    dbl.push_back ({ b0, b1, dsp::npMedian (g.data() + b0, (size_t) std::max<int64_t> (eI - b0, 0)) });
                }
                const std::vector<HalfRun> hr = halfRuns (a, K1, fh, valid, opts);
                for (int kind = 0; kind < 2; ++kind)
                {
                    for (const HalfRun& r : kind == 0 ? hr : dbl)
                    {
                        const double mg = r.b1 - 1 > r.b0 ? (a[r.b1 - 1] - a[r.b0]) / (double) (r.b1 - 1 - r.b0) : r.med;
                        OctaveSpan o;
                        o.t0 = a[r.b0] / sr;
                        o.t1 = a[r.b1 - 1] / sr;
                        o.half = kind == 0;
                        o.foldCents = kind == 0 ? -1200.0 : 1200.0;
                        o.periodS = (kind == 0 ? 2.0 : 0.5) * mg / sr;
                        o.status = st;
                        o.reason = why;
                        per[(size_t) s].push_back (o);
                    }
                }
            }
        });
        // a span that was not checked (cancelled, or a worker out of memory) would be missing from the list
        if (! checked || run.isCancelled())
            return stageFailed (run, "mark check", error, noY);
        for (auto& v : per)
            out.insert (out.end(), v.begin(), v.end());
        std::stable_sort (out.begin(), out.end(), [] (const OctaveSpan& a, const OctaveSpan& b)
        {
            return std::tie (a.t0, a.t1) < std::tie (b.t0, b.t1);
        });
        return RenderStatus::ok;
    }
    catch (...)
    {
        out.clear();
        setError (error, "out of memory");
        return RenderStatus::outOfMemory;
    }
}

//==============================================================================
// Memory estimates: the allocations of renderImpl / octaveSpans, stage by stage (docs/port_render.md 2 "Memory").
TakeShape shapeOf (const RenderInput& in) noexcept
{
    TakeShape s;
    s.numSamples = in.x.numSamples;
    s.numChannels = in.x.numChannels;
    s.sampleRate = in.sampleRate;
    s.outLen = in.outLen;
    s.contextSamples = std::max<int64_t> (in.contextPre.numSamples, 0) + std::max<int64_t> (in.contextPost.numSamples, 0);
    s.numMarks = in.numMarks;
    s.planPoints = in.plan.size;
    s.numF0Frames = in.f0.present() ? (in.voicingFrames != nullptr ? in.numVoicingFrames : in.f0.size) : 0;
    s.identityPlan = false;
    const PlanView& p = in.plan;
    const double sr = in.sampleRate;
    if (p.size >= 1 && p.outTime != nullptr && p.shiftCents != nullptr && std::isfinite (p.stepS) && p.stepS > 0.0
        && std::isfinite (sr) && sr > 0.0)
    {
        // a formant curve with a value other than 0 (render () refuses non-finite ones: counted as present)
        if (p.formantCents != nullptr)
            for (int64_t k = 0; k < p.size && ! s.formantCurve; ++k)
                s.formantCurve = ! (p.formantCents[k] == 0.0);
        // Plan.is_identity () without a formant curve: render () then only copies
        bool identity = ! s.formantCurve;
        for (int64_t k = 0; k < p.size && identity; ++k)
            identity = p.shiftCents[k] == 0.0 && p.outTime[k] == (double) k * p.stepS;
        s.identityPlan = identity;
        // the plan's slope d (out_time) / d (in_time) at grid point k (0 where it is not positive or not finite)
        auto slopeAt = [&p] (int64_t k) noexcept
        {
            double d = 1.0;
            if (k + 1 < p.size)
                d = (p.outTime[k + 1] - p.outTime[k]) / p.stepS;
            else if (k > 0)
                d = (p.outTime[k] - p.outTime[k - 1]) / p.stepS;
            return d > 0.0 && std::isfinite (d) ? d : 0.0;
        };
        // synthesis marks: every pitch mark's period comes out (pitch ratio x local stretch) times
        if (in.marks != nullptr && in.numMarks > 0)
        {
            double g = 0.0;
            for (int64_t i = 0; i < in.numMarks; ++i)
            {
                const double t = in.marks[i] / sr / p.stepS;        // grid position of the mark
                if (! (t >= 0.0))
                    continue;
                const int64_t k = t < (double) (p.size - 1) ? (int64_t) t : p.size - 1;
                g += std::pow (2.0, p.shiftCents[k] / 1200.0) * slopeAt (k);
            }
            // the marks' runs (gaps up to the longest period), and what extend_spans may add after each one (to be on the safe
            // side: as far as it goes, or up to the next run). Marks out of order: not counted, the whole take is assumed
            const RenderOptions o;
            const double longest = o.maxPeriodS * sr;
            double voiced = 0.0, added = 0.0, period = 0.0;
            bool ordered = true;
            for (int64_t i = 0; i < in.numMarks && ordered; ++i)
            {
                const double next = i + 1 < in.numMarks ? in.marks[i + 1] : (double) in.x.numSamples + longest;
                const double gap = next - in.marks[i];
                ordered = gap > 0.0;
                if (gap <= longest)
                {
                    voiced += gap;
                    period = gap;
                    continue;
                }
                const double ext = std::min (gap, o.extMaxS * sr);
                voiced += ext;
                added += period > 0.0 ? ext / period : 0.0;
                period = 0.0;
            }
            if (ordered)
            {
                s.voicedSamples = (int64_t) std::ceil (std::min (voiced, 2.0 * (double) in.x.numSamples));
                s.voicedMarks = in.numMarks + (int64_t) std::ceil (added);
                g *= (double) s.voicedMarks / (double) in.numMarks;
            }
            s.numSynthesisMarks = g < 9.0e15 ? (int64_t) std::ceil (g) : (int64_t) 9.0e15;     // false for NaN: unknown
            if (! (g >= 0.0))
                s.numSynthesisMarks = -1;
        }
        else
        {
            s.numSynthesisMarks = 0;
            s.voicedSamples = 0;
            s.voicedMarks = 0;
        }
        // output positions the take's content reaches: TimeMap.fwd of the take's ends (slope 1 beyond the grid),
        // together with the window
        const double n = (double) std::max<int64_t> (in.x.numSamples, 0);
        const double pLast = (double) (p.size - 1) * p.stepS * sr;
        const double q0 = p.outTime[0] * sr;
        double qn = p.outTime[p.size - 1] * sr + (n - pLast);
        if (n < pLast)
        {
            const double g = n / sr / p.stepS;
            const int64_t k = std::min<int64_t> (p.size - 2, (int64_t) g);
            qn = (p.outTime[k] + (g - (double) k) * (p.outTime[k + 1] - p.outTime[k])) * sr;
        }
        const double M = in.outLen < 0 ? n : (double) in.outLen;
        const double lo = std::min (std::min (0.0, q0), (double) in.outStart);
        const double hi = std::max (std::max (n, qn), (double) in.outStart + M);
        const double span = hi - lo;
        s.outputSpan = span < 9.0e15 ? (int64_t) std::ceil (std::max (span, 0.0)) : (int64_t) 9.0e15;
        if (! (span >= 0.0))
            s.outputSpan = -1;
    }
    return s;
}

namespace
{
    /** The sizes the two estimates share (doubles, so nothing overflows on the way; the result is clamped). */
    struct ShapeSizes
    {
        bool valid = false;
        double n = 0, C = 1, ctx = 0, ne = 0, M = 0, sr = 0, marks = 0, plan = 0, frames = 0, synth = 0, span = 0;
        double voiced = 0, voicedMarks = 0;
        double T = 1;
        bool identity = false;
    };

    ShapeSizes sizesOf (const TakeShape& s, int numThreads, bool render) noexcept
    {
        ShapeSizes z;
        if (s.numChannels < 1 || s.numSamples < 0 || s.contextSamples < 0 || s.outLen < -1
            || ! (std::isfinite (s.sampleRate) && s.sampleRate > 0.0))
            return z;
        z.valid = true;
        z.n = (double) s.numSamples;
        z.C = (double) s.numChannels;
        z.ctx = (double) s.contextSamples;
        z.ne = z.n + z.ctx;
        z.M = s.outLen < 0 ? z.n : (double) s.outLen;
        z.sr = s.sampleRate;
        const double seconds = z.n / z.sr;
        z.marks = s.numMarks >= 0 ? (double) s.numMarks : seconds / 0.002;
        z.plan = s.planPoints >= 0 ? (double) s.planPoints : seconds / dsp::kMapStepS + 1.0;
        z.frames = s.numF0Frames >= 0 ? (double) s.numF0Frames : seconds / dsp::kF0HopS + 1.0;
        z.identity = s.identityPlan || s.numSamples == 0;
        z.synth = s.numSynthesisMarks >= 0 ? (double) s.numSynthesisMarks : 2.0 * z.marks;
        z.voiced = s.voicedSamples >= 0 ? (double) s.voicedSamples : z.n;
        z.voicedMarks = s.voicedMarks >= 0 ? (double) s.voicedMarks : 1.25 * z.marks;
        z.span = std::max (s.outputSpan >= 0 ? (double) s.outputSpan : 0.0, std::max (z.n, z.M));
        // the threads the call uses (effectiveRun): one per 2^18 samples of work, at most the requested number
        analysis::RunOptions run;
        run.numThreads = numThreads;
        z.T = (double) effectiveRun (run, (int64_t) std::min (render ? z.n + z.M : 2.0 * z.n, 9.0e18)).numThreads;
        return z;
    }

    int64_t toBytes (double v) noexcept
    {
        if (! (v < 9.0e18))
            return std::numeric_limits<int64_t>::max();
        return (int64_t) std::ceil (std::max (v, 0.0));
    }

    /** Allocations that do not scale with the take (strings, tables per call, containers' slack). */
    constexpr double kFixedBytes = 262144.0;
} // namespace

int64_t estimateRenderBytes (const TakeShape& shape, const RenderOptions& opts, int numThreads) noexcept
{
    const ShapeSizes z = sizesOf (shape, numThreads, true);
    if (! z.valid)
        return -1;
    const bool lf = opts.lfSplitHz > 0.0;
    const double half = (double) std::max (opts.fdHalf, 1);
    // ---- an identity plan (or an empty take): the output, the context copies, the mono mix for the lost energy
    if (z.identity)
        return toBytes (8.0 * z.C * z.M + 8.0 * z.n + 8.0 * z.ctx * z.C + kFixedBytes);
    // ---- kept from the band split to the N layer: per channel xe's high band and its LF band; the context copies;
    // the mono mix of several channels (until the WSOLA search); and the tables per mark, F0 frame and plan point
    // (marks and their copies, voicing frames, the plan's and the effective time map with its RenderInfo copy)
    const double bands = 8.0 * z.ne * z.C * (lf ? 2.0 : 1.0) + 8.0 * z.ctx * z.C;
    const double mono = z.C > 1.0 ? 8.0 * z.n : 0.0;
    const double tables = 64.0 * z.marks + 10.0 * z.frames + 80.0 * z.plan + kFixedBytes;
    // ---- the band split: one running-sum array per channel in work
    const double split = bands + (lf ? 8.0 * (z.ne + 1.0) * std::min (z.T, z.C) : 0.0);
    // ---- bursts: the energy prefix of the first difference, and the 1 ms energy frames
    const double burstHop = std::max (1.0, std::floor (0.001 * z.sr + 0.5));
    const double bursts = bands + mono + 8.0 * (z.n + 1.0) + 24.0 * (z.n / burstHop);
    // ---- voiced layer: the spans' arrays per grain and mark; the models of their harmonics (per mark and harmonic: three
    // values and two per channel; up to harm_fmax_hz, at most 0.48 of the period); the output; and per thread the block in
    // work: its source and low band (at most 32,768 samples each and their margins), its output, two cells (all of them grow
    // from block to block, by half of what they were at least)
    const double grains = 1.02 * z.synth + 64.0;
    const double fir = std::max (8.0, std::floor (opts.hfFirS * z.sr + 0.5));
    const double margin = 4.0 * opts.maxPeriodS * z.sr + 2.0 * fir + 2.0 * half + 8.0;
    const double harmonics = opts.harmFix ? std::min (0.48 * z.voiced, opts.harmFmaxHz / z.sr * z.voiced + 2.0 * z.voicedMarks) : 0.0;
    const double models = 8.0 * (3.0 + 2.0 * z.C) * harmonics + 48.0 * z.voicedMarks;
    const double out = 8.0 * z.C * z.M;
    const double block = 1.5 * 8.0 * z.C * (2.0 * (32768.0 + margin) + 16384.0 + margin);
    const double voiced = bands + mono + out + 144.0 * grains + models + z.T * std::min (block, 8.0 * z.C * 5.0 * (z.ne + margin));
    // ---- the mark-tolerant path: a frame per 10 ms (of the whole output, at worst) with its taps
    const double spliceHop = std::max (2.0, std::floor (opts.spliceHopS * z.sr + 0.5));
    const double tolerant = bands + mono + out + 16.0 * grains + (z.span / spliceHop + 16.0) * (16.0 * half + 120.0);
    // ---- N layer: the weights on the extended window (float64 + 32-bit prefix counts, one block of displacement),
    // the WSOLA frames (one per hop plus two per burst island, each with its taps), one scratch block per thread
    const double H = std::max (2.0, std::floor (opts.wsolaHopS * z.sr + 0.5));
    const double ME = z.M + 4.0 * H + 4.0;
    const double nFrames = 1.25 * (z.span + 8.0 * H) / H + 16.0;
    const double weights = 12.0 * ME + 8.0 * std::min (65536.0, ME);
    const double noise = bands + mono + out + weights + nFrames * (16.0 * half + 240.0)
                       + z.T * (8.0 * 8192.0 * z.C + 4096.0);
    // ---- the end: the identity copies (their mask and the clean-sample counts), then, if content left the window,
    // the lost-energy sums over the mono mix of the take
    const double tail = out + 8.0 * z.ctx * z.C + std::max (4.0 * ME + z.M, 8.0 * z.n);
    return toBytes (std::max ({ split, bursts, voiced, tolerant, noise, tail }) + tables);
}

int64_t estimateOctaveSpansBytes (const TakeShape& shape, const RenderOptions& opts, int numThreads) noexcept
{
    const ShapeSizes z = sizesOf (shape, numThreads, false);
    if (! z.valid)
        return -1;
    if (! opts.checkMarks || shape.numSamples == 0)
        return toBytes (kFixedBytes);                       // nothing to do: octaveSpans returns at once
    const bool lf = opts.lfSplitHz > 0.0;
    const double tables = 64.0 * z.marks + 10.0 * z.frames + kFixedBytes;
    const double ctx = 8.0 * z.ctx * z.C;
    // the band split: every channel's xe, and per channel in work its LF band and the running sum; then the mono
    // mix of several channels next to them
    const double split = 8.0 * z.ne * z.C + (lf ? 16.0 * (z.ne + 1.0) * std::min (z.T, z.C) : 0.0);
    const double mixed = 8.0 * z.ne * z.C + (z.C > 1.0 ? 8.0 * z.n : 0.0);
    return toBytes (std::max (split, mixed) + ctx + tables);
}

} // namespace nazori::render
