// The renderer port behind plain types (RenderBridge.h says why this file exists). Only render::RenderInput is built
// here: what pipeline.correct passes to render.render / render.octave_spans (docs/port_render.md 8).
#include "RenderBridge.h"

#include "../render/Render.h"
#include "../render/RenderRegion.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <new>

namespace nazori::engine
{

namespace
{
    render::RenderInput inputOf (const RenderTake& t)
    {
        render::RenderInput in;
        in.x.channelsF = t.channels;            // the engine's float take, converted exactly (float -> float64)
        in.x.numChannels = t.numChannels;
        in.x.numSamples = t.numSamples;
        in.sampleRate = t.sampleRate;
        in.marks = t.marks;                     // Analysis.marks: int64 -> refined by the renderer
        in.numMarks = t.numMarks;
        in.fractionalMarks = false;
        in.f0.hopS = t.f0HopS;                  // F0Track.voiced () (voicing_frames None)
        in.f0.f0Cents = t.f0Cents;
        in.f0.voicingProb = t.voicingProb;
        in.f0.size = t.numF0Frames;
        in.f0.given = false;                    // an analysis always has a track (docs/port_render.md 8)
        in.voicingFrames = nullptr;
        in.numVoicingFrames = 0;
        in.classes = t.numClasses > 0 ? t.classes : nullptr;     // none: None (an empty array is refused)
        in.numClasses = t.numClasses > 0 ? t.numClasses : 0;
        in.outStart = 0;                        // the take's own window (pipeline.correct without keep_edges)
        in.outLen = -1;
        if (t.numContextPre > 0 && t.contextPre != nullptr)
        {
            in.contextPre.channelsF = t.contextPre;
            in.contextPre.numChannels = t.numChannels;
            in.contextPre.numSamples = t.numContextPre;
        }
        if (t.numContextPost > 0 && t.contextPost != nullptr)
        {
            in.contextPost.channelsF = t.contextPost;
            in.contextPost.numChannels = t.numChannels;
            in.contextPost.numSamples = t.numContextPost;
        }
        return in;
    }

    void setPlan (render::RenderInput& in, const RenderPlanView& p)
    {
        in.plan.stepS = p.stepS;
        in.plan.outTime = p.outTime;
        in.plan.shiftCents = p.shiftCents;
        in.plan.size = p.size;
        in.plan.edgeFadeS = p.edgeFadeS;
        in.plan.formantCents = p.formantCents;
    }

    BridgeStatus statusOf (render::RenderStatus s) noexcept
    {
        switch (s)
        {
            case render::RenderStatus::ok:              return BridgeStatus::ok;
            case render::RenderStatus::invalidArgument: return BridgeStatus::invalidArgument;
            case render::RenderStatus::outOfMemory:     return BridgeStatus::outOfMemory;
            case render::RenderStatus::cancelled:       return BridgeStatus::cancelled;
        }
        return BridgeStatus::invalidArgument;
    }
}

int64_t estimateOctaveSpansBytes (const RenderTake& take, int numThreads) noexcept
{
    const render::RenderInput in = inputOf (take);
    return render::estimateOctaveSpansBytes (render::shapeOf (in), render::RenderOptions(), numThreads);
}

int64_t estimateRenderBytes (const RenderTake& take, const RenderPlanView& plan, int numThreads) noexcept
{
    render::RenderInput in = inputOf (take);
    setPlan (in, plan);
    return render::estimateRenderBytes (render::shapeOf (in), render::RenderOptions(), numThreads);
}

BridgeStatus octaveSpans (const RenderTake& take, std::vector<OctaveRun>& out, int numThreads,
                          const std::atomic<bool>* cancel, std::string* error) noexcept
{
    out.clear();
    try
    {
        const render::RenderInput in = inputOf (take);
        analysis::RunOptions run;
        run.numThreads = numThreads;
        run.cancel = cancel;
        std::vector<render::OctaveSpan> spans;
        const auto st = render::octaveSpans (in, spans, render::RenderOptions(), run, error);
        if (st != render::RenderStatus::ok)
            return statusOf (st);
        out.reserve (spans.size());
        for (const auto& s : spans)
            out.push_back ({ s.t0, s.t1, s.periodS, s.foldCents });
        return BridgeStatus::ok;
    }
    catch (const std::bad_alloc&)
    {
        out.clear();
        return BridgeStatus::outOfMemory;
    }
    catch (...)
    {
        out.clear();
        return BridgeStatus::invalidArgument;
    }
}

BridgeStatus renderTake (const RenderTake& take, const RenderPlanView& plan, std::vector<std::vector<double>>& y,
                         int numThreads, const std::atomic<bool>* cancel, std::string* error) noexcept
{
    render::RenderInput in = inputOf (take);
    setPlan (in, plan);
    analysis::RunOptions run;
    run.numThreads = numThreads;
    run.cancel = cancel;
    return statusOf (render::render (in, y, nullptr, render::RenderOptions(), run, error));
}

//==============================================================================
// The note editor's renders

namespace
{
    constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
    const int64_t kNoBursts[1] = { 0 };         // a non-null pointer with 0 entries: "given, none"

