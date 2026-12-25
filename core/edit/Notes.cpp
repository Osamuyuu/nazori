// Note segmentation (see Notes.h): edit.prepare_segmentation + edit.finish_segmentation, step by step. Every
// expression keeps the Python's operation order; comments name the numpy / Python operation a line reproduces.
#include "Notes.h"

#include "../dsp/Numeric.h"
#include "../plan/PlannerParts.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <iterator>
#include <limits>

namespace nazori::edit
{

namespace
{
    using planner::detail::iround;
    using planner::detail::Mask;
    using planner::detail::Runs;

    constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
    /** std::isnan without the call MSVC makes for it under /fp:precise (x != x holds exactly for NaN). */
    inline bool isNaN (double x) noexcept { return x != x; }
    /** std::isfinite without a call: x - x is 0 exactly for a finite x, NaN for NaN and +-inf. */
    inline bool isFinite (double x) noexcept { return x - x == 0.0; }
    constexpr double kInf = std::numeric_limits<double>::infinity();
    constexpr double kPi = 3.141592653589793;      // np.pi

    /** Python min (a, b) / max (a, b) of two floats. */
    inline double pyMin (double a, double b) noexcept { return (b < a) ? b : a; }
    inline double pyMax (double a, double b) noexcept { return (b > a) ? b : a; }

    /** np.clip (x, lo, hi) for float64 (NaN propagating). */
    inline double npClip (double x, double lo, double hi) noexcept
    {
        const double m = isNaN (x) ? x : (x > lo ? x : lo);
        return isNaN (m) ? m : (m < hi ? m : hi);
    }

    enum CandKind : int { kPitch = 1, kReart = 2 };   // edit.K_PITCH, K_REART (priority order at one position)
    // edit.DP_FULL, DP_BACK: a run with more positions than the first looks back over the second and at its start only
    constexpr int64_t kDpFull = 128, kDpBack = 64;

    using Spans = std::vector<std::pair<double, double>>;

    struct Cand
    {
        int64_t pos;            // local frame (a boundary before frame pos)
        int kind;
        double v1, v2, v3;
    };

    /** edit._Run */
    struct Run
    {
        int64_t a = 0, b = 0;   // 10 ms frames [a, b)
        std::vector<double> L;
        std::vector<Cand> cands;
        double t0 = 0.0, t1 = 0.0, lead = 0.0, tail = 0.0;
    };

    /** edit.SegPrep (the parts finish_segmentation reads). */
    struct Prep
    {
        double H = 0.01, h = 0.0025;
        int64_t Q = 4;
        size_t nfe = 0;
        std::vector<double> fc;         // folded F0 cents
        Mask fv;                        // F0 voiced
        std::vector<Run> runs;
        std::vector<double> splits, merges;         // sorted
        std::vector<std::pair<double, int>> seps;   // (t, kind) of makeHard / makeSoft, sorted
        Spans kept;                                 // the kept spans that are whole notes, in time order
        double step = dsp::kMapStepS;
        size_t nGrid = 0;
    };

    /** float (np.median (x[0 .. n))) using a scratch copy. */
    double medianOf (const double* x, size_t n, std::vector<double>& scratch)
    {
        scratch.assign (x, x + n);
        return dsp::npMedianInPlace (scratch.data(), scratch.size());
    }

    // mirrors edit._voiced_runs
    std::vector<Run> voicedRuns (const Mask& vmask, const std::vector<double>& c10, const int8_t* cls, double H,
                                 const SegConfig& cfg)
    {
        const Runs raw = planner::detail::trueRuns (vmask.data(), vmask.size());
        const int64_t nb = iround (cfg.bridgeGapS / H);
        const int64_t ns = std::max<int64_t> (1, iround (cfg.bridgeSideS / H));
        std::vector<Run> runs;
        std::vector<double> ls, rs, scratch;
        for (const auto& [a, b] : raw)
        {
            if (! runs.empty())
            {
                Run& pr = runs.back();
                const int64_t g0 = pr.b, g1 = a;
                bool ok = g1 - g0 <= nb;
                for (int64_t k = g0; ok && k < g1; ++k)
                    ok = cls[k] != dsp::kClsConsonant;
                if (ok)
                {
                    ls.clear();                              // (a bridged gap is NaN)
                    rs.clear();
                    for (int64_t k = std::max (pr.a, g0 - ns); k < g0; ++k)
                        if (isFinite (c10[(size_t) k]))
                            ls.push_back (c10[(size_t) k]);
                    for (int64_t k = a; k < std::min (b, a + ns); ++k)
                        if (isFinite (c10[(size_t) k]))
                            rs.push_back (c10[(size_t) k]);
                    ok = ! ls.empty() && ! rs.empty()
                         && std::fabs (medianOf (ls.data(), ls.size(), scratch)
                                       - medianOf (rs.data(), rs.size(), scratch)) <= cfg.bridgeCents;
                }
                if (ok)
                {
                    pr.b = b;
                    continue;
                }
            }
            Run r;
            r.a = a;
            r.b = b;
            runs.push_back (std::move (r));
        }
        // short runs into the nearer neighbour run within attach_gap_s (ties to the previous), repeated until stable.
        // The Python restarts its scan at the first run after every merge; the runs before the merged one cannot have
        // become mergeable (their lengths and neighbour gaps are unchanged), so the scan resumes one run before it.
        const int64_t nmin = iround (cfg.minRunS / H);
        const int64_t natt = iround (cfg.attachGapS / H);
        size_t i = 0;
        while (i < runs.size())
        {
            Run& r = runs[i];
            if (r.b - r.a >= nmin)
            {
                ++i;
                continue;
            }
            const bool hasP = i > 0, hasN = i + 1 < runs.size();
            const int64_t gp = hasP ? r.a - runs[i - 1].b : 0;
            const int64_t gn = hasN ? runs[i + 1].a - r.b : 0;
            const bool useP = hasP && gp <= natt;
            const bool useN = hasN && gn <= natt;
            if (! (useP || useN))
            {
                ++i;
                continue;
            }
            if (useP && (! useN || gp <= gn))
            {
                runs[i - 1].b = r.b;
                runs.erase (runs.begin() + (std::ptrdiff_t) i);
                i = i - 1;
            }
            else
            {
                r.b = runs[i + 1].b;
                runs.erase (runs.begin() + (std::ptrdiff_t) i + 1);
                i = i > 0 ? i - 1 : 0;
            }
        }
        std::vector<Run> out;
        for (Run& r : runs)
            if (r.b - r.a >= nmin)
                out.push_back (std::move (r));
        return out;
    }

