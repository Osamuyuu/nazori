// Port of the pitch-synchronous renderer, proto/nazori/render.py (render.render, render.octave_spans and the helpers
// they use), DESIGN.md section 6. The Python is the oracle; docs/port_render.md says how the port mirrors it and what
// tools/parity/check_render.py measured.
//
//     RenderInput in;            // audio, sample rate, marks, F0 track, classes, plan, window, context
//     std::vector<std::vector<double>> y;
//     RenderInfo info;
//     std::string error;
//     RenderStatus st = render (in, y, &info, RenderOptions(), analysis::RunOptions(), &error);
//
// Units (common.py): sample positions at the take's own rate (input p, output q, both from the take's t = 0),
// plan curves in seconds and MIDI cents. Output y[c][i] is output position outStart + i.
//
// The structure of the output (render.py module docstring): y = V + w_N * N + LF per channel, the same grains /
// frames on every channel. V = TD-PSOLA on the voiced spans, each put together from three parts: its harmonics, measured
// at every mark, taken out of the source and synthesised at the output's pitch with the source's envelope; what is left
// below hf_split_hz in two-period Hann grains; what is left above it in cells, one plain copy of a source period per
// output period. The mark check repairs half-period marks, the marks of a span continue past its end while the waveform
// repeats, and suspect spans and unmarked voiced runs take the mark-tolerant path. N = WSOLA on 2H Hann frames (exact
// copies where the map is rigid; slowed sound keeps its natural continuation as long as it can), LF = the band below
// 25 Hz carried around PSOLA. Bursts outside voiced spans get rigid islands. Identity zones (constant integer offset, no
// voiced processing) are copied bit for bit; an identity plan returns the input itself.
//
// Rules (docs/port.md): float64 throughout, every expression in the Python's operation order, numba loops sequential,
// numpy reductions in numpy's orders, every rounding as the Python line does it. No exception leaves the entry points
// (they are noexcept and return a status); no global mutable state; threads only on disjoint outputs, so the result
// never depends on the thread count. A failed allocation anywhere (worker threads included) ends the call with
// outOfMemory and an empty output; estimateRenderBytes / estimateOctaveSpansBytes say beforehand how much a call
// needs.
#pragma once

#include "../dsp/Common.h"     // first: the port's floating-point model (no contraction)
#include "../analysis/F0.h"    // analysis::RunOptions (threads, cancel flag)

