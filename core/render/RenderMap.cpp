// Time map, input preparation, LF band, burst detector and the rigid islands of render.py (see RenderInternal.h).
#include "RenderInternal.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace nazori::render::detail
{

//==============================================================================
std::vector<double> TimeMap::segSlopes() const
{
    std::vector<double> s (p.size() > 0 ? p.size() - 1 : 0);
    for (size_t i = 0; i + 1 < p.size(); ++i)
        s[i] = (q[i + 1] - q[i]) / (p[i + 1] - p[i]);
    return s;
}

// mirrors render.TimeMap.from_plan
TimeMap timeMapFromPlan (const PlanView& plan, double sr, int64_t firstIndex)
{
    TimeMap tm;
    const size_t n = (size_t) plan.size;
    tm.p.resize (n);
    tm.q.resize (n);
    for (size_t k = 0; k < n; ++k)
    {
        tm.p[k] = (double) (firstIndex + (int64_t) k) * plan.stepS * sr;    // np.arange (len) * step_s * sr
        tm.q[k] = plan.outTime[k] * sr;
    }
    // steps <= 0 (float noise allowed by check_plan) are floored to MIN_MAP_STEP_SMP = 1e-6
    for (size_t i = 1; i < n; ++i)
    {
        if (tm.q[i] <= tm.q[i - 1])
        {
            tm.q[i] = tm.q[i - 1] + 1e-6;
            ++tm.nRepaired;
        }
    }
    return tm;
}

//==============================================================================
// mirrors render.lf_part for one channel (in place)
namespace
{
    inline bool pollCancel (const std::atomic<bool>* cancel, int64_t i) noexcept
    {
        return (i & 0xFFFFF) == 0 && cancel != nullptr && cancel->load (std::memory_order_relaxed);
    }
}

void lfPart (std::vector<double>& y, double sr, double fHz, const std::atomic<bool>* cancel)
{
    const int64_t h = (int64_t) std::floor (sr / (2.0 * fHz));
    const int64_t n = (int64_t) y.size();
    if (h < 1 || n == 0)
    {
        std::fill (y.begin(), y.end(), 0.0);
        return;
    }
    std::vector<double> c ((size_t) n + 1);
    for (int pass = 0; pass < 3; ++pass)
    {
        c[0] = 0.0;
        c[1] = y[0];                                     // np.cumsum: the first value is y[0] itself
        for (int64_t i = 1; i < n; ++i)
        {
            if (pollCancel (cancel, i))
                return;
            c[(size_t) i + 1] = c[(size_t) i] + y[(size_t) i];
        }
        for (int64_t i = 0; i < n; ++i)
        {
            if (pollCancel (cancel, i))
                return;
            const int64_t lo = std::max<int64_t> (i - h, 0);
            const int64_t hi = std::min<int64_t> (i + h + 1, n);
            y[(size_t) i] = (c[(size_t) hi] - c[(size_t) lo]) / (double) (hi - lo);
        }
    }
}

//==============================================================================
// mirrors render.detect_bursts
std::vector<int64_t> detectBursts (const double* xm, int64_t n, double sr,
                                   const std::vector<std::pair<double, double>>& exclude, const int8_t* classes,
                                   int64_t numClasses, double classHopS, const RenderOptions& opts,
                                   const std::atomic<bool>* cancel, bool* emptyClasses, double levelRefDb,
                                   double* ownLevelDb)
{
    std::vector<int64_t> none;
    if (emptyClasses != nullptr)
        *emptyClasses = false;
    if (n < 64)
        return none;
    // hp[0] = 0, hp[i] = xm[i] - xm[i - 1]: read where it is needed (the same difference each time), not stored
    auto hp = [xm] (int64_t i) noexcept { return i == 0 ? 0.0 : xm[i] - xm[i - 1]; };
    const int64_t hop = std::max<int64_t> (1, rhu (0.001 * sr));
    const int64_t win = std::max<int64_t> (2, rhu (0.004 * sr));
    std::vector<double> cs ((size_t) n + 1);
    cs[0] = 0.0;
    cs[1] = 0.0;                                         // hp[0] * hp[0]
    for (int64_t i = 1; i < n; ++i)
    {
        if (pollCancel (cancel, i))
            return none;
        const double d = hp (i);
        cs[(size_t) i + 1] = cs[(size_t) i] + d * d;
    }
    const int64_t last = n - win + 1;                    // np.arange (0, n - win + 1, hop)
    const int64_t nf = last > 0 ? (last + hop - 1) / hop : 0;
    if (nf < 16)
        return none;
    std::vector<double> edb ((size_t) nf);
    for (int64_t k = 0; k < nf; ++k)
    {
        const int64_t s = k * hop;
        const double E = (cs[(size_t) (s + win)] - cs[(size_t) s]) / (double) win;
        edb[(size_t) k] = 10.0 * std::log10 (E + 1e-30);
    }
    // level_min = e_db.max () + burst_rel_db; a region render (RenderInput::burstLevelRefDb) passes the whole take's
    // maximum instead of its own, so its threshold is the full render's (NaN: the Python's expression, bit for bit)
    const double ownMax = dsp::npMax (edb.data(), edb.size());
    if (ownLevelDb != nullptr)
        *ownLevelDb = ownMax;
    const double levelMin = (std::isnan (levelRefDb) ? ownMax : levelRefDb) + opts.burstRelDb;
    std::vector<double> rise ((size_t) nf);
    for (int64_t k = 0; k < nf; ++k)
    {
        double past = kInf;
        if (k >= 12)
        {
            // min (e_db[k - 12 : k - 2]) (sliding_window_view (e_db, 10).min (axis=1)): NaN propagates
            past = edb[(size_t) (k - 12)];
            bool nan = std::isnan (past);
            for (int64_t j = k - 11; j < k - 2; ++j)
            {
                const double v = edb[(size_t) j];
                if (std::isnan (v))
                    nan = true;
                else if (v < past)
                    past = v;
            }
            if (nan)
                past = kNaN;
        }
        rise[(size_t) k] = edb[(size_t) k] - past;
    }
    if (classes != nullptr && numClasses <= 0)
    {
        // classes given but empty: cls[np.clip (ci, 0, len (cls) - 1)] reads cls[-1] of an empty array (IndexError)
        if (emptyClasses != nullptr)
            *emptyClasses = true;
        return none;
    }
    std::vector<uint8_t> cand ((size_t) nf);
    for (int64_t k = 0; k < nf; ++k)
    {
        double thr = opts.burstRiseDb;
        if (classes != nullptr && numClasses > 0)
        {
            const int64_t s = k * hop;
            int64_t ci = (int64_t) rhuD (((double) s + 0.5 * (double) win) / sr / classHopS);
            ci = std::min (numClasses - 1, std::max<int64_t> (0, ci));
            if (classes[ci] == dsp::kClsConsonant)
                thr = opts.burstRiseDbConsonant;
        }
        cand[(size_t) k] = (rise[(size_t) k] >= thr) && (edb[(size_t) k] >= levelMin);
    }
    std::vector<std::pair<int64_t, double>> out;
    std::vector<double> seg;
    int64_t k = 0;
    while (k < nf)
    {
        if (! cand[(size_t) k])
        {
            ++k;
            continue;
        }
        int64_t k1 = k;
        while (k1 + 1 < nf && cand[(size_t) k1 + 1])
            ++k1;
        const int64_t kb = k + (int64_t) dsp::npArgmax (rise.data() + k, (size_t) (k1 - k + 1));
        const int64_t sb = kb * hop;
        const int64_t a = std::max<int64_t> (0, sb - hop);
        const int64_t b = std::min<int64_t> (n, sb + win);
        seg.resize ((size_t) std::max<int64_t> (b - a, 0));
        for (int64_t i = a; i < b; ++i)
        {
            const double d = hp (i);
            seg[(size_t) (i - a)] = d * d;
        }
        const double smax = dsp::npMax (seg.data(), seg.size());
        int64_t pos;
        if (smax > 0.0)
        {
            const double t = 0.1 * smax;
            int64_t first = 0;                             // np.argmax of the bool array: the first True (0 if none)
            for (size_t i = 0; i < seg.size(); ++i)
                if (seg[i] >= t)
                {
                    first = (int64_t) i;
                    break;
                }
            pos = a + first;
        }
        else
        {
            pos = sb;
        }
        out.emplace_back (pos, rise[(size_t) kb]);
        k = k1 + 1;
    }
    std::vector<std::pair<double, double>> ex = exclude;
    std::sort (ex.begin(), ex.end());
    std::vector<double> exLo;
    for (const auto& e : ex)
        exLo.push_back (e.first);
    std::vector<std::pair<int64_t, double>> res;
    for (const auto& [pos, strength] : out)
    {
        const int64_t j = (int64_t) (std::upper_bound (exLo.begin(), exLo.end(), (double) pos) - exLo.begin()) - 1;
        if (j >= 0 && ex[(size_t) j].first <= (double) pos && (double) pos <= ex[(size_t) j].second)
            continue;
        if (! res.empty() && (double) (pos - res.back().first) < opts.minBurstGapS * sr)
        {
            if (strength > res.back().second)
                res.back() = { pos, strength };
            continue;
        }
        res.emplace_back (pos, strength);
    }
    std::vector<int64_t> pos;
    for (const auto& r : res)
        pos.push_back (r.first);
    std::sort (pos.begin(), pos.end());
    return pos;
}

//==============================================================================
// mirrors render.side_fraction
double sideFraction (double m) noexcept
{
    if (m < 1.0)
        return m / (2.0 - m);
    if (m > 1.0)
        return m / (2.0 * m - 1.0);
    return 1.0;
}

// mirrors render.rigidise
TimeMap rigidise (const TimeMap& tm, const std::vector<int64_t>& bursts,
                  const std::vector<std::pair<double, double>>& voicedIv, double sr, const RenderOptions& opts,
                  const std::vector<FirstMark>& firsts, std::vector<IslandInfo>& islands, int64_t& nFix)
{
    islands.clear();
    nFix = 0;
    if (bursts.empty() && firsts.empty())
        return tm;
    const double pre = opts.islandPreS * sr;
    const double post = opts.islandPostS * sr;
    const double ramp = opts.islandRampS * sr;
    std::vector<std::pair<double, double>> iv = voicedIv;
    std::sort (iv.begin(), iv.end());
    std::vector<double> st, en, guards;
    for (const auto& v : iv)
    {
        st.push_back (v.first);
        en.push_back (v.second);
    }
    guards = st;
    guards.insert (guards.end(), en.begin(), en.end());
    std::sort (guards.begin(), guards.end());
    std::vector<double> ub;
    for (int64_t b : bursts)
        ub.push_back ((double) b);
    std::sort (ub.begin(), ub.end());
    ub.erase (std::unique (ub.begin(), ub.end()), ub.end());
    // what the map is made rigid around: bursts (lead 0), and first marks with the length of the stretch in front of them
    struct Centre { double b, lead; };
    std::vector<Centre> bs;
    double leadMax = 0.0;
    for (const FirstMark& f : firsts)
        leadMax = std::max (leadMax, opts.leadPeriods * f.period);
    for (double b : ub)
    {
        const int64_t j = (int64_t) dsp::searchSortedRight (st.data(), st.size(), b) - 1;
        if (j >= 0 && b <= en[(size_t) j])
            continue;                                       // inside a voiced span
        auto f = std::upper_bound (firsts.begin(), firsts.end(), b, [] (double v, const FirstMark& a) { return v < a.m; });
        while (f != firsts.end() && f->m - b <= leadMax && ! (f->m - b <= opts.leadPeriods * f->period))
            ++f;
        if (f != firsts.end() && f->m - b <= leadMax)
            continue;                                       // the pulse in front of a first mark
        bs.push_back ({ b, 0.0 });
    }
    for (const FirstMark& f : firsts)
        bs.push_back ({ f.m, opts.leadPeriods * f.period + opts.wsolaHopS * sr });
    std::sort (bs.begin(), bs.end(), [] (const Centre& a, const Centre& b) { return a.b < b.b; });
    auto U = [&tm] (double v) { return tm.fwd (v); };
    auto side = [&] (double b, double sgn, double xWant, double limit, double& x, double& T)
    {
        limit = std::min (limit, xWant + 8.0 * ramp);
        if (limit <= 1e-9)
        {
            x = 0.0;
            T = 0.0;
            return;
        }
        auto mslope = [&] (double TT) { return std::abs (U (b + sgn * TT) - U (b)) / TT; };
        T = std::min (xWant + ramp, limit);
        for (int it = 0; it < 16; ++it)
        {
            const double need = xWant / sideFraction (mslope (T));
            if (need <= T || T >= limit)
                break;
            T = std::min (need, limit);
        }
        x = std::min (xWant, T * sideFraction (mslope (T)));
    };
    std::vector<double> newP, newQ;
    std::vector<std::pair<double, double>> cuts;
    for (size_t i = 0; i < bs.size(); ++i)
    {
        const double b = bs[i].b;
        const bool first = bs[i].lead > 0.0;
        const size_t g = dsp::searchSortedLeft (guards.data(), guards.size(), b);
        double limL = g > 0 ? b - guards[g - 1] : kInf;
        const size_t gr = dsp::searchSortedRight (guards.data(), guards.size(), b);
        double limR = gr < guards.size() ? guards[gr] - b : kInf;
        if (i > 0)
            limL = std::min (limL, 0.5 * (b - bs[i - 1].b));
        if (i + 1 < bs.size())
            limR = std::min (limR, 0.5 * (bs[i + 1].b - b));
        double xL, TL, xR = 0.0, TR = 0.0;
        if (first)
            side (b, -1.0, bs[i].lead, std::min (limL, b), xL, TL);
        else
        {
            side (b, -1.0, pre, limL, xL, TL);
            side (b, +1.0, post, limR, xR, TR);
        }
        const double o = U (b) - b;
        const double lo = b - xL;
        const double hi = b + xR;
        if (hi - lo <= 1e-9)
            continue;
        // redundant: the plan is already slope 1 (offset o) over the whole island and no end offset reaches it
        const int64_t before = (int64_t) dsp::searchSortedLeft (en.data(), en.size(), b) - 1;
        const bool afterSpan = ! first && before >= 0 && U (lo) - U (en[(size_t) before]) < (opts.absorbS + opts.wsolaHopS) * sr;
        const size_t k0 = dsp::searchSortedRight (tm.p.data(), tm.p.size(), lo);
        const size_t k1 = dsp::searchSortedLeft (tm.p.data(), tm.p.size(), hi);
        bool redundant = std::abs ((U (lo) - lo) - o) <= 1e-9 && std::abs ((U (hi) - hi) - o) <= 1e-9;
        for (size_t k = k0; redundant && k < k1; ++k)
            if (! (std::abs ((tm.q[k] - tm.p[k]) - o) <= 1e-9))
                redundant = false;
        if (redundant && ! afterSpan)
            continue;
        if (TL > xL + 1e-9)
        {
            newP.push_back (b - TL);
            newQ.push_back (U (b - TL));
        }
        newP.push_back (lo);
        newQ.push_back (lo + o);
        newP.push_back (hi);
        newQ.push_back (hi + o);
        if (TR > xR + 1e-9)
        {
            newP.push_back (b + TR);
            newQ.push_back (U (b + TR));
        }
        cuts.emplace_back (b - TL, b + TR);
        if (! first)
            islands.push_back ({ lo, hi, o });
    }
    if (cuts.empty())
        return tm;
    std::vector<uint8_t> keep (tm.p.size(), 1);
    for (const auto& [c0, c1] : cuts)
    {
        const size_t k0 = dsp::searchSortedRight (tm.p.data(), tm.p.size(), c0);
        const size_t k1 = dsp::searchSortedLeft (tm.p.data(), tm.p.size(), c1);
        for (size_t k = k0; k < k1; ++k)
            keep[k] = 0;
    }
    std::vector<double> p, q;
    for (size_t k = 0; k < tm.p.size(); ++k)
        if (keep[k])
        {
            p.push_back (tm.p[k]);
            q.push_back (tm.q[k]);
        }
    p.insert (p.end(), newP.begin(), newP.end());
    q.insert (q.end(), newQ.begin(), newQ.end());
    std::vector<size_t> order (p.size());
    std::iota (order.begin(), order.end(), (size_t) 0);
    std::stable_sort (order.begin(), order.end(), [&p] (size_t a, size_t b) { return p[a] < p[b]; });
    std::vector<double> ps (p.size()), qs (p.size());
    for (size_t i = 0; i < order.size(); ++i)
    {
        ps[i] = p[order[i]];
        qs[i] = q[order[i]];
    }
    TimeMap out;
    for (size_t i = 0; i < ps.size(); ++i)
    {
        if (i == 0 || ps[i] - ps[i - 1] > 1e-9)        // duplicate knots (shared ramp ends at a midpoint)
        {
            out.p.push_back (ps[i]);
            out.q.push_back (qs[i]);
        }
    }
    for (size_t i = 1; i < out.q.size(); ++i)          // safety net; counted, expected never to fire
    {
        if (out.q[i] <= out.q[i - 1])
        {
            out.q[i] = out.q[i - 1] + 1e-6;
            ++nFix;
        }
    }
    return out;
}

//==============================================================================
std::vector<uint8_t> voicingFrames (const RenderInput& in)
{
    std::vector<uint8_t> vf;
    if (! in.f0.present())
        return vf;                                         // f0track None: the voicing is not used
    if (in.voicingFrames != nullptr)
    {
        // explicit frames, with the track's hop (also for an empty track; an empty array = no voicing)
        vf.assign (in.voicingFrames, in.voicingFrames + std::max<int64_t> (in.numVoicingFrames, 0));
        for (auto& v : vf)
            v = v ? 1 : 0;
        return vf;
    }
    vf.resize ((size_t) in.f0.size);
    for (int64_t k = 0; k < in.f0.size; ++k)                // F0Track.voiced (): prob >= 0.5 and a finite F0
        vf[(size_t) k] = (in.f0.voicingProb[k] >= 0.5 && std::isfinite (in.f0.f0Cents[k])) ? 1 : 0;
    return vf;
}

const char* checkArrays (const RenderInput& in, bool withClasses) noexcept
{
    if (in.numMarks < 0)
        return "marks has a negative length";
    if (in.numMarks > 0 && in.marks == nullptr)
        return "marks is null but numMarks is not 0";
    if (in.f0.size < 0)
        return "the F0 track has a negative length";
    if (in.f0.size > 0 && (in.f0.f0Cents == nullptr || in.f0.voicingProb == nullptr))
        return "the F0 track has a null array (f0_cents / voicing_prob)";
    if (in.numVoicingFrames < 0)
        return "voicing_frames has a negative length";
    if (in.numVoicingFrames > 0 && in.voicingFrames == nullptr)
        return "voicing_frames is null but numVoicingFrames is not 0";
    if (withClasses)
    {
        if (in.numClasses < 0)
            return "classes has a negative length";
        if (in.numClasses > 0 && in.classes == nullptr)
            return "classes is null but numClasses is not 0";
    }
    return nullptr;
}

std::string prepareAudio (const RenderInput& in, std::vector<std::vector<double>>& pre,
                          std::vector<std::vector<double>>& post)
{
    const int C = in.x.numChannels;
    const int64_t n = in.x.numSamples;
    if (C < 1)
        return "x has no channels";
    if (n < 0)
        return "x has a negative length";
    if (n > 0 && (int64_t) C > n)
        return "x has more channels than samples; pass (channels, n), not (n, channels)";
    if (n > 0 && ! in.x.hasData())
        return "x has no channel pointers";
    for (int c = 0; n > 0 && c < C; ++c)
        if (! in.x.channelOk (c))
            return "x has a null channel";
    auto ctx = [&] (const AudioView& v, const char* name, std::vector<std::vector<double>>& out) -> std::string
    {
        out.assign ((size_t) C, {});
        if (v.numSamples <= 0)
            return {};
        if (v.numChannels != C || ! v.hasData())
            return std::string (name) + " must have the channels of x";
        for (int c = 0; c < C; ++c)
        {
            if (! v.channelOk (c))
                return std::string (name) + " has a null channel";
            out[(size_t) c].resize ((size_t) v.numSamples);
            for (int64_t i = 0; i < v.numSamples; ++i)
            {
                const double s = v.at (c, i);
                out[(size_t) c][(size_t) i] = std::isfinite (s) ? s : 0.0;
            }
        }
        return {};
    };
    std::string e = ctx (in.contextPre, "context_pre", pre);
    if (! e.empty())
        return e;
    return ctx (in.contextPost, "context_post", post);
}

bool splitBands (const AudioView& x, const std::vector<std::vector<double>>& pre,
                 const std::vector<std::vector<double>>& post, double sr, const RenderOptions& opts,
                 std::vector<std::vector<double>>& hiE, std::vector<std::vector<double>>* lfE,
                 std::vector<double>& xm, int64_t& nNonfinite, const analysis::RunOptions& run)
{
    const int C = x.numChannels;
    const int64_t n = x.numSamples;
    const int64_t nPre = (int64_t) pre[0].size();
    const int64_t nPost = (int64_t) post[0].size();
    const int64_t ne = nPre + n + nPost;
    nNonfinite = 0;
    hiE.assign ((size_t) C, {});
    if (lfE != nullptr)
        lfE->assign ((size_t) C, {});
    std::vector<int64_t> bad ((size_t) C, 0);
    const bool ok = analysis::f0detail::parallelFor (C, 1, run.numThreads, run.cancel, [&] (int64_t b, int64_t e)
    {
        for (int64_t c = b; c < e; ++c)
        {
            std::vector<double>& h = hiE[(size_t) c];
            h.resize ((size_t) ne);
            std::copy (pre[(size_t) c].begin(), pre[(size_t) c].end(), h.begin());
            // xc: the take as float64 with non-finite samples zeroed (written straight into xe, no copy of its own)
            double* d = h.data() + nPre;
            int64_t nb = 0;
            if (x.channels != nullptr)
            {
                const double* s = x.channels[c];
                for (int64_t i = 0; i < n; ++i)
                {
                    const double v = s[i];
                    if (std::isfinite (v))
                        d[i] = v;
                    else
                    {
                        d[i] = 0.0;
                        ++nb;
                    }
                }
            }
            else
            {
                const float* s = x.channelsF[c];
                for (int64_t i = 0; i < n; ++i)
                {
                    const double v = (double) s[i];
                    if (std::isfinite (v))
                        d[i] = v;
                    else
                    {
                        d[i] = 0.0;
                        ++nb;
                    }
                }
            }
            bad[(size_t) c] = nb;
            std::copy (post[(size_t) c].begin(), post[(size_t) c].end(), h.begin() + nPre + n);
            if (opts.lfSplitHz > 0.0)
            {
                std::vector<double> lf = h;
                lfPart (lf, sr, opts.lfSplitHz, run.cancel);
                for (int64_t i = 0; i < ne; ++i)
                    h[(size_t) i] = h[(size_t) i] - lf[(size_t) i];        // xe - x_lo_e
                if (lfE != nullptr)
                    (*lfE)[(size_t) c].swap (lf);
            }
        }
    });
    if (! ok || run.isCancelled())
        return false;                                       // some channels were not split
    for (int64_t v : bad)
        nNonfinite += v;
    xm.clear();
    if (C == 1)
        return true;                                        // mono: the caller reads the high band itself
    xm.resize ((size_t) n);
    for (int64_t i = 0; i < n; ++i)
    {
        double acc = 0.0;                                   // x_hi.mean (axis=0): the rows added in order
        for (int c = 0; c < C; ++c)
            acc += hiE[(size_t) c][(size_t) (nPre + i)];
        xm[(size_t) i] = acc / (double) C;
    }
    return true;
}

} // namespace nazori::render::detail