    /** The references as render () reads them (render::cutSubTake does the same for a sub-take). */
    void applyRefs (render::RenderInput& in, const BridgeRefs* refs) noexcept
    {
        if (refs == nullptr)
            return;
        in.burstLevelRefDb = std::isinf (refs->burstLevelDb) ? kNaN : refs->burstLevelDb;
        in.widestFrameHalfRef = std::max<int64_t> (0, refs->widestFrameHalf);
        if (refs->haveBursts)
        {
            in.bursts = refs->bursts.empty() ? kNoBursts : refs->bursts.data();
            in.numBursts = (int64_t) refs->bursts.size();
        }
    }

    render::TakeRefs takeRefsOf (const BridgeRefs& r)
    {
        render::TakeRefs t;
        t.burstLevelDb = r.burstLevelDb;
        t.widestFrameHalf = r.widestFrameHalf;
        t.haveBursts = r.haveBursts;
        if (r.haveBursts)
        {
            t.bursts = r.bursts;
            t.voiced = r.voiced;
        }
        return t;
    }

    void bridgeRefsOf (const render::RenderInfo& info, BridgeRefs& out)
    {
        render::TakeRefs t = render::TakeRefs::of (info);
        out.haveBursts = t.haveBursts;
        out.burstLevelDb = t.burstLevelDb;
        out.widestFrameHalf = t.widestFrameHalf;
        out.bursts = std::move (t.bursts);
        out.voiced = std::move (t.voiced);
    }

    render::PlanArrays arraysOf (const RenderPlanView& p, const double* gain) noexcept
    {
        render::PlanArrays a;
        a.stepS = p.stepS;
        a.size = p.size;
        a.outTime = p.outTime;
        a.shiftCents = p.shiftCents;
        a.gainDb = gain;                        // compared bitwise only: the unit does not matter
        a.formantCents = p.formantCents;        // (P2) rendered by the sub-take too (cutSubTake slices it)
        a.edgeFadeS = p.edgeFadeS;
        return a;
    }

    render::Region regionOf (const RegionSpec& s) noexcept
    {
        render::Region r;
        r.kA = s.kA;
        r.kB = s.kB;
        r.atHead = s.atHead;
        r.atTail = s.atTail;
        r.outStart = s.outStart;
        r.outEnd = s.outEnd;
        r.fadeIn = s.fadeIn;
        r.fadeOut = s.fadeOut;
        r.changed.k0 = s.changedK0;
        r.changed.k1 = s.changedK1;
        r.affectedStartS = s.affectedStartS;
        r.affectedEndS = s.affectedEndS;
        r.s0 = s.s0;
        r.s1 = s.s1;
        r.outShift = s.outShift;
        r.contextPre = s.contextPre;
        r.contextPost = s.contextPost;
        return r;
    }

    RegionSpec specOf (const render::Region& r) noexcept
    {
        RegionSpec s;
        s.kA = r.kA;
        s.kB = r.kB;
        s.atHead = r.atHead;
        s.atTail = r.atTail;
        s.outStart = r.outStart;
        s.outEnd = r.outEnd;
        s.fadeIn = r.fadeIn;
        s.fadeOut = r.fadeOut;
        s.changedK0 = r.changed.k0;
        s.changedK1 = r.changed.k1;
        s.affectedStartS = r.affectedStartS;
        s.affectedEndS = r.affectedEndS;
        s.s0 = r.s0;
        s.s1 = r.s1;
        s.outShift = r.outShift;
        s.contextPre = r.contextPre;
        s.contextPost = r.contextPost;
        return s;
    }

