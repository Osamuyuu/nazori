// The helper functions of plan.py, one C++ function per Python function (namespace nazori::planner::detail, not API):
// used by Planner.cpp and, for kernel-level parity checks, by tools/dump_plan.cpp. Arrays are std::vector<double> for
// float64 and std::vector<uint8_t> (0 / 1) for bool masks; index ranges are [a, b) as int64.
#pragma once

#include "Planner.h"

#include <cstdint>
#include <utility>
#include <vector>

namespace nazori::planner::detail
{

using Mask = std::vector<uint8_t>;
using Runs = std::vector<std::pair<int64_t, int64_t>>;

// ---- Python scalar semantics
/** Python min (a, b) / max (a, b) of two floats: the first argument unless the second compares smaller / larger
    (so a NaN second argument never wins, a NaN first argument always stays). */
inline double pyMin (double a, double b) noexcept { return (b < a) ? b : a; }
inline double pyMax (double a, double b) noexcept { return (b > a) ? b : a; }
/** plan._iround: int (math.floor (float (x) + 0.5)) (x finite and within int64). */
int64_t iround (double x) noexcept;
/** np.sign for float64: 1, -1, 0 (also for -0.0), NaN for NaN. */
inline double npSign (double x) noexcept { return x > 0.0 ? 1.0 : (x < 0.0 ? -1.0 : (x == 0.0 ? 0.0 : x)); }
/** np.nan_to_num (x): NaN -> 0, +-inf -> +-DBL_MAX. */
double nanToNum (double x) noexcept;

// ---- curve helpers
/** plan.conf_weight (scalar): smoothstep ((c - lo) / (hi - lo)) of nan_to_num (c). */
double confWeight (double c, double lo, double hi) noexcept;
/** plan.deadzone_knee (x, tol, knee) element-wise into y (may alias x). */
void deadzoneKnee (const double* x, size_t n, double tol, double knee, double* y);
/** plan.soft_limit (x, m, knee) element-wise into y (may alias x). */
void softLimit (const double* x, size_t n, double m, double knee, double* y);
/** plan.true_runs: [(a, b)) of the runs of non-zero mask values. */
Runs trueRuns (const uint8_t* mask, size_t n);
/** plan.n_window: odd number of grid points of a centred window (round half up, +1 if even). */
int64_t nWindow (double windowS, double stepS) noexcept;

// ---- smoothers (NaN outside the runs of valid)
/** plan.box_per_run: centred moving average of n points per run (running sums, np.cumsum order). Bit for bit. */
std::vector<double> boxPerRun (const double* x, const Mask& valid, int64_t n);
/** plan.hann_weights (n): 0.5 - 0.5 cos (2 pi (j + 1) / (n + 1)). Bit for bit. */
std::vector<double> hannWeights (int64_t n);
/** plan.hann_per_run: Hann-weighted average of n points per run, weights truncated and renormalised at the run
    edges. numpy computes both convolutions with OpenBLAS ddot; here two outputs per SSE2 register, each summed over
    the window in index order: within a few ulp of the terms' magnitude, not bit for bit. */
std::vector<double> hannPerRun (const double* x, const Mask& valid, int64_t n);
/** plan._median_per_run / median_per_run: running median over 2 half + 1 points per run, truncated at the run edges
    (x is where (valid, x, 0)). A sorted window updated by one insertion and one removal per point (binary search,
    NaN ordered last as np.sort does): the same order statistics as sorting every window, bit for bit. */
std::vector<double> medianPerRun (const double* x, const Mask& valid, int64_t n);
/** plan.lp_per_run (x already where (valid, x, 0)): lp_kind "hann" or "box"; the window uses n_window's default step
    MAP_STEP_S. */
std::vector<double> lpPerRun (const double* x, const Mask& valid, const PlanConfig& cfg);

// ---- level of r - c
/** plan.pitch_level / _level_run / _vibrato_windows (numba): the slow part of r - c per voiced run of the target, ds NaN
    off the valid points, far = the valid points whose level is beyond maxC. The running medians use one sorted window
    per pass (as medianPerRun), the vibrato correlations eight lags per pass, each lag its own chain of additions in
    sample order, the average's cosines one table per window length: the same values, bit for bit. */
void pitchLevel (const std::vector<double>& r, const std::vector<double>& c, const Mask& valid, const Mask& voiced,
                 double maxC, std::vector<double>& ds, Mask& far);
/** plan.slow_difference: pitchLevel, or the difference of two plain averages. */
void slowDifference (const std::vector<double>& r, const std::vector<double>& c, const Mask& valid, const Mask& voiced,
                     double maxC, const PlanConfig& cfg, std::vector<double>& ds, Mask& far);

// ---- which points count
/** plan.octave_offset: whole octaves in an interval (cents; finite). */
double octaveOffset (double intervalC, double borderC) noexcept;
/** (C++ only) The octave the target sings in, stretch by stretch, on top of K: over the points where both takes have a
    pitch ('both'), e = r - c after K. foldT / foldR: the change a known octave fold of the target's / reference's track
    would make at each point (0 = none; empty = no folds known), of which the best counts. A dynamic program over 10 ms
    points chooses among -2400 .. 2400: |e + s| plus 600 c per octave away from K (so an octave counts from 900 c on, as
    for K), and a price for every change of octave: that of 0.15 s of a note 600 c off inside a voice, a third of it across
    a pause of 0.1 s or more. Empty: everywhere K. */
std::vector<OctaveStretch> octaveStretches (const std::vector<double>& c, const std::vector<double>& r0, double Km,
                                            const std::vector<double>& foldT, const std::vector<double>& foldR,
                                            const Mask& both, double stepS);
/** (C++ only) Where a known octave fold holds: change[k] = what it would do to point k (0 = nothing). A point the plan compared
    (compared) as it took it (used); another one as the last one compared in the same run, else as the first one, and a run in
    which nothing was compared is folded, as the notes are. */
std::vector<OctaveStretch> foldStretches (const std::vector<double>& change, const Mask& used, const Mask& compared);
/** plan.drop_isolated: true (and the track in out) where isolated voiced fragments were taken out; false = the track as
    it is (out untouched). hopS finite and positive, 1 / hopS finite. */
bool dropIsolated (const F0Input& f0, std::vector<double>& out);
/** plan.drop_rejected_rests: valid without what is left of the voiced runs that were mostly rejected. */
Mask dropRejectedRests (const Mask& valid, const Mask& rejected, const Mask& voiced, int64_t nMin);
/** plan.drop_short_runs (mask, n_min, container); container nullptr = None. */
Mask dropShortRuns (const Mask& mask, int64_t nMin, const Mask* container);
/** plan.drop_inconsistent_fragments: returns the new valid and the number of grid points dropped. */
Mask dropInconsistentFragments (const Mask& valid, const Mask& container, const std::vector<double>& ds,
                                const std::vector<double>& c, double marginC, int64_t& nDropped);
/** plan.fill_gaps (shift, valid, hold_gap_s, ramp_s, step). */
std::vector<double> fillGaps (const std::vector<double>& shift, const Mask& valid, double holdGapS, double rampS,
                              double stepS);
/** plan.other_notes: the points of the target's voiced runs where it sings another note on purpose. */
Mask otherNotes (const Mask& ok, const Mask& far, const Mask& voiced, double stepS);
/** plan.hold_voiced: y (given at the ok points) on every point of the voiced runs, and the points it is defined at. */
std::vector<double> holdVoiced (const std::vector<double>& y, const Mask& ok, const Mask& voiced, double holdGapS,
                                double stepS, Mask& on);
/** plan.onset_hold: returns the number of runs held. */
int64_t onsetHold (std::vector<double>& shift, const Mask& voiced, int64_t nHold);
/** plan._octave_err_flags (numba): ok points whose e differs by more than thr from the median of e over the ok
    points i - half .. i + half sampled every stride points. Per residue class of i modulo stride one sorted window,
    shifted by one sample per step: the same medians as sorting each window, bit for bit. */
Mask octaveErrFlags (const std::vector<double>& e, const Mask& ok, int64_t half, int64_t stride, double thr);
/** The grow step of build_plan (np.add.at difference array): every flagged k marks [k - gw, k + gw] (clipped), then
    & within. gw >= 0; k + gw + 1 wraps in int64 as numpy's does (a growth within N of 2^63 grid steps). */
Mask growMask (const Mask& flags, int64_t gw, const Mask& within);

// ---- timing
/** plan.phrases_from_classes: [(a, b)) of frames. */
Runs phrasesFromClasses (const int8_t* classes, size_t n, double hopS, double mergeGapS, double minS);
/** The reference's events (plan.timing_weights' ref_events, PlanOptions::refExtent) sorted and merged: one search per
    frame in place of the Python's test against every event, the same frames. */
struct ExtentUnion
{
    std::vector<double> lo, hi;          // disjoint, increasing: lo[i] <= hi[i] < lo[i + 1]