    // mirrors edit._vibrato_mask
    Mask vibratoMask (const std::vector<double>& e, double H, const SegConfig& cfg)
    {
        const int64_t n = (int64_t) e.size();
        Mask out ((size_t) n, 0);
        if (n < 3)
            return out;
        std::vector<int64_t> j;                           // a crossing between frames j - 1 and j
        for (int64_t k = 1; k < n; ++k)
            if ((e[(size_t) k] >= 0.0) != (e[(size_t) k - 1] >= 0.0))
                j.push_back (k);
        if ((int64_t) j.size() < cfg.vibCrossings)
            return out;
        const size_t nc = j.size();
        std::vector<double> xc (nc), sp (nc - 1);
        for (size_t q = 0; q < nc; ++q)
        {
            const double e0 = e[(size_t) j[q] - 1], e1 = e[(size_t) j[q]];
            xc[q] = (double) (j[q] - 1) + e0 / (e0 - e1);   // (j - 1) + e0 / (e0 - e1)
        }
        Mask good (nc - 1);
        for (size_t q = 0; q + 1 < nc; ++q)
        {
            sp[q] = (xc[q + 1] - xc[q]) * H;                // np.diff (xc) * H
            good[q] = (sp[q] >= cfg.vibSpacingLoS && sp[q] <= cfg.vibSpacingHiS) ? 1 : 0;
        }
        std::vector<double> ee;
        for (const auto& [p, q] : planner::detail::trueRuns (good.data(), good.size()))
        {
            if (q - p + 1 < cfg.vibCrossings)
                continue;
            const double ext = dsp::npMean (sp.data() + p, (size_t) (q - p)) / H;
            const double s0 = xc[(size_t) p] - ext, s1 = xc[(size_t) q] + ext;
            if ((s1 - s0) * H < cfg.vibMinS)
                continue;
            const int64_t i0 = std::max<int64_t> (0, (int64_t) std::floor (s0));
            const int64_t i1 = std::min<int64_t> (n, (int64_t) std::ceil (s1) + 1);
            if (i1 <= i0)
                continue;
            ee.resize ((size_t) (i1 - i0));
            for (int64_t k = i0; k < i1; ++k)
                ee[(size_t) (k - i0)] = e[(size_t) k] * e[(size_t) k];
            if (std::sqrt (dsp::npMean (ee.data(), ee.size())) < cfg.vibRmsC)
                continue;
            std::fill (out.begin() + i0, out.begin() + i1, (uint8_t) 1);
        }
        return out;
    }

    // mirrors edit._run_edges
    void runEdges (const Mask& fv, int64_t a, int64_t b, int64_t Q, double h, double& t0, double& t1)
    {
        const int64_t nf = (int64_t) fv.size();
        const int64_t half = Q / 2;
        int64_t lo = std::max<int64_t> (0, a * Q - half), hi = std::min<int64_t> (nf - 1, a * Q + half);
        int64_t f = std::min<int64_t> (std::max<int64_t> (a * Q, 0), nf - 1);
        for (int64_t i = lo; i <= hi; ++i)
            if (fv[(size_t) i])
            {
                f = i;
                break;
            }
        const int64_t stopF = std::max<int64_t> (0, (a - 1) * Q + 1);
        while (f - 1 >= stopF && fv[(size_t) f - 1])
            --f;
        const int64_t c = (b - 1) * Q;
        lo = std::max<int64_t> (0, c - half);
        hi = std::min<int64_t> (nf - 1, c + half);
        int64_t g = std::min<int64_t> (std::max<int64_t> (c, 0), nf - 1);
        for (int64_t i = hi; i >= lo; --i)
            if (fv[(size_t) i])
            {
                g = i;
                break;
            }
        const int64_t stopG = std::min<int64_t> (nf - 1, b * Q - 1);
        while (g + 1 <= stopG && fv[(size_t) g + 1])
            ++g;
        if (g < f)
            g = f;
        t0 = (double) f * h;
        t1 = (double) (g + 1) * h;
    }

    // mirrors edit._whole_spans
    Spans wholeSpans (const Spans& spans, const Mask& fv, double h, double end, const SegConfig& cfg)
    {
        Spans sorted = spans, out;
        std::sort (sorted.begin(), sorted.end());
        const int64_t nf = (int64_t) fv.size();
        const double last = (double) nf * h;             // the voice of the last frame ends here, up to a frame after
        for (const auto& [t0, t1] : sorted)              // 'end': a note that ends with it is whole
        {
            const double a = pyMax (t0, 0.0), b = t1 <= last + 1e-9 ? t1 : end;
            const double first = out.empty() ? a : pyMax (a, out.back().second);
            if (first < b && b - first >= 0.5 * (b - a))
            {
                int64_t count = 0;                       // np.count_nonzero (fv[round (first / h):round (b / h)])
                for (int64_t k = iround (first / h), k1 = std::min (iround (b / h), nf); k < k1; ++k)
                    count += fv[(size_t) k] ? 1 : 0;
                if ((double) count * h >= pyMin (cfg.minRunS, 0.5 * (t1 - t0)) - 1e-9)
                    out.emplace_back (first, b);
            }
        }
        return out;
    }