    BridgeStatus failure (const std::string& why) noexcept
    {
        return why.find ("out of memory") != std::string::npos ? BridgeStatus::outOfMemory
                                                                : BridgeStatus::invalidArgument;
    }
}

BridgeStatus renderTakeWithRefs (const RenderTake& take, const RenderPlanView& plan,
                                 std::vector<std::vector<double>>& y, int numThreads, const std::atomic<bool>* cancel,
                                 std::string* error, const BridgeRefs* refsIn, BridgeRefs* refsOut) noexcept
{
    try
    {
        if (refsOut != nullptr)
            *refsOut = BridgeRefs();
        render::RenderInput in = inputOf (take);
        setPlan (in, plan);
        applyRefs (in, refsIn);
        analysis::RunOptions run;
        run.numThreads = numThreads;
        run.cancel = cancel;
        render::RenderInfo info;
        const auto st = render::render (in, y, refsOut != nullptr ? &info : nullptr, render::RenderOptions(), run, error);
        if (st == render::RenderStatus::ok && refsOut != nullptr)
            bridgeRefsOf (info, *refsOut);
        return statusOf (st);
    }
    catch (const std::bad_alloc&)
    {
        y.clear();
        return BridgeStatus::outOfMemory;
    }
    catch (...)
    {
        y.clear();
        return BridgeStatus::invalidArgument;
    }
}

BridgeStatus chooseRegions (const RenderTake& take, const RegionPlans& plans, const double* energy, int64_t numEnergy,
                            const BridgeRefs* refs, double maxRegionSeconds, std::vector<RegionSpec>& regions,
                            bool& fullRenderNeeded, std::string& reason, std::string* error) noexcept
{
    try
    {
        regions.clear();
        fullRenderNeeded = false;
        reason.clear();
        const render::RenderInput in = inputOf (take);
        render::TakeRefs tr;
        if (refs != nullptr)
            tr = takeRefsOf (*refs);
        render::RegionTake rt;
        rt.take = &in;
        rt.energy = energy;
        rt.numEnergy = numEnergy;
        rt.refs = refs != nullptr ? &tr : nullptr;
        render::RegionOptions ro;
        ro.maxRegionSeconds = maxRegionSeconds;
        render::RegionChoice rc;
        std::string why;
        if (! render::regionFor (arraysOf (plans.oldPlan, plans.oldGain), arraysOf (plans.newPlan, plans.newGain), rt, rc,
                                 render::RenderOptions(), ro, &why))
        {
            if (error != nullptr)
                *error = why;
            return failure (why);
        }
        fullRenderNeeded = rc.fullRenderNeeded;
        reason = rc.reason;
        regions.reserve (rc.regions.size());
        for (const auto& r : rc.regions)
            regions.push_back (specOf (r));
        return BridgeStatus::ok;
    }
    catch (const std::bad_alloc&)
    {
        regions.clear();
        return BridgeStatus::outOfMemory;
    }
    catch (...)
    {
        regions.clear();
        return BridgeStatus::invalidArgument;
    }
}

int64_t estimateSubTakeBytes (const RenderTake& take, const RenderPlanView& newPlan, const RegionSpec& region,
                              const BridgeRefs* refs, int numThreads) noexcept
{
    try
    {
        const render::RenderInput in = inputOf (take);
        render::TakeRefs tr;
        if (refs != nullptr)
            tr = takeRefsOf (*refs);
        render::RegionTake rt;
        rt.take = &in;
        rt.refs = refs != nullptr ? &tr : nullptr;
        render::SubTake sub;
        if (! render::cutSubTake (rt, arraysOf (newPlan, nullptr), regionOf (region), sub, nullptr))
            return -1;
        const int64_t est = render::estimateRenderBytes (render::shapeOf (sub.in), render::RenderOptions(), numThreads);
        if (est < 0)
            return -1;
        const auto own = (int64_t) ((sub.marks.size() + sub.outTime.size() + sub.bursts.size()) * 8);
        return est > std::numeric_limits<int64_t>::max() - own ? std::numeric_limits<int64_t>::max() : est + own;
    }
    catch (...)
    {
        return -1;
    }
}

BridgeStatus renderSubTake (const RenderTake& take, const RenderPlanView& newPlan, const RegionSpec& region,
                            const BridgeRefs* refs, std::vector<std::vector<double>>& y, int numThreads,
                            const std::atomic<bool>* cancel, std::string* error) noexcept
{
    try
    {
        y.clear();
        const render::RenderInput in = inputOf (take);
        render::TakeRefs tr;
        if (refs != nullptr)
            tr = takeRefsOf (*refs);
        render::RegionTake rt;
        rt.take = &in;
        rt.refs = refs != nullptr ? &tr : nullptr;
        render::SubTake sub;
        std::string why;
        if (! render::cutSubTake (rt, arraysOf (newPlan, nullptr), regionOf (region), sub, &why))
        {
            if (error != nullptr)
                *error = why;
            return failure (why);
        }
        analysis::RunOptions run;
        run.numThreads = numThreads;
        run.cancel = cancel;
        return statusOf (render::render (sub.in, y, nullptr, render::RenderOptions(), run, error));
    }
    catch (const std::bad_alloc&)
    {
        y.clear();
        return BridgeStatus::outOfMemory;
    }
    catch (...)
    {
        y.clear();
        return BridgeStatus::invalidArgument;
    }
}

} // namespace nazori::engine
