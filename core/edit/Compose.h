// Composition of the manual edits onto the automatic plan (DESIGN_edit.md 5.3, 7.3-7.8): C++ port of proto/nazori/
// edit.py from bind_edits on. Compose.cpp: binding, strength fields, held spans, the automatic map and shift, gain,
// formant, edges, apply_edits, reference_free_plan (Job::noReference); ComposeTiming.cpp: the pins, attack speeds and
// free room (compose_timing, attack_range, note_free_room); ComposePitch.cpp: compose_pitch, speed_applies and
// start_percents; Commands.cpp: the editor's commands. Each function names its Python twin; the module docstring of
// edit.py describes every rule.
//
// Inputs: the plan's AutomaticLayers (made by planner::buildPlan with PlanOptions::layers, or referenceFreePlan), the
// take's notes (segmentNotes with the edits' boundary edits and keptSpans) and the edits (take time).
//
// Parity (tools/parity/check_edit.py, docs/edit.md): binding, strength fields, the timing map and the edges are the
// Python's bit for bit (same arithmetic, np.sum = npSum, np.cumsum = running sums, Python's sum () sequential); the
// pitch composition goes through plan.hann_per_run (np.convolve) and agrees within 1e-8 c; the gain curve within
// 1 ulp (10 ** x: the static UCRT's pow against the OS's).
//
// No exception leaves this module except std::bad_alloc.
#pragma once

