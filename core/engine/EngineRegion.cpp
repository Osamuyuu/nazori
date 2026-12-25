// Region rendering of the real engine (core/Engine.h renderRegion, DESIGN_edit.md 9, docs/engine.md 15): an edit
// re-renders only the part of the take it changed.
//
//     notes (given, or segmented with the edits' boundary edits)
//     -> the new final plan: the edits composed on the published plan's layers (empty edits: the automatic plan)
//     -> regions: render::regionFor (published plan vs new plan; cut points in quiet frames where both agree)
//     -> per region: render::cutSubTake + render::render with the take's frozen references (RenderRefs), the gain
//        curve applied, float patches
//     -> the new plan's curves
//
// Everything render-side goes through RenderBridge (this file sees Engine.h, which declares a function
// nazori::render, so it cannot include core/render/Render.h). Same validation, flush-to-zero scope, Progress and
// MemoryBudget handling as correct ().
#include "AnalysisData.h"
#include "EngineInternal.h"
#include "EngineSupport.h"
#include "RenderBridge.h"

#include "../dsp/Common.h"
#include "../edit/EditCodec.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <string>

namespace nazori
{

namespace
{
    using Clock = std::chrono::steady_clock;

    /** The gain curve of a plan for the region comparison (render::PlanArrays::gainDb: both or neither): its own, or
        ones when the other plan has one. */
    const double* gainForCompare (const Plan& p, bool needed, std::vector<double>& ones)
    {
        if (! needed)
            return nullptr;
        if (! p.gainLin.empty())
            return p.gainLin.data();
        ones.assign (p.outTime.size(), 1.0);
        return ones.data();
    }

    /** render.py's identity path takes this plan (no shift, outTime = k step bit for bit, no formant curve or one of
        zeros: render::render's test): the renderer's output is the take itself, whatever references it is given. */
    bool copiesInput (const Plan& p) noexcept
    {
        for (const double s : p.shiftCents)
            if (! (s == 0.0))
                return false;
        for (size_t k = 0; k < p.outTime.size(); ++k)
            if (! (p.outTime[k] == (double) k * p.step))
                return false;
        for (const double f : p.formantCents)
            if (! (f == 0.0))
                return false;
        return true;
    }