    // mirrors edit.prepare_segmentation (loose = False)
    void prepare (const SegInput& in, const std::vector<planner::OctaveSpan>& spans,
                  const std::vector<BoundaryEdit>& boundaries, const Spans& keep, const SegConfig& cfg, Prep& P,
                  SegDebug* dbg)
    {
        const double H = in.featureHopS, h = in.f0HopS;
        P.H = H;
        P.h = h;
        P.Q = std::max<int64_t> (1, iround (H / h));
        const size_t nfe = in.numFrames;
        P.nfe = nfe;
        P.step = dsp::kMapStepS;
        P.nGrid = gridSize (in, P.step);
        // the F0 frames, folded
        P.fc.assign (in.f0Cents, in.f0Cents + in.numF0Frames);
        if (! spans.empty())
        {
            std::vector<double> tf (in.numF0Frames);
            for (size_t k = 0; k < tf.size(); ++k)
                tf[k] = (double) k * h;                  // np.arange (len (fc), dtype=float64) * h
            planner::detail::foldOctaveSpans (P.fc, tf, spans);
        }
        P.fv.resize (in.numF0Frames);
        for (size_t k = 0; k < in.numF0Frames; ++k)
            P.fv[k] = (in.voicingProb[k] >= 0.5 && isFinite (P.fc[k])) ? 1 : 0;
        // the 10 ms contour
        Mask vmask (nfe);
        std::vector<double> c10 (nfe);
        for (size_t k = 0; k < nfe; ++k)
        {
            vmask[k] = (in.voiced[k] != 0 && isFinite (in.semitones[k])) ? 1 : 0;
            c10[k] = vmask[k] ? in.semitones[k] * 100.0 : kNaN;
        }
        if (! spans.empty())
        {
            std::vector<double> tt (nfe);
            for (size_t k = 0; k < nfe; ++k)
                tt[k] = (double) k * H;
            planner::detail::foldOctaveSpans (c10, tt, spans);
        }
        const int8_t* cls = in.classes;
        const double* energy = in.energy;
        // boundary edits and kept spans. A split lies on the F0 grid, or where a kept span ends next to it (the edits'
        // times lie off the grid in a trimmed event)
        P.kept = wholeSpans (keep, P.fv, h, (double) ((int64_t) P.nGrid - 1) * P.step, cfg);
        auto splitTime = [&] (double t)
        {
            for (const auto& span : P.kept)
                for (double e : { span.first, span.second })
                    if (std::fabs (e - t) <= 0.5 * h + 1e-9)
                        return e;
            return (double) iround (t / h) * h;
        };
        for (const BoundaryEdit& b : boundaries)
        {
            if (b.kind == BoundaryEdit::split)
            {
                if (isFinite (b.t))
                    P.splits.push_back (splitTime (b.t));
            }
            else if (b.kind == BoundaryEdit::merge)
                P.merges.push_back (b.t);
            else if (b.kind == BoundaryEdit::makeHard || b.kind == BoundaryEdit::makeSoft)
                P.seps.emplace_back (b.t, (int) b.kind);
        }
        auto lessNanLast = [] (double a, double b) { return a < b || (! isNaN (a) && isNaN (b)); };
        std::sort (P.splits.begin(), P.splits.end());
        std::stable_sort (P.merges.begin(), P.merges.end(), lessNanLast);
        // sorted ((t, kind)): kind strings "makeHard" < "makeSoft", as the enum values 2 < 3
        std::stable_sort (P.seps.begin(), P.seps.end(), [&] (const std::pair<double, int>& x, const std::pair<double, int>& y)
        {
            if (lessNanLast (x.first, y.first))
                return true;
            if (lessNanLast (y.first, x.first))
                return false;
            return x.second < y.second;
        });
        P.runs = voicedRuns (vmask, c10, cls, H, cfg);
        auto& runs = P.runs;
        // ---- step 2: contours
        std::vector<double> xfill (nfe, 0.0);
        Mask rmask (nfe, 0);
        std::vector<double> xp, fp;
        for (const Run& r : runs)
        {
            bool all = true;
            for (int64_t k = r.a; k < r.b; ++k)
                all = all && isFinite (c10[(size_t) k]);
            if (all)
            {
                std::copy (c10.begin() + r.a, c10.begin() + r.b, xfill.begin() + r.a);
            }
            else
            {
                // np.interp (idx, idx[fin], seg[fin])
                xp.clear();
                fp.clear();
                for (int64_t k = r.a; k < r.b; ++k)
                    if (isFinite (c10[(size_t) k]))
                    {
                        xp.push_back ((double) k);
                        fp.push_back (c10[(size_t) k]);
                    }
                for (int64_t k = r.a; k < r.b; ++k)
                    xfill[(size_t) k] = dsp::npInterp ((double) k, xp.data(), fp.data(), xp.size());
            }
            std::fill (rmask.begin() + r.a, rmask.begin() + r.b, (uint8_t) 1);
        }
        const int64_t nMed = planner::detail::nWindow (cfg.medianS, H);
        const int64_t nVib = planner::detail::nWindow (cfg.vibMedianS, H);
        const std::vector<double> L90 = runs.empty() ? std::vector<double> (nfe, kNaN)
                                                     : planner::detail::medianPerRun (xfill.data(), rmask, nMed);
        const std::vector<double> M250 = runs.empty() ? std::vector<double> (nfe, kNaN)
                                                      : planner::detail::medianPerRun (xfill.data(), rmask, nVib);
        std::vector<double> o (nfe);
        for (size_t k = 0; k < nfe; ++k)
            o[k] = (in.onset[3 * k] + in.onset[3 * k + 1]) + in.onset[3 * k + 2];   // onset[:,0] + onset[:,1] + onset[:,2]
        const int64_t lag = std::max<int64_t> (1, iround (cfg.pitchLagS / H));
        const int64_t win = std::max<int64_t> (1, iround (cfg.reartWinS / H));
        const double pfloor = cfg.pitchCandC;
        std::vector<double> e, Dp, scratch, absDev;
        if (dbg)
            dbg->L.assign (nfe, kNaN);
        for (size_t ri = 0; ri < runs.size(); ++ri)
        {
            Run& r = runs[ri];
            const int64_t n = r.b - r.a;
            e.resize ((size_t) n);
            for (int64_t j = 0; j < n; ++j)
                e[(size_t) j] = xfill[(size_t) (r.a + j)] - M250[(size_t) (r.a + j)];
            const Mask vm = vibratoMask (e, H, cfg);
            r.L.assign (L90.begin() + r.a, L90.begin() + r.b);
            for (int64_t j = 0; j < n; ++j)
                if (vm[(size_t) j])
                    r.L[(size_t) j] = M250[(size_t) (r.a + j)];
            const std::vector<double>& Lr = r.L;
            auto& cands = r.cands;
            // (a) pitch change
            Dp.resize ((size_t) n);
            for (int64_t j = 0; j < n; ++j)
                Dp[(size_t) j] = std::fabs (Lr[(size_t) std::min (j + lag, n - 1)] - Lr[(size_t) std::max<int64_t> (j - lag, 0)]);
            int64_t j = 1;
            while (j < n)
            {
                if (Dp[(size_t) j] >= pfloor && Dp[(size_t) j] > Dp[(size_t) j - 1])
                {
                    int64_t e_ = j;
                    while (e_ + 1 < n && Dp[(size_t) e_ + 1] == Dp[(size_t) j])
                        ++e_;
                    if (e_ == n - 1 || Dp[(size_t) e_ + 1] < Dp[(size_t) j])
                    {
                        const int64_t pos = (j + e_ + 1) / 2;   // (j + e_ + 1) // 2 (non-negative)
                        if (0 < pos && pos < n)
                            cands.push_back ({ pos, kPitch, Dp[(size_t) j], 0.0, 0.0 });
                    }
                    j = e_ + 1;
                }
                else
                {
                    ++j;
                }
            }
            // (b) re-articulation
            if (cfg.reartOn && n >= 3)
            {
                const double* orr = o.data() + r.a;
                const double* er = energy + r.a;
                const double med = medianOf (orr, (size_t) n, scratch);
                absDev.resize ((size_t) n);
                for (int64_t q = 0; q < n; ++q)
                    absDev[(size_t) q] = std::fabs (orr[q] - med);
                const double mad = medianOf (absDev.data(), absDev.size(), scratch);
                for (int64_t q = 1; q < n - 1; ++q)
                {
                    if (! (orr[q] > orr[q - 1] && orr[q] >= orr[q + 1]))
                        continue;
                    const double exc = orr[q] - med;
                    if (exc <= 0.0 || ! (exc > cfg.reartMad * mad))
                        continue;
                    const int64_t lo_ = std::max<int64_t> (0, q - win), hi_ = std::min (n, q + win + 1);
                    const int64_t im = lo_ + (int64_t) dsp::npArgmin (er + lo_, (size_t) (hi_ - lo_));
                    const int64_t l0 = std::max<int64_t> (0, im - 2 * win);
                    const double left = dsp::npMax (er + l0, (size_t) (im + 1 - l0));
                    const int64_t r1 = std::min (n, im + 2 * win + 1);
                    const double right = dsp::npMax (er + im, (size_t) (r1 - im));
                    const double depth = pyMin (left, right) - er[im];
                    if (depth < cfg.reartDip || ! (0 < im && im < n))
                        continue;
                    cands.push_back ({ im, kReart, exc, mad, depth });
                }
            }
            std::stable_sort (cands.begin(), cands.end(), [] (const Cand& x, const Cand& y)
            {
                return x.pos != y.pos ? x.pos < y.pos : x.kind < y.kind;
            });
            runEdges (P.fv, r.a, r.b, P.Q, h, r.t0, r.t1);
            if (dbg)
                std::copy (r.L.begin(), r.L.end(), dbg->L.begin() + r.a);
        }
        // ---- step 6: attachments (lead-ins first, they have priority)
        const int64_t nlead = iround (cfg.leadInMaxS / H);
        const int64_t ntail = iround (cfg.tailMaxS / H);
        auto attachable = [&] (int64_t k) { return cls[k] == dsp::kClsConsonant || cls[k] == dsp::kClsBreath; };
        std::vector<int64_t> leadFirst (runs.size());
        for (size_t i = 0; i < runs.size(); ++i)
        {
            Run& r = runs[i];
            const int64_t floor_ = i > 0 ? runs[i - 1].b : 0;
            int64_t k = r.a - 1, cnt = 0;
            while (k >= floor_ && cnt < nlead && attachable (k))
            {
                --k;
                ++cnt;
            }
            leadFirst[i] = r.a - cnt;
            r.lead = cnt ? pyMax (0.0, pyMin (cfg.leadInMaxS, r.t0 - ((double) (r.a - cnt) * H - 0.5 * H))) : 0.0;
        }
        for (size_t i = 0; i < runs.size(); ++i)
        {
            Run& r = runs[i];
            const int64_t ceil_ = i + 1 < runs.size() ? leadFirst[i + 1] : (int64_t) nfe;
            int64_t k = r.b, cnt = 0;
            while (k < ceil_ && cnt < ntail && attachable (k))
            {
                ++k;
                ++cnt;
            }
            r.tail = cnt ? pyMax (0.0, pyMin (cfg.tailMaxS, ((double) (r.b + cnt - 1) * H + 0.5 * H) - r.t1)) : 0.0;
        }
        if (dbg)
        {
            dbg->runs.clear();
            dbg->candidates.clear();
            for (size_t i = 0; i < runs.size(); ++i)
            {
                const Run& r = runs[i];
                SegDebug::Run d;
                d.a = r.a;
                d.b = r.b;
                d.t0 = r.t0;
                d.t1 = r.t1;
                d.lead = r.lead;
                d.tail = r.tail;
                dbg->runs.push_back (d);
                for (const Cand& c : r.cands)
                    dbg->candidates.push_back ({ (int64_t) i, c.pos, (int64_t) c.kind, c.v1, c.v2, c.v3 });
            }
        }
    }

