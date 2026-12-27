// THE SEAM FOR MANUAL EDITS (core/Engine.h applyEdits, docs/engine.md 14.1 and 15) and the note editor's engine
// functions: segmentNotes, describeNotes, noteFreeRoom, EditWorkspace, and the helpers correct () and renderRegion
// share (EngineInternal.h).
//
// applyEdits runs inside correct () between the plan and the render, on the job's thread, under the job's
// flush-to-zero scope:
//
//     analyse -> align -> octave spans -> plan (automatic, with layers) -> applyEdits (here) -> render -> makeCurves
//
// It is edit::applyEdits (core/edit/Compose.h, the C++ port of edit.apply_edits, docs/edit.md): the edits bound to
// the take's notes, the strength fields, the timing composition (anchors, neighbours make room), the pitch
// composition, the gain curve, the final edges. The plan's layers (planner::PlanOptions::layers, or
// edit::referenceFreePlan's for a take without a reference) are what it composes from; empty edits leave the plan as
// it is, bit for bit. What the editor shows of a note (describeNotes, noteFreeRoom, attackRange) comes from the same
// composition (core/edit/ComposeInternal.h).
#include "AnalysisData.h"
#include "EngineInternal.h"
#include "EngineSupport.h"

#include "../edit/Compose.h"
#include "../edit/ComposeInternal.h"    // the composition's parts (describeNotes), DecompCache::points
#include "../edit/EditCodec.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>

namespace nazori
{

//==============================================================================
// EditWorkspace

struct EditWorkspace::Impl
{
    edit::ComposeWorkspace compose;
    edit::EditResult result;
};

EditWorkspace::EditWorkspace() noexcept = default;
EditWorkspace::~EditWorkspace() = default;

size_t EditWorkspace::memoryBytes() const noexcept
{
    if (impl == nullptr)
        return 0;
    size_t b = sizeof (Impl);
    const edit::ComposeWorkspace& c = impl->compose;
    const edit::EditResult& r = impl->result;
    for (const auto* v : { &c.fieldT, &c.fieldP, &c.fieldD, &c.uA, &c.clampF, &c.lo2, &c.hi2, &c.cumLo, &c.cumHi, &c.delta,
                           &c.shape, &c.gain, &r.outTime, &r.shiftCents, &r.gainLin, &r.gainDb, &r.formantCents })
        b += v->capacity() * sizeof (double);
    // the decomposition cache: per grid point of a cached note a voiced flag, a weight and the slow part
    // (edit::detail::RecordedNote, 17 bytes per point)
    if (impl->compose.decomp.cache != nullptr)
        b += 17 * impl->compose.decomp.cache->points;
    return b;
}

void EditWorkspace::clear() noexcept
{
    impl.reset();
}

namespace
{
    using engine::guarded;

    const AnalysisData* dataOf (const Analysis& a) noexcept
    {
        const auto* d = a.data.get();
        return (d != nullptr && ! d->stub && d->complete()) ? d : nullptr;
    }

    /** The plan's layers, when they belong to its grid. */
    const AutomaticLayers* layersOf (const Plan& plan) noexcept
    {
        const AutomaticLayers* L = plan.layers.get();
        if (L == nullptr || ! L->consistent() || L->n != plan.outTime.size() || plan.shiftCents.size() != L->n
            || ! (L->step == plan.step))
            return nullptr;
        return L;
    }

    edit::Binding bindingOf (const std::vector<Note>& notes, const TakeEdits& canonical, const edit::ComposeConfig& cfg)
    {
        return edit::bindEdits (notes, canonical.notes, cfg.bindMinRatio);
    }