    /** (E4) Two plans the renderer copies the input for differ in their gain curves alone: the output samples [a, b)
        where the gain can differ. edit.apply_gain reads a grid point's gain between its two neighbours (linear, through
        the map) and holds the last value past the last point: each differing point k gives the samples of grid points
        k - 2 .. k + 2 (to the end when k is within 2 of the last point); merged when they touch. Absent = 1, compared by
        value (planFits: finite gains). */
    std::vector<std::pair<int64_t, int64_t>> gainRanges (const Plan& a, const Plan& b, double sr, int64_t n)
    {
        std::vector<std::pair<int64_t, int64_t>> out;
        const size_t N = b.outTime.size();
        auto g = [] (const Plan& p, size_t k) { return p.gainLin.empty() ? 1.0 : p.gainLin[k]; };
        for (size_t k = 0; k < N; ++k)
        {
            if (g (a, k) == g (b, k))
                continue;
            const auto q0 = k < 2 ? (int64_t) 0
                                  : std::max<int64_t> (0, (int64_t) std::floor ((double) (k - 2) * b.step * sr));
            const auto q1 = k + 3 >= N ? n
                                       : std::min<int64_t> (n, (int64_t) std::ceil ((double) (k + 2) * b.step * sr) + 1);
            if (q1 <= q0)
                continue;
            if (! out.empty() && q0 <= out.back().second)
                out.back().second = std::max (out.back().second, q1);
            else
                out.emplace_back (q0, q1);
        }
        return out;
    }
}

Status renderRegion (const RegionJob& job, RegionResult& result, Progress* progress) noexcept
{
    result = RegionResult();
    // the inputs: the take of the published render, its analysis, alignment and final plan with layers
    if (job.targetAnalysis == nullptr || job.alignment == nullptr || job.previous == nullptr)
        return Status::invalidArgument;
    const AnalysisData* T = engine::completeData (*job.targetAnalysis);
    if (T == nullptr || checkTake (job.target, false) != nullptr || T->numSamples != job.target.numSamples
        || T->sampleRate != job.target.sampleRate || T->numChannels != job.target.numChannels
        || job.context.check (job.target) != nullptr || ! engine::alignmentFits (*job.alignment, *T)
        || ! engine::planFits (*job.previous, *T) || job.numThreads < 0
        || ! (job.maxRegionSeconds > 0.0) || ! std::isfinite (job.maxRegionSeconds)
        || ! (job.curveStep > 0.0) || ! std::isfinite (job.curveStep))
        return Status::invalidArgument;
    if (job.referenceAnalysis != nullptr && engine::completeData (*job.referenceAnalysis) == nullptr)
        return Status::invalidArgument;
    if (! job.edits.empty() && edit::checkEdits (job.edits) != nullptr)
        return Status::invalidArgument;
    if (job.notes != nullptr && job.notes->algorithm != edit::kSegmentationAlgorithm)
        return Status::invalidArgument;

    return engine::guarded ([&]
    {
        engine::ScopedFlushDenormals ftz;
        const auto tStart = Clock::now();
        auto lap = Clock::now();
        auto msLap = [&lap]
        {
            const auto now = Clock::now();
            const double ms = std::chrono::duration<double, std::milli> (now - lap).count();
            lap = now;
            return ms;
        };
        if (engine::step (progress, Stage::plan, 0.0))
            return Status::cancelled;
        RegionResult r;
        std::string why;

        // the notes of the new edits
        if (job.notes != nullptr)
            r.notes = *job.notes;
        else if (const Status s = engine::segment (*T, job.targetOctaveSpans, job.edits, r.notes, &why);
                 s != Status::ok)
            return s;
        r.ms.notes = msLap();

        // the new final plan: the previous plan's grid, rigid flags, take-level fields and layers, composed again
        r.plan = *job.previous;
        bool composed = false;
        if (job.previous->layers == nullptr)
        {
            r.fullRenderNeeded = true;
            r.reason = "the published plan has no layers (plan it with Job::keepLayers or edits)";
        }
        else if (job.edits.empty())
        {
            if (const Status s = engine::automaticPlan (r.plan, &why); s != Status::ok)
                return s;
            composed = true;
        }
        else
        {
            // the published plan holds the previous edits: compose from its layers alone (no automatic view)
            if (const Status s = engine::compose (job.edits, r.notes, r.plan, &r.report, job.workspace, false, &why);
                s != Status::ok)
                return s;
            composed = true;
        }
        r.ms.edits = msLap();
        if (engine::step (progress, Stage::plan, 1.0))
            return Status::cancelled;

        // the regions of the change (DESIGN_edit.md 9.1 step 3)
        engine::RenderInputs in;
        engine::makeRenderInputs (job.target, *T, &job.context, &r.plan, 0, job.target.numSamples, in);
        std::vector<engine::RegionSpec> regions;
        const bool refsFit = job.refs.fits (T->contentHash);
        const engine::BridgeRefs refs = refsFit ? engine::bridgeRefsOf (job.refs) : engine::BridgeRefs();
        std::vector<std::pair<int64_t, int64_t>> copies;    // (E4) patches cut from the take: a gain change alone
        if (composed && copiesInput (*job.previous) && copiesInput (r.plan))
        {
            // the renderer copies the input for both plans, so only the gain can differ, and the full render writes the
            // take times the new gain there: no sub-take render and no references (a plan the renderer copies the input
            // for makes none, so a gain edit of such a take rendered in full every time before)
            const int64_t n = job.target.numSamples;
            copies = gainRanges (*job.previous, r.plan, (double) T->sr, n);
            for (const auto& c : copies)
            {
                const double seconds = (double) (c.second - c.first) / (double) T->sr;
                if (seconds > job.maxRegionSeconds || (c.first == 0 && c.second == n))
                {
                    r.fullRenderNeeded = true;
                    r.reason = seconds > job.maxRegionSeconds
                                   ? "a gain change of " + std::to_string (seconds) + " s is longer than maxRegionSeconds"
                                   : std::string ("the gain change covers the whole take");
                    copies.clear();
                    break;
                }
            }
        }
        else if (composed)
        {
            const Plan& old = *job.previous;
            const bool gains = ! old.gainLin.empty() || ! r.plan.gainLin.empty();
            std::vector<double> onesOld, onesNew;
            engine::RegionPlans plans;
            plans.oldPlan = { old.step, old.outTime.data(), old.shiftCents.data(), (int64_t) old.outTime.size(),
                              old.edgeFadeSeconds, old.formantCents.empty() ? nullptr : old.formantCents.data() };
            plans.newPlan = in.plan;            // its formant curve too (makeRenderInputs): render::changedRanges
                                                // compares a curve present in one plan only with zeros
            plans.oldGain = gainForCompare (old, gains, onesOld);
            plans.newGain = gainForCompare (r.plan, gains, onesNew);
            bool full = false;
            std::string reason;
            if (const Status s = engine::fromBridge (engine::chooseRegions (in.take, plans, T->features.energy.data(),
                                                                            (int64_t) T->features.energy.size(),
                                                                            refsFit ? &refs : nullptr,
                                                                            job.maxRegionSeconds, regions, full, reason,
                                                                            &why));
                s != Status::ok)
                return s;
            if (full)
            {
                r.fullRenderNeeded = true;
                r.reason = ! refsFit && job.refs.valid && reason.find ("references") != std::string::npos
                               ? "the references were made for another take: render in full once"
                               : reason;
                regions.clear();
            }
        }
        r.ms.regions = msLap();

        // the sub-take renders (DESIGN_edit.md 9.1 step 4), each with the memory asked first
        struct Hold
        {
            MemoryBudget* budget = nullptr;
            bool held = false;
            ~Hold() { release(); }
            void release() noexcept
            {
                if (held && budget != nullptr)
                    budget->release();
                held = false;
            }
        } hold { job.memory };
        const int threads = std::max (1, job.numThreads);
        const double sr = (double) T->sr;
        const int C = job.target.numChannels;
        if (engine::step (progress, Stage::render, 0.0))
            return Status::cancelled;
        for (size_t i = 0; i < regions.size(); ++i)
        {
            const engine::RegionSpec& spec = regions[i];
            const int64_t len = spec.outEnd - spec.outStart;
            if (len <= 0)
                continue;
            if (job.memory != nullptr)
            {
                const int64_t est = engine::estimateSubTakeBytes (in.take, in.plan, spec, &refs, threads);
                const int64_t need = std::max<int64_t> (0, est) + (int64_t) C * len * 4;     // + the float patch
                if (! job.memory->acquire (Stage::render, need))
                {
                    if (progress != nullptr && progress->isCancelled())
                        return Status::cancelled;
                    result.memoryNeededBytes = need;
                    return Status::memoryLimit;
                }
                hold.held = true;
            }
            std::vector<std::vector<double>> y;
            const double subSeconds = (double) (spec.s1 - spec.s0) / sr;
            const Status s = engine::runWatched (progress, Stage::render, (double) i / (double) regions.size(),
                                                 (double) (i + 1) / (double) regions.size(),
                                                 engine::expectRender (subSeconds, sr, C, threads),
                                                 [&] (const std::atomic<bool>& cancel)
            {
                return engine::fromBridge (engine::renderSubTake (in.take, in.plan, spec, &refs, y, threads, &cancel,
                                                                  &why));
            });
            if (s != Status::ok)
                return s;
            if ((int) y.size() != C)
                return Status::internalError;
            RegionPatch p;
            p.outStart = spec.outStart;
            p.fadeIn = spec.fadeIn;
            p.fadeOut = spec.fadeOut;
            p.audio.resize ((size_t) C);
            for (int c = 0; c < C; ++c)
            {
                auto& v = y[(size_t) c];
                if ((int64_t) v.size() != len)
                    return Status::internalError;
                engine::applyGainCurve (v.data(), v.size(), sr, r.plan, spec.outStart);    // as the full render
                auto& o = p.audio[(size_t) c];
                o.resize ((size_t) len);
                for (int64_t k = 0; k < len; ++k)
                {
                    const double x = v[(size_t) k];
                    o[(size_t) k] = std::isfinite (x) ? (float) x : 0.0f;      // as renderImpl writes the full render
                }
                std::vector<double>().swap (v);
            }
            hold.release();
            r.patches.push_back (std::move (p));
            if (engine::step (progress, Stage::render, (double) (i + 1) / (double) regions.size()))
                return Status::cancelled;
        }
        // (E4) the gain-only patches: the renderer's input (its identity path's copy) times the new gain, written as the
        // full render writes it; no crossfade (the gain is the same on both sides of each patch, so are the samples)
        for (size_t i = 0; i < copies.size(); ++i)
        {
            const int64_t a = copies[i].first;
            const int64_t len = copies[i].second - a;
            if (job.memory != nullptr)
            {
                const int64_t need = (int64_t) C * len * 4 + len * 8;       // the float patch + one float64 channel
                if (! job.memory->acquire (Stage::render, need))
                {
                    if (progress != nullptr && progress->isCancelled())
                        return Status::cancelled;
                    result.memoryNeededBytes = need;
                    return Status::memoryLimit;
                }
                hold.held = true;
            }
            RegionPatch p;
            p.outStart = a;
            p.audio.resize ((size_t) C);
            std::vector<double> v ((size_t) len);
            for (int c = 0; c < C; ++c)
            {
                const float* x = in.take.channels[c] + a;
                for (int64_t k = 0; k < len; ++k)
                    v[(size_t) k] = (double) x[k];
                engine::applyGainCurve (v.data(), v.size(), sr, r.plan, a);
                auto& o = p.audio[(size_t) c];
                o.resize ((size_t) len);
                for (int64_t k = 0; k < len; ++k)
                {
                    const double y = v[(size_t) k];
                    o[(size_t) k] = std::isfinite (y) ? (float) y : 0.0f;
                }
            }
            hold.release();
            r.patches.push_back (std::move (p));
            if (engine::step (progress, Stage::render, (double) (i + 1) / (double) copies.size()))
                return Status::cancelled;
        }
        r.ms.render = msLap();

        // the curves of the new plan (no reference: none drawn)
        const Analysis noReference;
        if (const Status s = engine::makeCurvesImpl (job.referenceAnalysis != nullptr ? *job.referenceAnalysis : noReference,
                                                     *job.targetAnalysis, *job.alignment, r.plan, job.curveStep, r.curves,
                                                     job.referenceAnalysis == nullptr);
            s != Status::ok)
            return s;
        r.ms.curves = msLap();
        r.ms.total = std::chrono::duration<double, std::milli> (Clock::now() - tStart).count();
        result = std::move (r);
        return Status::ok;
    });
}

} // namespace nazori