#include "EditTypes.h"
#include "Notes.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nazori::edit
{

/** edit.SPLIT_TOL_S: a user's split and the note edge made by it differ by at most this (s): the F0 grid of a trimmed
    event is shifted by up to half a hop. */
constexpr double kSplitTolS = 0.002;

/** edit.ComposeConfig: the composition's constants with the Python's defaults. */
struct ComposeConfig
{
    double bindMinRatio = 0.5;          // bind_min_ratio        5.3
    double rampTimingS = 0.040;         // ramp_timing_s         7.3
    double rampPitchS = 0.030;          // ramp_pitch_s
    double rampGainS = 0.010;           // ramp_gain_s           7.6
    double anchorGapS = 0.030;          // anchor_gap_s          7.4 implicit anchors
    double wSilence = 4.0;              // w_silence             7.4 weights
    double wBreath = 2.0;               // w_breath
    double wVoiced = 1.0;               // w_voiced
    double breathLongS = 0.100;         // breath_long_s
    double stretchLo = 0.5;             // stretch_lo            7.4 widened voiced bounds inside a stretched note
    double stretchHi = 2.0;             // stretch_hi
    double attackMaxS = 0.080;          // attack_max_s          7.5 body
    double attackFrac = 0.25;           // attack_frac
    double releaseMaxS = 0.060;         // release_max_s
    double releaseFrac = 0.20;          // release_frac
    double bodyRampS = 0.020;           // body_ramp_s
    double zoneMaxS = 0.150;            // zone_max_s            7.5 legato zones
    double zoneNoteFrac = 0.2;          // zone_note_frac        a zone reaches at most this far into a note (+ half of
                                        //                       zone_smooth_s)
    double zoneSmoothS = 0.060;         // zone_smooth_s         smoothing of the blend where the deltas make the step
                                        //                       larger
    double centreRaiseMax = 0.5;        // centre_raise_max      step 5: largest raise of a pinned note (x the
                                        //                       difference of moves)
    double centreTolC = 1.0;            // centre_tol_c          a published centre further from its pin is reported
    double zoneStandOut = 1.5;          // zone_stand_out        the step between two notes counts as a transition from
                                        //                       this many times their own movement (vibrato), fully
                                        //                       from one more time on
    double zoneLeastMoveC = 30.0;       // zone_least_move_c     least movement assumed there
    double zoneSmallS = 0.030;          // zone_small_s          raised cosine around a separation whose step does not
                                        //                       stand out
    double zoneLo = 0.05;               // zone_lo
    double zoneHi = 0.95;               // zone_hi
    double centreLimitC = 1200.0;       // centre_limit_c        7.5 / 10.1 limits
    double pctMax = 200.0;              // pct_max
    double gainMinDb = -60.0;           // gain_min_db
    double gainMaxDb = 12.0;            // gain_max_db
    double clampReportS = 1e-9;         // clamp_report_s
    double moveTolS = 0.001;            // move_tol_s            a note pinned at its automatic length +- this was
                                        //                       moved, not stretched
    double heldTolS = 0.001;            // held_tol_s            a protected area / a note with its own strength further
                                        //                       off is reported
    bool releaseNeighbours = true;      // release_neighbours    owner decision 2026-12-22: neighbours make room
    // P2 (2026-12-23)
    double kappaMin = 0.25;             // kappa_min             F3 transition speed (transitionIn of the later note)
    double kappaMax = 4.0;              // kappa_max
    double attackSpeedMin = 0.5;        // attack_speed_min      F6 attack speed (the renderer's stretch range)
    double attackSpeedMax = 2.0;        // attack_speed_max
    double rampFormantS = 0.020;        // ramp_formant_s        F2 formant curve ramps (7.6)
    double formantMaxC = 700.0;         // formant_max_c         F2 limit (10.1)

    /** Every field as (Python name, value): bools 0 / 1. */
    std::vector<std::pair<std::string, double>> fields() const;
    /** Sets the field with this Python name; false (and *error) for an unknown name or an unusable value. */
    bool set (const std::string& pythonName, double value, std::string* error = nullptr);
    /** Finite values, durations in [0, 1e3] s, zoneLo < zoneHi. */
    bool valid (std::string* why = nullptr) const;
};

//==============================================================================
// Binding (5.3)

/** edit.Binding */
struct Binding
{
    std::vector<int64_t> noteEdit;              // per note: index into the edit list, -1 = none
    std::vector<int64_t> editNote;              // per edit: index into the note list, -1 = orphan
    std::vector<std::pair<int64_t, int64_t>> pairs;   // (note index, edit index), sorted by note index

    std::vector<int64_t> orphans() const;
};

/** edit.bind_edits: every (edit, note) pair with overlap >= minRatio x min (both lengths), taken greedily in the order
    (larger overlap, smaller |note centre - centreWhenEdited| (NaN last), edit index, note index); a note and an edit
    used once. notes sorted by t0 and non-overlapping (a NoteList). May throw std::bad_alloc. */
Binding bindEdits (const std::vector<Note>& notes, const std::vector<NoteEdit>& edits, double minRatio = 0.5);

/** edit._Sung: a note as the voice sings it. Across the user's own splits it goes on, so the rules that go by a note's
    ends, its length, its centre or its slow part (attack, release, legato zones, drift) take the notes first .. last
    joined by them as one. A split then changes nothing that is heard. */
struct SungNote
{
    int64_t first = 0, last = 0;
    double t0 = 0.0, t1 = 0.0;

    double length() const noexcept { return t1 - t0; }
};

/** edit._as_sung: the SungNote of every note (the same one for all the parts of a note). An edited note that the event's
    border has cut reaches as far as the span of its edit. edits: canonical. May throw std::bad_alloc. */
std::vector<SungNote> asSung (const std::vector<Note>& notes, const TakeEdits& edits, const Binding& bind);

//==============================================================================
// Strength fields (7.3)

struct StrengthFields
{
    std::vector<double> sigmaT, sigmaP, D;      // per grid point
};

/** edit.strength_fields: the knobs (layers.params), note overrides over their regions, protected areas 0, raised-cosine
    ramps; np.full (N, knob) bit for bit where nothing overrides. edits: canonical. */
void strengthFields (const AutomaticLayers& layers, const std::vector<Note>& notes, const Binding& bind,
                     const TakeEdits& edits, const ComposeConfig& cfg, StrengthFields& out);

//==============================================================================
// Timing (7.4)

/** edit._Held: the grid points k0 .. k1 (both included) that keep t + strength g_full: a protected area (note -1,
    strength 0) or a note with its own timing strength from its lead-in to its tail. */
struct HeldSpan
{
    int64_t k0 = 0, k1 = 0;
    double strength = 0.0;
    int64_t note = -1;
};

/** edit.held_spans: the held spans of a take in time order: the protected areas (overlapping ones as one) and the parts
    of the notes with their own timing strength outside them. */
std::vector<HeldSpan> heldSpans (const AutomaticLayers& layers, const std::vector<Note>& notes, const Binding& bind,
                                 const TakeEdits& edits);

/** edit.automatic_map: u^A with the timing strength field (= build_plan's out_time bit for bit when sigmaT == s_T).
    held: their points keep t + strength g_full exactly wherever the slope bounds allow it. */
std::vector<double> automaticMap (const AutomaticLayers& layers, const std::vector<double>& sigmaT,
                                  const std::vector<HeldSpan>& held);

/** One anchor of compose_timing's final list (info['anchors']). kind: 0 edge, 1 onset, 2 handle, 3 end, 4 held (a point
    that keeps the map on a held span between two pins). */
struct AnchorInfo
{
    int64_t k = 0;
    double wanted = 0.0, value = 0.0;
    bool hard = false;
    int64_t note = -1;
    int kind = 0;
};

/** compose_timing's info dict (the parts the parity tool and the editor use). */
struct TimingInfo
{
    std::vector<double> clamped;                // take times of the explicit anchors moved (not sorted)
    std::vector<std::pair<int64_t, int>> released;   // (note, side 0 end / 1 onset) of the released anchors, sorted
                                                // as the Python sorts (n, 'end' | 'onset')
    std::vector<AnchorInfo> anchors;
    int64_t projectedSegments = 0, copiedSegments = 0, neighbourSegments = 0, nMonotoneRepairs = 0;
    double unplaced = 0.0;
    std::vector<int64_t> timingEdited;          // notes with timing pins, sorted
    std::vector<double> weights, lo2, hi2;      // per step: w, the final bounds (lo', hi')
    /** (P2) info['attack']: (note, k_att, wanted output time of the attack's end) of every attack speed played, in bind
        order; info['attack_skipped']: (note, speed) that changes nothing (edit._attack_of). */
    struct Attack
    {
        int64_t note = -1, k = 0;
        double value = 0.0;
    };
    std::vector<Attack> attack;
    std::vector<std::pair<int64_t, double>> attackSkipped;
    std::vector<std::pair<int64_t, double>> notHeld;    // (note, -1 = a protected area; seconds): edit._not_held
    /** Diagnostics: wall-clock ms of the phases (u^A and the anchors, the map in which nobody gives way, the map, the
        attacks). */
    double phaseMs[4] = {};
};

/** What ends a limit of a FreeRoom (not in edit.py: for the editor's text). */
enum class RoomEnd : uint8_t
{
    edge = 0,           // the event's edge: no note there
    unedited = 1,       // an unedited neighbour and the gap to it gave all they can
    pinned = 2,         // a neighbour with timing pins of its own
    stretch = 3,        // the note itself: one of its parts between two pins cannot be stretched or squeezed further
    held = 4            // a protected area or a note with its own timing strength would begin to give way
};

/** edit.note_free_room: where note ni plays now and how far it can go (output times): as a whole with the neighbours'
    anchors in place (own) and as the composition plays it (released: the immediate unedited neighbours give way), of
    its onset alone (front) and of its end alone (back), its handles with them. */
struct FreeRoom
{
    double onset = 0.0, end = 0.0;
    double ownEarliest = 0.0, ownLatest = 0.0;              // onset
    double releasedEarliest = 0.0, releasedLatest = 0.0;    // onset
    double frontEarliest = 0.0, frontLatest = 0.0;          // onset
    double backEarliest = 0.0, backLatest = 0.0;            // end
    // ---- not in edit.py, from the same compositions: what ends each limit, and whether the note before / after has
    // time pins of its own (it keeps its place)
    RoomEnd releasedEarliestBy = RoomEnd::edge, releasedLatestBy = RoomEnd::edge;
    RoomEnd frontEarliestBy = RoomEnd::edge, frontLatestBy = RoomEnd::edge;
    RoomEnd backEarliestBy = RoomEnd::edge, backLatestBy = RoomEnd::edge;
    bool previousPinned = false, nextPinned = false;
};

/** edit.note_free_room: from a composition with note ni pinned where it plays now, the other edits as they are, read
    between the note and the next point on either side that keeps its place. False when ni is not a note index or the
    take has a single grid point (the Python raises). edits: canonical. */
bool noteFreeRoom (const AutomaticLayers& layers, const std::vector<double>& sigmaT, const std::vector<Note>& notes,
                   const Binding& bind, const TakeEdits& edits, int64_t ni, const ComposeConfig& cfg, FreeRoom& out);

/** (P2) edit.attack_range: the slowest and the fastest attack speed that note ni can play with the other edits as they
    are, within [attackSpeedMin, attackSpeedMax]. available false (the Python's None): no speed changes its attack (too
    short a note, nothing but protected onset in it, a time handle at or before its end, a note that is stretched or
    squeezed as far as it goes, or the event's border has cut its attack off). */
struct AttackRange
{
    bool available = false;
    double alphaMin = 1.0, alphaMax = 1.0;
    // ---- not in edit.py, from the same composition
    double alphaNow = 1.0;                              // the speed the note plays now (its own within the range; 1: none)
    double attackEarliest = 0.0, attackLatest = 0.0;    // output time of the attack's end at alphaMax / alphaMin
    double attackNow = 0.0;                             // ... now
    double attackTime = 0.0;                            // take time of the attack's end: onset + min (80 ms, 25 %)
};
bool attackRange (const AutomaticLayers& layers, const std::vector<double>& sigmaT, const std::vector<Note>& notes,
                  const Binding& bind, const TakeEdits& edits, int64_t ni, const ComposeConfig& cfg, AttackRange& out);

//==============================================================================
// Pitch (7.5)

/** edit.automatic_shift: shift^A with the strength fields (= build_plan's shift bit for bit for knob fields). */
std::vector<double> automaticShift (const AutomaticLayers& layers, const std::vector<double>& sigmaP,
                                    const std::vector<double>& D);

/** compose_pitch's info dict. */
struct PitchInfo
{
    std::vector<int64_t> edited;                // notes recomposed
    std::vector<double> pAuto, pRec, pFinal, raise;     // their centres P^A, P^c, P' and raise_c (info['centres'])
    std::vector<std::array<int64_t, 3>> zones;          // (separation i, first, end): the blends at speed 1
    std::vector<std::array<int64_t, 3>> kappaZones;     // ... with a transition speed
    /** What the shapes (drift and vibrato amounts, reshaped transitions) add to the centres of the notes they reach:
        (note, cents). The published centre leaves it out: the editor's centre is that of the curve minus this. */
    std::vector<std::pair<int64_t, double>> shapeCentres;
    std::vector<std::pair<int64_t, double>> centreMissing;  // info['short']: (note, cents) further off its pin than
                                                            // centreTolC
    std::vector<std::pair<int64_t, double>> noTransition;   // (note, step in cents): its speed changes nothing
    std::vector<int64_t> lifted;                // notes put on one level (edit._Decomposer.levelled)
    std::vector<double> delta;                  // the final delta curve
    /** Diagnostics: wall-clock ms of the phases (shift^A, the notes' moves and shapes, the transitions and levels, the
        curves). */
    double phaseMs[4] = {};
};

/** edit.speed_applies: whether a transition speed into note i can change anything, for the editor's circle at that
    separation: the notes are legato and either the automatic curve has a transition that can be reshaped or the pinned
    centres move the two notes by different amounts. shiftA: automaticShift of these fields (sigmaP and D of
    strengthFields). A speed that changes nothing is reported (EditReport::limits, transitionIn). */
bool speedApplies (const AutomaticLayers& layers, const std::vector<double>& sigmaP, const std::vector<double>& D,
                   const std::vector<double>& shiftA, const std::vector<Note>& notes, const Binding& bind,
                   const TakeEdits& edits, int64_t i, const ComposeConfig& cfg = {}, const SegConfig& segCfg = {});

/** edit.grid_energy: the target's 10 ms energy at the nearest frame of grid points k0 .. k1 - 1 (into e, k1 - k0
    values). */
void gridEnergy (const AutomaticLayers& layers, int64_t k0, int64_t k1, double* e);

//==============================================================================
// Gain (7.7)

/** edit.gain_curve: linear gain per grid point (1 = unchanged); false (gain left empty) when no bound edit has a gain
    or mute property. */
bool gainCurve (const AutomaticLayers& layers, const std::vector<Note>& notes, const Binding& bind,
                const TakeEdits& edits, const ComposeConfig& cfg, std::vector<double>& gain);

/** edit.gain_db: 20 log10 (g) where g > 0, else -inf. */
std::vector<double> gainDb (const std::vector<double>& gainLin);

/** edit.apply_gain: the engine's post-gain. Output sample q (q + outStart on the take's output axis) times the linear
    gain at input time u^-1 (q / sr) (np.interp both ways). y has n samples; outTime / gainLin on the plan grid
    (t_k = k * step). */
void applyGain (double* y, size_t n, double sr, const std::vector<double>& outTime, double step,
                const std::vector<double>& gainLin, int64_t outStart = 0);

/** (P2) edit.formant_curve: formant shift in cents per grid point (0 = none; the plan grid, like shift_cents); false
    (formant left empty) when no bound edit has a finite formant value. The pinned value clipped to +-formantMaxC over
    the note's voiced span [t0, t1), rampFormantS raised-cosine ramps placed as the gain's (outside the span next to a
    gap and clipped to it, centred on an edge a neighbour touches). */
bool formantCurve (const AutomaticLayers& layers, const std::vector<Note>& notes, const Binding& bind,
                   const TakeEdits& edits, const ComposeConfig& cfg, std::vector<double>& formant);

/** edit.plan_is_identity: common.Plan.is_identity (), no gain curve (or one that is 1 everywhere) and (P2) no formant
    curve (or one that is 0 everywhere). */
bool planIsIdentity (const std::vector<double>& outTime, const std::vector<double>& shiftCents, double step,
                     const std::vector<double>& gainLin,
                     const std::vector<double>& formantCents = std::vector<double>());

//==============================================================================
// The seam (7.6, 7.8)

/** The four edge fields of Plan, recomputed from the final map (edit.final_edges): head dv = u[0], tail dv =
    u[N - 1] - (N - 1) step. */
struct EdgeFields
{
    double headDispAfterMs = 0.0, headGapS = 0.0, headLostS = 0.0;
    double tailDispAfterMs = 0.0, tailGapS = 0.0, tailLostS = 0.0;
};
EdgeFields finalEdges (const std::vector<double>& u, double step);

/** What applyEdits returns. identity: the edits are empty, the plan stays as it is (edit.apply_edits returns the plan
    object itself; nothing else is filled). */
struct EditResult
{
    bool identity = false;
    std::vector<double> outTime, shiftCents;
    std::vector<double> gainLin, gainDb;        // empty = no gain curve
    /** (P2) Plan::formantCents: cents per plan grid point, 0 = none; EMPTY when no note has a formant edit
        (edit.apply_edits sets plan.formant_cents only then). formantCurve. */
    std::vector<double> formantCents;
    EdgeFields edges;
    EditReport report;
};

namespace detail
{
    struct DecompCache;   // ComposeInternal.h

    /** The owner of a workspace's decomposition cache. A copied or copy-assigned workspace starts with an empty cache:
        a copy never shares the cache with its source, so two threads can each own a copy. */
    struct DecompCacheSlot
    {
        std::shared_ptr<DecompCache> cache;

        DecompCacheSlot() = default;
        DecompCacheSlot (const DecompCacheSlot&) noexcept {}
        DecompCacheSlot& operator= (const DecompCacheSlot& other) noexcept
        {
            if (this != &other)
                cache.reset();
            return *this;
        }
        DecompCacheSlot (DecompCacheSlot&&) noexcept = default;
        DecompCacheSlot& operator= (DecompCacheSlot&&) noexcept = default;
        ~DecompCacheSlot() = default;
    };
}

/** Scratch memory of applyEdits that a caller can keep between calls (one per thread, e.g. per region worker): the
    arrays the composition needs keep their capacity, so a repeated composition of a take touches no fresh pages, and
    what the recording alone decides of each note's decomposition (the voiced mask, the recording's slow part, its centre
    and the weights of the published centre: detail::RecordedNote) is kept per note. An entry is reused only when its
    fingerprint (XXH64 of the spans, the constants, the recording's contour and the energy frames the spans read)
    matches, so the result is the same bit for bit with a warm, a cold or no workspace (tools/parity/check_edit.py checks
    it). The cache holds at most about two takes' worth of grid points (17 bytes each) and is emptied at the start of a
    composition that finds it fuller; a workspace used for another take simply misses. Contents are internal; never
    shared between threads (a copy starts with an empty cache). */
struct ComposeWorkspace
{
    std::vector<double> fieldT, fieldP, fieldD;     // strength fields with overrides
    std::vector<double> uA;                         // u^A
    std::vector<double> clampF;                     // the slope clamp's forward pass, then the map in which no
                                                    // neighbour gives way (u0)
    std::vector<double> lo2, hi2;                   // per step: the slope bounds with the edits' changes
    std::vector<double> cumLo, cumHi;               // per grid point: their running sums (before the factor step)
    std::vector<double> delta;                      // the pitch delta
    std::vector<double> shape;                      // what the drift / vibrato amounts and the transitions' speeds add
    std::vector<double> gain;                       // the gain curve before the result
    detail::DecompCacheSlot decomp;                 // the notes' parts that the recording alone decides
};

/** The automatic plan the layers belong to (plan ()'s Plan::outTime / shiftCents): optional input of applyEdits.
    Where a strength field equals its knob everywhere, u^A / shift^A ARE these arrays bit for bit (buildPlan computes
    them from the same g_full / slow / fast with the same arithmetic; check_edit.py checks automaticMap /
    automaticShift against edit.py), so they are copied instead of recomputed. */
struct AutomaticPlanView
{
    const double* outTime = nullptr;
    const double* shiftCents = nullptr;
    size_t n = 0;
};

/** Intermediate results for diagnostics and the parity tool (edit.EditReport.details). */
struct EditDebug
{
    TakeEdits canonicalEdits;
    Binding binding;
    StrengthFields fields;
    std::vector<double> uAuto, shiftAuto;
    TimingInfo timing;
    PitchInfo pitch;
};

/** edit.apply_edits (plan, layers, notes, edits): the final plan of a take. notes: segmentNotes made with
    edits.boundaries and keptSpans (edits). False (and *error) when the layers are not consistent, an edit value is not
    finite (checkEdits: the Python raises or composes NaN there), or the final out_time is not strictly increasing (the
    Python's AssertionError). out's vectors keep their capacity (pass the same EditResult again to avoid reallocation);
    workspace (optional) keeps the scratch arrays between calls; plan (optional): see AutomaticPlanView. May throw
    std::bad_alloc. */
bool applyEdits (const AutomaticLayers& layers, const std::vector<Note>& notes, const TakeEdits& edits,
                 EditResult& out, std::string* error = nullptr, const ComposeConfig& cfg = {},
                 const SegConfig& segCfg = {}, EditDebug* debug = nullptr, ComposeWorkspace* workspace = nullptr,
                 const AutomaticPlanView* plan = nullptr);

/** Not in edit.py: readies a workspace for a take before its first applyEdits (optional; meant for the background job
    that builds the plan with layers and segments the notes). Writes the workspace's take-sized scratch arrays once
    (their pages then exist) and computes the edit-independent half of every note's pitch decomposition into the
    workspace's cache, dropping the entries of spans that are no longer notes. result (optional): the EditResult the
    caller will pass to applyEdits; its arrays get the take's capacity, written once, and are left empty. The first
    applyEdits with them is then about as fast as a repeated one; no result changes (the entries are the ones
    applyEdits would store, and an entry is used only when its fingerprint matches). segCfg: the one applyEdits gets.
    May throw std::bad_alloc. */
void prepareWorkspace (const AutomaticLayers& layers, const std::vector<Note>& notes, ComposeWorkspace& workspace,
                       const SegConfig& segCfg = {}, EditResult* result = nullptr);

//==============================================================================
// Commands (DESIGN_edit 5.3, 8.2): each takes the edits and gives the canonical edits after the command. notes: the
// take's notes made with these edits. finalOutTime / finalShift: the composed plan that the user sees (layers.n values):
// a command keeps what plays where it plays, so it needs the plan and not only the pins. A note that the event's border
// has cut is one with the edit of the whole note (its span goes on beyond the note's end): values given for it are those
// of what is left of it, as the editor shows them, and the commands keep what the edit says beyond the border.

/** edit.note_at: index of the note with t0 <= t < t1, -1 if none. */
int64_t noteAt (const std::vector<Note>& notes, double t) noexcept;

/** edit.split_command: split the note at t (rounded to the F0 grid). The edit of the split note becomes two with the
    halves' spans, and both halves stay where they play: with a timing edit (pin, handle, attack) their ends and handles
    are pinned at the current output times, with a centre or a drift amount their centres where their bodies play now
    (with a vibrato amount alone the halves go on following the automatic pitch). The attack (its speed fitted) and the
    speed of the transition into the note stay with the first half. */
TakeEdits splitCommand (const TakeEdits& edits, const std::vector<Note>& notes, double t,
                        const std::vector<double>& finalOutTime, const std::vector<double>& finalShift,
                        const AutomaticLayers& layers, double f0Hop, const SegConfig& segCfg = {});

/** edit.merge_command: merge note i with note i + 1 (a merge edit, or the split edit there removed). The merged note
    takes the values of the longer note, the attack and the transition of the first, and stays where its parts play (a
    split and its merge change nothing): its ends and handles pinned at the current output times when one of the two has
    a timing edit, with time handles at the separation when the parts were moved against each other, a pinned centre at
    the level at which the longer part plays. The edits unchanged (canonical) when i + 1 is not a note (the Python
    raises). */
TakeEdits mergeCommand (const TakeEdits& edits, const std::vector<Note>& notes, int64_t i,
                        const std::vector<double>& finalOutTime, const std::vector<double>& finalShift,
                        const AutomaticLayers& layers, const SegConfig& segCfg = {});
/** ... without a plan (final_plan or layers None): onsetOut of the first, endOut of the second, the longer's centre. */
TakeEdits mergeCommand (const TakeEdits& edits, const std::vector<Note>& notes, int64_t i);

/** edit.reset_note: the edit of note i without the properties 'bits' (NoteProp bits; NoteProp::kAll = every property,
    the Python's props=None); a timing reset (onsetOut or endOut in bits) also drops the time handles; (P2) macroPitch
    goes when no pitch pin is left; an edit left with nothing is removed. Returns the canonical edits. */
TakeEdits resetNote (const TakeEdits& edits, const std::vector<Note>& notes, int64_t i,
                     uint32_t bits = NoteProp::kAll);

/** What editNotesCommand pins on one note: every bit of setBits with its value from 'values' (a flag of
    NoteProp::kFlags is set), every flag of clearFlags cleared (NoteEdit.with_props (mute=False)). */
struct NotePins
{
    int64_t note = -1;
    uint32_t setBits = 0;
    NoteEdit values;
    uint32_t clearFlags = 0;
};

/** edit.edit_notes_command: ONE command for one or several notes; the same changes one by one give other edits: the
    later of two touching notes has the separation's pin, and it follows the earlier one's end only where the command
    does not set it itself. A pitch pin set by hand (centre / drift / vibrato) clears macroPitch: the note counts as
    tuned by hand from then on. A note's time handles keep their place in it when its onset or end is set. finalOutTime
    (optional): the plan that the user sees, at k * step: where an end without a pin plays. A note's edit is created
    when it has none; notes that are not there are skipped (the Python raises); of two entries for one note the later
    one counts in the earlier one's place (a dict). */
TakeEdits editNotesCommand (const TakeEdits& edits, const std::vector<Note>& notes, const std::vector<NotePins>& changes,
                            const std::vector<double>* finalOutTime = nullptr, double step = dsp::kMapStepS);
/** edit.edit_note_command: editNotesCommand for one note. */
TakeEdits editNoteCommand (const TakeEdits& edits, const std::vector<Note>& notes, int64_t i, uint32_t setBits,
                           const NoteEdit& values, uint32_t clearFlags = 0,
                           const std::vector<double>* finalOutTime = nullptr, double step = dsp::kMapStepS);

/** (P2) edit.transition_command: the speed of the transition between note i and note i + 1 (25-400 % as 0.25-4),
    stored as transitionIn of note i + 1. A hard separation has no transition: the edits come back (canonical)
    unchanged. */
TakeEdits transitionCommand (const TakeEdits& edits, const std::vector<Note>& notes, int64_t i, double kappa);

/** (P2) edit.time_handle_command: a time handle on note i at take time tIn (strictly inside the note), output time uOut
    (NaN: where tIn plays now). A handle on the same grid point is replaced; the note's onset and end are pinned where
    they play now when they are not pinned yet, so moving the handle warps the note's interior while its ends stay
    (Melodyne's time handles). The other handles keep their values: the handles of several notes are set with one call
    each, all on the plan from before the first of them. Outside the note (or not a note): the edits come back
    (canonical) unchanged. */
TakeEdits timeHandleCommand (const TakeEdits& edits, const std::vector<Note>& notes, int64_t i, double tIn, double uOut,
                             const std::vector<double>& finalOutTime, const AutomaticLayers& layers);

/** (P2) edit.start_percents (core/engine's startPercents, DESIGN_edit 4.3): where a first drift / vibrato pin of the
    note starts: a pinned property its own % (clipped to [0, pctMax]); else the least-squares % p = 100 sum b^2 D^c D^A /
    sum b^2 D^c^2 (b the body mask; vibrato the same with M), 100 when the recording has no such component (sum b^2
    D^c^2 <= 1e-4 sum b^2) or the note no voiced point; clipped. fA = c + shift^A (layers.n values); e: the note's
    edit (nullptr: none); sung: asSung (...) of the note (nullptr: the note itself). Sums: numpy's pairwise sums over the
    voiced body points. */
void startPercents (const AutomaticLayers& layers, const double* fA, const Note& note, const NoteEdit* e,
                    const ComposeConfig& cfg, const SegConfig& segCfg, double& driftPct, double& vibratoPct,
                    const SungNote* sung = nullptr);

/** (P2) edit.ghost_at: the index of the ghost note with the largest overlap with the output span [u0, u1) (ties: the
    earlier one), -1 when none overlaps. */
int64_t ghostAt (const std::vector<GhostNote>& ghosts, double u0, double u1) noexcept;

/** (P2) The options of the 음정 맞춤 macro (F4, Melodyne's Correct Pitch). */
struct PitchMacro
{
    enum class Target : uint8_t { semitone = 0, scale = 1, ghost = 2 };
    double centrePct = 100.0;           // centre_pct: how far towards the target (clipped to 0-100; 0: no centre)
    double driftReductionPct = 0.0;     // drift_reduction_pct (clipped to 0-100; 0: no drift pin)
    Target target = Target::semitone;
    uint32_t mask = 0xFFF;              // the scale's 12-bit pitch-class set (Scales.h scaleMask), for scale / ghost
    bool hasMask = false;               // false: mask None (chromatic)
    double tuningCents = 0.0;           // the semitone grid shifted by this
    /** C++ only: a scale that changes in the song (its keys), for the target scale without a mask. Each from its output time on, in
        order (the first: from the beginning on); a note goes by the one in its middle. Empty: none. */
    struct ScaleSpan { double u = 0.0; uint32_t mask = 0xFFF; double tuningCents = 0.0; };
    std::vector<ScaleSpan> scales;
    double transition = std::numeric_limits<double>::quiet_NaN();   // transitionIn written when finite (None: NaN)
    bool includeEdited = false;         // include_edited: also the notes tuned by hand
};

/** (P2) edit.correct_pitch_command: writes pins, nothing else (composing the result equals composing the same pins
    without the macroPitch flag). Per note of the selection (nullptr: all; indices sorted and deduplicated, those
    that are not notes skipped): skipped when tuned by hand (a centre / drift / vibrato pin without macroPitch) unless
    includeEdited; centre = P_now + centrePct / 100 (T - P_now), P_now = the note's centre as published (the pinned one
    clipped to P^c +- centreLimitC, or P^A, the composition's automatic centre with the current strength fields), T =
    scaleSnap (P_now) on the chromatic grid ('semitone' or no mask) or the mask, or the centre of the ghost note
    overlapping the note most in output time (outTime: the current final map; nullptr: composed from these edits) else
    the scale snap; drift = p0 (1 - r / 100) with p0 = startPercents; transitionIn on notes after a soft separation when a
    transition is given; macroPitch on the notes it pinned unless tuned by hand. Returns the canonical edits. May throw
    std::bad_alloc. */
TakeEdits correctPitchCommand (const TakeEdits& edits, const std::vector<Note>& notes, const AutomaticLayers& layers,
                               const PitchMacro& macro, const std::vector<int64_t>* selection = nullptr,
                               const std::vector<GhostNote>* ghosts = nullptr,
                               const std::vector<double>* outTime = nullptr, const ComposeConfig& cfg = {},
                               const SegConfig& segCfg = {});

//==============================================================================
// Job::noReference (DESIGN_edit 7.9)

/** edit.reference_free_plan: the identity plan (outTime = k * step, shift 0, rigid flags from the target's classes as
    plan._grid_rigid does without rigid cells, all false with protect off) and zero layers of a take analysed alone
    (state referenceNotCovering, gated, noReference; c = the folded target track). params are validated
    (planner::validateParams). False for unusable input. */
bool referenceFreePlan (const SegInput& target, const std::vector<planner::OctaveSpan>& tgtOctave,
                        const planner::Params& params, const planner::PlanConfig& config,
                        std::vector<double>& outTime, std::vector<double>& shiftCents, std::vector<uint8_t>& rigid,
                        AutomaticLayers& layers, std::string* error = nullptr);

} // namespace nazori::edit
