// Internal helpers shared by core/engine/EngineReal.cpp, EngineEdits.cpp and EngineRegion.cpp (not part of the API).
// This header sees core/Engine.h, so it must never include core/render/Render.h (RenderBridge.h says why).
#pragma once

#include "AnalysisData.h"
#include "RenderBridge.h"

#include "../edit/Notes.h"
#include "../plan/Planner.h"

#include <cstdint>
#include <string>
#include <vector>

namespace nazori::engine
{

//==============================================================================
// EngineReal.cpp

/** The analysis' data when it is a complete real analysis (not empty, not the stub's, features present), else null. */
const AnalysisData* completeData (const Analysis& a) noexcept;

/** Points of the 1 ms plan / alignment grid over the take (align.py: int (np.floor (dur / MAP_STEP_S + 1e-9)) + 1). */
int64_t gridPoints (const AnalysisData& d) noexcept;

/** What plan.py checks of an alignment, and that it is this target's (its grid). */
bool alignmentFits (const Alignment& al, const AnalysisData& tgt) noexcept;

/** A plan render () accepts for this target: its grid, finite values, outTime strictly increasing; gainLin empty or
    of the grid's size. */
bool planFits (const Plan& pl, const AnalysisData& tgt) noexcept;

Status fromBridge (BridgeStatus s) noexcept;

/** The take (and, for the target, its context) as render.py reads it, plus the arrays the engine makes for it. */
struct RenderInputs
{
    std::vector<double> marks;
    std::vector<std::vector<float>> masked;
    std::vector<const float*> channels, pre, post;
    RenderTake take;
    RenderPlanView plan;
};

/** pipeline.correct's render inputs: the take, Analysis.sr, Analysis.marks (as doubles), the F0 track, the frame
    classes, the context; with a keep range that is not the whole take a muted copy. Allocates. */
void makeRenderInputs (const Take& take, const AnalysisData& d, const RenderContext* context, const Plan* plan,
                       int64_t keepStart, int64_t keepEnd, RenderInputs& in);

/** makeCurves (); allowNoReference: the reference may be empty (Job::noReference, a region job without one): its
    curve is NaN, displacement and confidence 0. */
Status makeCurvesImpl (const Analysis& reference, const Analysis& target, const Alignment& alignment, const Plan& plan,
                       double step, Curves& out, bool allowNoReference) noexcept;

/** The rough expected cost of a render (progress estimates only). */
double expectRender (double seconds, double sr, int channels, int threads) noexcept;

//==============================================================================
// EngineEdits.cpp (DESIGN_edit.md 7, docs/engine.md 15). None of these catches: the callers run them in guarded ().

/** edit::SegInput of an analysis (non-owning). */
edit::SegInput segInputOf (const AnalysisData& d) noexcept;

/** The engine's octave spans as the planner's (the fields plan.fold_octave_spans reads). */
std::vector<planner::OctaveSpan> plannerSpans (const std::vector<OctaveSpan>& spans);

/** The planner's folds (PlanResult::targetFolds) in seconds, from half a grid step before their first point to half a step
    before the point after the last. */
std::vector<OctaveShift> octaveShiftsOf (const std::vector<planner::OctaveStretch>& folds, double stepS);

/** edit::segmentNotes with the edits' boundary edits and the spans of their note edits (edit::keptSpans);
    invalidArgument (reason in *error) for unusable input. */
Status segment (const AnalysisData& d, const std::vector<OctaveSpan>& spans, const TakeEdits& edits, NoteList& out,
                std::string* error);

/** edit::ghostNotes: the reference's notes in the target's output time (u = reference time - offsetSeconds), centre + K. */
Status ghosts (const AnalysisData& reference, const std::vector<OctaveSpan>& referenceSpans, double offsetSeconds,
               double kCents, std::vector<GhostNote>& out, std::string* error);

/** The ghosts as the plan compares them: moved by the reference's own edits (Plan::referenceMoves) and into the octave the
    target sings that stretch in (Plan::octaveShifts). */
void moveGhosts (const Plan& plan, const Alignment& alignment, std::vector<GhostNote>& ghosts);

//==============================================================================
// EngineHarmony.cpp (docs/harmony.md): callers run them in guarded ()

/** What the harmony of a take is found from, made before its plan: both takes' notes without edits, and the keys. */
struct HarmonySource
{
    harmony::Mode mode = harmony::Mode::off;
    double prior = 0.0;
    harmony::KeyMap keys;                       // in the target's take time
    NoteList target, reference;
    std::vector<planner::OctaveSpan> targetSpans, referenceSpans;
};
Status prepareHarmony (const HarmonyJob& job, const AnalysisData* reference, const std::vector<OctaveSpan>& referenceSpans,
                       const AnalysisData& target, const std::vector<OctaveSpan>& targetSpans, double offsetSeconds,
                       HarmonySource& out, std::string* error);
/** The planner's question (PlanOptions::harmony) answered; reference and moves may be null. */
void followHarmony (const HarmonySource& source, const AnalysisData* reference, const AnalysisData& target,
                    const ReferenceMoves* moves, double step, const planner::HarmonyQuery& query, planner::HarmonyFollow& out,
                    harmony::Harmony& found);
/** The notes of a take without edits as the key search reads them, dt added to their times. */
Status keyNotesOf (const AnalysisData& d, const std::vector<OctaveSpan>& spans, std::vector<harmony::KeyNote>& out, double dt,
                   NoteList* notes, std::string* error);
/** What the target follows at t (take time) when the reference has this pitch there: NaN = nothing, harmony::kAsEver = the
    reference as a double does. */
double harmonyAt (const harmony::Harmony& h, double t, double reference) noexcept;
/** The ghosts of a plan with a harmony: where the target sings one, the pitch its own notes are corrected to. */
void harmonyGhosts (const Plan& plan, std::vector<GhostNote>& ghosts);

/** The composition of the edits onto a plan with layers (edit::applyEdits): outTime, shiftCents, gainLin (the notes' gains
    times the layers' level match) and the four edge fields of 'plan' replaced; report (null = not wanted) set. Empty edits: nothing changes (the report is reset).
    automaticView: the plan's outTime / shiftCents are the automatic plan (as the planner made them), so u^A / shift^A
    are copied from them where the strengths are the knobs (edit::AutomaticPlanView; the same values bit for bit).
    invalidArgument without layers, with layers of another grid, or edits that do not pass edit::checkEdits. */
Status compose (const TakeEdits& edits, const NoteList& notes, Plan& plan, EditReport* report, EditWorkspace* workspace,
                bool automaticView, std::string* error);

/** The plan's arrays set to its layers' automatic plan (the knobs' strengths, no pins: edit.automatic_map /
    automatic_shift), the gain curve of the level match alone, the edge fields from that map: what plan () made, for a region job whose edits
    became empty. invalidArgument without consistent layers. */
Status automaticPlan (Plan& plan, std::string* error);

/** edit::prepareWorkspace for this plan's layers and notes (nothing without layers). */
void prepareWorkspace (const Plan& plan, const NoteList& notes, EditWorkspace& workspace);

/** RenderRefs <-> the bridge's plain form. */
BridgeRefs bridgeRefsOf (const RenderRefs& refs);
RenderRefs renderRefsOf (const BridgeRefs& refs, uint64_t targetHash);

//==============================================================================
// EngineRegion.cpp

/** Two final plans of one take: the stretches where they differ are rendered from the new one as sub-takes with the take's
    frozen references (DESIGN_edit.md 9.1 steps 3-4, docs/engine.md 15). For renderRegion and correct () with Job::published. */
struct PatchInput
{
    const Take* take = nullptr;
    const AnalysisData* analysis = nullptr;
    const RenderContext* context = nullptr;
    const Plan* before = nullptr;               // what the audio the caller holds was rendered from
    Plan* now = nullptr;                        // the new plan as composed; its level match is held back as on the render
    const RenderRefs* refs = nullptr;
    double maxRegionSeconds = 10.0;
    double maxShare = 0.0;                      // more than this share of the take in sub-takes: full (0: no limit)
    int threads = 1;
    MemoryBudget* memory = nullptr;
};
struct PatchOutput
{
    std::vector<RegionPatch> patches;           // sorted, disjoint; empty when the audio does not change
    bool full = false;                          // the whole take has to be rendered, and why
    std::string reason;
    int64_t memoryNeededBytes = 0;              // Status::memoryLimit
    double msRegions = 0.0, msRender = 0.0;
};
/** Never catches (as the others above). in.now's gainLin and levelLimits are the ones of the patched audio afterwards (the
    limits of the changed stretches found on their renders, everything else as published); as they were composed when there
    are no patches (out.full, or a status that is not ok). */
Status makePatches (const PatchInput& in, PatchOutput& out, Progress* progress, std::string* error);

/** edit::applyGain on one channel of output samples [outStart, outStart + n) of the take's output axis (nothing when
    the plan has no gain curve). sr: the rate the render ran at (Analysis.sr). */
void applyGainCurve (double* y, size_t n, double sr, const Plan& plan, int64_t outStart);

} // namespace nazori::engine
