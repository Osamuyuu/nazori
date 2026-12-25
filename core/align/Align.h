// Alignment of a target take to a reference take: banded DTW and the dense time map tau. C++ port of align.py
// (DESIGN.md section 4); the module docstring there describes every step, and each function in Align.cpp /
// AlignKernels.cpp / AlignMap.cpp names the Python function it mirrors. The elastic time map is timemap.py's
// (TimeMap.h).
//
//   align (ref, tgt, offset, method, slopeLo, slopeHi, config, protect, refEvents, context, out)  mirrors align.align
//
// Conventions (as in the Python): target time t in seconds from the target's own start, reference time from the
// reference's start; offset = where the target's start sits on the reference's time axis (song-time prior
// tau (t) = t + offset); tau is dense on a 1 ms grid of target time covering [0, target duration]. Every float -> index
// rounding is half up (floor (x + 0.5), align._iround / _rint), never half to even.
//
// Parity (tools/parity/check_align.py, docs/port_align.md): with identical features the DTW kernels, the path
// processing, the evidence, the confidence and the time map are the same arithmetic in the same order (numba kernels:
// sequential sums; numpy reductions: numpy's pairwise order via dsp::npSum / npMean / npMedian), so the result is the
// Python's bit for bit.
//
// No exception leaves this module except std::bad_alloc; invalid arguments return false with a message.
#pragma once

#include "../analysis/Features.h"

