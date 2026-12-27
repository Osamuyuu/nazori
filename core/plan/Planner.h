// The plan: strength semantics (DESIGN.md section 5). C++ port of proto/nazori/plan.py (build_plan with every
// PlanConfig option) and of common.validate_params / common.Params; the module docstring of plan.py describes every
// rule, and each function in Planner.cpp / PlannerParts.cpp names the Python function it mirrors.
//
//   buildPlan (ref, tgt, alignment, params, offset, config, refOctave, tgtOctave, out)   mirrors plan.build_plan (...)
//   validateParams (params, issues)                                                      mirrors common.validate_params
//   composeShift (slow, fast, sigmaP, D, snap)                                           mirrors plan.compose_shift
//
// Everything is evaluated on the alignment's 1 ms grid of TARGET input time, t_k = k * step, k = 0 .. N - 1.
// Units as in the Python: seconds, MIDI cents (NaN = unvoiced), frame k of a hop-h grid centred at k * h.
//
// Namespace nazori::planner (not nazori::plan: the Engine API has a function nazori::plan and a struct nazori::Plan).
//
// Parity (tools/parity/check_plan.py, docs/port_plan.md): the same arithmetic in the same order as the Python
// (numpy element-wise expressions, numba kernels, Python's sequential sum (CPython 3.11), np.median, np.interp,
// floor (x + 0.5) roundings), so with identical inputs every decision is the Python's. Not bit for bit by
// construction: np.tanh in the max-shift limiter (numpy's own SIMD tanh, not the C runtime's), np.power (x, 3) in the
// dead-zone knee (the OS's pow, this build links the static UCRT's) and, only with lp_kind "hann", np.convolve (numpy
// calls OpenBLAS ddot); docs/port_plan.md has the measured differences.
//
// No exception leaves this module except std::bad_alloc; invalid arguments make buildPlan return false with a message
// (where the Python raises, and for inputs the Python would turn into NaN plans).
#pragma once

#include "../dsp/Common.h"   // first: the port's floating-point model (no contraction) for the whole translation unit

#include <atomic>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nazori::edit
{
    struct AutomaticLayers;   // core/edit/EditTypes.h: the planner's unit-strength layers (PlanOptions::layers)
}

namespace nazori::planner
{

//==============================================================================
/** plan.PlanConfig: every field with the Python default (the Python name in the comment). */
struct PlanConfig
{
    enum class LpKind : uint8_t { hann = 0, box = 1, level = 2 };

