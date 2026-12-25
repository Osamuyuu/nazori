// The renderer port (core/render, namespace nazori::render: render.render, render.octave_spans and their memory
// estimates) behind plain types, for the real engine. core/Engine.h declares a FUNCTION nazori::render, and C++ does
// not allow a namespace and a function of one name in one scope, so no translation unit can see both Engine.h and
// core/render/Render.h: RenderBridge.cpp includes only the latter, EngineReal.cpp only this file. Not part of the API.
#pragma once

#include <atomic>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace nazori::engine
{

/** One take as render.py reads it (pipeline.correct: the take, Analysis.sr, Analysis.marks, Analysis.f0, features'
    classes, the target's context). Non-owning: everything must stay valid and unchanged during a call. */
struct RenderTake
{
    const float* const* channels = nullptr;     // numChannels pointers to numSamples floats (converted exactly)
    int numChannels = 0;
    int64_t numSamples = 0;
    double sampleRate = 0.0;                    // Analysis.sr: the rounded rate, as pipeline.correct passes it
    const double* marks = nullptr;              // the int64 pitch marks as doubles (render.py refines them)
    int64_t numMarks = 0;
    double f0HopS = 0.0;                        // the F0 track (F0Track.voiced () is read)
    const double* f0Cents = nullptr;
    const double* voicingProb = nullptr;
    int64_t numF0Frames = 0;
    const int8_t* classes = nullptr;            // features.classes (null when there are none)
    int64_t numClasses = 0;
    const float* const* contextPre = nullptr;   // the source before / after the take (target only; 0 samples = none)
    int64_t numContextPre = 0;
    const float* const* contextPost = nullptr;
    int64_t numContextPost = 0;
};

/** common.Plan as render.py reads it. */
struct RenderPlanView
{
    double stepS = 0.001;
    const double* outTime = nullptr;
    const double* shiftCents = nullptr;
    int64_t size = 0;
    double edgeFadeS = 0.0;
    /** (P2) the formant curve (Plan::formantCents: size points, cents; null = none; all zeros renders as none). */
    const double* formantCents = nullptr;
};

/** One entry of render.octave_spans (the fields plan.fold_octave_spans reads). */
struct OctaveRun
{
    double t0 = 0.0, t1 = 0.0, periodS = 0.0, foldCents = 0.0;
};

enum class BridgeStatus { ok = 0, invalidArgument, outOfMemory, cancelled };

/** render::estimateOctaveSpansBytes / estimateRenderBytes (render::shapeOf (the call's input), default
    RenderOptions, numThreads): the peak bytes the call holds beyond its inputs; -1 for a shape the call refuses,
    INT64_MAX if it does not fit. */
int64_t estimateOctaveSpansBytes (const RenderTake& take, int numThreads) noexcept;
int64_t estimateRenderBytes (const RenderTake& take, const RenderPlanView& plan, int numThreads) noexcept;

/** render::octaveSpans with the default RenderOptions (out sorted by (t0, t1) as the Python sorts). */
BridgeStatus octaveSpans (const RenderTake& take, std::vector<OctaveRun>& out, int numThreads,
                          const std::atomic<bool>* cancel, std::string* error) noexcept;

/** render::render with the default RenderOptions into the take's own window (out_start 0, out_len n): y receives
    numChannels vectors of numSamples float64 values. */
BridgeStatus renderTake (const RenderTake& take, const RenderPlanView& plan, std::vector<std::vector<double>>& y,
                         int numThreads, const std::atomic<bool>* cancel, std::string* error) noexcept;

//==============================================================================
// The note editor's renders (DESIGN_edit.md 9; core/render/RenderRegion.h, docs/port_render.md 11)

/** render::TakeRefs as plain data: the take-wide references of a full render (its burst list, the burst detector's
    reference level, the N layer's widest frame half, its voiced intervals). haveBursts false: an identity copy (no
    detector ran). */
struct BridgeRefs
{
    bool haveBursts = false;
    double burstLevelDb = std::numeric_limits<double>::quiet_NaN();     // NaN = none
    int64_t widestFrameHalf = 0;
    std::vector<int64_t> bursts;
    std::vector<std::pair<double, double>> voiced;
};

/** renderTake with the take-wide references: refsIn (null = none) are passed as RenderInput::bursts,
    burstLevelRefDb and widestFrameHalfRef (DESIGN_edit.md 9.1 step 7: the frozen references); refsOut (null = not
    wanted) receives render::TakeRefs::of the render's RenderInfo (its own values, whatever refsIn was). */
BridgeStatus renderTakeWithRefs (const RenderTake& take, const RenderPlanView& plan,
                                 std::vector<std::vector<double>>& y, int numThreads, const std::atomic<bool>* cancel,
                                 std::string* error, const BridgeRefs* refsIn, BridgeRefs* refsOut) noexcept;

/** The plans of one edit (render::PlanArrays): the published render's and the new one, with their gain curves
    (null = none; compared bitwise like PlanArrays::gainDb, both or neither: the caller materialises a missing one). */
struct RegionPlans
{
    RenderPlanView oldPlan, newPlan;
    const double* oldGain = nullptr;
    const double* newGain = nullptr;
};

/** render::Region as plain data (RenderRegion.h has the meaning of every field). */
struct RegionSpec
{
    int64_t kA = 0, kB = 0;
    bool atHead = false, atTail = false;
    int64_t outStart = 0, outEnd = 0, fadeIn = 0, fadeOut = 0;
    int64_t changedK0 = 0, changedK1 = 0;
    double affectedStartS = 0.0, affectedEndS = 0.0;
    int64_t s0 = 0, s1 = 0, outShift = 0, contextPre = -1, contextPost = -1;
};

/** render::regionFor with the default RenderOptions and RegionOptions (maxRegionSeconds given): the take as
    renderTake reads it (its own window), the features' energy (one value per 10 ms frame), the references (null =
    none: fullRenderNeeded when anything changed). regions sorted, disjoint; fullRenderNeeded + reason instead. No
    changed range: no region and no full render. invalidArgument only for unusable arguments. */
BridgeStatus chooseRegions (const RenderTake& take, const RegionPlans& plans, const double* energy, int64_t numEnergy,
                            const BridgeRefs* refs, double maxRegionSeconds, std::vector<RegionSpec>& regions,
                            bool& fullRenderNeeded, std::string& reason, std::string* error) noexcept;

/** render::estimateRenderBytes (render::shapeOf (the sub-take's RenderInput), default options, numThreads) of a
    region (render::cutSubTake on the new plan), plus the sub-take's own arrays; -1 when it cannot be cut. */
int64_t estimateSubTakeBytes (const RenderTake& take, const RenderPlanView& newPlan, const RegionSpec& region,
                              const BridgeRefs* refs, int numThreads) noexcept;

/** render::cutSubTake + render::render of one region: y receives numChannels vectors of outEnd - outStart float64
    samples, the output samples [outStart, outEnd) of the take's own window (the new plan's render there). */
BridgeStatus renderSubTake (const RenderTake& take, const RenderPlanView& newPlan, const RegionSpec& region,
                            const BridgeRefs* refs, std::vector<std::vector<double>>& y, int numThreads,
                            const std::atomic<bool>* cancel, std::string* error) noexcept;

} // namespace nazori::engine
