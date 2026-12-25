// The note editor's data model (DESIGN_edit.md 5.1, 5.2, 7.2, 7.9): C++ port of the data part of
// proto/nazori/edit.py (Note, NoteList, GhostNote, NoteEdit, BoundaryEdit, ProtectedArea, TakeEdits, AutomaticLayers,
// EditReport). Namespace nazori::edit (core/Engine.h uses these types since phase E2). P2 (2026-12-23): the flag
// NoteProp::macroPitch and the bit sets of the blob's format rule.
//
// Axes (DESIGN_edit 4.1): take time t (seconds from the take's start; the plan grid t_k = k * step, step = the
// alignment's 1 ms), output time u (Plan.outTime: where take content plays, take-relative). Pitch in MIDI cents.
// Strengths 0..1 (the knobs' scale; the UI shows %). Grid index of a time: k = floor (t / step + 0.5) clipped to
// [0, N - 1] (edit._iround).
//
// Everything here is plain data. The operations live in EditCodec.h (canonical order, encoding, hash, JSON, the
// archive blob), Notes.h (segmentation) and Compose.h (binding and composition). No exception leaves the module except
// std::bad_alloc (documented per function).
#pragma once

#include "../dsp/Common.h"   // first: the port's floating-point model (no contraction) for the whole translation unit
#include "../plan/Planner.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace nazori::edit
{

/** NoteList::algorithm of the segmentation implemented here (edit.SEGMENTATION_ALGORITHM; bump when its output
    changes). */
constexpr uint32_t kSegmentationAlgorithm = 1;

//==============================================================================
// Notes (derived, never stored; DESIGN_edit 5.1)

/** One note of a take (edit.Note). Times in take time (s). */
struct Note
{
    double t0 = 0.0, t1 = 0.0;          // voiced span: first voiced F0 frame .. last voiced frame + one hop
    double leadIn = 0.0, tail = 0.0;    // attached consonant / breath before t0 / after t1 (s): lead_in, tail
    double onset = 0.0;                 // the note's musical start (= t0 in P1)
    double centre = std::numeric_limits<double>::quiet_NaN();   // perceived pitch of the recording (cents, step 8)
    bool softBefore = false;            // soft_before: legato, one voiced run with the previous note
    bool softAfter = false;             // soft_after: ... with the next note
    uint8_t origin = 0;                 // 0 automatic boundaries, 1 a user split, 2 a user merge
    int32_t run = -1;                   // index of its voiced run (the Python's helper field 'run')
};

/** edit.NoteList: the notes of a take, sorted by t0, non-overlapping. */
struct NoteList
{
    uint32_t algorithm = kSegmentationAlgorithm;
    std::vector<Note> notes;
};

/** edit.GhostNote: a reference note in the target's OUTPUT time (u = reference time - offset), centre + K. */
struct GhostNote
{
    double u0 = 0.0, u1 = 0.0, centre = 0.0;
};

//==============================================================================
// Edits of one take (DESIGN_edit 5.2; take time)

/** Property bits of a NoteEdit (edit.PROP_BITS; DESIGN_edit 5.2 NoteProp). mute and macroPitch are flags: no value
    (their f64 in the canonical encoding is 1.0). */
struct NoteProp
{
    enum : uint32_t
    {
        centre = 1, drift = 2, vibrato = 4, onsetOut = 8, endOut = 16, timingStrength = 32, pitchStrength = 64,
        detail = 128, transitionIn = 256, attack = 512, gain = 1024, formant = 2048, mute = 4096,
        /** (P2) the note's pitch pins were written by the 음정 맞춤 macro (correctPitchCommand), so the note does not
            count as tuned by hand; a pitch pin set by hand clears it (editNoteCommand). Composition ignores it. */
        macroPitch = 8192
    };
    static constexpr uint32_t kAll = 16383;                                    // ALL_PROP_BITS
    static constexpr uint32_t kP1All = 8191;                                   // P1_PROP_BITS: what a P1 reader knows
    /** P2_COMPOSED_BITS: properties a P1 build stores without composing (or does not know); an edit set using one is
        written as blob format 2 (blobFormat, EditCodec.h). */
    static constexpr uint32_t kP2Composed = transitionIn | attack | formant | macroPitch;
    static constexpr uint32_t kFlags = mute | macroPitch;                      // FLAG_PROPS: no value
    static constexpr uint32_t kTimingPins = onsetOut | endOut;                 // TIMING_PIN_BITS
    static constexpr uint32_t kPitchPins = centre | drift | vibrato;           // PITCH_PIN_BITS
    static constexpr uint32_t kStrengths = timingStrength | pitchStrength | detail;   // STRENGTH_BITS
    static constexpr int kCount = 14;
};

/** edit.NoteEdit: the edit of one note. t0 / t1: the note's span when it was last edited (binds the edit). */
struct NoteEdit
{
    double t0 = 0.0, t1 = 0.0;
    double centreWhenEdited = 0.0;      // centre_when_edited: the recording's centre then (diagnostics, tie-break)
    uint32_t set = 0;                   // NoteProp bits present (set_bits)
    double centre = 0.0;                // MIDI cents (absolute)
    double driftPct = 100.0;            // drift_pct: % of the RECORDING's drift (100 = as recorded, 0 = flat)
    double vibratoPct = 100.0;          // vibrato_pct
    double onsetOut = 0.0;              // onset_out: output time of the onset (s, take-relative)
    double endOut = 0.0;                // end_out
    double timingStrength = 1.0;        // timing_strength 0..1
    double pitchStrength = 1.0;         // pitch_strength 0..1
    double detail = 0.0;                // detail 0..1: per-note 디테일 (F7), the strength field D over the note
    double transitionIn = 1.0;          // transition_in (P2 F3): speed kappa of the transition INTO this note (soft
                                        //   separations), clipped to [kappaMin, kappaMax] = 0.25-4 when composed
    double attack = 1.0;                // attack (P2 F6): attack speed alpha (2 = the attack in half the time), 0.5-2
    double gainDb = 0.0;                // gain_db (F1)
    double formantCents = 0.0;          // formant_cents (P2 F2): formant shift over the voiced span, +-700 c
    std::vector<std::pair<double, double>> timeHandles;   // time_handles: (take time, output time), extra anchors

    bool has (uint32_t bit) const noexcept { return (set & bit) != 0; }

    /** The value field of one property bit (edit.PROP_FIELDS); nullptr for the flags mute and macroPitch (their
        encoded value is 1.0) and for a bit that is not exactly one known property. */
    double* field (uint32_t bit) noexcept;
    const double* field (uint32_t bit) const noexcept;

    /** NoteEdit.without: a copy with the given bits cleared and their values back at the defaults. */
    NoteEdit without (uint32_t bits) const;
};

/** edit.BoundaryEdit. */
struct BoundaryEdit
{
    enum Kind : uint8_t { split = 0, merge = 1, makeHard = 2, makeSoft = 3 };   // BOUNDARY_KINDS order
    double t = 0.0;
    Kind kind = split;
};

/** edit.ProtectedArea: automatic correction off over [t0, t1). */
struct ProtectedArea
{
    double t0 = 0.0, t1 = 0.0;
};

/** edit.TakeEdits (the seam's TakeEdits, DESIGN_edit 5.2): plain data in take time, independent of the parameters.
    The operations are in EditCodec.cpp. */
struct TakeEdits
{
    std::vector<NoteEdit> notes;                  // sorted by t0 in the canonical form
    std::vector<BoundaryEdit> boundaries;         // sorted by t
    std::vector<ProtectedArea> protectedAreas;    // sorted, disjoint

    /** Structural: no note edit, no boundary edit, no protected area (an edit with nothing set is not empty: it binds
        and changes nothing, edit.TakeEdits.empty). */
    bool empty() const noexcept { return notes.empty() && boundaries.empty() && protectedAreas.empty(); }

    /** TakeEdits.canonical: notes sorted by (t0, t1, centreWhenEdited, set) with their time handles sorted,
        boundaries by (t, kind), protected areas with t1 > t0 sorted by (t0, t1) and overlapping / touching ones merged.
        Stable sorts (Python's sorted). Times that are NaN sort last (the Python's order is undefined there).
        May throw std::bad_alloc. */
    TakeEdits canonical() const;

    /** TakeEdits.encode: the canonical little-endian payload (DESIGN_edit 5.4 layout, take time): u32 n | n x (f64 t0,
        f64 t1, f64 centreWhenEdited, u32 set & kAll, one f64 per set bit in bit order (mute: 1.0), u16 h, h x (f64,
        f64)) | u32 m | m x (u8 kind, f64 t) | u32 p | p x (f64 t0, f64 t1); -0.0 written as 0.0. More than 65,535
        time handles on one note are cut to the first 65,535 of the canonical order (the Python raises there).
        May throw std::bad_alloc. */
    std::vector<uint8_t> encode() const;

    /** TakeEdits.hash: 0 when empty (), else XXH64 of encode () with the seed "NZEDITS1" (0x3153544944455A4E), 1 when
        that happens to be 0. Never throws: if the encoding cannot be allocated, a hash of the fields in their stored
        order is returned instead (still content-dependent, never 0). */
    uint64_t hash() const noexcept;

    /** TakeEdits.automatic_part: the strengths (timing / pitch strength, detail), the protected areas AND the boundary
        edits (the note spans the strengths apply to): every pin removed; canonical. The 자동 compare (DESIGN_edit 8.6).
        May throw std::bad_alloc. */
    TakeEdits automaticPart() const;

    /** TakeEdits.shifted: every time (input and pinned output times, handles, boundaries, areas) + dt: the shell's
        source time <-> take time conversion. Input times that are on the pitch track's grid (kF0HopS) but for rounding
        come out exactly on it, so that (t + s) - s plays as t does: shift single items with it too, not by hand. May
        throw std::bad_alloc. */
    TakeEdits shifted (double dt) const;

    /** Member by member in the stored order, doubles by their bits (the dataclass equality, NaN equal to itself);
        two orders of the same edits differ here but hash () alike. */
    bool operator== (const TakeEdits& o) const noexcept;
    bool operator!= (const TakeEdits& o) const noexcept { return ! operator== (o); }
};

/** What a composition could not meet (an entry of edit.EditReport.limits). */
struct EditLimit
{
    /** The property; amount is ... (the values are the Python's order of the names). */
    enum Kind : uint8_t
    {
        attack = 0,             // the attack speed that has no effect
        centre = 1,             // the cents the published centre is off the pinned one
        protectedArea = 2,      // seconds the area is off the recording's time at the worst point (note -1)
        timingStrength = 3,     // seconds the note is off its own timing strength at the worst point
        transitionIn = 4        // the step (cents) that has no transition a speed could change
    };
    int64_t note = -1;                          // index of the note; -1 = a protected area
    Kind kind = attack;
    double amount = 0.0;
};

/** The report of one composition (DESIGN_edit 7.9; edit.EditReport without the Python's diagnostics dict). */
struct EditReport
{
    int bound = 0;                              // note edits bound to a note
    std::vector<NoteEdit> orphans;              // edits bound to no note (kept, not applied)
    /** Take times (s) of explicit anchors that were moved, sorted. The end pin of a note whose touching neighbour has
        an onset pin of its own is among them: the two share one grid point and the onset has it. */
    std::vector<double> clampedAnchors;
    std::vector<EditLimit> limits;              // sorted by (note, kind, amount)
    /** (added in phase E2) the implicit anchors of unedited neighbours released so they make room (owner decision
        2026-12-22, DESIGN_edit 7.4): (note index, side 0 = its end / 1 = its onset), sorted (compose_timing's
        info['released']). */
    std::vector<std::pair<int64_t, int>> released;
};

//==============================================================================
// The planner's automatic layers at unit strength (DESIGN_edit 7.2; edit.AutomaticLayers)

/** Made by planner::buildPlan with PlanOptions::layers (from build_plan's own intermediates, as edit.automatic_layers
    takes them) or by referenceFreePlan (Compose.h) for a take without a reference. Per grid point: N values; per grid
    step (between points k and k + 1): N - 1 values. */
struct AutomaticLayers
{
    double step = 0.001;                        // the plan grid (the alignment's step)
    size_t n = 0;                               // grid points N
    // ---- per grid point
    std::vector<double> gFull;                  // g_full: unit-strength displacement (s): snap, pin_edges, snap,
                                                //   slope_clamp, hold_sound of g_limited whatever s_T is (0 when gated)
    std::vector<double> slow;                   // PlanResult::shiftSlow: with the confidence weight, the gap rule, the
                                                //   onset hold and a transposition on top (0 when gated)
    std::vector<double> fast;                   // PlanResult::shiftFast: the same for the fast part (0 when gated)
    std::vector<double> wp;                     // that weight, for display
    std::vector<double> c;                      // target cents after the folds (NaN unvoiced)
    std::vector<double> r;                      // reference cents + K after the folds (NaN unvoiced)
    std::vector<uint8_t> rigid;                 // Plan.rigid
    std::vector<uint8_t> ok;                    // the points with a correction of their own
    std::vector<uint8_t> voicedT;               // isfinite (c)
    std::vector<double> level;                  // the automatic level match, linear gain (engine/LevelMatch.h); empty = none
    // ---- per grid step
    std::vector<double> lo, hi;                 // plan.slope_bounds
    std::vector<uint8_t> rigidStep;             // rigid[k] and |tau slope - 1| <= 1e-9 (slope_bounds' rigid steps)
    std::vector<int8_t> stepClass;              // the target's 10 ms class of each step (edit._step_class)
    // ---- the target's features (10 ms frames)
    std::vector<double> energy;                 // features.energy
    std::vector<int8_t> classes;                // features.classes
    double featHop = 0.010;                     // features.hop_s
    // ---- scalars
    planner::Params params;                     // the validated parameters the plan used (params_used)
    planner::PlanConfig config;                 // the plan's configuration
    bool gated = false;                         // state != ok
    planner::PlanState state = planner::PlanState::ok;
    bool noReference = false;                   // made by referenceFreePlan
    double K = 0.0;                             // K_cents
    bool edgesPresent = false;                  // pin_edges ran on the unit-strength map (edges_unit)
    planner::EdgeReport edgeHead, edgeTail;     // its report (unit strength, before s_T)

    /** Bytes held by the arrays. */
    size_t memoryBytes() const noexcept;
    /** Sizes consistent (every per-point array N, every per-step array N - 1, classes and energy of one length,
        step > 0). */
    bool consistent() const noexcept;
};

} // namespace nazori::edit