    // slow part of r - c (DESIGN 5)
    LpKind lpKind = LpKind::level;       // lp_kind: "level" (pitch_level) | the plain averages "hann" and "box"
    double lpWindowS = 0.450;            // lp_window_s: window of the plain averages; also the editor's split of a note
                                         //   into centre, drift and modulation (edit._decompose)
    double holdGapS = 0.080;             // hold_gap_s
    double rampS = 0.060;                // ramp_s
    // pitch spikes
    double minValidRunS = 0.080;         // min_valid_run_s
    double fragmentMarginC = 200.0;      // fragment_margin_c (< 0 = off)
    // onset hold
    double onsetHoldS = 0.080;           // onset_hold_s (0 = off)
    // confidence weighting and take-level gate
    /** Since 1.1.0 every phrase is corrected in full, however sure the match is (W (c) = 1 for every c >= 0: conf_lo -1,
        conf_hi 0; no take is left alone for a small matched share: gate_share 0), and the aligner gives every phrase that
        has any evidence its own path (align::AlignConfig::rigidConf -1). Before, W rose from 0 at 0.4 to 1 at 0.7 and a
        take below 0.15 kept its original. Measured on 610 pairs of real takes of one line (another take, singer, sex, or
        the line spoken): where the confidence was 0.1 to 0.4 the phrase's own path was right for 97 % of the sound, the
        move with its neighbours that replaced it for 21 %; below 0.1 for 59 and 21 %. */
    double confLo = -1.0;                // conf_lo: W (c) = 0 at or below it
    double confHi = 0.0;                 // conf_hi
    double gateShare = 0.0;              // gate_share
    double neighbourFadeS = 1.5;         // neighbour_fade_s: a weak phrase takes its trusted neighbours' shift with an
                                         //   influence that falls to 0 at this distance
    /** reweight_timing (plan.py's module docstring and PlanConfig, Iteration 2b): the confidence weights the timing in
        one place only, this W (c) blend of d_w towards the trusted neighbours' line. The aligner no longer weights:
        tau follows each phrase's own path above AlignConfig::rigidConf (= confLo) and moves the phrase rigidly at or
        below it, where W (c) = 0. false = tau as align gives it. confLo and AlignConfig::rigidConf change together.
        (With today's confLo every W is 1 and d_w is d.) */
    bool reweightTiming = true;          // reweight_timing
    double kTrustedConf = 0.7;           // k_trusted_conf
    double phraseMergeGapS = 0.15;       // phrase_merge_gap_s
    double phraseMinS = 0.05;            // phrase_min_s
    // strength law
    double tolKnee = 0.5;                // tol_knee
    double limiterKnee = 0.6;            // limiter_knee
    // edges
    bool edgePin = true;                 // edge_pin
    double edgeGuardS = 0.010;           // edge_guard_s
    double edgeMinRampS = 0.010;         // edge_min_ramp_s
    double edgeMinSlope = 0.05;          // edge_min_slope
    double edgeMaxSlope = 20.0;          // edge_max_slope
    double edgeFadeS = 0.008;            // edge_fade_s
    double holdSlope = 0.8;              // hold_slope: sound that catches up from a held edge (PlanOptions::holdHead)
    // octave folds, gross gate, octave-error guard
    bool octaveFold = true;              // octave_fold
    double grossGateC = 900.0;           // gross_gate_c (< 0 = off)
    double grossGateWindowS = 0.100;     // gross_gate_window_s
    double octaveErrWindowS = 0.100;     // octave_err_window_s
    double octaveErrStrideS = 0.005;     // octave_err_stride_s
    double octaveErrCents = 600.0;       // octave_err_cents
    // octave between the takes
    int64_t minKFrames = 300;            // min_k_frames
    double kBorderC = 900.0;             // k_border_c: a median interval from here on is an octave
    bool slopeClamp = true;              // slope_clamp
    double monotoneMinSlope = 0.02;      // monotone_min_slope
    double snapTimeS = 1e-6;             // snap_time_s
    double snapCents = 0.01;             // snap_cents

    /** Every field as (Python name, value): bools 0 / 1, lp_kind 0 hann, 1 box, 2 level. */
    std::vector<std::pair<std::string, double>> fields() const;
    /** Sets the field with this Python name (lp_kind as its number). False (and *error) for an unknown name or a
        value the field cannot hold (non-integral for an integer field, a bool that is not 0 / 1, an unknown kind). */
    bool set (const std::string& pythonName, double value, std::string* error = nullptr);
    /** The values buildPlan accepts: every value finite, the durations (Python names ending in _s) in [0, 1e6] s,
        neighbour_fade_s above 0 (the Python divides by it), conf_lo < conf_hi, limiter_knee in [0, 1), min_k_frames in
        [0, 1e9], monotone_min_slope and the edge slopes positive with edge_min_slope <= edge_max_slope. (The Python
        accepts anything and raises or returns NaN plans for most values outside these; the defaults and every override
        check_plan.py uses are inside.) */
    bool valid (std::string* why = nullptr) const;
};

//==============================================================================
/** common.Params (the parameter part the plan reads; DESIGN.md 7). validateParams clamps it as the Python does. */
struct Params
{
    double timingAmount = 1.0;           // timing_amount        s_T, 0..1
    double pitchAmount = 1.0;            // pitch_amount         s_P, 0..1
    double detail = 0.0;                 // detail               D, 0..1
    bool octaveAuto = true;              // octave_auto
    double transposeSemitones = 0.0;     // transpose_semitones  -12..12, integral after validateParams
    bool matchUnisonOnly = false;        // match_unison_only
    double maxShiftMs = 250.0;           // max_shift_ms         20..500
    double timingToleranceMs = 15.0;     // timing_tolerance_ms  0..100
    double pitchToleranceCents = 10.0;   // pitch_tolerance_cents 0..50
    std::string flexibility = "normal";  // flexibility          "narrow" | "normal" | "wide" (other: 'normal')
    bool protect = true;                 // protect
    double fineCents = 0.0;              // fine_cents           -100..100, on top of the corrected take and the transposition
    /** Only for the text of the issues validateParams writes: the Python prints transpose_semitones as it was given,
        an int (12) or a float (12.0); true = given as an integer. */
    bool transposeGivenAsInt = true;