#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace nazori::render
{

//==============================================================================
/** render.RenderOptions: every field and default of the Python dataclass (names in the comments). */
struct RenderOptions
{
    enum class GrainRule { source, min, max };

    bool refineMarks = true;                 // refine_marks
    double refineReg = 0.05;                 // refine_reg
    double refineMaxDev = 2.0;               // refine_max_dev
    bool refineFloatMarks = false;           // refine_float_marks
    double hysteresis = 0.2;                 // hysteresis
    int hystRampMarks = 4;                   // hyst_ramp_marks
    int fdHalf = 32;                         // fd_half
    double fdBeta = 10.0;                    // fd_beta
    int fdHalfLow = 8;                       // fd_half_low
    double wsolaHopS = 0.010;                // wsola_hop_s
    double wsolaTolS = 0.005;                // wsola_tol_s
    double noiseSlow = 0.98;                 // noise_slow (0 = off)
    double noiseJumpS = 0.013;               // noise_jump_s
    double noiseJumpSearchS = 0.003;         // noise_jump_search_s
    double noiseSteadyDb = 6.0;              // noise_steady_db
    double islandPreS = 0.015;               // island_pre_s
    double islandPostS = 0.015;              // island_post_s
    double islandRampS = 0.020;              // island_ramp_s
    double leadPeriods = 1.5;                // lead_periods (0 = off)
    double leadRMin = 0.7;                   // lead_r_min
    double absorbS = 0.025;                  // absorb_s
    double maxPeriodS = 1.0 / (0.9 * dsp::kF0MinHz);   // max_period_s = 1.0 / (0.9 * F0_MIN_HZ)
    double splitRatio = 1.7;                 // split_ratio
    double gapRepairTol = 0.15;              // gap_repair_tol
    double lfSplitHz = 0.5 * dsp::kF0MinHz;  // lf_split_hz = 0.5 * F0_MIN_HZ
    double burstRiseDb = 18.0;               // burst_rise_db
    double burstRiseDbConsonant = 12.0;      // burst_rise_db_consonant
    double burstRelDb = -40.0;               // burst_rel_db
    double minBurstGapS = 0.020;             // min_burst_gap_s
    // iteration 2a
    GrainRule grainRule = GrainRule::source; // grain_rule ("source" | "min" | "max")
    bool levelMatch = true;                  // level_match
    bool checkMarks = true;                  // check_marks
    int checkMinMarks = 8;                   // check_min_marks
    int checkMinRun = 10;                    // check_min_run
    double halfExtMinShare = 0.5;            // half_ext_min_share
    double halfR1Max = 0.98;                 // half_r1_max
    double halfR2Min = 0.85;                 // half_r2_min
    double halfRatio = 0.25;                 // half_ratio
    double dblRhMin = 0.90;                  // dbl_rh_min
    double dblRatio = 1.5;                   // dbl_ratio
    bool noperCheck = false;                 // noper_check
    double noperMax = 0.3;                   // noper_max
    bool extendMarks = true;                 // extend_marks
    double extRMin = 0.60;                   // ext_r_min
    double extSearch = 0.15;                 // ext_search
    double extWide = 2.3;                    // ext_wide
    double extMaxS = 0.150;                  // ext_max_s
    double extFloorDb = -30.0;               // ext_floor_db
    double extBurstDb = 18.0;                // ext_burst_db
    double extAttackDb = 6.0;                // ext_attack_db
    double extJoinPeriods = 2.6;             // ext_join_periods
    double lockJump = 1.4;                   // lock_jump (0 = off)
    double lockCents = 10.0;                 // lock_cents
    double lockMaxCents = 35.0;              // lock_max_cents
    // the voiced layer's bands and harmonics
    double hfSplitHz = 2000.0;               // hf_split_hz (0 = all grains)
    double hfFirS = 0.0015;                  // hf_fir_s
    double hfPos = 0.7;                      // hf_pos
    double hfFadeS = 0.001;                  // hf_fade_s
    double hfFadeRel = 0.35;                 // hf_fade_rel
    double hfFreshS = 0.012;                 // hf_fresh_s (0 = off)
    double hfFreshDb = 4.0;                  // hf_fresh_db
    bool harmFix = true;                     // harm_fix
    double harmFmaxHz = 12000.0;             // harm_fmax_hz
    double harmAvgS = 0.008;                 // harm_avg_s
    double harmGate = 0.33;                  // harm_gate
    double harmStepDb = 6.0;                 // harm_step_db
    double harmRefS = 0.060;                 // harm_ref_s
    double harmDipDb = 2.0;                  // harm_dip_db
    double harmPowerReach = 4.0;             // harm_power_reach
    double harmMaxDb = 6.0;                  // harm_max_db
    double startXfS = 0.001;                 // start_xf_s
    double edgeOnDb = 12.0;                  // edge_on_db
    bool spliceUnmarked = true;              // splice_unmarked
    double spliceMinS = 0.020;               // splice_min_s
    double spliceHopS = 0.010;               // splice_hop_s
    double spliceSearchS = 0.011;            // splice_search_s
    double spliceTol = 0.10;                 // splice_tol
    int sincQ = 256;                         // sinc_q
    double spliceF0MinHz = 0.0;              // splice_f0_min_hz
    double grainScale = 1.0;                 // grain_scale
    double grainScaleF0Hz = 0.0;             // grain_scale_f0_hz
    double grainScaleMaxCents = 1e9;         // grain_scale_max_cents

    /** Sets a field by its Python name (the parity tool's --opt name=value); false for an unknown name or a value
        that does not fit the field (non-integral for an integer field, grain_rule other than 0 / 1 / 2 =
        source / min / max). */
    bool set (const std::string& pythonName, double value) noexcept;
    /** Every field as (Python name, value) (grain_rule: 0 source, 1 min, 2 max; bools 0 / 1). */
    std::vector<std::pair<std::string, double>> fields() const;
    /** The checks of the values the render needs to be defined (finite, positive where the Python divides by them,
        integer fields within [0, 1e6]); null if valid, else the reason. The Python does not check its options (a
        programming error there raises or gives NaN); the C++ refuses such options with invalidArgument. */
    const char* check() const noexcept;
};

//==============================================================================
/** (channels, n) audio: numChannels pointers to numSamples samples each, float64 (channels) or float32 (channelsF,
    used when channels is null; converted exactly, as the Python converts any input to float64). */
struct AudioView
{
    const double* const* channels = nullptr;
    int numChannels = 0;
    int64_t numSamples = 0;
    const float* const* channelsF = nullptr;

    bool hasData() const noexcept { return channels != nullptr || channelsF != nullptr; }
    bool channelOk (int c) const noexcept { return channels != nullptr ? channels[c] != nullptr : channelsF[c] != nullptr; }
    double at (int c, int64_t i) const noexcept { return channels != nullptr ? channels[c][i] : (double) channelsF[c][i]; }
};

/** common.Plan as render reads it: out_time / shift_cents on the step_s grid of input time (k * step_s), and
    edge_fade_s. Plan.rigid is not read by the renderer (as in the Python). formantCents (P2, plan.formant_cents,
    render.formant_curve): formant shift in cents on the same grid (size values), null = none; all zeros is the same
    as none, bit for bit; finite and within +-2400 cents (FORMANT_MAX_CENTS), else invalidArgument. Each PSOLA grain
    is resampled by 1 / rho, rho = 2^(formant at its source mark / 1200), and its harmonics take their levels from the
    envelope moved by rho (docs/port_render.md 12). */
struct PlanView
{
    double stepS = dsp::kMapStepS;
    const double* outTime = nullptr;
    const double* shiftCents = nullptr;
    int64_t size = 0;
    double edgeFadeS = 0.0;
    const double* formantCents = nullptr;
};

/** render.FORMANT_MAX_CENTS: a plan's formant curve beyond +-this is refused. */
constexpr double kFormantMaxCents = 2400.0;

/** common.F0Track as render reads it: hop_s, and f0_cents / voicing_prob for F0Track.voiced () (prob >= 0.5 and a
    finite F0). size 0 = no track (Python None), unless 'given' says the track exists and is empty. */
struct TrackView
{
    double hopS = dsp::kF0HopS;
    const double* f0Cents = nullptr;
    const double* voicingProb = nullptr;
    int64_t size = 0;
    /** An EMPTY track that is still a track (Python: f0track is not None, len 0). render.py then reads explicit
        voicing frames with this track's hop_s and octave_spans runs; with given = false an empty track is None
        (no voicing at all, octave_spans returns nothing). Not read when size > 0. */
    bool given = false;

    /** The Python's "f0track is not None". */
    bool present() const noexcept { return size > 0 || given; }
};

/** Everything render.render takes. */
struct RenderInput
{
    AudioView x;                       // the take ((n,) = one channel, or (channels, n))
    double sampleRate = 0.0;           // sr (float, as the Python's float (sr))
    /** marks: int64 pitch marks (fractional = false; refined here) or float64 fractional positions (fractional =
        true; used as given unless RenderOptions::refineFloatMarks). Any order, duplicates and non-finite values
        allowed (the Python takes np.unique of the finite ones inside [0, n)). */
    const double* marks = nullptr;
    int64_t numMarks = 0;
    bool fractionalMarks = false;
    TrackView f0;                      // f0track (size 0 and not 'given' = None)
    /** voicing_frames (optional): one value per F0 frame, voiced = non-zero; null = None (F0Track.voiced ()). As in
        the Python, the frames are used only when a track is present (TrackView::present; its hop_s), and a non-null
        pointer with numVoicingFrames 0 is an empty array: no voicing is used at all (len (vf) == 0). */
    const uint8_t* voicingFrames = nullptr;
    int64_t numVoicingFrames = 0;
    /** classes (optional): CLS_* per 10 ms frame (features.classes); null = None. A non-null pointer with
        numClasses 0 is an empty array, which render () refuses (invalidArgument) wherever the Python's burst
        detector would index it (IndexError): pass null when there are no class frames. */
    const int8_t* classes = nullptr;
    int64_t numClasses = 0;
    PlanView plan;
    int64_t outStart = 0;              // out_start
    int64_t outLen = -1;               // out_len (-1 = None: n)
    AudioView contextPre, contextPost; // context_pre / context_post: 0 samples = None; else the take's channel count
    /** burst_level_ref_db (region rendering, RenderRegion.h): the burst detector's reference level in dB of its 1 ms frame
        energies (e_db). NaN (the default; render.py: None) = the take's own maximum. A
        sub-take render passes the level of the whole take (RenderInfo::burstLevelDb of the take's full render), so its
        burst threshold (reference + burst_rel_db) is the full render's. NaN or finite (an infinite value is refused). */
    double burstLevelRefDb = std::numeric_limits<double>::quiet_NaN();
    /** widest_frame_half_ref (region rendering): the N layer's widest frame half in samples (render.py 'Hm', the largest WSOLA
        frame half-width of the whole take: island edges make it up to 1.5 hops). It sets take-wide margins: which
        frames near voiced spans and islands are not searched, and how far identity copies keep from zone edges. 0 (the
        default) = the render's own. A sub-take render passes the whole
        take's (RenderInfo::widestFrameHalf of its full render), or its own value differs where the take's widest frame
        lies outside the sub-take and its WSOLA chains move. 0 .. 2^30. */
    int64_t widestFrameHalfRef = 0;
    /** bursts (region rendering): the burst positions to use (take samples; any order, those outside [0, n) are
        ignored). Null (the default; render.py: None) = the detector finds them. The
        bursts of a take depend on its audio, context, marks, F0 track and classes, never on the plan, so a sub-take
        render passes the full render's (RenderInfo::bursts) inside it: the detector's frame energies and class lookups
        are rounded on the sub-take's own positions and would differ near its thresholds (measured: a burst lost at
        32 kHz, where the detector's frame centres fall exactly between class frames). burstLevelRefDb is then not
        read. numBursts >= 0. */
    const int64_t* bursts = nullptr;
    int64_t numBursts = 0;
    /** C++ only (region rendering): where this input was cut out of a longer take. Every position (refined marks, time
        map, burst islands, grains, WSOLA frames) is then computed on the take's own axes, by the same operations on the
        same numbers as in the take's full render, and the start of this input comes off only where its samples are
        read. So every rounding, tie and comparison falls as it does there. Positions often are whole or half samples (a
        note moved by whole milliseconds); computed on this input's own axes they came out an ulp beside them, a ceil or
        floor gave the next sample and a WSOLA frame was placed elsewhere than in the full render (measured: up to 0.078
        of the peak over a few frames; docs/port_render.md 11.2). The positions and times of RenderInfo and RenderDebug
        are then the take's too (outStart / outLen stay this render's window).
        The fades that end a sound at the take's own first and last sample ("head_cut" / "tail_cut") are the take's too:
        only an input that starts at sample 0, or ends at takeSamples, has that edge, and only where the take's own render
        has the fade (headCut / tailCut: a window that reaches beyond the edge shows the sound there instead).
        outTime null (the default) = not cut out of anything. */
    struct TakeAxes
    {
        const double* outTime = nullptr;   // the take's out_time from this input's first grid point on (plan.size values)
        int64_t gridStart = 0;             // that grid point's index in the take's plan
        int64_t sampleStart = 0;           // the take sample of x[0]
        int64_t outShift = 0;              // the take's output sample q = this render's q + outShift
        int64_t takeSamples = 0;           // samples of the take (its last one is x's only if sampleStart + n reaches it)
        bool headCut = true;               // the take's render starts at output sample 0 or later (render.py: o0 >= 0)
        bool tailCut = true;               // ... and ends at takeSamples or before (o0 + M <= n)
    };
    TakeAxes takeAxes;
};

//==============================================================================
enum class MarkStatus : int { ok = 0, fixed = 1, suspect = 2 };
enum class SpliceKind : int { marks = 0, unmarked = 1 };

struct SpanInfo { int64_t i0 = 0, i1 = 0; bool processed = false; };   // (first_mark_idx, last_mark_idx, processed)
struct IslandInfo { double lo = 0, hi = 0, offset = 0; };              // (lo, hi, offset), input samples
struct MarkCheckInfo { double tFirst = 0, tLast = 0; MarkStatus status = MarkStatus::ok; std::string reason; };
struct SpliceInfo { double t0 = 0, t1 = 0; SpliceKind kind = SpliceKind::marks; bool processed = false; };
/** cut: the fade that ends a sound the map moves out over the take's own first / last sample ("head_cut" / "tail_cut"),
    else the one where the source runs out ("head" / "tail"). */
struct EdgeFadeInfo { bool head = true; double atS = 0, fadeS = 0; bool cut = false; };

/** render.RenderInfo (the diagnostics; names in the comments). */
struct RenderInfo
{
    std::vector<SpanInfo> spans;                    // spans
    std::vector<double> marksF;                     // marks_f
    int64_t nMarksInserted = 0;                     // n_marks_inserted
    std::vector<int64_t> bursts;                    // bursts
    std::vector<IslandInfo> islands;                // islands
    std::vector<std::pair<double, double>> voicedIv;   // voiced_iv: spans (with the marks added past their ends) and
                                                    // mark-tolerant intervals, take samples (the sound's, not the plan's)
    std::vector<std::vector<double>> synMarks;      // syn_marks (per processed span)
    std::vector<std::vector<int64_t>> grainIdx;     // grain_idx (per processed span, global mark index)
    std::vector<double> endOffsets;                 // end_offsets
    int64_t nWsolaFrames = 0;                       // n_wsola_frames
    int64_t nSearchedFrames = 0;                    // n_searched_frames
    int64_t identitySamples = 0;                    // identity_samples
    std::vector<double> effMapP, effMapQ;           // eff_map (p, q)
    int64_t nMonotoneFixes = 0;                     // n_monotone_fixes
    int64_t nPlanRepairs = 0;                       // n_plan_repairs
    int64_t nNonfiniteInput = 0;                    // n_nonfinite_input
    int64_t outStart = 0, outLen = 0;               // out_start, out_len
    double lostHeadS = 0.0, lostTailS = 0.0;        // lost_head_s, lost_tail_s
    double lostEnergy = 0.0;                        // lost_energy
    std::vector<MarkCheckInfo> markCheck;           // mark_check
    int64_t nMarksDropped = 0;                      // n_marks_dropped
    int64_t nSuspectSpans = 0;                      // n_suspect_spans
    std::vector<SpliceInfo> splice;                 // splice
    double spliceS = 0.0;                           // splice_s
    double unmarkedVoicedS = 0.0;                   // unmarked_voiced_s
    std::vector<EdgeFadeInfo> edgeFades;            // edge_fades
    bool identityPath = false;                      // C++ only: the whole render was the identity copy
    /** C++ only: the take's own burst reference level, max (e_db) of the burst detector (dB), whatever
        RenderInput::burstLevelRefDb was; NaN when the detector did not run (identity path, fewer than 64 samples or
        16 frames). What a later sub-take render of the same take (and context) passes as burstLevelRefDb. */
    double burstLevelDb = std::numeric_limits<double>::quiet_NaN();
    /** The render's own widest frame half (render.py 'Hm', samples; RenderInfo.widest_frame_half) whatever
        RenderInput::widestFrameHalfRef was; 0 when the N layer was not made (identity path). What a later sub-take
        render of the same take passes as widestFrameHalfRef. */
    int64_t widestFrameHalf = 0;
    int64_t nFormantGrains = 0;                     // n_formant_grains: PSOLA grains resampled for formantCents
    int64_t nMarksExtended = 0;                     // n_marks_extended
    int64_t nSpansJoined = 0;                       // n_spans_joined
    std::vector<double> shiftUsed;                  // plan_used.shift_cents: the shift held over the added marks
};

/** Intermediate arrays for the parity tool (not part of the contract). The renderer fills them only when 'keep' is
    set, except powFn and atan2Fn, which it uses when set. */
struct RenderDebug
{
    /** pow for np.power (2.0, ...) and Python's 10.0 ** x, atan2 for the phases of the harmonics: the parity tool passes
        the OS runtime's, which numpy, numba and CPython call; this build links others, <= 1 ulp apart in ~0.15 % (pow) and
        ~0.005 % (atan2) of arguments (docs/port_render.md 5). */
    double (*powFn) (double, double) = nullptr;
    double (*atan2Fn) (double, double) = nullptr;
    bool keep = false;
    // N layer (WSOLA): frame centres, nominal and chosen source positions, similarity of the two frames at each join,
    // hops / half-widths, searchable, slowed, selected
    std::vector<double> qk, pNom, pSrc, joinRho, lw, rw;
    std::vector<uint8_t> searchable, slow, nsel, inwin;
    // V layer, per PSOLA grain of the processed spans in order (_render_span's arguments): source, destination, L, R, gain,
    // formant ratio (1 = none), pitch ratio, the source of its cell in the high band; per span: its fades, the marks of
    // its harmonic model (0 = none)
    std::vector<double> gSrc, gDst, gL, gR, gG, gRho, gRatio, gCell, fadeIn, fadeOut;
    std::vector<int64_t> spanHarm;
    // the harmonic models one after the other (_Harmonics): per mark K, rot, noise; per mark and harmonic 1 .. K gate, lev,
    // arc; per channel, mark and harmonic Hr, Hi
    std::vector<int64_t> hK;
    std::vector<double> hRot, hNoise, hGate, hLev, hArc, hHr, hHi;
    // mark-tolerant frames read at rate 1 ...
    std::vector<double> tSrc, tDst, tL, tR;
    // ... and at another rate
    std::vector<double> rSrc, rDst, rL, rR, rRate;
    std::vector<double> wN;                         // the N layer's weight on the window
    std::vector<uint8_t> copyMask;                  // identity zones on the window
    std::vector<double> firsts, leadOut;            // render's firsts (the marks), lead_out (start, end of each stretch)
    std::vector<double> spliceIvA, spliceIvB;       // splice_iv after sorting (input samples)
    std::vector<int64_t> spliceIvKind;
    std::vector<double> spliceP;                    // _splice_positions of every processed interval, concatenated
    std::vector<std::pair<std::string, double>> stageMs;   // wall-clock time per stage (ms), in order
    int threadsUsed = 0;                            // the thread count the call used (see render ())
};

enum class RenderStatus { ok = 0, invalidArgument, outOfMemory, cancelled };
const char* toString (RenderStatus) noexcept;

/** render.render. y receives numChannels vectors of the window's length (outLen, or n). Integer input is not a
    separate case here: the caller converts to float64 (the Python's float64 output equals the conversion). On any
    status but ok, y is empty and error (if given) says why. Up to run.numThreads threads work on disjoint output
    ranges / spans (one more thread per 2^18 samples of input + output, so a short call stays on the caller's thread:
    starting threads for a few seconds of audio costs more than it saves); the result does not depend on it.
    The take's samples (in.x) are read during the whole call, not copied: they must stay valid and unchanged until it
    returns.
    invalidArgument: everything render.py raises for (docs/port_render.md 2), a null array with a positive count, a
    negative count, a plan shift that makes a processed span's pitch ratio or synthesis-mark count overflow
    (2^(cents / 1200) not finite: the Python raises OverflowError / ZeroDivisionError), an empty classes array where
    the Python indexes it. outOfMemory: an allocation failed, in this thread or in a worker (also what options that
    ask for absurd buffers end in, where the Python raises MemoryError). cancelled: only when run.cancel is set. */
RenderStatus render (const RenderInput& in, std::vector<std::vector<double>>& y, RenderInfo* info,
                     const RenderOptions& options = RenderOptions(), const analysis::RunOptions& run = {},
                     std::string* error = nullptr, RenderDebug* debug = nullptr) noexcept;

//==============================================================================
/** One run of render.octave_spans: where the take's F0 track is an octave off by the renderer's mark check. */
struct OctaveSpan
{
    double t0 = 0.0, t1 = 0.0;         // first / last mark of the run (s, take's own time)
    bool half = true;                  // kind: "half" (true) | "double"
    double foldCents = -1200.0;        // -1200 (half) | +1200 (double)
    double periodS = 0.0;              // the waveform's period there (2 x / 0.5 x the mean mark gap over the run)
    MarkStatus status = MarkStatus::fixed;   // the span's verdict ('fixed' | 'suspect')
    std::string reason;                // its reason
};

/** render.octave_spans (x, sr, marks, f0track, voicing_frames, options, context_pre, context_post): uses in.x,
    sampleRate, marks, f0, voicingFrames, contextPre / contextPost (the plan, classes and window are not read).
    Empty when options.checkMarks is off or there is no track (TrackView::present). Sorted by (t0, t1) as the Python
    sorts (stable). Statuses as render (): out is empty on anything but ok. */
RenderStatus octaveSpans (const RenderInput& in, std::vector<OctaveSpan>& out,
                          const RenderOptions& options = RenderOptions(), const analysis::RunOptions& run = {},
                          std::string* error = nullptr, RenderDebug* debug = nullptr) noexcept;

/** render.output_window (plan, sr, n, margin_s): (out_start, out_len) of a window that holds everything an n-sample
    take can produce. False if the plan is invalid (check_plan) or sr is not finite and positive. */
bool outputWindow (const PlanView& plan, double sampleRate, int64_t n, int64_t& outStart, int64_t& outLen,
                   double marginS = 0.050, std::string* error = nullptr) noexcept;

/** render.check_plan: empty if usable, else the reason (the Python's ValueError text). May throw std::bad_alloc
    (the text); render () and outputWindow () call it inside their own catch. */
std::string checkPlan (const PlanView& plan);

//==============================================================================
// Memory (docs/port_render.md 2 "Memory"): what a call allocates at its peak, for a limit checked before the work.

/** The sizes the estimates below read. */
struct TakeShape
{
    int64_t numSamples = 0;            // n: samples of the take (per channel)
    int numChannels = 1;
    double sampleRate = 0.0;
    int64_t outLen = -1;               // the output window (-1 = n); not read by estimateOctaveSpansBytes
    int64_t contextSamples = 0;        // contextPre + contextPost samples (per channel)
    int64_t numMarks = -1;             // pitch marks given; -1 = unknown (one mark per 2 ms of the take is assumed)
    int64_t planPoints = -1;           // grid points of the plan; -1 = one per MAP_STEP_S of the take
    int64_t numF0Frames = -1;          // frames of the F0 track / voicing frames; -1 = one per F0_HOP_S of the take
    /** The plan is the identity (Plan.is_identity: render () only copies the take into the window): set by shapeOf.
        The estimate is then the output plus 8 bytes per sample. */
    bool identityPlan = false;
    /** Synthesis marks the PSOLA spans will make (one grain each): shapeOf sums, over the pitch marks, the plan's
        pitch ratio 2^(shift / 1200) times its local stretch d (out_time) / d (in_time) there. -1 = unknown: twice the
        marks are assumed (a take shifted up by 700 cents AND stretched 2x throughout, the planner's limits, would
        make three times as many; shapeOf counts what the plan really asks for). */
    int64_t numSynthesisMarks = -1;
    /** Output samples from the first to the last position the take's content or the window reaches (the N layer has a
        frame per 10 ms of it): shapeOf takes it from the plan's ends. -1 = unknown: max (n, outLen). */
    int64_t outputSpan = -1;
    /** The plan has a formant curve with a value other than 0 (P2, PlanView::formantCents): set by shapeOf. Such a
        plan is no identity copy. */
    bool formantCurve = false;
    /** Samples inside the runs of marks and up to 150 ms after each run (where extend_spans may go on), and the marks with
        those it may add: the models of the harmonics grow with them. -1 = unknown: the whole take, and a quarter more marks
        than given. shapeOf counts them. */
    int64_t voicedSamples = -1;
    int64_t voicedMarks = -1;
};

/** The shape of a render () / octaveSpans () call. */
TakeShape shapeOf (const RenderInput& in) noexcept;

/** Peak bytes render () has allocated at any moment of a call of this shape: its working buffers plus the output y
    and the RenderInfo arrays; the caller's own arrays (the take, marks, plan) are not counted. About 36 bytes per
    sample of a mono take rendered into a window of its own length (24 per channel for the two bands and the output,
    12 for the N layer's weights), plus what scales with the marks, frames and plan points; where a take is voiced
    throughout, the models of its harmonics can need more than the N layer (docs/port_render.md 2 "Memory").
    An upper estimate: on the validation set of tools/oom/memcheck.py (8 - 192 kHz, 1 - 6 channels, context, windows,
    formant curves, options, region patches; takes of 10 s to 5 minutes) it was 1.3 % to 31 % above the measured peak,
    0.3 % to 21 % on takes made to be bad for it, and never below. Where the shape does not say (shapeOf does), it
    assumes twice as many synthesis marks as pitch marks and voice from end to end; a call that needs more than the
    estimate still ends in outOfMemory, never in a crash. -1 for a shape render () refuses (no channel, a negative
    length, a sample rate that is not finite and positive); INT64_MAX if the sum does not fit. */
int64_t estimateRenderBytes (const TakeShape& shape, const RenderOptions& options = RenderOptions(),
                             int numThreads = 1) noexcept;

/** The same for octaveSpans () (it has no output buffer: the band split of the take is its peak). */
int64_t estimateOctaveSpansBytes (const TakeShape& shape, const RenderOptions& options = RenderOptions(),
                                  int numThreads = 1) noexcept;

} // namespace nazori::render