    // edit::RoomEnd has the values of RoomKind
    static_assert ((int) edit::RoomEnd::edge == (int) RoomKind::none
                   && (int) edit::RoomEnd::unedited == (int) RoomKind::neighbourFull
                   && (int) edit::RoomEnd::pinned == (int) RoomKind::neighbourPinned
                   && (int) edit::RoomEnd::stretch == (int) RoomKind::stretch
                   && (int) edit::RoomEnd::held == (int) RoomKind::held, "RoomKind mirrors edit::RoomEnd");
    RoomKind kindOf (edit::RoomEnd e) noexcept { return (RoomKind) e; }
}

namespace engine
{

//==============================================================================
// helpers (EngineInternal.h)

edit::SegInput segInputOf (const AnalysisData& d) noexcept
{
    edit::SegInput s;
    s.f0HopS = d.f0.hopS;
    s.f0Cents = d.f0.f0Cents.data();
    s.voicingProb = d.f0.voicingProb.data();
    s.numF0Frames = d.f0.f0Cents.size();
    s.featureHopS = d.features.hopS;
    s.numFrames = d.features.n;
    s.voiced = d.features.voiced.data();
    s.semitones = d.features.semitones.data();
    s.classes = d.features.classes.data();
    s.energy = d.features.energy.data();
    s.onset = d.features.onset.data();
    s.durationS = d.durationS;                  // Analysis.duration_s
    s.numSamples = d.numSamples;
    s.sampleRate = (double) d.sr;               // Analysis.sr
    return s;
}

std::vector<planner::OctaveSpan> plannerSpans (const std::vector<OctaveSpan>& spans)
{
    std::vector<planner::OctaveSpan> out;
    out.reserve (spans.size());
    for (const auto& x : spans)
    {
        planner::OctaveSpan o;
        o.t0 = x.t0;
        o.t1 = x.t1;
        o.periodS = x.periodS;
        o.foldCents = x.foldCents;
        out.push_back (o);
    }
    return out;
}

std::vector<OctaveShift> octaveShiftsOf (const std::vector<planner::OctaveStretch>& folds, double stepS)
{
    std::vector<OctaveShift> out;
    out.reserve (folds.size());
    for (const auto& o : folds)
        out.push_back ({ ((double) o.g0 - 0.5) * stepS, ((double) o.g1 - 0.5) * stepS, o.cents });
    return out;
}

Status segment (const AnalysisData& d, const std::vector<OctaveSpan>& spans, const TakeEdits& edits, NoteList& out,
                std::string* error)
{
    NoteList nl;
    std::string why;
    if (! edit::segmentNotes (segInputOf (d), plannerSpans (spans), edits.boundaries, edit::keptSpans (edits), nl, &why))
    {
        if (error != nullptr)
            *error = "segmentNotes: " + why;
        return Status::invalidArgument;
    }
    out = std::move (nl);
    return Status::ok;
}

Status ghosts (const AnalysisData& reference, const std::vector<OctaveSpan>& referenceSpans, double offsetSeconds,
               double kCents, std::vector<GhostNote>& out, std::string* error)
{
    std::vector<GhostNote> g;
    std::string why;
    if (! edit::ghostNotes (segInputOf (reference), plannerSpans (referenceSpans), offsetSeconds, kCents, g, &why))
    {
        if (error != nullptr)
            *error = "ghostNotes: " + why;
        return Status::invalidArgument;
    }
    out = std::move (g);
    return Status::ok;
}

void moveGhosts (const Plan& plan, const Alignment& alignment, std::vector<GhostNote>& ghosts)
{
    const ReferenceMoves* const moves = plan.referenceMoves.get();
    if (moves == nullptr && plan.octaveShifts.empty())
        return;
    const auto& tau = alignment.tau;
    for (GhostNote& g : ghosts)
    {
        const double a = g.u0 + alignment.offsetSeconds, b = g.u1 + alignment.offsetSeconds;     // reference take time
        if (! plan.octaveShifts.empty())                 // the octave the target sings that note in
        {
            const auto k = std::lower_bound (tau.begin(), tau.end(), 0.5 * (a + b)) - tau.begin();
            g.centre += plan.referenceOffsetAt ((double) k * alignment.step) - plan.referenceOffsetCents;
        }
        if (moves == nullptr)
            continue;
        double sum = 0.0;
        constexpr int kPoints = 16;                      // over the middle half: the edit's ramps lie at the ends
        for (int i = 0; i < kPoints; ++i)
            sum += moves->centsAt (a + (b - a) * (0.25 + 0.5 * ((double) i + 0.5) / kPoints));
        g.centre += sum / kPoints;
        g.u0 += moves->moveAt (a);
        g.u1 += moves->moveAt (b);
    }
}

namespace
{
    /** The automatic level match under the notes' own gains (plan.gainLin: theirs alone, empty = none). */
    void multiplyLevel (Plan& plan, const AutomaticLayers& L)
    {
        plan.levelLimits.clear();                        // found on the render of this plan
        if (L.level.size() != plan.outTime.size() || L.level.empty())
            return;
        if (plan.gainLin.empty())
            plan.gainLin = L.level;
        else
            for (size_t k = 0; k < plan.gainLin.size(); ++k)
                plan.gainLin[k] *= L.level[k];
    }
}

Status compose (const TakeEdits& edits, const NoteList& notes, Plan& plan, EditReport* report, EditWorkspace* workspace,
                bool automaticView, std::string* error)
{
    if (report != nullptr)
        *report = EditReport();
    if (edits.empty())
        return Status::ok;                      // nothing to apply: the plan as it is (also without layers)
    const AutomaticLayers* L = layersOf (plan);
    if (L == nullptr)
    {
        if (error != nullptr)
            *error = plan.layers == nullptr ? "the plan has no layers (plan it with edits or Job::keepLayers)"
                                            : "the plan's layers do not fit its grid";
        return Status::invalidArgument;
    }
    edit::EditResult local;
    edit::EditResult* res = &local;
    edit::ComposeWorkspace* cws = nullptr;
    if (workspace != nullptr)
    {
        if (workspace->impl == nullptr)
            workspace->impl = std::make_unique<EditWorkspace::Impl>();
        cws = &workspace->impl->compose;
        res = &workspace->impl->result;
    }
    const edit::AutomaticPlanView view { plan.outTime.data(), plan.shiftCents.data(), plan.outTime.size() };
    std::string why;
    if (! edit::applyEdits (*L, notes.notes, edits, *res, &why, edit::ComposeConfig(), edit::SegConfig(), nullptr, cws,
                            automaticView ? &view : nullptr))
    {
        if (error != nullptr)
            *error = why;
        return Status::invalidArgument;
    }
    if (res->identity)
        return Status::ok;
    if (res == &local)
    {
        plan.outTime.swap (local.outTime);
        plan.shiftCents.swap (local.shiftCents);
        plan.gainLin.swap (local.gainLin);
        plan.formantCents.swap (local.formantCents);
    }
    else
    {
        // copied, not swapped: the workspace's result keeps its capacity for the next composition
        plan.outTime.assign (res->outTime.begin(), res->outTime.end());
        plan.shiftCents.assign (res->shiftCents.begin(), res->shiftCents.end());
        plan.gainLin.assign (res->gainLin.begin(), res->gainLin.end());
        plan.formantCents.assign (res->formantCents.begin(), res->formantCents.end());   // (P2) empty = none
    }
    multiplyLevel (plan, *L);
    // DESIGN_edit.md 7.8 item 4: the edges from the final map, as plan.build_plan computes them after the clamp
    plan.headGapSeconds = res->edges.headGapS;
    plan.headLostSeconds = res->edges.headLostS;
    plan.tailGapSeconds = res->edges.tailGapS;
    plan.tailLostSeconds = res->edges.tailLostS;
    if (report != nullptr)
        *report = res == &local ? std::move (local.report) : res->report;
    return Status::ok;
}

Status automaticPlan (Plan& plan, std::string* error)
{
    const AutomaticLayers* L = layersOf (plan);
    if (L == nullptr)
    {
        if (error != nullptr)
            *error = "the plan has no layers that fit its grid";
        return Status::invalidArgument;
    }
    // edit.automatic_map / automatic_shift with the knobs' strength fields: build_plan's out_time and shift bit for bit
    // (check_edit.py, part compose: the empty sets and the knob variants)
    const planner::Params& p = L->params;
    edit::ComposeWorkspace ws;
    std::vector<double> u, h;
    edit::detail::automaticMapInto (*L, { nullptr, p.timingAmount, L->n }, {}, u, ws);
    edit::detail::automaticShiftInto (*L, { nullptr, p.pitchAmount, L->n }, { nullptr, p.detail, L->n }, h);
    const edit::EdgeFields e = edit::finalEdges (u, L->step);
    plan.outTime.swap (u);
    plan.shiftCents.swap (h);
    plan.gainLin.clear();
    multiplyLevel (plan, *L);
    plan.formantCents.clear();
    plan.headGapSeconds = e.headGapS;
    plan.headLostSeconds = e.headLostS;
    plan.tailGapSeconds = e.tailGapS;
    plan.tailLostSeconds = e.tailLostS;
    return Status::ok;
}

void prepareWorkspace (const Plan& plan, const NoteList& notes, EditWorkspace& workspace)
{
    const AutomaticLayers* L = layersOf (plan);
    if (L == nullptr)
        return;
    if (workspace.impl == nullptr)
        workspace.impl = std::make_unique<EditWorkspace::Impl>();
    edit::prepareWorkspace (*L, notes.notes, workspace.impl->compose, edit::SegConfig(), &workspace.impl->result);
}

BridgeRefs bridgeRefsOf (const RenderRefs& refs)
{
    BridgeRefs b;
    b.haveBursts = refs.valid;
    b.burstLevelDb = refs.burstLevelDb;
    b.widestFrameHalf = refs.widestFrameHalf;
    b.bursts = refs.bursts;
    b.voiced = refs.voiced;
    return b;
}

RenderRefs renderRefsOf (const BridgeRefs& refs, uint64_t targetHash)
{
    RenderRefs r;
    r.valid = refs.haveBursts;                  // an identity copy (no burst detector) makes no references
    if (! r.valid)
        return r;
    r.targetHash = targetHash;
    r.burstLevelDb = refs.burstLevelDb;
    r.widestFrameHalf = refs.widestFrameHalf;
    r.bursts = refs.bursts;
    r.voiced = refs.voiced;
    return r;
}

void applyGainCurve (double* y, size_t n, double sr, const Plan& plan, int64_t outStart)
{
    if (plan.gainLin.empty() || y == nullptr || n == 0)
        return;
    edit::applyGain (y, n, sr, plan.outTime, plan.step, plan.gainLin, outStart);
}

} // namespace engine

//==============================================================================
// the seam

Status applyEdits (const Analysis& reference, const Analysis& target, const Alignment& alignment,
                   const TakeEdits& edits, Plan& plan) noexcept
{
    return applyEdits (reference, target, alignment, edits, plan, nullptr, nullptr, nullptr);
}

Status applyEdits (const Analysis& reference, const Analysis& target, const Alignment& alignment,
                   const TakeEdits& edits, Plan& plan, EditReport* report, const NoteList* notes,
                   EditWorkspace* workspace) noexcept
{
    if (report != nullptr)
        *report = EditReport();
    const auto* T = dataOf (target);
    if (T == nullptr || alignment.tau.empty() || plan.outTime.size() != alignment.tau.size()
        || plan.shiftCents.size() != plan.outTime.size())
        return Status::invalidArgument;
    // a take without a reference (Job::noReference) composes on reference-free layers: no reference analysis
    const bool referenceFree = plan.layers != nullptr && plan.layers->noReference;
    if (! referenceFree && (reference.data == nullptr || reference.data->stub))
        return Status::invalidArgument;
    if (edits.empty())
        return Status::ok;                      // nothing to apply: the automatic plan, unchanged
    return guarded ([&]
    {
        engine::ScopedFlushDenormals ftz;
        NoteList own;
        const NoteList* nl = notes;
        if (nl == nullptr)
        {
            // without octave spans, as plan () plans without them
            if (const Status s = engine::segment (*T, {}, edits, own, nullptr); s != Status::ok)
                return s;
            nl = &own;
        }
        // the given plan may already hold edits: compose from its layers alone (no automatic view)
        return engine::compose (edits, *nl, plan, report, workspace, false, nullptr);
    });
}

//==============================================================================
// the note editor's queries

Status segmentNotes (const Analysis& take, const std::vector<OctaveSpan>& octaveSpans, const TakeEdits& edits,
                     NoteList& out) noexcept
{
    out = NoteList();
    const auto* d = dataOf (take);
    if (d == nullptr)
        return Status::invalidArgument;
    return guarded ([&]
    {
        engine::ScopedFlushDenormals ftz;
        return engine::segment (*d, octaveSpans, edits, out, nullptr);
    });
}

Status describeNotes (const Plan& plan, const NoteList& notes, const TakeEdits& edits,
                      std::vector<NoteState>& out) noexcept
{
    out.clear();
    const AutomaticLayers* L = layersOf (plan);
    if (L == nullptr || L->n < 1)
        return Status::invalidArgument;
    return guarded ([&]
    {
        engine::ScopedFlushDenormals ftz;
        const TakeEdits ed = edits.canonical();
        if (edit::checkEdits (ed) != nullptr)
            return Status::invalidArgument;
        const edit::ComposeConfig cfg;
        const edit::SegConfig segCfg;
        const edit::Binding bind = bindingOf (notes.notes, ed, cfg);
        edit::ComposeWorkspace ws;
        const edit::detail::Fields f = edit::detail::fieldsInto (*L, notes.notes, bind, ed, cfg, ws);
        edit::detail::automaticMapInto (*L, f.T, edit::heldSpans (*L, notes.notes, bind, ed), ws.uA, ws);
        const std::vector<edit::detail::NotePitch> pitch = edit::detail::describePitch (
            *L, f.P, f.D, plan.shiftCents.data(), notes.notes, bind, ed, cfg, segCfg);
        const auto kof = [&] (double t) { return (size_t) edit::detail::gridPoint (t, L->step, (int64_t) L->n - 1); };
        std::vector<NoteState> res (notes.notes.size());
        for (size_t i = 0; i < notes.notes.size(); ++i)
        {
            const Note& nt = notes.notes[i];
            NoteState& s = res[i];
            const int64_t bi = i < bind.noteEdit.size() ? bind.noteEdit[i] : -1;
            const NoteEdit* be = bi >= 0 ? &ed.notes[(size_t) bi] : nullptr;
            s.centre = pitch[i].centre;
            s.autoCentre = pitch[i].autoCentre;
            s.driftStartPct = pitch[i].driftStart;
            s.vibratoStartPct = pitch[i].vibratoStart;
            s.transitionAvailable = pitch[i].speedApplies;
            // (P2) the properties as the composition takes them: the pin clipped to its range, else neutral
            if (be != nullptr)
            {
                auto finite = [] (double v) { return v - v == 0.0; };
                auto clip = [] (double v, double lo, double hi) { return std::min (hi, std::max (lo, v)); };
                if (be->has (NoteProp::transitionIn) && finite (be->transitionIn))
                    s.transitionIn = clip (be->transitionIn, cfg.kappaMin, cfg.kappaMax);
                if (be->has (NoteProp::attack) && finite (be->attack))
                    s.attackSpeed = clip (be->attack, cfg.attackSpeedMin, cfg.attackSpeedMax);
                if (be->has (NoteProp::formant) && finite (be->formantCents))
                    s.formantCents = clip (be->formantCents, -cfg.formantMaxC, cfg.formantMaxC);
                if (be->has (NoteProp::gain) && finite (be->gainDb))
                    s.gainDb = clip (be->gainDb, cfg.gainMinDb, cfg.gainMaxDb);
                s.muted = be->has (NoteProp::mute);
                s.macroPitch = be->has (NoteProp::macroPitch);
            }
            s.u0 = plan.outTime[kof (nt.t0)];
            s.u1 = plan.outTime[kof (nt.t1)];
            s.autoU0 = ws.uA[kof (nt.t0)];
            s.autoU1 = ws.uA[kof (nt.t1)];
            s.edit = bi;
            s.pinned = be != nullptr ? be->set : 0u;
        }
        out = std::move (res);
        return Status::ok;
    });
}

Status noteFreeRoom (const Plan& plan, const NoteList& notes, const TakeEdits& edits, int64_t note,
                     NoteRoom& out) noexcept
{
    out = NoteRoom();
    const AutomaticLayers* L = layersOf (plan);
    if (L == nullptr || L->n < 2 || note < 0 || note >= (int64_t) notes.notes.size())
        return Status::invalidArgument;
    return guarded ([&]
    {
        engine::ScopedFlushDenormals ftz;
        const TakeEdits ed = edits.canonical();
        if (edit::checkEdits (ed) != nullptr)
            return Status::invalidArgument;
        const edit::ComposeConfig cfg;
        const edit::Binding bind = bindingOf (notes.notes, ed, cfg);
        edit::ComposeWorkspace ws;
        const edit::detail::Fields f = edit::detail::fieldsInto (*L, notes.notes, bind, ed, cfg, ws);
        edit::FreeRoom fr;
        if (! edit::detail::noteFreeRoomInto (*L, f.T, notes.notes, bind, ed, note, cfg, ws, nullptr, fr))
            return Status::invalidArgument;
        NoteRoom r;
        r.onset = fr.onset;
        r.ownEarliest = fr.ownEarliest;
        r.ownLatest = fr.ownLatest;
        r.releasedEarliest = fr.releasedEarliest;
        r.releasedLatest = fr.releasedLatest;
        r.hasPrevious = note > 0;
        r.hasNext = note + 1 < (int64_t) notes.notes.size();
        r.previousPinned = fr.previousPinned;
        r.nextPinned = fr.nextPinned;
        r.end = fr.end;
        r.earliestWhy = kindOf (fr.releasedEarliestBy);
        r.latestWhy = kindOf (fr.releasedLatestBy);
        r.onsetEarliest = fr.frontEarliest;
        r.onsetLatest = fr.frontLatest;
        r.endEarliest = fr.backEarliest;
        r.endLatest = fr.backLatest;
        r.onsetEarliestWhy = kindOf (fr.frontEarliestBy);
        r.onsetLatestWhy = kindOf (fr.frontLatestBy);
        r.endEarliestWhy = kindOf (fr.backEarliestBy);
        r.endLatestWhy = kindOf (fr.backLatestBy);
        out = r;
        return Status::ok;
    });
}

//==============================================================================
// (P2) the commands that need the engine's data

Status correctPitch (const Plan& plan, const NoteList& notes, const TakeEdits& edits, const PitchMacro& macro,
                     const std::vector<int64_t>* selection, const std::vector<GhostNote>* ghosts,
                     TakeEdits& out) noexcept
{
    const AutomaticLayers* L = layersOf (plan);
    if (L == nullptr || L->n < 1)
        return Status::invalidArgument;
    return guarded ([&]
    {
        engine::ScopedFlushDenormals ftz;
        const TakeEdits ed = edits.canonical();
        if (edit::checkEdits (ed) != nullptr)
            return Status::invalidArgument;
        // the ghost overlap in the output time the take plays now: the final map of the plan composed from these edits
        TakeEdits res = edit::correctPitchCommand (ed, notes.notes, *L, macro, selection, ghosts, &plan.outTime);
        out = std::move (res);
        return Status::ok;
    });
}

Status attackRange (const Plan& plan, const NoteList& notes, const TakeEdits& edits, int64_t note,
                    AttackRange& out) noexcept
{
    out = AttackRange();
    const AutomaticLayers* L = layersOf (plan);
    if (L == nullptr || L->n < 2 || note < 0 || note >= (int64_t) notes.notes.size())
        return Status::invalidArgument;
    return guarded ([&]
    {
        engine::ScopedFlushDenormals ftz;
        const TakeEdits ed = edits.canonical();
        if (edit::checkEdits (ed) != nullptr)
            return Status::invalidArgument;
        const edit::ComposeConfig cfg;
        const edit::Binding bind = bindingOf (notes.notes, ed, cfg);
        edit::ComposeWorkspace ws;
        const edit::detail::Fields f = edit::detail::fieldsInto (*L, notes.notes, bind, ed, cfg, ws);
        AttackRange r;
        if (! edit::detail::attackRangeInto (*L, f.T, notes.notes, bind, ed, note, cfg, ws, nullptr, r))
            return Status::invalidArgument;
        out = r;
        return Status::ok;
    });
}

Status addTimeHandle (const Plan& plan, const NoteList& notes, const TakeEdits& edits, int64_t note, double tIn,
                      double uOut, TakeEdits& out) noexcept
{
    const AutomaticLayers* L = layersOf (plan);
    if (L == nullptr || L->n < 1 || note < 0 || note >= (int64_t) notes.notes.size() || ! (tIn - tIn == 0.0)
        || std::isinf (uOut))
        return Status::invalidArgument;
    return guarded ([&]
    {
        const TakeEdits ed = edits.canonical();
        if (edit::checkEdits (ed) != nullptr)
            return Status::invalidArgument;
        TakeEdits res = edit::timeHandleCommand (ed, notes.notes, note, tIn, uOut, plan.outTime, *L);
        out = std::move (res);
        return Status::ok;
    });
}

Status suggestKey (const Analysis& reference, const std::vector<OctaveSpan>& referenceOctaveSpans,
                   const std::vector<GhostNote>& ghosts, KeySuggestion& out) noexcept
{
    out = KeySuggestion();
    const auto* d = dataOf (reference);
    if (d == nullptr)
        return Status::invalidArgument;
    return guarded ([&]
    {
        engine::ScopedFlushDenormals ftz;
        // the reference's notes in the ghosts' order (edit.ghost_notes: segment_notes of the reference, no boundaries)
        NoteList refNotes;
        if (const Status s = engine::segment (*d, referenceOctaveSpans, {}, refNotes, nullptr); s != Status::ok)
            return s;
        if (refNotes.notes.size() != ghosts.size())          // a harmony's (engine::harmonyGhosts): no longer note for note
        {
            KeySuggestion k;
            if (edit::ghostKey (ghosts, nullptr, k))
                out = k;
            return Status::ok;
        }
        const std::vector<double> stability = edit::noteStability (engine::segInputOf (*d),
                                                                   engine::plannerSpans (referenceOctaveSpans),
                                                                   refNotes.notes);
        if (stability.size() != ghosts.size())
            return Status::invalidArgument;
        KeySuggestion k;
        if (edit::ghostKey (ghosts, &stability, k))
            out = k;
        return Status::ok;
    });
}

} // namespace nazori