    /** Params.max_pitch_shift_cents: 100 in unison-only mode, else 700. */
    double maxPitchShiftCents() const noexcept { return matchUnisonOnly ? 100.0 : 700.0; }
    /** Params.slope_limits: FLEX_LIMITS of the flexibility, 'normal' for an unknown value. */
    void slopeLimits (double& lo, double& hi) const noexcept;
};

/** common.validate_params: every numeric field clamped to its DESIGN 7 range (NaN -> the default, +-inf and other
    out-of-range values -> the nearest end; transpose rounded half up first), an unknown flexibility -> 'normal'.
    issues (optional) receives the Python's issue strings, character for character (float values printed as Python's
    repr). */
Params validateParams (const Params& p, std::vector<std::string>* issues = nullptr);

/** common.PARAM_RANGES and the Python's text of a value (repr) -- exposed for the parity tool. */
std::string pythonFloatRepr (double x);

/** plan.compose_shift at one grid point: the pitch shift (cents) from the plan's two layers at unit strength
    (PlanResult::shiftSlow, shiftFast), 0 below snapCents (never -0.0). buildPlan calls it with the two knobs, the note
    editor (edit::automaticShift) with their curves: the same arithmetic, so equal strengths give equal bits. */
inline double composeShift (double slow, double fast, double sigmaP, double D, double snapCents) noexcept
{
    const double h = sigmaP * slow + (sigmaP * D) * fast;
    return std::fabs (h) < snapCents ? 0.0 : h;
}

//==============================================================================
// Inputs (non-owning views; the data must outlive the call)

/** An F0 track (common.F0Track): frame k centred at k * hopS; only f0_cents is read. Without frames: no pitch. */
struct F0Input
{
    double hopS = 0.0025;
    const double* f0Cents = nullptr;     // NaN where unvoiced
    size_t size = 0;
};

/** What the plan reads of an Analysis (common.Analysis). For the reference: the F0 track and the duration; for the
    target: the F0 track and the frame classes (features.classes, hop features.hop_s). */
struct TakeInput
{
    F0Input f0;
    double durationS = 0.0;              // Analysis.duration_s (0: numSamples / sampleRate, as build_plan falls back)
    int64_t numSamples = 0;              // Analysis.n_samples
    double sampleRate = 0.0;             // Analysis.sr
    double featureHopS = 0.010;          // features.hop_s
    const int8_t* classes = nullptr;     // features.classes (dsp::FrameClass per frame)
    size_t numFrames = 0;
    /** features.energy (numFrames values): read only for PlanOptions::layers (the composition's note centres). */
    const double* energy = nullptr;
};

/** What the plan reads of an Alignment (common.Alignment). */
struct AlignmentInput
{
    double stepS = 0.001;                // step_s (must be MAP_STEP_S)
    const double* tau = nullptr;         // N values, finite
    size_t size = 0;                     // N
    const double* confidence = nullptr;  // N values (NaN read as 0, +-inf as the largest finite double: np.nan_to_num)
    size_t confidenceSize = 0;           // must equal size (the Python raises otherwise)
    const double* pitchConfidence = nullptr;    // N values: what the pitch correction is weighted by instead (C++ only; null:
                                                // 'confidence')
    double octaveOffsetCents = 0.0;      // octave_offset_cents
    /** debug['rigid_cells'] (one per 1 ms cell); hasRigidCells false = absent (a prior map): the plan then takes the
        target's consonant / breath frames. Used only if it holds at least N - 1 cells (as _grid_rigid). */
    bool hasRigidCells = false;
    const uint8_t* rigidCells = nullptr;
    size_t numRigidCells = 0;
    /** debug['reference_silent']: the aligner found no sound of the reference within reach (tau is the song time). The
        plan is then the identity (PlanState::referenceMismatch). C++ only, false = not consulted. */
    bool referenceSilent = false;
};

/** The reference as it plays after its own edits (C++ only), at the grid points of the target: point k of the target is
    matched to the reference's recording at tau[k]; what the reference sings there now sounds moveS[k] seconds later (< 0:
    earlier) and shiftCents[k] higher. Both arrays of the alignment's size N and finite, or null (not edited).
    What the takes sang decides everything as before: the octave, the notes that are another line, the octave errors (with
    the edited pitch where that is the nearer one). The edit then comes on top of the correction, outside the tolerances and
    limits, so moving a note of the reference by x moves the target's by x. */
struct RefEditInput
{
    const double* moveS = nullptr;
    const double* shiftCents = nullptr;
};

/** What is known when the pitch of a harmony voice is asked for (C++ only; PlanOptions::harmony). */
struct HarmonyQuery
{
    /** Per grid point the reference time that sounds together with it: in a phrase the alignment is sure of tau (its own syllable),
        elsewhere what plays when the point plays. */
    const std::vector<double>& with;
    const std::vector<uint8_t>& matched;     // 1 = in a phrase the alignment is sure of
    bool gated = false;                      // the reference does not reach this take: the timing stays as recorded
};

/** The answer: where governs is not 0 the pitch to follow is 'follow' (cents; NaN = nothing to follow there) in place of the
    reference's + K. 1: its bends are followed too (the detail knob); 2: a line, the singer's own detail stays. Both as long as the
    grid, or both empty: no harmony, and the plan is what it is without the question, bit for bit. */
struct HarmonyFollow
{
    std::vector<double> follow;
    std::vector<uint8_t> governs;
};
using HarmonyAsk = std::function<void (const HarmonyQuery&, HarmonyFollow&)>;

/** A stretch of the target that sings in another octave than the rest of it (C++ only): over the grid points [g0, g1) the
    reference is compared (and drawn) with 'cents' on top of K, a multiple of 1200. */
struct OctaveStretch
{
    int64_t g0 = 0, g1 = 0;
    double cents = 0.0;
};

/** One entry of render.octave_spans (): the fields the plan reads. */
struct OctaveSpan
{
    double t0 = 0.0, t1 = 0.0;           // s, first / last mark of the run (take's own time)
    double periodS = 0.0;                // period_s: the waveform's period there
    double foldCents = 0.0;              // fold_cents: -1200 (half-period marks) or +1200 (double-period marks)
};

/** An event of the reference (an entry of build_plan's ref_events): a span of TARGET time (seconds from the target
    take's start), both ends included; nazori::TimeSpan of a ReferenceExtent (core/Engine.h). */
struct ExtentSpan
{
    double t0 = 0.0, t1 = 0.0;
};

//==============================================================================
// Result

/** debug['state'] (the UI's take-level state). */
enum class PlanState : uint8_t { ok = 0, referenceMismatch = 1, referenceNotCovering = 2, targetSilent = 3 };
/** The Python's strings: "ok", "reference does not match", "reference does not cover the target", "target is silent". */
const char* toString (PlanState) noexcept;

/** One entry of debug['phrases'] (plus the grid range timing_weights works with). */
struct PlanPhrase
{
    int64_t g0 = 0, g1 = 0;              // grid range [g0, g1)
    double conf = 0.0;                   // c_p: max of the confidence over the range
    double weight = 0.0;                 // W (c_p)
    int64_t soundFrames = 0;             // non-silent 10 ms frames of the phrase
    int64_t coveredFrames = 0;           // ... whose song-time position lies on the reference
    double t0 = 0.0;                     // debug t0 = g0 * step
    double t1 = 0.0;                     // debug t1 = (g1 - 1) * step
    double soundS = 0.0;                 // debug sound_s = soundFrames * feature hop
    double coveredS = 0.0;               // debug covered_s = coveredFrames * feature hop
};

/** One side of debug['edges'] (head or tail), present only when pin_edges ran (s_T != 0 and a non-zero map). */
struct EdgeReport
{
    double dispBeforeMs = 0.0;           // disp_before_ms (full-strength map before the pin)
    double silenceS = 0.0;               // silence_s
    bool inSound = false;                // in_sound
    double kappa = 0.0;                  // kappa
    double dispAfterMs = 0.0;            // disp_after_ms (of the final map: s_T and the clamp applied)
    double gapS = 0.0;                   // gap_s: output time at this edge that no target content reaches
    double lostS = 0.0;                  // lost_s: target content moved past this edge
    double heldS = 0.0;                  // held_s: content kept from leaving here (PlanOptions::holdHead / holdTail)
};

/** plan.build_plan's debug dict (scalars always; the per-grid-point arrays only with PlanOptions::debugArrays), plus
    the masks the Python keeps in local variables (for the parity test). */
struct PlanDebug
{
    // ---- parameters, gate
    Params paramsUsed;                   // params_used (validated)
    std::vector<std::string> paramIssues;// param_issues
    double offsetS = 0.0;                // offset_s
    /** ref_extent_s: (-offset, reference duration - offset). With PlanOptions::refExtent: the first start and the last
        end of all its spans. */
    double refExtentLo = 0.0, refExtentHi = 0.0;
    /** C++ only: the disjoint spans the coverage was counted against (PlanOptions::refExtent sorted and merged); 0 =
        the single interval above. */
    int64_t nRefExtentSpans = 0;
    PlanState state = PlanState::ok;     // state
    /** C++ only: the reference does not match or reach the take, and its harmony notes were corrected all the same: state is ok, the
        timing the recording's. */
    bool pitchOnly = false;
    double matchedShare = 0.0;           // matched_share
    /** C++ only, for the display: how sure the match is, the covered sound's mean of smoothstep ((c_p - 0.4) / 0.3): what
        matched_share was while the confidence weighted the correction. */
    double agreement = 0.0;
    double coveredShare = 0.0;           // covered_share
    int64_t nSoundFrames = 0;            // sound frames over all phrases (timing_weights' tot)
    int64_t nCoveredFrames = 0;          // ... on the reference's extent (covered)
    std::vector<PlanPhrase> phrases;     // phrases (n_phrases = size)
    // ---- timing
    int64_t nMonotoneRepairs = 0;        // n_monotone_repairs
    int64_t nSlopeClamped = 0;           // n_slope_clamped
    int64_t nWeightFlattened = 0;        // n_weight_flattened
    int64_t limitedPoints = 0;           // limited_points
    bool holdHead = false, holdTail = false;   // hold_edges
    bool edgesPresent = false;           // debug['edges'] non-empty
    EdgeReport head, tail;               // edges['head'], edges['tail']
    // ---- pitch
    double K = 0.0;                      // K_cents
    double kOctave = 0.0;                // K_octave_cents
    std::string kSource;                 // K_source
    /** C++ only: seconds of the compared (voiced in both takes) sound by the octave the target sings it in, against the
        reference: below, the same, above (K's octave + the stretches'). */
    double octaveBelowS = 0.0, octaveSameS = 0.0, octaveAboveS = 0.0;
    double transposeOnTopCents = 0.0;    // transpose_on_top_cents: the transposition where it is no key difference
    int64_t nBoth = 0, nTrusted = 0, nOctaveErr = 0, nGrossGated = 0, nValid = 0;
    int64_t nOctaveFoldedTgt = 0, nOctaveFoldedRef = 0;
    int64_t nShortRunPoints = 0, nRestPoints = 0, nFragmentPoints = 0, nIntentional = 0, nOk = 0, nOnsetHolds = 0;
    std::string rigidSource;             // rigid_source