#include <atomic>
#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace nazori::aligner
{

/** align.AlignConfig: tunable constants with the Python defaults (see align.py for what each one does). A Python tuple
    is two fields, set () and fields () name them <python name>_lo / _hi. */
struct AlignConfig
{
    double coarseBandS = 1.5;            // coarse_band_s
    double fineBandS = 0.3;              // fine_band_s
    // local cost weights
    double wEnv = 1.5;                   // w_env
    double wOnset = 0.5;                 // w_onset
    double wEnergy = 0.5;                // w_energy
    double wVoicing = 0.5;               // w_voicing
    double wPitch = 0.4;                 // w_pitch
    double pitchCapSt = 2.0;             // pitch_cap_st
    double wSlope = 0.5;                 // w_slope
    double slopeCap = 0.3;               // slope_cap
    double silCost = 0.05;               // sil_cost
    double wSilmis = 0.5;                // w_silmis
    double pitchSmoothS = 0.12;          // pitch_smooth_s: the pitch terms read the contour averaged over this
    double pitchBridgeS = 0.03;          // pitch_bridge_s: ... across unvoiced gaps up to this
    // steps
    double wDiag = 1.0;                  // w_diag
    double wSide = 1.0;                  // w_side
    double penVoiced = 0.3;              // pen_voiced
    double penOther = 0.15;              // pen_other
    double penSilence = 0.0;             // pen_silence
    double edgeS = 0.05;                 // edge_s
    int64_t pileupMinRows = 3;           // pileup_min_rows
    double skipCost = 2.5;               // skip_cost
    double gapCost = 1.2;                // gap_cost
    double gapMinS = 0.5;                // gap_min_s
    double maxRunS = 0.08;               // max_run_s
    double islandMaxS = 0.05;            // island_max_s
    double islandJumpS = 0.1;            // island_jump_s
    double priorCostPerS = 0.5;          // prior_cost_per_s
    // pitch terms of the coarse pass
    double nearLagS = 0.25;              // near_lag_s
    double nearMinShare = 0.5;           // near_min_share
    // global offset scan
    double lagScanS = 5.0;               // lag_scan_s
    double lagScanRatio = 0.8;           // lag_scan_ratio
    double lagScanMinSoundS = 2.0;       // lag_scan_min_sound_s
    double lagScanCap = 3.0;             // lag_scan_cap
    double bandEdgeS = 0.15;             // band_edge_s
    double bandEdgeMaxShare = 0.25;      // band_edge_max_share
    // path refinement
    int64_t subframeHalfFrames = 5;      // subframe_half_frames
    // pitch offset
    int64_t minPitchPairs = 20;          // min_pitch_pairs
    double pitchModeMinShare = 0.3;      // pitch_mode_min_share
    // confidence
    double phraseMergeGapS = 0.15;       // phrase_merge_gap_s
    double phraseMinS = 0.05;            // phrase_min_s
    double confHalfS = 5.0;              // conf_half_s
    int64_t confStep = 4;                // conf_step
    int64_t confMinFrames = 10;          // conf_min_frames
    int64_t confRows = 200;              // conf_rows
    double confMovedLoS = 0.2;           // conf_moved_s[0]
    double confMovedHiS = 1.5;           // conf_moved_s[1]
    int64_t confMovedRows = 100;         // conf_moved_rows
    int64_t confRunMin = 4;              // conf_run_min
    double confBias = -3.5;              // conf_bias
    double confContrast = 10.0;          // conf_contrast
    double confRatio = 6.0;              // conf_ratio
    double confRuns = 20.0;              // conf_runs
    double confSound = 2.0;              // conf_sound
    double confOnset = 5.0;              // conf_onset
    double confMelody = 4.0;             // conf_melody
    double confMelodyOwn = 1.5;          // conf_melody_own
    double confMelodySt = 0.25;          // conf_melody_st
    double confOneSoundLo = 0.25;        // conf_one_sound[0]
    double confOneSoundHi = 0.35;        // conf_one_sound[1]
    double confMid = 0.55;               // conf_mid
    double confScale = 4.0;              // conf_scale
    double confShift = 6.0;              // conf_shift
    double dispWindowS = 5.0;            // disp_window_s
    double supportLo = -3.0;             // support_range[0]
    double supportHi = 6.0;              // support_range[1]
    double neighbourShiftS = 0.5;        // neighbour_shift_s
    double trustedConf = 0.7;            // trusted_conf
    double rigidConf = -1.0;             // rigid_conf: phrases at or below it move rigidly (= plan.PlanConfig.conf_lo: none
                                         //   since 1.1.0, but those without any evidence; see there)
    /** A phrase whose confidence is at or below stray_conf (another interval sung on one vowel, other words) stays near the
        line of the trusted phrases beside it (the prior without any): what of its path lies further off than stray_s is no
        evidence, or than stray_max_s where the reference is clearly more like it at its own place (the cost without the
        pitch smaller by stray_gain than on the line); a phrase that lies there for the greater part moves with them. Of 216
        unsure phrases of real takes of one line 44 were moved away from their neighbours to a wrong place without this, 17
        with it; of 180 harmony phrases sung in time 14 and 0 (docs/engine.md 17). */
    double strayConf = 0.4;              // stray_conf (below 0: off)
    double strayS = 0.15;                // stray_s
    double strayMaxS = 0.3;              // stray_max_s
    double strayGain = 0.25;             // stray_gain
    // time map (timemap.fit_map)
    double mapWeight = 1.0;              // map_weight
    double mapKappaMin = 0.03;           // map_kappa_min
    double mapDeltaS = 0.03;             // map_delta_s
    double mapStiffSilence = 0.05;       // map_stiff_silence
    double mapStiffReleased = 50.0;      // map_stiff_released
    double mapReleaseS = 0.010;          // map_release_s
    double mapBlockWeight = 0.06;        // map_block_weight
    double mapSmoothS = 0.15;            // map_smooth_s
    double longUnvoicedS = 0.15;         // long_unvoiced_s
    double longUnvoicedEdgeS = 0.03;     // long_unvoiced_edge_s
    double longUnvoicedSlopeLo = 0.5;    // long_unvoiced_slope[0]
    double longUnvoicedSlopeHi = 2.0;    // long_unvoiced_slope[1]
    double silenceSlopeMin = 0.05;       // silence_slope_min
    double silenceSlopeMax = 20.0;       // silence_slope_max
    // Soens baseline
    double soensWindowS = 0.5;           // soens_window_s
    double soensBeta = 1.5;              // soens_beta
    // pair floor (features.pair_floor)
    double noiseMask = 4.0;              // noise_mask (features.NOISE_MASK; 0 = each take on its own floor)

    /** Sets a field by its Python name (e.g. "w_env", "conf_moved_s_lo"). False (field unchanged) if the name is
        unknown or the value is not valid for the field (see valid()); an integer field takes only whole numbers. */
    bool set (const std::string& pythonName, double value) noexcept;

    /** Every field under its Python name with its value as a double: the double fields, then the integer ones. */
    std::vector<std::pair<std::string, double>> fields() const;

    /** The ranges align() accepts: every value finite, the durations (Python names ending in _s) in
        [0, kMaxSeconds], the integer fields within +-kMaxCount and the frame counts of the evidence (conf_step,
        conf_min_frames, conf_rows, conf_moved_rows) at least 1. They keep every float -> index conversion and every
        array size of the port defined (the Python raises on NaN / inf at those conversions, on the negative array
        dimensions some negative durations give and on a step of 0; it checks nothing else, and neither does this).
        False with the offending field in 'why'. */
    bool valid (std::string* why = nullptr) const;
    static constexpr double kMaxSeconds = 1e6;
    static constexpr int64_t kMaxCount = 1000000000;
};

enum class Method { elastic, soens };

/** One take as align() sees it (common.Analysis): its 10 ms features and its length. */
struct Take
{
    const analysis::Features* features = nullptr;
    double sampleRate = 0.0;        // Analysis.sr
    int64_t numSamples = 0;         // Analysis.n_samples
    double durationS = 0.0;         // Analysis.duration_s (0: numSamples / sampleRate)
};

/** align()'s ref_events: the reference's events as (t0, t1) in target time (s). */
using EventSpans = std::vector<std::pair<double, double>>;

/** align()'s context: the target is a part of a recording. wide: a longer stretch of it, first: the frame of wide at
    which the target starts (analysis.analyse_event; the same feature hop, and the target lies inside wide). */
struct Context
{
    Take wide;
    int64_t first = 0;
};

/** One entry of debug['phrases'] (a phrase = run of non-silent target frames). NaN where the Python leaves NaN (and
    where the key is absent: onset_corr of a phrase without evidence). */
struct PhraseInfo
{
    static constexpr double kNone = std::numeric_limits<double>::quiet_NaN();
    int64_t a = 0, b = 0;           // frames [a, b)
    double conf = 0.0;
    double evidence = kNone;        // E of align.py step 6; NaN: too little of the phrase is matched
    double ratio = kNone, contrast = kNone, runShare = kNone, onsetCorr = kNone;     // run_share, onset_corr
    double matched = 0.0, uncovered = 0.0, edgeShare = kNone;                        // edge_share
    double disp = kNone, dispExpected = kNone;                                       // disp_expected
    double melody = 0.0, soundS = 0.0;                                               // sound_s
    bool rigidMove = false;         // rigid_move
    double shiftNb = 0.0;           // shift_nb
};

/** debug['noise'] of align.align: the pair floor's info (features.pair_floor) plus target_sound_below_floor. present =
    false where the Python has None (align stopped before step 0: a silent take, or no reference sound within reach of
    the target's). NaN where the Python's value is None. */
struct NoiseInfo
{
    bool present = false;
    double mask = 0.0;                          // mask (AlignConfig.noise_mask)
    int64_t noiseFramesTgt = 0, noiseFramesRef = 0;     // noise_frames_tgt / _ref
    double noiseDbTgt = std::numeric_limits<double>::quiet_NaN();     // noise_db_tgt (None: no noise estimate)
    double noiseDbRef = std::numeric_limits<double>::quiet_NaN();     // noise_db_ref
    double rangeDbTgt = std::numeric_limits<double>::quiet_NaN();     // range_db_tgt
    double rangeDbRef = std::numeric_limits<double>::quiet_NaN();     // range_db_ref
    double pairRangeDb = std::numeric_limits<double>::quiet_NaN();    // pair_range_db (None: neither has an estimate)
    double bandFloorDb = std::numeric_limits<double>::quiet_NaN();    // band_floor_db
    double targetSoundBelowFloor = std::numeric_limits<double>::quiet_NaN();   // target_sound_below_floor
};

/** debug['context'] of align.align: which alignment of an event with its context was taken (present = false without
    a context, or where the context is the event itself). */
struct ContextInfo
{
    bool present = false;
    bool used = false;                          // used: the alignment of the wide stretch, cut to the event
    double supportOwn = 0.0, supportWide = 0.0; // support_own, support_wide (align._support)
};

/** Alignment.debug of the Python, as far as the port and its parity test use it. */
struct AlignDebug
{
    std::string reason;                         // set when the prior map was returned (debug['reason'])
    std::vector<std::string> warnings;
    // present in every result (the prior returns included)
    bool referenceSilent = false;               // debug['reference_silent']: no reference sound (within reach)
    bool targetSilent = false;                  // debug['target_silent']: the target has no sound
    NoiseInfo noise;                            // debug['noise']
    ContextInfo context;                        // debug['context']
    double pitchOffsetCents = 0.0, pitchOffsetCoarseCents = 0.0, pitchModeShare = 0.0;
    std::string pitchSource;
    int64_t pitchPairs = 0;
    bool usePitch = false;
    double nearIntervalCents = 0.0, nearShare = 0.0;          // near_interval_cents, near_share
    bool coarsePitch = false;                                 // coarse_pitch: the coarse pass read the pitch terms
    double coarseCost = 0.0, fineCost = 0.0;
    std::vector<int64_t> coarseI, coarseJ, fineI, fineJ;      // DTW paths (target row, reference column); a result cut
                                                              // out of its context has no coarse path
    std::vector<double> frameRefTime;           // reference time of each target frame centre (NaN = none)
    std::vector<PhraseInfo> phrases;
    int64_t bandWidthFine = 0;
    std::vector<double> lagScan;                // empty when the scan did not run
    double recentreLagS = 0.0, priorDispS = 0.0;
    int64_t coarseEdgePoints = 0, pileupRows = 0, runRows = 0;
    // map_stats
    int64_t mapIterations = 0, releasedRuns = 0, consonantRuns = 0;   // elastic: iterations, released_runs, consonant_runs
    int64_t guardFixes = 0;                     // soens: guard_fixes
    std::vector<uint8_t> rigidCells;            // per 1 ms cell: consonant / short breath that was kept rigid
    // timings (ms)
    double msPairView = 0.0, msLagScan = 0.0, msCoarseDtw = 0.0, msFineDtw = 0.0, msConfidence = 0.0, msMap = 0.0,
           msTotal = 0.0;
    // parity only (align._Match and the evidence rows of the map; empty in a prior result and in one cut out of its
    // context)
    std::vector<uint8_t> matched, defined, uncovered, atEdge, evidenceRows;
    std::vector<double> column, path, kappa;
    analysis::Features pairViewT, pairViewR;    // the takes as the costs read them (smoothed pitch)
};

/** common.Alignment */
struct AlignResult
{
    double step = 0.001;
    std::vector<double> tau;
    std::vector<double> confidence;
    double octaveOffsetCents = 0.0;
    AlignDebug debug;
};

/** align.REASON_*: debug['reason'] of the prior returned for a silent take; the two reference reasons set
    AlignDebug::referenceSilent, the target's targetSilent. */
constexpr const char* kReasonTargetSilent = "target is silent";
constexpr const char* kReasonReferenceSilent = "reference is silent";
constexpr const char* kReasonReferenceSilentHere = "reference is silent where the target plays";

/** Bounds of align()'s arguments (see there). */
constexpr double kMaxOffsetS = 1e9;
constexpr double kMaxDurationS = 1e7;

/** Parity only (tools/dump_align.cpp, tools/parity/check_align.py's isolated mode): the pair views (features.pair_view)
    step 0 uses instead of making them (the oracle's own, so the costs read bit-identical inputs; the views' cepstra are
    a BLAS product in numpy, which the port computes sequentially). The pair floor and debug['noise'] are still computed.
    wide / wideReference: the views of the second run, with the context. Each must have the frame count of its take;
    otherwise align fails. Not used by the engine. */
struct ViewOverride
{
    const analysis::Features *target = nullptr, *reference = nullptr;
    const analysis::Features *wide = nullptr, *wideReference = nullptr;
};

/** align.align (ref, tgt, tgt_offset_in_ref_s, method, slope_limits, config, protect, ref_events, context). refEvents
    null: the reference is one event (None); an empty list: nothing of the reference plays. context null: the target
    alone; with it the target is aligned twice, alone and with the recording beside it, and the alignment that has the
    stronger evidence inside the event is returned (AlignDebug::context).
    False (with a message) for invalid arguments, where the Python raises or asserts (or, for a non-finite offset or
    config value, returns a meaningless NaN / inf or no-path map): missing features, different feature hops, a hop that
    is not a whole number of 1 ms grid steps (elastic: an even one), mismatched array sizes, a config outside
    AlignConfig::valid(), a non-finite offset, slope limit or event time, slope limits that do not lie on either side of
    1 (elastic), a take duration that is not finite or beyond kMaxDurationS, a context that does not hold the target.
    An offset beyond +-kMaxOffsetS (finite) gives the prior map, as in the Python (no reference sound lies within reach
    of an offset that far); the bound keeps the port's int64 band arithmetic from overflowing.
    cancel (optional): polled between the steps, every 256 rows of the DTWs, every 16 lags of the lag scan, every phrase
    of the evidence and every iteration of the time map's solver; once it is true, align returns false ("align:
    cancelled") with 'out' cleared. Never changes a result otherwise. */
bool align (const Take& ref, const Take& tgt, double tgtOffsetInRefS, Method method, double slopeLo, double slopeHi,
            const AlignConfig& config, bool protect, const EventSpans* refEvents, const Context* context,
            AlignResult& out, std::string* error = nullptr, const std::atomic<bool>* cancel = nullptr,
            const ViewOverride* views = nullptr);

} // namespace nazori::aligner