    /** Spans in any order, overlapping or touching; a span that holds no time (NaN bound, t0 > t1) is dropped. */
    static ExtentUnion make (const std::vector<ExtentSpan>& spans);
    /** t0 <= t <= t1 for one of the spans. */
    bool contains (double t) const noexcept;
    size_t size() const noexcept { return lo.size(); }
};

/** plan.timing_weights: W_g per grid point, phrases, share, sound and covered frames. hasExtent false = ref_extent_s
    None; spans (nullptr = None) = ref_events, in place of the interval (extentLo, extentHi). */
void timingWeights (const std::vector<double>& conf, const int8_t* classes, size_t numFrames, double featHopS,
                    const PlanConfig& cfg, bool hasExtent, double extentLo, double extentHi, double stepS,
                    std::vector<double>& W, std::vector<PlanPhrase>& phrases, double& share, int64_t& nSound,
                    int64_t& nCovered, const ExtentUnion* spans = nullptr);
/** plan.weighted_displacement (d, W, step, min_slope, phrases, fade_s): d_w, d_rig and the number of flattened runs. */
void weightedDisplacement (const std::vector<double>& d, const std::vector<double>& W, double stepS, double minSlope,
                           const std::vector<PlanPhrase>& phrases, double fadeS, std::vector<double>& dW,
                           std::vector<double>& dRig, int64_t& nFlat);
/** plan.pin_edges: pins disp in place, fills the two reports. False only where the Python raises (an alignment of a
    single grid point with a non-zero displacement: IndexError in the Python). */
bool pinEdges (std::vector<double>& disp, const int8_t* classes, size_t numFrames, double featHopS, double stepS,
               const PlanConfig& cfg, EdgeReport& head, EdgeReport& tail);
/** The feature frame nearest to grid point g, np.clip ((2 g + R) // (2 R), 0, frames - 1) with R = _iround (hop /
    MAP_STEP_S) >= 1, for points asked in increasing order (a count instead of a division each). */
class NearestFrame
{
public:
    NearestFrame (double featHopS, size_t numFrames) noexcept
        : r (iround (featHopS / dsp::kMapStepS)), last ((int64_t) numFrames - 1) {}
    int64_t at (int64_t g) noexcept
    {
        while (fr < last && 2 * g + r >= 2 * r * (fr + 1))
            ++fr;
        return fr;
    }

private:
    int64_t r, last, fr = 0;
};
/** plan.silent_steps: per step of a grid of n points, does it lie in silence (every step without frames). */
Mask silentSteps (const int8_t* classes, size_t numFrames, double featHopS, size_t n);
/** plan.slope_bounds: (lo, hi) per grid step. */
void slopeBounds (const double* tau, size_t n, const Mask& rigid, const int8_t* classes, size_t numFrames,
                  double featHopS, double stepS, double voicedLo, double voicedHi, double silenceLo, double silenceHi,
                  std::vector<double>& lo, std::vector<double>& hi);
/** plan.slope_clamp: u clamped in place; returns the number of grid points changed (0: u untouched). */
int64_t slopeClamp (std::vector<double>& u, const std::vector<double>& lo, const std::vector<double>& hi, double stepS);
/** plan.hold_sound: u held inside the take, 0 .. T, in place, at the edges named; the seconds held back at each (both 0:
    u untouched). */
void holdSound (std::vector<double>& u, const std::vector<double>& lo, const Mask& silent, double stepS, bool atHead,
                bool atTail, double soundSlope, double& head, double& tail);
/** What fullDisplacement did: pin_edges' two reports, the points slope_clamp changed, the seconds held at the edges. */
struct FullDisplacement
{
    EdgeReport head, tail;
    int64_t nClamp = 0;
    double heldHead = 0.0, heldTail = 0.0;
};
/** The steps of build_plan between "g_full = np.where (...)" and "disp = s_T * g_full" (= edit._unit_g_full): pin_edges,
    snap, slope_clamp, hold_sound, on g (the snapped displacement at full strength, some of it not 0) in place. lo, hi:
    slopeBounds. One function for the plan and for its layers. False where pinEdges is. */
bool fullDisplacement (std::vector<double>& g, const std::vector<double>& t, const std::vector<double>& lo,
                       const std::vector<double>& hi, const int8_t* classes, size_t numFrames, double featHopS,
                       double stepS, const PlanConfig& cfg, bool holdHead, bool holdTail, FullDisplacement& info);
/** plan.monotone_repair: u repaired in place; returns the number of grid points changed. */
int64_t monotoneRepair (std::vector<double>& u, double stepS, double minSlope);

// ---- pitch
/** plan._cents_at (F0Track.cents_at with NaN outside [0, last frame time]; NaN for a track without frames). */
double centsAt (const F0Input& f0, double t) noexcept;
/** plan.fold_octave_spans: cents folded in place; returns the number folded. */
int64_t foldOctaveSpans (std::vector<double>& cents, const std::vector<double>& times,
                         const std::vector<OctaveSpan>& spans);
/** plan._grid_rigid: rigid flags per grid point and the source string. */
Mask gridRigid (const AlignmentInput& al, const TakeInput& tgt, size_t n, std::string& source);

} // namespace nazori::planner::detail