    // ---- per grid point (PlanOptions::debugArrays), Python names
    std::vector<double> weightTiming;    // weight_timing (W_g)
    std::vector<double> dWanted;         // d_wanted
    std::vector<double> dWeighted;       // d_weighted
    std::vector<double> dRigid;          // d_rigid
    std::vector<double> gLimited;        // g_limited
    std::vector<double> cTgt;            // c_tgt (after the folds)
    std::vector<double> rRef;            // r_ref (r0 + K, after the folds)
    std::vector<double> ds;              // ds: the slow part of r - c (NaN off the valid points)
    std::vector<double> weightPitch;     // weight_pitch
    std::vector<uint8_t> ok;             // ok
    // locals of build_plan, kept for the parity test (same names as the Python variables)
    std::vector<double> gFull;           // g_full after the pins / clamp (before s_T)
    std::vector<uint8_t> both, trusted;  // both, trusted
    std::vector<uint8_t> foldT, foldR;   // use_t, use_r (the folds applied)
    std::vector<uint8_t> octErr;         // oct_err (grown, & both)
    std::vector<uint8_t> gross;          // gross (grown, & valid0)
    std::vector<double> grossMedian;     // em: running median of e over valid0 (NaN outside)
    std::vector<uint8_t> valid0;         // valid0 after the gross gate
    std::vector<uint8_t> validShort;     // valid1 (drop_short_runs)
    std::vector<uint8_t> validRest;      // valid after drop_rejected_rests
    std::vector<uint8_t> valid;          // valid after drop_inconsistent_fragments
    std::vector<uint8_t> far;            // far: valid points whose slow part is beyond the largest pitch shift
    std::vector<uint8_t> other;          // other_notes (ok, far, voiced_t) (zeros when gated)
    std::vector<uint8_t> on;             // on: the points hold_voiced defines the slow layer at (zeros when gated)
};

/** plan.build_plan's result (common.Plan): both curves on the alignment's grid of target input time. */
struct PlanResult
{
    double stepS = 0.001;                // step_s
    std::vector<double> outTime;         // out_time: strictly increasing
    std::vector<double> shiftCents;      // shift_cents (0 = none)
    std::vector<uint8_t> rigid;          // rigid
    double edgeFadeS = 0.0;              // edge_fade_s
    /** The pitch shift's two layers at unit strength (debug['shift_slow'], debug['shift_fast']): confidence weight, gap
        rule and onset hold are in both, a transposition on top in the slow one; both 0 when gated.
        shiftCents[k] = composeShift (shiftSlow[k], shiftFast[k], pitchAmount, detail, snap_cents). */
    std::vector<double> shiftSlow, shiftFast;
    /** PlanOptions::octavePerStretch: the stretches in another octave than the rest (sorted, disjoint; usually none). */
    std::vector<OctaveStretch> octaveStretches;
    /** C++ only, for the display: where the plan took the target's / the reference's track to be an octave off (sorted,
        disjoint; foldStretches, PlannerParts.h), and what puts it right there (-1200 or +1200 c). */
    std::vector<OctaveStretch> targetFolds, referenceFolds;
    PlanDebug debug;
    /** The automatic layers at unit strength (DESIGN_edit.md 7.2; edit.automatic_layers of this plan): made only with
        PlanOptions::layers, null otherwise. Shared, immutable once returned. */
    std::shared_ptr<edit::AutomaticLayers> layers;