    // mirrors edit._seg_cost: float (np.sum (np.minimum (np.abs (seg - np.median (seg)), clip)))
    double segCost (const std::vector<double>& L, int64_t p, int64_t q, double clip, std::vector<double>& scratch,
                    std::vector<double>& terms)
    {
        const double* seg = L.data() + p;
        const size_t n = (size_t) (q - p);
        const double m = medianOf (seg, n, scratch);
        terms.resize (n);
        for (size_t i = 0; i < n; ++i)
        {
            const double a = std::fabs (seg[i] - m);
            terms[i] = isNaN (a) ? a : (a < clip ? a : clip);   // np.minimum (NaN propagates)
        }
        return dsp::npSum (terms.data(), n);
    }

    bool passes (const Cand& c, const SegConfig& cfg) noexcept
    {
        if (c.kind == kPitch)
            return c.v1 >= cfg.pitchCandC;
        return cfg.reartOn && c.v1 > cfg.reartMad * c.v2 && c.v3 >= cfg.reartDip;
    }

    // mirrors edit._place_pitch
    double placePitch (const Prep& P, const Run& r, int64_t pp, int64_t p, int64_t pn, int64_t lag, double frac,
                       std::vector<double>& scratch)
    {
        const std::vector<double>& L = r.L;
        const double m1 = medianOf (L.data() + pp, (size_t) (p - pp), scratch);
        const double level = m1 + frac * (medianOf (L.data() + p, (size_t) (pn - p), scratch) - m1);
        const int64_t W = lag + 2;
        int64_t best = -1;
        for (int64_t j = std::max (pp + 1, p - W); j <= std::min (pn - 1, p + W); ++j)
        {
            if ((L[(size_t) j - 1] < level) != (L[(size_t) j] < level))
                if (best < 0 || std::llabs (j - p) < std::llabs (best - p))
                    best = j;
        }
        double x;
        if (best < 0)
        {
            x = (double) p - 0.5;
        }
        else
        {
            const double a_ = L[(size_t) best - 1], b_ = L[(size_t) best];
            x = (double) (best - 1) + (b_ != a_ ? (level - a_) / (b_ - a_) : 0.5);
        }
        const double X = ((double) r.a + x) * (double) P.Q;      // (r.a + x) * Q
        const int64_t nf = (int64_t) P.fc.size();
        const int64_t fLo = std::max<int64_t> (1, (int64_t) std::floor (X - (double) P.Q));
        const int64_t fHi = std::min<int64_t> (nf - 1, (int64_t) std::ceil (X + (double) P.Q));
        int64_t bf = -1;
        for (int64_t f = fLo; f <= fHi; ++f)
        {
            const double u = P.fc[(size_t) f - 1], v = P.fc[(size_t) f];
            if (isFinite (u) && isFinite (v) && ((u < level) != (v < level)))
                if (bf < 0 || std::fabs ((double) f - X) < std::fabs ((double) bf - X))
                    bf = f;
        }
        if (bf < 0)
            bf = iround (X);
        return (double) bf * P.h;
    }

    /** edit.span_centre on local arrays: xLocal / eLocal hold the k1 - k0 grid points of the span. */
    double centreOfSpan (const double* xLocal, const double* eLocal, int64_t k0, int64_t k1, double step, double t0,
                         double t1, const SegConfig& cfg, HannTables* tables = nullptr)
    {
        if (k1 <= k0)
            return kNaN;
        const size_t L = (size_t) (k1 - k0);
        Mask v (L);
        bool any = false;
        for (size_t i = 0; i < L; ++i)
        {
            v[i] = isFinite (xLocal[i]) ? 1 : 0;
            any = any || v[i];
        }
        if (! any)
            return kNaN;
        std::vector<double> xs (L), lp (L);
        for (size_t i = 0; i < L; ++i)
            xs[i] = v[i] ? xLocal[i] : 0.0;               // np.where (v, seg, 0.0)
        // plan.hann_per_run (..., n_window (centre_lp_s, step)) in O(L) (hannPerRunFast: within 1e-8 c)
        hannPerRunFast (xs.data(), v.data(), L, planner::detail::nWindow (cfg.centreLpS, step), lp.data(), tables);
        std::vector<double> w (L);
        centreWeights (eLocal, step, t0, t1, k0, k1, cfg, w.data());
        for (size_t i = 0; i < L; ++i)
            if (! v[i])
                w[i] = 0.0;
        const double sw = dsp::npSum (w.data(), L);
        if (! (sw > 0.0))
        {
            std::vector<double> sel;
            for (size_t i = 0; i < L; ++i)
                if (v[i])
                    sel.push_back (xLocal[i]);
            return dsp::npMean (sel.data(), sel.size());   // float (np.mean (seg[v]))
        }
        for (size_t i = 0; i < L; ++i)
            xs[i] = v[i] ? w[i] * lp[i] : 0.0;            // np.where (v, w * lp, 0.0)
        return dsp::npSum (xs.data(), L) / sw;
    }

    /** edit._Chain: legato notes in a row: the times of their edges (start, separations, end) and what is attached
        before the first and after the last note. */
    struct Chain
    {
        std::vector<double> edges;
        double lead = 0.0, tail = 0.0;
        int32_t run = -1;
    };

    // mirrors edit._keep_spans' beyond: the edges of a chain beyond the end e, going away from it ('edges' come in that
    // order). pause: the first one is the facing end of another kept span so near that what lies between was a pause.
    // facing: ascending.
    std::vector<double> beyond (const std::vector<double>& edges, double e, const std::vector<double>& facing, double h,
                                const SegConfig& cfg, bool& pause)
    {
        pause = false;
        std::vector<double> out;
        for (double t : edges)
            if (std::fabs (t - e) > 0.5 * h + 1e-9)
                out.push_back (t);
        if (out.size() == edges.size())                  // (else the chain has this end already)
        {
            size_t k = 0;
            while (k < out.size() && std::fabs (out[k] - e) < cfg.minSegS - 1e-9)
            {
                if (std::binary_search (facing.begin(), facing.end(), out[k]))
                {
                    pause = true;
                    break;
                }
                ++k;
            }
            out.erase (out.begin(), out.begin() + (std::ptrdiff_t) k);
        }
        return out;
    }

