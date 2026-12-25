// Internal pieces shared by Compose.cpp, ComposeTiming.cpp, ComposePitch.cpp and Commands.cpp (namespace
// nazori::edit::detail, not API; core/engine/EngineEdits.cpp reads the pitch composition through it): numpy's scalar
// semantics, the allocation-free forms of plan.fill_gaps / plan.slope_clamp, strength fields that are constant without
// an array, the timing composition in a workspace, and the pitch composition's parts.
#pragma once

#include "Compose.h"

#include "../plan/PlannerParts.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace nazori::edit::detail
{

//==============================================================================
// Scalars

using planner::detail::iround;
using planner::detail::Mask;
using planner::detail::pyMax;
using planner::detail::pyMin;
using planner::detail::Runs;

constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kPi = 3.141592653589793;      // np.pi

/** std::isnan without the call MSVC makes for it under /fp:precise (x != x holds exactly for NaN). */
inline bool isNaN (double x) noexcept { return x != x; }
/** std::isfinite without a call: x - x is 0 exactly for a finite x, NaN for NaN and +-inf. */
inline bool isFinite (double x) noexcept { return x - x == 0.0; }

/** np.minimum / np.maximum of two floats (NaN propagates). */
inline double npMinimum (double a, double b) noexcept
{
    if (isNaN (a)) return a;
    if (isNaN (b)) return b;
    return a < b ? a : b;
}
inline double npMaximum (double a, double b) noexcept
{
    if (isNaN (a)) return a;
    if (isNaN (b)) return b;
    return a > b ? a : b;
}

/** np.clip (x, lo, hi) for float64 (NaN propagating). */
inline double npClip (double x, double lo, double hi) noexcept
{
    const double m = isNaN (x) ? x : (x > lo ? x : lo);
    return isNaN (m) ? m : (m < hi ? m : hi);
}

/** edit._raised: 0.5 - 0.5 cos (pi clip (x, 0, 1)). */
inline double raised (double x) noexcept
{
    return 0.5 - 0.5 * std::cos (kPi * npClip (x, 0.0, 1.0));
}

/** where (|x| < snap, 0, x) */
inline double snapTo0 (double x, double snap) noexcept { return std::fabs (x) < snap ? 0.0 : x; }

/** min (max (_iround (t / step), 0), last): the grid point of a time, inside [0, last] (the Python's kof with last =
    N - 1; the borders of a span with last = N). */
inline int64_t gridPoint (double t, double step, int64_t last) noexcept
{
    return std::min<int64_t> (std::max<int64_t> (iround (t / step), 0), last);
}

//==============================================================================
// Fields, map and shift (Compose.cpp)

/** A strength field: an array (v) or one value everywhere (v == nullptr). */
struct FieldRef
{
    const double* v = nullptr;
    double c = 0.0;
    size_t n = 0;

    double at (size_t k) const noexcept { return v != nullptr ? v[k] : c; }
    /** Every value equal to the first (np.all (f == f[0])); a NaN first value is not constant. */
    bool allEqual() const noexcept;
    /** np.any (f != 0.0). */
    bool anyNonZero() const noexcept;
    /** The field as an array. */
    void materialise (std::vector<double>& out) const;
};

/** The strength fields of an edit set: arrays in the workspace where something overrides a knob, else its value
    (edit.strength_fields). */
struct Fields
{
    FieldRef T, P, D;
};
Fields fieldsInto (const AutomaticLayers& layers, const std::vector<Note>& notes, const Binding& bind,
                   const TakeEdits& edits, const ComposeConfig& cfg, ComposeWorkspace& ws);

/** plan.fill_gaps (x, valid, hold_gap_s, ramp_s, step) in place, without allocating: the same arithmetic. */
void fillGapsInPlace (double* x, const uint8_t* valid, size_t n, double holdGapS, double rampS, double stepS) noexcept;

/** edit._held_position: where the span wants its grid point k (output time). */
inline double heldPosition (const AutomaticLayers& layers, const HeldSpan& h, int64_t k) noexcept
{
    return (double) k * layers.step + snapTo0 (h.strength * layers.gFull[(size_t) k], layers.config.snapTimeS);
}

/** edit.automatic_map into u (resized to N): in the workspace's clampF, cumLo and cumHi. */
void automaticMapInto (const AutomaticLayers& layers, const FieldRef& sigmaT, const std::vector<HeldSpan>& held,
                       std::vector<double>& u, ComposeWorkspace& ws);

/** edit.automatic_shift into h (resized to N). */
void automaticShiftInto (const AutomaticLayers& layers, const FieldRef& sigmaP, const FieldRef& D,
                         std::vector<double>& h);

//==============================================================================
// Notes that the event's border has cut (Compose.cpp)

/** edit._cut: whether the span of the edit goes on beyond that end of its note. */
struct CutEnds
{
    bool start = false, end = false;

    bool any() const noexcept { return start || end; }
};
CutEnds cutEnds (const NoteEdit& e, const Note& nt) noexcept;

/** edit._end_pins: the output times to which the edit pins the ends of its note (nothing = the Python's None). uA: u^A
    per grid point (the Python's auto), nullptr = None. */
struct EndPins
{
    std::optional<double> onset, end;
};
EndPins endPins (const NoteEdit& e, const Note& nt, const std::vector<double>* uA = nullptr, double step = 0.0);

//==============================================================================
// Timing (ComposeTiming.cpp)

/** edit.compose_timing with a workspace: u (resized), u^A in ws.uA. info optional; its weights and bounds only with
    infoArrays. planOutTime: the automatic plan's (u^A when sigmaT is its knob everywhere) or nullptr. */
void composeTimingInto (const AutomaticLayers& layers, const FieldRef& sigmaT, const std::vector<Note>& notes,
                        const Binding& bind, const TakeEdits& edits, const ComposeConfig& cfg, ComposeWorkspace& ws,
                        std::vector<double>& u, TimingInfo* info, bool infoArrays, const double* planOutTime);

/** noteFreeRoom / attackRange with fields that need no array and a workspace. */
bool noteFreeRoomInto (const AutomaticLayers& layers, const FieldRef& sigmaT, const std::vector<Note>& notes,
                       const Binding& bind, const TakeEdits& edits, int64_t ni, const ComposeConfig& cfg,
                       ComposeWorkspace& ws, const double* planOutTime, FreeRoom& out);
bool attackRangeInto (const AutomaticLayers& layers, const FieldRef& sigmaT, const std::vector<Note>& notes,
                      const Binding& bind, const TakeEdits& edits, int64_t ni, const ComposeConfig& cfg,
                      ComposeWorkspace& ws, const double* planOutTime, AttackRange& out);

/** edit._attack_terms: false = None. */
struct AttackTerms
{
    int64_t kAtt = 0;               // grid point and take time of the attack's end
    double t = 0.0;
    double fixed = 0.0, free = 0.0; // at the speed alpha the attack ends at U_on + step (fixed + free / alpha)
};
bool attackTerms (const AutomaticLayers& layers, const std::vector<double>& uA, const Note& nt, double length,
                  double uOn, double uEnd, const ComposeConfig& cfg, AttackTerms& out);

//==============================================================================
// Pitch (ComposePitch.cpp)

/** What the recording alone decides of a note's decomposition (edit._Decomp: v, sv, SC, PC and centre ()), kept in a
    workspace between compositions. */
struct RecordedNote
{
    std::vector<uint8_t> sv;            // voiced points of the note as sung, [s0, s1)
    std::vector<double> SC;             // the recording's slow part there (NaN off sv)
    std::vector<double> weight;         // the published centre as the linear functional that it is of a curve on the
                                        // note's points [k0, k1): sum weight x, its weights adding up to 1
    Runs runs;                          // the note's voiced points as runs of [k0, k1), from 0
    double PC = 0.0;                    // the recording's centre

    /** _Decomp.centre: x on the note's points (read at the voiced ones). */
    double centre (const double* x) const noexcept;
};

/** RecordedNotes by (k0, k1, s0, s1). An entry is used only when its fingerprint matches the note's inputs. */
struct DecompCache
{
    struct Key
    {
        int64_t k0, k1, s0, s1;
        bool operator< (const Key& o) const noexcept
        {
            return k0 != o.k0 ? k0 < o.k0 : k1 != o.k1 ? k1 < o.k1 : s0 != o.s0 ? s0 < o.s0 : s1 < o.s1;
        }
    };
    struct Entry
    {
        uint64_t fingerprint = 0;
        uint64_t generation = 0;                        // the last use (prepareWorkspace drops the notes that are gone)
        std::shared_ptr<const RecordedNote> note;       // nullptr: no voiced point
    };
    std::map<Key, Entry> entries;
    size_t points = 0;                                  // the grid points the entries hold (sum of s1 - s0)
    uint64_t generation = 0;

    /** Before a composition of a take with that many grid points: emptied when fuller than one take. */
    void next (size_t takePoints);
    /** Drops the entries that nothing has asked for since next (). */
    void dropUnused();
};

/** What decompositions reuse from note to note: the tables of their two smoothers (the slow part's and the published
    centre's) and scratch curves. */
struct DecompScratch
{
    HannTables slow, centre;
    std::vector<double> curve, lift, x;
};

/** edit._Decomp */
struct Decomp
{
    int64_t k0 = 0, k1 = 0;             // grid points [k0, k1) of the note, [s0, s1) of the note as sung
    int64_t s0 = 0, s1 = 0;
    std::shared_ptr<const RecordedNote> rec;
    std::vector<double> fa, SA;         // the automatic curve over [s0, s1), on one level (Decomposer::lift), and its
                                        // slow part (NaN off sv)
    double PA = 0.0;                    // the centre of fa and of the automatic curve as it plays
    double autoCentre = 0.0;
    double movement = -1.0;             // rms of fa - SA over the voiced points (_stands_out), < 0: not made yet
};

/** The recorded part of the span [t0, t1) of a note that is sung over the grid points [s0, s1), from the cache
    (optional) or made and stored there. nullptr: no voiced point in the span. */
std::shared_ptr<const RecordedNote> recordedNote (const AutomaticLayers& layers, double t0, double t1, int64_t s0,
                                                  int64_t s1, const SegConfig& segCfg, DecompCache* cache,
                                                  DecompScratch& scratch);

/** edit._decompose of the span [t0, t1) of a note that is sung over the grid points [s0, s1): false = None. fA: c +
    shift^A at the points [s0, s1); lift: over the same points, nullptr = None. cache optional. */
bool decompose (const AutomaticLayers& layers, const double* fA, double t0, double t1, int64_t s0, int64_t s1,
                const SegConfig& segCfg, const double* lift, DecompCache* cache, DecompScratch& scratch, Decomp& d);

/** edit._body_mask over [k0, k1). */
std::vector<double> bodyMask (const SungNote& sung, int64_t k0, int64_t k1, double step, const ComposeConfig& cfg);

/** edit._pct, edit._lean */
double pctFactor (double x, const ComposeConfig& cfg) noexcept;
struct Lean
{
    double rec = 0.0, left = 0.0;
};
Lean lean (const NoteEdit& e, const Note& nt, const ComposeConfig& cfg) noexcept;
/** edit._pinned_centre */
double pinnedCentre (const NoteEdit& e, const Note& nt, const Decomp& d, const ComposeConfig& cfg) noexcept;

/** edit._Join */
struct Join
{
    Decomp* da = nullptr;
    Decomp* db = nullptr;
    double b = 0.0;
    int64_t kb = 0, z0 = 0, z1 = 0;
    double Pa = 0.0, Pb = 0.0, change = 0.0;
};

/** The blend at a separation (edit._transition): over the grid points [first, end), from its first to its last voiced
    point: w = how far the change from the note before to the note after has gone, change = the reshaped automatic
    transition (empty = the Python's None); values at the voiced points, 0 elsewhere. */
struct Zone
{
    int64_t first = 0, end = 0;
    std::vector<double> w, change;
};

/** edit._Decomposer: the automatic curve f^A = c + shift^A and the decompositions of a take's notes, each made when it
    is first asked for. Everything passed in is referred to and must outlive it. */
class Decomposer
{
public:
    Decomposer (const AutomaticLayers& layers, const double* shiftA, const FieldRef& sigmaP, const FieldRef& D,
                const std::vector<Note>& notes, const TakeEdits& edits, const Binding& bind, const ComposeConfig& cfg,
                const SegConfig& segCfg, DecompCache* cache);

    /** Other values of the pins of the same edits (their spans, strengths and boundaries unchanged): the
        decompositions stay. */
    void setEdits (const TakeEdits& edits, const Binding& bind);

    const NoteEdit* edit (int64_t ni) const noexcept { return edit_[(size_t) ni]; }
    /** _Decomposer.note / whole: nullptr = None. */
    Decomp* note (int64_t ni);
    Decomp* whole (int64_t ni);
    /** _Decomposer.about: (P^A, P^c). */
    std::pair<double, double> about (int64_t ni);
    /** _Decomposer.level: false = None. */
    bool hasLevel (int64_t ni) { return level (ni).set; }
    /** _Decomposer.lift at one grid point. */
    double lift (int64_t ni, int64_t k) { return liftOf (level (ni), k); }
    bool levelled (int64_t ni);
    /** _Decomposer.join: false = None. moves: per note, 0 without one. */
    bool join (int64_t i, const std::vector<double>& moves, Join& out);
    /** edit._pitch_move: (move, aside) of a note with an edit and a decomposition. */
    std::pair<double, double> pitchMove (int64_t ni);
    /** edit._transition: false = None. */
    bool transition (const Join& j, double kp, Zone& out);
    /** edit.speed_applies with the moves of all the edited notes (pitchMove). */
    bool speedApplies (int64_t i, const std::vector<double>& moves);
    /** edit.start_percents of note ni on _Decomposer.curve. */
    void startPercents (int64_t ni, const NoteEdit* e, double& driftPct, double& vibratoPct);
    /** f^A at a grid point. */
    double fA (int64_t k) const noexcept { return layers.c[(size_t) k] + shiftA[k]; }

    const AutomaticLayers& layers;
    const double* const shiftA;
    const std::vector<Note>& notes;
    const ComposeConfig& cfg;
    const SegConfig& segCfg;
    const std::vector<SungNote> sung;

private:
    struct Level
    {
        bool made = false, set = false;
        double top = 0.0, L = 0.0;
    };
    struct Slot
    {
        bool made = false;
        std::unique_ptr<Decomp> d;
    };
    const Level& level (int64_t ni);
    double liftOf (const Level& l, int64_t k) const noexcept;
    /** The automatic shift at full strength (_unit) at a grid point. */
    double unit (int64_t k) const noexcept
    {
        return planner::composeShift (layers.slow[(size_t) k], layers.fast[(size_t) k], 1.0, D.at ((size_t) k),
                                      layers.config.snapCents);
    }
    Decomp* made (Slot& slot, double t0, double t1, int64_t ni);
    double standsOut (const Join& j);
    bool zoneBlend (const Join& j, double q, int64_t& g0, std::vector<double>& W) const;
    void voicedAround (const Join& j, int64_t nz, std::vector<int64_t>& kk) const;
    bool progress (double P0, double P1, const std::vector<int64_t>& kk, std::vector<double>& p) const;
    bool reshaped (const Join& j, double q, const std::vector<int64_t>& KK, const std::vector<double>& tq,
                   std::vector<double>& change) const;

    const FieldRef sigmaP, D;
    DecompCache own;                    // when the caller has none
    DecompCache* const cache;
    DecompScratch scratch;
    std::vector<const NoteEdit*> edit_;
    std::vector<Slot> note_, whole_;    // whole_ and level_ by the first note of the note as sung
    std::vector<Level> level_;
};

/** edit._voice_beside_notes on delta in place. */
void voiceBesideNotes (double* delta, const Mask& voiced, const std::vector<Note>& notes, double step,
                       const ComposeConfig& cfg);

/** edit.compose_pitch up to the curve: what a set of pitch pins and transition speeds makes of the notes. */
class PitchComposer
{
public:
    explicit PitchComposer (Decomposer& decomposer) : dec (decomposer) {}

    /** Steps 2 to 5 for the bound edits. False: no pitch pin and no transition speed (the shift is shift^A; noTransition
        is filled all the same). */
    bool solve (const std::vector<std::pair<int64_t, int64_t>>& pairs, const TakeEdits& edits);
    /** Adds the levels and the shapes of the notes at the grid points [a, b) to level[k - a] and shape[k - a] (shape:
        only at voiced points and only when hasShape; level: at unvoiced ones any finite value). */
    void addTo (int64_t a, int64_t b, double* level, double* shape);
    /** What the shapes add to the centre of note ni (info['shape_centres'], 0 = not there). shape: over the take or at
        least over the note, starting at the grid point a. */
    double shapeCentre (int64_t ni, const double* shape, int64_t a);
    /** The notes that shapeCentre can say something of, ascending. */
    std::vector<int64_t> shapeNotes() const;
    bool hasShape() const noexcept { return anyShape; }

    Decomposer& dec;
    std::vector<int64_t> edited;                        // moves' keys, ascending
    std::vector<double> moves, aside, levels;           // per note (0 without one)
    std::vector<uint8_t> moved;                         // per note: in moves
    std::vector<int64_t> lifted;
    std::vector<std::pair<int64_t, double>> missing, noTransition;
    std::vector<std::array<int64_t, 3>> zones, kappaZones;

private:
    bool hasZone (int64_t i) const noexcept { return i >= 0 && i < (int64_t) zone.size() && zone[(size_t) i].end > 0; }
    /** share (ni, ...) at the grid points [a, b) into x[k - a]; it is 0 outside [lo, hi), where x is not written. */
    void share (int64_t ni, int64_t a, int64_t b, double* x, int64_t& lo, int64_t& hi) const;
    /** The centre of what note n's level (its lift, with lift) gives to the points of a note. */
    double shareCentre (const Decomp& d, int64_t n, bool lift);
    void shapeOf (int64_t ni, const NoteEdit& e, const Decomp& d);

    std::vector<Zone> zone;                             // per separation; end = 0: none
    std::vector<int64_t> firstK;                        // first_k
    std::vector<std::vector<double>> shapes;            // per note over [s0, s1) (empty: None)
    std::vector<int64_t> reshaped;                      // the separations whose zone has a change, ascending
    std::vector<double> buf;
    bool anyShape = false;
};

/** edit.compose_pitch in a workspace: shift receives shift^A first (from the automatic plan where the fields are the
    knobs, bit for bit), then the final shift. info: centreMissing and noTransition always, the rest with infoArrays. */
void composePitchInto (const AutomaticLayers& layers, const FieldRef& sigmaP, const FieldRef& D,
                       const std::vector<Note>& notes, const Binding& bind, const TakeEdits& edits,
                       const ComposeConfig& cfg, const SegConfig& segCfg, std::vector<double>& shift,
                       std::vector<double>* shiftAOut, PitchInfo& info, bool infoArrays, ComposeWorkspace& ws,
                       const double* planShift);

/** What the editor shows of a note's pitch, from the composition that makes the curve (core/engine describeNotes; not one
    function of edit.py). */
struct NotePitch
{
    double centre = kNaN;               // the published centre of the final curve, without what the shapes add to it
                                        // (info['shape_centres']): the pin where it is met; NaN without a pitch
    double autoCentre = kNaN;           // that of the automatic curve (_Decomp.auto)
    double driftStart = 100.0, vibratoStart = 100.0;    // edit.start_percents on _Decomposer.curve
    bool speedApplies = false;          // edit.speed_applies
};
/** Per note. shift: the final shift composed from these edits (layers.n values). edits: canonical. */
std::vector<NotePitch> describePitch (const AutomaticLayers& layers, const FieldRef& sigmaP, const FieldRef& D,
                                      const double* shift, const std::vector<Note>& notes, const Binding& bind,
                                      const TakeEdits& edits, const ComposeConfig& cfg, const SegConfig& segCfg);

} // namespace nazori::edit::detail