    /** common.Plan.is_identity: shift 0 everywhere and out_time == k * step bit for bit. */
    bool isIdentity() const noexcept;
};

struct PlanOptions
{
    /** Fill the per-grid-point debug arrays (parity, UI diagnostics). The engine can turn them off: for a 3-hour take
        each costs 86 MB. The scalars and the result never depend on it. */
    bool debugArrays = true;

    /** build_plan's ref_events: the reference's events in TARGET time, for a reference assembled from several events (the
        engine's ReferenceExtent, core/Engine.h, DESIGN.md 5). Empty (the default) = None: the reference take is one
        event, the interval ref_extent_s = (-offset, reference duration - offset).
        Not empty: the take-level gate counts a sound frame as covered (timing_weights' cov, so PlanPhrase::
        coveredFrames, nCoveredFrames, coveredShare, the weighted share and the state) iff its time k * feature hop
        lies in one of these spans, t0 <= t <= t1 with both ends included; the reference take's own duration and the
        offset are then not consulted. Nothing else of the plan reads them.
        The spans may come in any order, overlap or touch; they are sorted and merged here (the Python tests every
        frame against every span: the same frames). A span that can hold no time (a NaN bound, or t0 > t1) covers
        nothing; with only such spans no frame is covered (state referenceNotCovering for a take with sound), which is
        also how the Python's empty list, not None, is written here. The engine validates the extent before
        (ReferenceExtent::check: finite bounds, t0 <= t1, at most 65,536 spans); buildPlan itself refuses nothing. */
    std::vector<ExtentSpan> refExtent;