    // mirrors edit._keep_spans
    void keepSpans (std::vector<Chain>& chains, const Spans& kept, double h, const SegConfig& cfg)
    {
        std::vector<double> starts, ends, side;          // (ascending: the kept spans are disjoint and in time order)
        for (const auto& span : kept)
        {
            starts.push_back (span.first);
            ends.push_back (span.second);
        }
        for (const auto& [a, b] : kept)
        {
            size_t i = 0, j = 0;                         // chains[i:j] reach into the span
            for (const Chain& c : chains)
            {
                i += c.edges.back() <= a ? 1 : 0;
                j += c.edges.front() < b ? 1 : 0;
            }
            std::vector<Chain> before, after;            // the pieces of chains[i:j] beyond a pause
            Chain nw;
            nw.edges = { a, b };
            if (i < j)
            {
                const Chain &c = chains[i], &d = chains[j - 1];
                nw.run = c.run;
                bool pause = false;
                side.clear();
                for (size_t q = c.edges.size(); q-- > 0;)
                    if (c.edges[q] < a + 0.5 * h)
                        side.push_back (c.edges[q]);
                std::vector<double> left = beyond (side, a, ends, h, cfg, pause);
                std::reverse (left.begin(), left.end());
                if (pause)
                {
                    if (left.size() > 1)
                        before.push_back ({ std::move (left), c.lead, 0.0, c.run });
                }
                else if (! left.empty())
                {
                    nw.edges.insert (nw.edges.begin(), left.begin(), left.end());
                    nw.lead = c.lead;
                }
                else
                {
                    nw.lead = c.edges.front() == a ? c.lead
                                                   : pyMin (pyMax (a - (c.edges.front() - c.lead), 0.0), cfg.leadInMaxS);
                }
                side.clear();
                for (double t : d.edges)
                    if (t > b - 0.5 * h)
                        side.push_back (t);
                std::vector<double> right = beyond (side, b, starts, h, cfg, pause);
                if (pause)
                {
                    if (right.size() > 1)
                        after.push_back ({ std::move (right), 0.0, d.tail, d.run });
                }
                else if (! right.empty())
                {
                    nw.edges.insert (nw.edges.end(), right.begin(), right.end());
                    nw.tail = d.tail;
                }
                else
                {
                    nw.tail = d.edges.back() == b ? d.tail
                                                  : pyMin (pyMax (d.edges.back() + d.tail - b, 0.0), cfg.tailMaxS);
                }
            }
            if (before.empty() && nw.edges.front() == a && i > 0 && chains[i - 1].edges.back() >= a - 0.5 * h - 1e-9)
            {
                --i;                                     // the chain before touches the span: legato
                const Chain& p = chains[i];
                nw.edges.insert (nw.edges.begin(), p.edges.begin(), p.edges.end() - 1);
                nw.lead = p.lead;
                nw.run = p.run;
            }
            before.push_back (std::move (nw));
            before.insert (before.end(), std::make_move_iterator (after.begin()), std::make_move_iterator (after.end()));
            chains.erase (chains.begin() + (std::ptrdiff_t) i, chains.begin() + (std::ptrdiff_t) j);
            chains.insert (chains.begin() + (std::ptrdiff_t) i, std::make_move_iterator (before.begin()),
                           std::make_move_iterator (before.end()));
        }
    }

    // mirrors edit._merge_at. (Every chain has a note, two edges: the test of the sizes only keeps the reads inside.)
    void mergeAt (std::vector<Chain>& chains, double t, const Spans& kept, const SegConfig& cfg)
    {
        double bestD = kInf;
        size_t bestQ = 0, bestP = 0;                     // the chain; its separation, 0 = the pause after it
        bool found = false;
        auto consider = [&] (double a0, double a1, double b0, double b1, size_t q, size_t p)
        {
            const double d = pyMax (pyMax (a1 - t, t - b0), 0.0);
            if (! (d <= cfg.mergeTolS + 1e-9 && (! found || d < bestD)))
                return;
            for (const auto& [k0, k1] : kept)            // one of the two notes was edited after the merge
            {
                const double ma = 0.5 * (a0 + a1), mb = 0.5 * (b0 + b1);
                if ((k0 <= ma && ma <= k1 && a1 - cfg.minSegS <= k1 && k1 <= b0 + cfg.minSegS)
                    || (k0 <= mb && mb <= k1 && a1 - cfg.minSegS <= k0 && k0 <= b0 + cfg.minSegS))
                    return;
            }
            bestD = d;
            bestQ = q;
            bestP = p;
            found = true;
        };
        for (size_t q = 0; q < chains.size(); ++q)
        {
            const std::vector<double>& e = chains[q].edges;
            for (size_t p = 1; p + 1 < e.size(); ++p)
                consider (e[p - 1], e[p], e[p], e[p + 1], q, p);
            if (q + 1 < chains.size() && e.size() >= 2 && chains[q + 1].edges.size() >= 2)
            {
                const std::vector<double>& f = chains[q + 1].edges;
                consider (e[e.size() - 2], e.back(), f[0], f[1], q, 0);
            }
        }
        if (! found)
            return;
        Chain& c = chains[bestQ];
        if (bestP > 0)
        {
            c.edges.erase (c.edges.begin() + (std::ptrdiff_t) bestP);
            return;
        }
        const Chain& d = chains[bestQ + 1];              // edit._Chain.joined
        c.edges.pop_back();
        c.edges.insert (c.edges.end(), d.edges.begin() + 1, d.edges.end());
        c.tail = d.tail;
        chains.erase (chains.begin() + (std::ptrdiff_t) bestQ + 1);
    }

    // mirrors edit._split_at
    void splitAt (Chain& c, const std::vector<double>& splits, const SegConfig& cfg)
    {
        const double first = c.edges.front(), last = c.edges.back();
        std::vector<double> own;
        for (double t : splits)
            if (first < t && t < last)
                own.push_back (t);
        std::vector<double> edges = own;
        edges.push_back (first);
        edges.push_back (last);
        for (size_t q = 1; q + 1 < c.edges.size(); ++q)
        {
            const double e = c.edges[q];
            bool far = true;
            for (double t : own)
                far = far && std::fabs (e - t) >= 0.5 * cfg.minSegS - 1e-9;
            if (far)
                edges.push_back (e);
        }
        std::sort (edges.begin(), edges.end());
        edges.erase (std::unique (edges.begin(), edges.end()), edges.end());
        c.edges = std::move (edges);
    }

