// The engine's side of the harmony (core/harmony, docs/harmony.md): what findHarmony reads from the two analyses, the pitch the plan
// follows, and what the curves and the note editor show of it.
#include "EngineInternal.h"
#include "EngineSupport.h"

#include "../harmony/Harmony.h"
#include "../plan/PlannerParts.h"

#include <algorithm>
#include <cmath>

namespace nazori::engine
{
namespace
{
    constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

    /** The pitch in the octave nearest to a note's centre (the pitch track may be an octave off for a moment). */
    double nearest (double cents, double centre) noexcept
    {
        return std::isfinite (centre) ? cents - 1200.0 * std::floor ((cents - centre) / 1200.0 + 0.5) : cents;
    }

    /** Per grid point the pitch at at[k], known octave errors put right as the notes have them. */
    std::vector<double> contourOf (const AnalysisData& d, const std::vector<planner::OctaveSpan>& spans, const std::vector<double>& at,
                                   const ReferenceMoves* moves)
    {
        std::vector<double> c (at.size());
        planner::F0Input f0;
        f0.hopS = d.f0.hopS;
        f0.f0Cents = d.f0.f0Cents.data();
        f0.size = d.f0.f0Cents.size();
        for (size_t k = 0; k < at.size(); ++k)
            c[k] = planner::detail::centsAt (f0, at[k]);
        if (! spans.empty())
            planner::detail::foldOctaveSpans (c, at, spans);
        if (moves != nullptr)
            for (size_t k = 0; k < at.size(); ++k)
                c[k] += moves->centsAt (at[k]);
        return c;
    }
} // namespace

Status keyNotesOf (const AnalysisData& d, const std::vector<OctaveSpan>& spans, std::vector<harmony::KeyNote>& out, double dt,
                   NoteList* notes, std::string* error)
{
    NoteList nl;
    if (const Status s = segment (d, spans, {}, nl, error); s != Status::ok)
        return s;
    const std::vector<planner::OctaveSpan> known = plannerSpans (spans);
    const std::vector<double> steady = edit::noteStability (segInputOf (d), known, nl.notes);
    // the middle of what each one sings (its listed centre can be pulled away by an octave slip of the pitch track)
    constexpr double kStep = 0.005;
    std::vector<double> at, part;
    for (size_t i = 0; i < nl.notes.size(); ++i)
    {
        const auto& x = nl.notes[i];
        at.clear();
        for (double t = x.t0 + 0.5 * kStep; t < x.t1; t += kStep)
            at.push_back (t);
        part = contourOf (d, known, at, nullptr);
        const double c = harmony::middleOf (part);
        if (std::isfinite (c))
            out.push_back ({ x.t0 + dt, x.t1 + dt, c, i < steady.size() ? steady[i] : 1.0 });
    }
    if (notes != nullptr)
        *notes = std::move (nl);
    return Status::ok;
}

Status prepareHarmony (const HarmonyJob& job, const AnalysisData* reference, const std::vector<OctaveSpan>& referenceSpans,
                       const AnalysisData& target, const std::vector<OctaveSpan>& targetSpans, double offsetSeconds,
                       HarmonySource& out, std::string* error)
{
    out = HarmonySource();
    out.mode = job.mode;
    out.prior = job.prior;
    out.targetSpans = plannerSpans (targetSpans);
    out.referenceSpans = plannerSpans (referenceSpans);
    std::vector<harmony::KeyNote> notes;
    if (const Status s = keyNotesOf (target, targetSpans, notes, 0.0, &out.target, error); s != Status::ok)
        return s;
    if (reference != nullptr)
        if (const Status s = keyNotesOf (*reference, referenceSpans, notes, -offsetSeconds, &out.reference, error); s != Status::ok)
            return s;
    if (job.keys != nullptr)
        out.keys = *job.keys;
    else
        harmony::findKeys (notes, out.keys);
    return Status::ok;
}

void followHarmony (const HarmonySource& s, const AnalysisData* reference, const AnalysisData& target, const ReferenceMoves* moves,
                    double step, const planner::HarmonyQuery& query, planner::HarmonyFollow& out, harmony::Harmony& found)
{
    const size_t n = query.with.size();
    std::vector<double> t (n);
    for (size_t k = 0; k < n; ++k)
        t[k] = (double) k * step;
    const std::vector<double> c = contourOf (target, s.targetSpans, t, nullptr);
    std::vector<double> r;
    if (reference != nullptr)                                            // as it sounds after its own edits
        r = contourOf (*reference, s.referenceSpans, query.with, moves);
    harmony::Input in;
    in.step = step;
    in.size = n;
    in.target = c.data();
    in.notes = &s.target.notes;
    if (reference != nullptr)
    {
        in.reference = r.data();
        in.with = query.with.data();
        in.matched = query.matched.data();
        in.referenceNotes = &s.reference.notes;
    }
    in.keys = &s.keys;
    in.mode = s.mode;
    in.prior = s.prior;
    found = harmony::findHarmony (in, &out.follow, &out.governs);
}

//==============================================================================
double harmonyAt (const harmony::Harmony& h, double t, double reference) noexcept
{
    const auto& notes = h.notes;
    // the note t lies in (the nearest one in a gap: the curve is only drawn where the reference has a pitch)
    size_t lo = 0, hi = notes.size();
    while (lo < hi)
    {
        const size_t m = (lo + hi) / 2;
        if (notes[m].t0 <= t)
            lo = m + 1;
        else
            hi = m;
    }
    if (lo == 0)
        return lo < notes.size() && notes[0].harmony ? kNaN : harmony::kAsEver;
    const harmony::HarmonyNote& x = notes[lo - 1];
    if (t >= x.t1 && lo < notes.size() && ! (x.harmony && notes[lo].harmony))
        return x.harmony || notes[lo].harmony ? kNaN : harmony::kAsEver;
    if (! x.harmony)
        return harmony::kAsEver;
    if (t >= x.t1 || x.passing)
        return kNaN;
    if (x.line)
        return x.follow + h.onTopCents;
    return nearest (reference, 100.0 * x.reference) + x.follow + h.onTopCents;
}

void harmonyGhosts (const Plan& plan, std::vector<GhostNote>& ghosts)
{
    const harmony::Harmony* const h = plan.harmony.get();
    if (h == nullptr || ! h->any())
        return;
    const auto outAt = [&] (double t)
    {
        const double x = std::max (0.0, t / plan.step);
        const size_t k = std::min (plan.outTime.size() - 1, (size_t) x);
        return k + 1 < plan.outTime.size() ? plan.outTime[k] + (x - (double) k) * (plan.outTime[k + 1] - plan.outTime[k])
                                           : plan.outTime[k] + (x - (double) k) * plan.step;
    };
    struct Span { double u0, u1; bool harmony; };
    std::vector<Span> spans;
    std::vector<GhostNote> own;
    for (const auto& x : h->notes)
    {
        const double u0 = outAt (x.t0), u1 = outAt (x.t1);
        spans.push_back ({ u0, u1, x.harmony });
        if (x.harmony && ! x.passing && std::isfinite (x.wanted) && u1 > u0)
            own.push_back ({ u0, u1, x.wanted + h->onTopCents + (std::isfinite (x.listed) ? x.listed - x.sung : 0.0) });
    }
    // the reference's own notes stay where the target is a double (by the target's note nearest to their middle)
    std::vector<GhostNote> out;
    for (const auto& g : ghosts)
    {
        const double mid = 0.5 * (g.u0 + g.u1);
        double best = std::numeric_limits<double>::infinity();
        bool isHarmony = false;
        for (const auto& s : spans)
        {
            const double d = std::max ({ 0.0, s.u0 - mid, mid - s.u1 });
            if (d < best)
            {
                best = d;
                isHarmony = s.harmony;
            }
            else if (s.u0 > mid)
                break;
        }
        if (! isHarmony)
            out.push_back (g);
    }
    out.insert (out.end(), own.begin(), own.end());
    std::sort (out.begin(), out.end(), [] (const GhostNote& a, const GhostNote& b) { return a.u0 < b.u0; });
    ghosts = std::move (out);
}

} // namespace nazori::engine

namespace nazori
{
Status keyNotes (const Analysis& analysis, const std::vector<OctaveSpan>& octaveSpans, std::vector<harmony::KeyNote>& out) noexcept
{
    out.clear();
    const auto* d = engine::completeData (analysis);
    if (d == nullptr)
        return Status::invalidArgument;
    return engine::guarded ([&]
    {
        engine::ScopedFlushDenormals ftz;
        return engine::keyNotesOf (*d, octaveSpans, out, 0.0, nullptr, nullptr);
    });
}
} // namespace nazori