    /** build_plan's hold_edges = (holdHead, holdTail): the sound may not leave the take at its start / end. Where the map
        would move content past such an edge, it starts (ends) exactly there and catches up inside the take (hold_sound,
        after the slope clamp); EdgeReport::heldS says how much was kept. For every edge beyond which no other event
        goes on with the same recording. */
    bool holdHead = false, holdTail = false;

    /** Also make PlanResult::layers (the note editor's automatic layers at unit strength, DESIGN_edit.md 7.2), exactly
        as edit.automatic_layers / edit._unit_g_full take them from build_plan's intermediates: g_full (snap, pin_edges,
        snap, slope_clamp, hold_sound whatever s_T is), the slope bounds, rigid steps, step classes, shift_slow /
        shift_fast, W, ok, c, r, the target's energy and classes (TakeInput::energy is then required). The plan itself
        (every output and debug value) is the same with this on or off. buildPlan returns false where
        edit.automatic_layers raises (a target without frames; the edge pin of a one-point alignment at s_T = 0). About
        70 bytes per grid point. */
    bool layers = false;

    /** Find the octave stretch by stretch (octaveStretches, PlannerParts.h), not only one for the take: a line sung partly
        an octave below the reference is corrected in the octave it was sung in. Only with Params::octaveAuto. false: the
        Python's one K. The plan is the same bit for bit where no stretch is found. */
    bool octavePerStretch = false;