    // mirrors edit.finish_segmentation; false when cancelled
    bool finish (Prep& P, const SegConfig& cfg, const SegInput& in, const std::atomic<bool>* cancel, NoteList& out)
    {
        const double H = P.H;
        const int64_t nmin = std::max<int64_t> (1, iround (cfg.minSegS / H));
        const int64_t lag = std::max<int64_t> (1, iround (cfg.pitchLagS / H));
        std::vector<Chain> chains;
        std::vector<double> scratch, terms;
        std::vector<Cand> cs;
        std::vector<int64_t> Pos;
        std::vector<double> lam, best;
        std::vector<int64_t> prev, path;
        for (size_t ri = 0; ri < P.runs.size(); ++ri)
        {
            const Run& r = P.runs[ri];
            const int64_t n = r.b - r.a;
            // the first passing candidate at each position (cands are sorted by (pos, kind): the lowest kind)
            cs.clear();
            for (const Cand& c : r.cands)
                if (passes (c, cfg) && (cs.empty() || cs.back().pos != c.pos))
                    cs.push_back (c);
            Pos.assign (1, 0);
            lam.assign (1, 0.0);
            for (const Cand& c : cs)
            {
                Pos.push_back (c.pos);
                lam.push_back (c.kind == kPitch ? cfg.lambdaPitch : cfg.lambdaReart);
            }
            Pos.push_back (n);
            lam.push_back (0.0);
            const int64_t M = (int64_t) Pos.size();
            best.assign ((size_t) M, kInf);
            prev.assign ((size_t) M, -1);
            best[0] = 0.0;
            for (int64_t k = 1; k < M; ++k)
            {
                if (cancel != nullptr && cancel->load (std::memory_order_relaxed))
                    return false;
                const int64_t back = M > kDpFull ? std::max<int64_t> (0, k - kDpBack) : 0;
                for (int64_t i = 0; i < k; i = i == 0 && back > 0 ? back : i + 1)
                {
                    const int64_t ln = Pos[(size_t) k] - Pos[(size_t) i];
                    if (best[(size_t) i] == kInf || (ln < nmin && ! (i == 0 && k == M - 1)))
                        continue;
                    const double v = best[(size_t) i] + segCost (r.L, Pos[(size_t) i], Pos[(size_t) k], cfg.dpClipC, scratch, terms)
                                   + lam[(size_t) k];
                    if (v < best[(size_t) k])
                    {
                        best[(size_t) k] = v;
                        prev[(size_t) k] = i;
                    }
                }
            }
            path.assign (1, M - 1);
            while (path.back() > 0)              // (one segment is always allowed: the path reaches the start)
                path.push_back (prev[(size_t) path.back()]);
            std::reverse (path.begin(), path.end());
            Chain chain;
            chain.lead = r.lead;
            chain.tail = r.tail;
            chain.run = (int32_t) ri;
            chain.edges.push_back (r.t0);
            for (size_t q = 1; q + 1 < path.size(); ++q)
            {
                const int64_t i = path[q];
                const Cand& c = cs[(size_t) i - 1];
                const double tb = c.kind == kReart
                                      ? (double) (r.a + c.pos) * H
                                      : placePitch (P, r, Pos[(size_t) path[q - 1]], Pos[(size_t) i],
                                                    Pos[(size_t) path[q + 1]], lag, cfg.pitchLevel, scratch);
                if ((chain.edges.size() > 1 && tb <= chain.edges.back()) || ! (r.t0 < tb && tb < r.t1))
                    continue;
                chain.edges.push_back (tb);
            }
            chain.edges.push_back (r.t1);
            chains.push_back (std::move (chain));
        }
        // step 5b: the kept spans and the user's merges and splits change the finished notes, not the search
        if (! P.kept.empty())
            keepSpans (chains, P.kept, P.h, cfg);
        for (double t : P.merges)
            mergeAt (chains, t, P.kept, cfg);
        std::vector<Note> notes;
        auto isSplit = [&] (double t) { return std::binary_search (P.splits.begin(), P.splits.end(), t); };
        for (Chain& c : chains)
        {
            splitAt (c, P.splits, cfg);
            const size_t m = c.edges.size() - 1;
            for (size_t j = 0; j < m; ++j)
            {
                Note nt;
                nt.t0 = c.edges[j];
                nt.t1 = c.edges[j + 1];
                nt.onset = c.edges[j];
                nt.softBefore = j > 0;
                nt.softAfter = j + 1 < m;
                nt.run = c.run;
                nt.leadIn = j == 0 ? c.lead : 0.0;
                nt.tail = j + 1 == m ? c.tail : 0.0;
                bool merged = false;
                for (double t : P.merges)
                    merged = merged || (nt.t0 < t && t < nt.t1);
                if (merged)
                    nt.origin = 2;
                else if ((j > 0 && isSplit (c.edges[j])) || (j + 1 < m && isSplit (c.edges[j + 1])))
                    nt.origin = 1;
                notes.push_back (nt);
            }
        }
        // step 7: user separation overrides
        for (const auto& [t, kind] : P.seps)
        {
            int64_t bi = -1;
            double bd = 0.0;
            for (size_t i = 0; i + 1 < notes.size(); ++i)
            {
                const double a_ = notes[i].t1, b_ = notes[i + 1].t0;
                const double d = (a_ <= t && t <= b_) ? 0.0 : pyMin (std::fabs (t - a_), std::fabs (t - b_));
                if (d <= cfg.sepTolS + 1e-9 && (bi < 0 || d < bd))
                {
                    bi = (int64_t) i;
                    bd = d;
                }
            }
            if (bi >= 0)
            {
                const bool soft = kind == (int) BoundaryEdit::makeSoft;
                notes[(size_t) bi].softAfter = soft;
                notes[(size_t) bi + 1].softBefore = soft;
            }
        }
        // step 8: centres (the folded track and the energy on the grid points of each note's span)
        const int64_t R = iround (H / P.step);
        const planner::F0Input trk { P.h, P.fc.data(), P.fc.size() };
        std::vector<double> xl, el;
        HannTables tables;
        for (Note& nt : notes)
        {
            int64_t k0, k1;
            spanGrid (nt.t0, nt.t1, P.step, P.nGrid, k0, k1);
            if (k1 <= k0)
            {
                nt.centre = kNaN;
                continue;
            }
            xl.resize ((size_t) (k1 - k0));
            el.resize ((size_t) (k1 - k0));
            for (int64_t k = k0; k < k1; ++k)
            {
                xl[(size_t) (k - k0)] = P.fc.empty() ? kNaN : planner::detail::centsAt (trk, (double) k * P.step);
                el[(size_t) (k - k0)] = P.nfe > 0 ? in.energy[frameOfGridPoint (k, R, P.nfe)] : 0.0;
            }
            nt.centre = centreOfSpan (xl.data(), el.data(), k0, k1, P.step, nt.t0, nt.t1, cfg, &tables);
        }
        out.algorithm = kSegmentationAlgorithm;
        out.notes = std::move (notes);
        return true;
    }