    /** The reference's own edits (see RefEditInput). */
    RefEditInput refEdit;

    /** For a harmony voice (C++ only, docs/harmony.md): asked once, when the timing is known. The governed points follow the pitch it
        gives (which has the reference's edits in it): they do not count for K and the octaves, the transposition comes on top of
        them, and they are corrected also where the reference does not reach the take at all (PlanDebug::pitchOnly). */
    HarmonyAsk harmony;
};

/** plan.build_plan (ref, tgt, alignment, params, tgt_offset_in_ref_s=offset, config=cfg, ref_octave, tgt_octave).
    refOctave / tgtOctave: render.octave_spans () of each take (nullptr or empty = none known).
    cancel (optional) is polled between the steps (false, "plan: cancelled").
    Returns false with a message (out left empty) wherever the Python raises: alignment step more than 1e-15 from
    MAP_STEP_S or NaN, empty or non-finite tau, confidence of another length, an F0 hop so short that 1 s holds infinitely
    many frames (drop_isolated: OverflowError), an octave span whose period makes math.log2 (1 / (P * 440)) see 0 while
    the folds run (ValueError), the edge pin of a one-point alignment over a one-step ramp (IndexError), out_time not
    increasing after the repair (AssertionError; cannot happen for finite input), a median interval for K that is not
    finite with octave_auto on (math.floor: OverflowError, ValueError), a target F0 hop of 2^63 grid steps or more
    (about 9.2e15 s) when the octave-error guard or the gross gate has flags to grow (math.ceil (inf): OverflowError;
    an index beyond int64 in np.add.at: IndexError). Also (where the Python returns a plan of no use): a config outside
    PlanConfig::valid, a target feature hop below half a grid step or not finite, an F0 hop that is not finite and
    positive, missing arrays. A non-finite offset is accepted as in the Python (the take is then gated: no sound on
    the reference's extent). docs/port_plan.md section 4 lists every case. May throw std::bad_alloc. */
bool buildPlan (const TakeInput& ref, const TakeInput& tgt, const AlignmentInput& alignment, const Params& params,
                double tgtOffsetInRefS, const PlanConfig& config, const std::vector<OctaveSpan>* refOctave,
                const std::vector<OctaveSpan>* tgtOctave, PlanResult& out, std::string* error = nullptr,
                const PlanOptions& options = {}, const std::atomic<bool>* cancel = nullptr);

} // namespace nazori::planner