    bool checkInput (const SegInput& in, const std::vector<planner::OctaveSpan>& spans, const SegConfig& cfg,
                     std::string& err)
    {
        std::string why;
        if (! cfg.valid (&why))
        {
            err = why;
            return false;
        }
        if (! (isFinite (in.f0HopS) && in.f0HopS > 0.0 && in.f0HopS <= 1e3))
        {
            err = "the F0 hop must be finite and positive";
            return false;
        }
        if (! (isFinite (in.featureHopS) && in.featureHopS <= 1e3 && iround (in.featureHopS / dsp::kMapStepS) >= 1))
        {
            err = "the feature hop must be finite and at least half a grid step";
            return false;
        }
        if (in.numF0Frames > 0 && (in.f0Cents == nullptr || in.voicingProb == nullptr))
        {
            err = "F0 arrays missing";
            return false;
        }
        if (in.numFrames > 0 && (in.voiced == nullptr || in.semitones == nullptr || in.classes == nullptr
                                 || in.energy == nullptr || in.onset == nullptr))
        {
            err = "feature arrays missing";
            return false;
        }
        if (octaveSpanUnusable (spans))
        {
            err = "an octave span's period is too long (math.log2 (0): the Python raises)";
            return false;
        }
        return true;
    }
}

//==============================================================================
// SegConfig

namespace
{
    enum class SegField { real, integer, boolean };
    struct SegFieldDesc
    {
        const char* name;
        SegField type;
        double SegConfig::*real;
        int64_t SegConfig::*integer;
        bool SegConfig::*flag;
    };
    constexpr SegFieldDesc SR (const char* n, double SegConfig::*m) { return { n, SegField::real, m, nullptr, nullptr }; }
    const SegFieldDesc kSegFields[] = {
        SR ("bridge_gap_s", &SegConfig::bridgeGapS),
        SR ("bridge_cents", &SegConfig::bridgeCents),
        SR ("bridge_side_s", &SegConfig::bridgeSideS),
        SR ("min_run_s", &SegConfig::minRunS),
        SR ("attach_gap_s", &SegConfig::attachGapS),
        SR ("median_s", &SegConfig::medianS),
        SR ("vib_median_s", &SegConfig::vibMedianS),
        { "vib_crossings", SegField::integer, nullptr, &SegConfig::vibCrossings, nullptr },
        SR ("vib_spacing_lo_s", &SegConfig::vibSpacingLoS),
        SR ("vib_spacing_hi_s", &SegConfig::vibSpacingHiS),
        SR ("vib_rms_c", &SegConfig::vibRmsC),
        SR ("vib_min_s", &SegConfig::vibMinS),
        SR ("pitch_lag_s", &SegConfig::pitchLagS),
        SR ("pitch_cand_c", &SegConfig::pitchCandC),
        SR ("pitch_level", &SegConfig::pitchLevel),
        { "reart_on", SegField::boolean, nullptr, nullptr, &SegConfig::reartOn },
        SR ("reart_mad", &SegConfig::reartMad),
        SR ("reart_dip", &SegConfig::reartDip),
        SR ("reart_win_s", &SegConfig::reartWinS),
        SR ("merge_tol_s", &SegConfig::mergeTolS),
        SR ("dp_clip_c", &SegConfig::dpClipC),
        SR ("lambda_pitch", &SegConfig::lambdaPitch),
        SR ("lambda_reart", &SegConfig::lambdaReart),
        SR ("min_seg_s", &SegConfig::minSegS),
        SR ("lead_in_max_s", &SegConfig::leadInMaxS),
        SR ("tail_max_s", &SegConfig::tailMaxS),
        SR ("sep_tol_s", &SegConfig::sepTolS),
        SR ("centre_lp_s", &SegConfig::centreLpS),
        SR ("centre_taper", &SegConfig::centreTaper),
        SR ("centre_e_lo", &SegConfig::centreELo),
        SR ("centre_e_hi", &SegConfig::centreEHi),
    };
}

std::vector<std::pair<std::string, double>> SegConfig::fields() const
{
    std::vector<std::pair<std::string, double>> v;
    for (const auto& f : kSegFields)
    {
        double x = 0.0;
        switch (f.type)
        {
            case SegField::real: x = this->*f.real; break;
            case SegField::integer: x = (double) (this->*f.integer); break;
            case SegField::boolean: x = (this->*f.flag) ? 1.0 : 0.0; break;
        }
        v.emplace_back (f.name, x);
    }
    return v;
}

bool SegConfig::set (const std::string& name, double value, std::string* error)
{
    for (const auto& f : kSegFields)
    {
        if (name != f.name)
            continue;
        switch (f.type)
        {
            case SegField::real:
                this->*f.real = value;
                return true;
            case SegField::integer:
                if (! (std::fabs (value) <= 1e9) || value != std::floor (value))
                {
                    if (error) *error = "SegConfig." + name + ": not an integer";
                    return false;
                }
                this->*f.integer = (int64_t) value;
                return true;
            case SegField::boolean:
                if (value != 0.0 && value != 1.0)
                {
                    if (error) *error = "SegConfig." + name + ": a bool must be 0 or 1";
                    return false;
                }
                this->*f.flag = value != 0.0;
                return true;
        }
    }
    if (error) *error = "SegConfig has no field " + name;
    return false;
}

bool SegConfig::valid (std::string* why) const
{
    for (const auto& f : kSegFields)
    {
        if (f.type != SegField::real)
            continue;
        const double v = this->*f.real;
        if (! isFinite (v))
        {
            if (why) *why = std::string ("SegConfig: ") + f.name + " is not finite";
            return false;
        }
        const size_t len = std::strlen (f.name);
        if (len > 2 && std::strcmp (f.name + len - 2, "_s") == 0 && ! (v >= 0.0 && v <= 1e3))
        {
            if (why) *why = std::string ("SegConfig: ") + f.name + " outside [0, 1e3] s";
            return false;
        }
    }
    if (! (vibCrossings >= 1 && vibCrossings <= 1000000))
    {
        if (why) *why = "SegConfig: vib_crossings outside [1, 1e6]";
        return false;
    }
    return true;
}

//==============================================================================
size_t gridSize (const SegInput& in, double step) noexcept
{
    const double dur = in.durationS > 0.0 ? in.durationS
                     : (in.sampleRate != 0.0 ? (double) in.numSamples / in.sampleRate : 0.0);
    const double g = std::floor (dur / step + 1e-9);     // int (np.floor (dur / step + 1e-9)) + 1
    if (! (g >= 0.0 && g < 9.0e15))
        return 0;
    return (size_t) g + 1;
}

void spanGrid (double t0, double t1, double step, size_t n, int64_t& k0, int64_t& k1) noexcept
{
    const int64_t N = (int64_t) n;
    k0 = std::min<int64_t> (std::max<int64_t> (iround (t0 / step), 0), N);
    k1 = std::min<int64_t> (std::max<int64_t> (iround (t1 / step), 0), N);
}

// mirrors edit.centre_weights
void centreWeights (const double* eLocal, double step, double t0, double t1, int64_t k0, int64_t k1,
                    const SegConfig& cfg, double* w)
{
    const double span = t1 - t0;
    const double a = cfg.centreTaper;
    for (int64_t k = k0; k < k1; ++k)
    {
        const double t = (double) k * step;              // np.arange (k0, k1, dtype=float64) * step
        const double x = span > 0.0 ? (t - t0) / span : 0.5;
        double v = 1.0;
        if (x < a)
            v = 0.5 - 0.5 * std::cos (kPi * npClip (x, 0.0, a) / a);
        if (x > 1.0 - a)
            v = 0.5 - 0.5 * std::cos (kPi * npClip (1.0 - x, 0.0, a) / a);
        w[k - k0] = v * npClip (eLocal[k - k0], cfg.centreELo, cfg.centreEHi);
    }
}

// mirrors edit.span_centre
double spanCentre (const double* x, size_t n, const double* e1Local, double step, double t0, double t1,
                   const SegConfig& cfg)
{
    int64_t k0, k1;
    spanGrid (t0, t1, step, n, k0, k1);
    if (k1 <= k0)
        return kNaN;
    return centreOfSpan (x + k0, e1Local, k0, k1, step, t0, t1, cfg);
}

// plan.hann_per_run in O(N) (see Notes.h)
void hannPerRunFast (const double* x, const uint8_t* valid, size_t N, int64_t n, double* y, HannTables* tables)
{
    std::fill (y, y + N, kNaN);
    if (n <= 0 || N == 0)
        return;
    // the runs of valid points (plan.true_runs) and the longest one
    int64_t maxL = 0;
    for (size_t k = 0; k < N;)
    {
        if (! valid[k])
        {
            ++k;
            continue;
        }
        const size_t a = k;
        while (k < N && valid[k])
            ++k;
        maxL = std::max<int64_t> (maxL, (int64_t) (k - a));
    }
    if (maxL == 0)
        return;
    HannTables local;
    HannTables& T = tables != nullptr ? *tables : local;
    const int64_t half = dsp::floorDiv (n, 2);
    const double phi = 2.0 * kPi / ((double) n + 1.0);
    if (T.n != n)
    {
        // W[j] = w[0] + ... + w[j - 1], w[j] = 0.5 - 0.5 cos (2 pi (j + 1) / (n + 1)) (plan.hann_weights)
        T.n = n;
        T.W.assign ((size_t) n + 1, 0.0);
        for (int64_t j = 0; j < n; ++j)
            T.W[(size_t) j + 1] = T.W[(size_t) j]
                                + (0.5 - 0.5 * std::cos (2.0 * kPi * ((double) j + 1.0) / ((double) n + 1.0)));
        T.cm.clear();
        T.sm.clear();
    }
    // cos / sin (phi m) for the local indices m and for c_i = half + 1 + i (grown as needed; each value depends on m
    // only)
    const size_t nt = (size_t) (maxL + half + 2);
    for (size_t m = T.cm.size(); m < nt; ++m)
    {
        T.cm.push_back (std::cos (phi * (double) m));
        T.sm.push_back (std::sin (phi * (double) m));
    }
    const double* W = T.W.data();
    const double* cm = T.cm.data();
    const double* sm = T.sm.data();
    // compensated (Kahan) prefix sums of x', x' cos and x' sin: six numbers per point, each sum and its compensation
    if (T.sums.size() < 6 * ((size_t) maxL + 1))
        T.sums.resize (6 * ((size_t) maxL + 1));
    double* sums = T.sums.data();
    // Kahan summation: s - c is the running sum, c minus the low part s lost (branch-free; /fp:precise keeps it)
    auto add = [] (double& s, double& c, double t)
    {
        const double yv = t - c;
        const double u = s + yv;
        c = (u - s) - yv;
        s = u;
    };
    for (size_t k = 0; k < N;)
    {
        if (! valid[k])
        {
            ++k;
            continue;
        }
        const int64_t a = (int64_t) k;
        while (k < N && valid[k])
            ++k;
        const int64_t L = (int64_t) k - a;
        const double ref = x[a];
        double S0 = 0.0, C0 = 0.0, S1 = 0.0, C1 = 0.0, S2 = 0.0, C2 = 0.0;
        std::fill (sums, sums + 6, 0.0);
        for (int64_t m = 0; m < L; ++m)
        {
            const double xm = x[a + m] - ref;
            add (S0, C0, xm);
            add (S1, C1, xm * cm[m]);
            add (S2, C2, xm * sm[m]);
            double* p = sums + 6 * (m + 1);
            p[0] = S0;
            p[1] = C0;
            p[2] = S1;
            p[3] = C1;
            p[4] = S2;
            p[5] = C2;
        }
        for (int64_t i = 0; i < L; ++i)
        {
            const int64_t lo = std::max<int64_t> (0, i - half);
            const int64_t hi = std::min<int64_t> (L - 1, i + half);
            const int64_t jlo = half + i - hi, jhi = half + i - lo;
            const double den = W[jhi + 1] - W[jlo];
            const int64_t ci = half + 1 + i;
            const double* p = sums + 6 * lo;
            const double* q = sums + 6 * (hi + 1);
            // Kahan's c holds the NEGATIVE of the lost part: the sum is s - c
            const double sum0 = (q[0] - p[0]) - (q[1] - p[1]);
            const double sum1 = (q[2] - p[2]) - (q[3] - p[3]);
            const double sum2 = (q[4] - p[4]) - (q[5] - p[5]);
            // sum of x' w over the window: w (half + i - m) = 0.5 - 0.5 (cos (phi c) cos (phi m) + sin (phi c) sin (phi m))
            const double num = 0.5 * sum0 - 0.5 * (cm[ci] * sum1 + sm[ci] * sum2);
            y[a + i] = ref + num / den;
        }
    }
}

int64_t frameOfGridPoint (int64_t g, int64_t R, size_t nFrames) noexcept
{
    if (nFrames == 0)
        return 0;
    const int64_t fr = dsp::floorDiv (2 * g + R, 2 * R);
    return std::min<int64_t> (std::max<int64_t> (fr, 0), (int64_t) nFrames - 1);
}

bool octaveSpanUnusable (const std::vector<planner::OctaveSpan>& spans) noexcept
{
    for (const auto& s : spans)
        if (s.periodS > 0.0 && s.foldCents != 0.0 && ! (1.0 / (s.periodS * 440.0) > 0.0))
            return true;
    return false;
}

// mirrors edit.folded_cents_at
std::vector<double> foldedCentsAt (double f0HopS, const double* f0Cents, size_t numF0Frames, const double* t, size_t nt,
                                   const std::vector<planner::OctaveSpan>& spans)
{
    std::vector<double> fc (f0Cents, f0Cents + numF0Frames);
    if (! spans.empty())
    {
        std::vector<double> tf (numF0Frames);
        for (size_t k = 0; k < numF0Frames; ++k)
            tf[k] = (double) k * f0HopS;
        planner::detail::foldOctaveSpans (fc, tf, spans);
    }
    std::vector<double> out (nt);
    const planner::F0Input trk { f0HopS, fc.data(), fc.size() };
    for (size_t i = 0; i < nt; ++i)
        out[i] = fc.empty() ? kNaN : planner::detail::centsAt (trk, t[i]);
    return out;
}

// mirrors edit.kept_spans
std::vector<std::pair<double, double>> keptSpans (const TakeEdits& edits)
{
    std::vector<std::pair<double, double>> out;
    for (const NoteEdit& e : edits.canonical().notes)
        out.emplace_back (e.t0, e.t1);
    return out;
}

// mirrors edit.segment_notes
bool segmentNotes (const SegInput& in, const std::vector<planner::OctaveSpan>& octaveSpans,
                   const std::vector<BoundaryEdit>& boundaries, const std::vector<std::pair<double, double>>& keep,
                   NoteList& out, std::string* error, const SegConfig& config, const std::atomic<bool>* cancel,
                   SegDebug* debug)
{
    std::string err;
    if (! checkInput (in, octaveSpans, config, err))
    {
        if (error)
            *error = "segmentation: " + err;
        return false;
    }
    Prep P;
    prepare (in, octaveSpans, boundaries, keep, config, P, debug);
    NoteList nl;
    if (! finish (P, config, in, cancel, nl))
    {
        if (error)
            *error = "segmentation: cancelled";
        return false;
    }
    out = std::move (nl);
    return true;
}

// mirrors edit.ghost_notes
bool ghostNotes (const SegInput& reference, const std::vector<planner::OctaveSpan>& refOctaveSpans,
                 double tgtOffsetInRefS, double kCents, std::vector<GhostNote>& out, std::string* error,
                 const SegConfig& config)
{
    NoteList nl;
    if (! segmentNotes (reference, refOctaveSpans, {}, {}, nl, error, config))
        return false;
    std::vector<GhostNote> g;
    g.reserve (nl.notes.size());
    for (const Note& n : nl.notes)
        g.push_back ({ n.t0 - tgtOffsetInRefS, n.t1 - tgtOffsetInRefS, n.centre + kCents });
    out = std::move (g);
    return true;
}

} // namespace nazori::edit
