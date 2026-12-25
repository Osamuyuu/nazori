// F0 / voicing tracker: C++ port of the Python reference proto/nazori/f0.py (DESIGN.md section 3.1).
//
// The algorithm, its constants, frame conventions (frame k centred at k * F0_HOP_S; at the source rate the centre
// sample is floor (k * hop * sr + 0.5)), edge handling and tie-breaking are those of f0.py; every function in F0.cpp
// names the Python function it mirrors. Arithmetic is float64 in the Python's operation order, so most outputs are
// bit for bit those of the oracle; the measured differences and their causes are in docs/port_f0.md (in short: the
// 16 kHz analysis signal differs from scipy's in its last bits because scipy.special.i0 has another exp; with the
// oracle's own 16 kHz signal every output of this module is bit for bit the oracle's).
//
// Nothing here throws: the entry points check their arguments (AnalysisStatus::invalidArgument, see checkTrackArgs),
// catch std::bad_alloc (outOfMemory) and poll an optional cancel flag (cancelled). Work is split over threads by frame
// (or by sample for the FIR); every output is written by exactly one task in a fixed order, and the worker threads run
// in the caller's floating-point mode (flush-to-zero / denormals-are-zero included), so the result does not depend on
// the number of threads or on scheduling. No global state, no JUCE.
#pragma once

#include "../dsp/Common.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <thread>
#include <vector>

namespace nazori::analysis
{

/** f0.F0Config with the same defaults (Python field name in the comment). tools/parity/check_f0.py compares every
    default against the Python dataclass. */
struct F0Config
{
    // ---- stage 1: 16 kHz candidates
    int nPeaks = 8;                       // n_peaks
    int nOctaveParents = 3;               // n_octave_parents
    double octaveCost = 0.055;            // octave_cost
    double subharmRatio = 0.92;           // subharm_ratio
    double subharmCost = 0.10;            // subharm_cost
    // Iteration 2b (reports/f0.md 7.2): 0 for both residual fields (and MarkConfig::periodCheck false) = Iteration 2a
    double subharmResid = 2.0;            // subharm_resid: the cost only if 1 - r(L/2) <= this * (1 - r(L)) (0 = off)
    double harmResid = 0.25;              // harm_resid: harmonic check (0 = off): L loses harm_cost x log2 (m) if a
    double harmGain = 0.02;               // harm_gain:  multiple mL (m = 2, 3) has 1 - r(mL) <= harm_resid (1 - r(L)),
    double harmCost = 0.04;               // harm_cost:  r(mL) >= r(L) + harm_gain ...
    double harmMin = 0.97;                // harm_min:   ... and r(mL) >= harm_min
    double multiCheckS = 0.010;           // multi_check_s
    // ---- stage 1: Viterbi
    double octaveJumpCost = 0.35;         // octave_jump_cost
    double voicedUnvoicedCost = 0.14;     // voiced_unvoiced_cost
    double voicingThreshold = 0.30;       // voicing_threshold
    double silenceDb = -50.0;             // silence_db
    // ---- stage 2: refinement at the source rate
    double periodsPerWindow = 1.5;        // periods_per_window
    double minWindowS = 0.004;            // min_window_s
    double longPeriods = 4.0;             // long_periods
    double longMinS = 0.025;              // long_min_s
    double longMaxS = 0.045;              // long_max_s
    double longTrigger = 0.95;            // long_trigger
    double longDrop = 0.10;               // long_drop
    double searchCents = 60.0;            // search_cents
    int sincHalfWidth = 12;               // sinc_half_width
    double sincGauss = 3.5;               // sinc_gauss
    double lpPassHz = 5000.0;             // lp_pass_hz
    double lpStopHz = 7000.0;             // lp_stop_hz
    double lpAttenDb = 80.0;              // lp_atten_db
    int goldenIters = 32;                 // golden_iters
    std::vector<int> neighbourFrames { 4, 8 };   // neighbour_frames (tuple)
    double neighbourMinCents = 30.0;      // neighbour_min_cents
    double extendS = 0.040;               // extend_s
    double hypMargin = 0.02;              // hyp_margin
    // ---- stage 3: voicing
    double scoreMid = 0.45;               // score_mid
    double scoreWidth = 0.04;             // score_width
    double gateLoDb = -60.0;              // gate_lo_db
    double gateHiDb = -50.0;              // gate_hi_db
    // level reference (f0._level_reference): the loudest frame, but at most refOverDb above the voice (0 = always it)
    double refOverDb = 20.0;              // ref_over_db
    double refHeldS = 0.500;              // ref_held_s
    double refPitchS = 0.100;             // ref_pitch_s
    double refPitchR = 0.60;              // ref_pitch_r
    double refPitchHz = 75.0;             // ref_pitch_hz
    double refFallDb = 3.0;               // ref_fall_db
    double refFallS = 0.050;              // ref_fall_s
    double hystOn = 0.6;                  // hyst_on
    double hystOff = 0.4;                 // hyst_off
    double minVoicedS = 0.030;            // min_voiced_s
    double runMinLong = 0.45;             // run_min_long
    int symMode = 1;                      // sym_mode
    // ---- noise-adaptive smoothing
    double smoothTrigger = 0.97;          // smooth_trigger
    double smoothFull = 0.85;             // smooth_full
    double smoothMaxS = 0.020;            // smooth_max_s
    double smoothMaxMoveCents = 50.0;     // smooth_max_move_cents
    double localS = 0.050;                // local_s
    double localLoDb = -30.0;             // local_lo_db
    double localHiDb = -20.0;             // local_hi_db
    // ---- review fixes (2026-12-19)
    bool aboveRange = true;               // above_range
    double aboveMin = 0.6;                // above_min
    double aboveMargin = 0.40;            // above_margin
    double abovePartDb = -24.0;           // above_part_db (f0._lower_partials_db; 0 = not asked)
    bool chirp = true;                    // chirp
    double chirpMinShift = 0.05;          // chirp_min_shift
    double chirpMaxRate = 20.0;           // chirp_max_rate
    double chirpLinTol = 0.01;            // chirp_lin_tol
    bool longUseChirp = false;            // long_use_chirp
    bool smoothUseChirp = false;          // smooth_use_chirp
    double gapTrackS = 0.200;             // gap_track_s
    double gapSearchCents = 40.0;         // gap_search_cents
    double gapTrust = 0.8;                // gap_trust
    double gapKeep = 0.6;                 // gap_keep
    double gapMargin = 0.05;              // gap_margin
    double bridgeMaxS = 0.015;            // bridge_max_s
    double bridgeSideCents = 100.0;       // bridge_side_cents
    double bridgeP1 = 0.5;                // bridge_p1
    double bridgeCents = 50.0;            // bridge_cents
    // holes that the tracked pitch goes on through (f0._hold_tracked; holdMaxS 0 = off)
    double holdMaxS = 0.200;              // hold_max_s
    double holdStepCents = 40.0;          // hold_step_cents
    double holdSideCents = 250.0;         // hold_side_cents
    double holdPl = 0.40;                 // hold_pl
    double holdPlMin = 0.20;              // hold_pl_min
    double floorQ = 0.05;                 // floor_q
    double floorSpanDb = 20.0;            // floor_span_db
    double floorBandDb = 6.0;             // floor_band_db
    int floorMinFrames = 40;              // floor_min_frames
    double floorCents = 15.0;             // floor_cents
    double floorShare = 0.75;             // floor_share
    double floorGateLoDb = 6.0;           // floor_gate_lo_db
    double floorGateHiDb = 12.0;          // floor_gate_hi_db
    double decayRateDbS = 20.0;           // decay_rate_db_s
    double decayLoDb = 20.0;              // decay_lo_db
    double decayHiDb = 26.0;              // decay_hi_db
};

/** Calls fn (pythonName, value) for every scalar field of F0Config (neighbour_frames excluded), with value a double&,
    int& or bool& through the three overloads of the visitor (used by the parity tool to read and print the config). */
template <typename Visitor>
void visitF0Config (F0Config& c, Visitor&& fn)
{
    fn ("n_peaks", c.nPeaks); fn ("n_octave_parents", c.nOctaveParents); fn ("octave_cost", c.octaveCost);
    fn ("subharm_ratio", c.subharmRatio); fn ("subharm_cost", c.subharmCost);
    fn ("subharm_resid", c.subharmResid); fn ("harm_resid", c.harmResid); fn ("harm_gain", c.harmGain);
    fn ("harm_cost", c.harmCost); fn ("harm_min", c.harmMin); fn ("multi_check_s", c.multiCheckS);
    fn ("octave_jump_cost", c.octaveJumpCost); fn ("voiced_unvoiced_cost", c.voicedUnvoicedCost);
    fn ("voicing_threshold", c.voicingThreshold); fn ("silence_db", c.silenceDb);
    fn ("periods_per_window", c.periodsPerWindow); fn ("min_window_s", c.minWindowS); fn ("long_periods", c.longPeriods);
    fn ("long_min_s", c.longMinS); fn ("long_max_s", c.longMaxS); fn ("long_trigger", c.longTrigger);
    fn ("long_drop", c.longDrop); fn ("search_cents", c.searchCents); fn ("sinc_half_width", c.sincHalfWidth);
    fn ("sinc_gauss", c.sincGauss); fn ("lp_pass_hz", c.lpPassHz); fn ("lp_stop_hz", c.lpStopHz);
    fn ("lp_atten_db", c.lpAttenDb); fn ("golden_iters", c.goldenIters);
    fn ("neighbour_min_cents", c.neighbourMinCents); fn ("extend_s", c.extendS); fn ("hyp_margin", c.hypMargin);
    fn ("score_mid", c.scoreMid); fn ("score_width", c.scoreWidth); fn ("gate_lo_db", c.gateLoDb);
    fn ("gate_hi_db", c.gateHiDb); fn ("ref_over_db", c.refOverDb); fn ("ref_held_s", c.refHeldS);
    fn ("ref_pitch_s", c.refPitchS); fn ("ref_pitch_r", c.refPitchR); fn ("ref_pitch_hz", c.refPitchHz);
    fn ("ref_fall_db", c.refFallDb); fn ("ref_fall_s", c.refFallS); fn ("hyst_on", c.hystOn); fn ("hyst_off", c.hystOff);
    fn ("min_voiced_s", c.minVoicedS); fn ("run_min_long", c.runMinLong); fn ("sym_mode", c.symMode);
    fn ("smooth_trigger", c.smoothTrigger); fn ("smooth_full", c.smoothFull); fn ("smooth_max_s", c.smoothMaxS);
    fn ("smooth_max_move_cents", c.smoothMaxMoveCents); fn ("local_s", c.localS); fn ("local_lo_db", c.localLoDb);
    fn ("local_hi_db", c.localHiDb); fn ("above_range", c.aboveRange); fn ("above_min", c.aboveMin);
    fn ("above_margin", c.aboveMargin); fn ("above_part_db", c.abovePartDb); fn ("chirp", c.chirp);
    fn ("chirp_min_shift", c.chirpMinShift);
    fn ("chirp_max_rate", c.chirpMaxRate); fn ("chirp_lin_tol", c.chirpLinTol); fn ("long_use_chirp", c.longUseChirp);
    fn ("smooth_use_chirp", c.smoothUseChirp); fn ("gap_track_s", c.gapTrackS);
    fn ("gap_search_cents", c.gapSearchCents); fn ("gap_trust", c.gapTrust); fn ("gap_keep", c.gapKeep);
    fn ("gap_margin", c.gapMargin); fn ("bridge_max_s", c.bridgeMaxS); fn ("bridge_side_cents", c.bridgeSideCents);
    fn ("bridge_p1", c.bridgeP1); fn ("bridge_cents", c.bridgeCents); fn ("hold_max_s", c.holdMaxS);
    fn ("hold_step_cents", c.holdStepCents); fn ("hold_side_cents", c.holdSideCents); fn ("hold_pl", c.holdPl);
    fn ("hold_pl_min", c.holdPlMin); fn ("floor_q", c.floorQ);
    fn ("floor_span_db", c.floorSpanDb); fn ("floor_band_db", c.floorBandDb); fn ("floor_min_frames", c.floorMinFrames);
    fn ("floor_cents", c.floorCents); fn ("floor_share", c.floorShare); fn ("floor_gate_lo_db", c.floorGateLoDb);
    fn ("floor_gate_hi_db", c.floorGateHiDb); fn ("decay_rate_db_s", c.decayRateDbS); fn ("decay_lo_db", c.decayLoDb);
    fn ("decay_hi_db", c.decayHiDb);
}

/** common.F0Track: one value per frame, frame k centred at k * hopS. */
struct F0Track
{
    double hopS = dsp::kF0HopS;
    std::vector<double> f0Cents;        // MIDI cents, NaN where unvoiced
    std::vector<double> voicingProb;    // 0..1, >= 0.5 exactly on voiced frames
    std::vector<double> periodicity;    // normalised correlation at the period used (>= 0.001 voiced, 0 unvoiced)

    size_t size() const noexcept { return f0Cents.size(); }
    /** common.F0Track.voiced: voicing_prob >= threshold and f0 finite. */
    bool voiced (size_t k, double threshold = 0.5) const noexcept
    {
        return voicingProb[k] >= threshold && std::isfinite (f0Cents[k]);
    }
};

/** The intermediate arrays of f0.track_debug (same names in the comments), plus a few the Python does not return
    (marked "C++ only") that make a disagreement traceable. Per-frame arrays have nF entries; candF / candR are
    nF x maxCandidates and hyp nF x maxHypotheses, row-major. */
struct F0Debug
{
    // ---- inputs (parity only)
    /** If set, used instead of common.resample (x, sr, 16000) as the stage-1 signal (the parity script passes the
        oracle's own 16 kHz signal to separate the resampler's last-bit noise from everything downstream). */
    const std::vector<double>* overrideY16 = nullptr;
    bool keepSignals = false;           // also keep y16 and xl below (they are large)
    std::vector<int64_t> probeFrames;   // frames whose stage-1 NCCF row r[tdet .. thi] is kept in probeR

    // ---- outputs
    int64_t sr = 0;                     // sr
    int64_t maxCandidates = 0, maxHypotheses = 0;
    std::vector<double> pathF;          // path_f (Hz, 0 = unvoiced)
    std::vector<double> candF, candR;   // cand_f, cand_r
    std::vector<int64_t> candN;         // cand_n
    std::vector<double> candD;          // C++ only: candidate strengths (cand_d, -1e30 where unused)
    std::vector<double> frameRms;       // C++ only: frame_rms
    std::vector<double> uvD;            // C++ only: uv_d
    double rmsRef = 0.0;                // rms_ref (the level reference: level_db counts from it)
    std::vector<double> levelDb;        // level_db
    std::vector<double> hyp;            // hyp
    std::vector<double> T, TL, pL1;     // T (after gap tracking), TL, pL1
    std::vector<uint8_t> useLong;       // use_long
    std::vector<double> Tfin;           // T_fin
    std::vector<double> p1, p2, p1c, p2c, p1e, p2e, pl, s1, s2;
    std::vector<double> fT, fP, bT, bP, chainP;     // C++ only: gap chains (forward / backward) and chain_p
    std::vector<double> centsRaw;       // C++ only: cents_raw before bridging
    std::vector<double> score;          // C++ only: min (p1e * f1, p2e * f2) (the voicing score)
    std::vector<double> aboveR, inBest; // above_r, in_best
    std::vector<double> partsDb;        // C++ only: _lower_partials_db where step 5 asked for it, else NaN
    std::vector<uint8_t> above;         // above
    std::vector<double> depth, gDecay, gFloor, gLocal, gate0, probRaw;
    int64_t nGap = 0, nBridge = 0, nHold = 0;   // n_gap, n_bridge, n_hold
    bool tonalFloor = false;            // tonal_floor
    double floorDb = std::numeric_limits<double>::quiet_NaN();     // floor_db
    double floorHz = std::numeric_limits<double>::quiet_NaN();     // floor_hz
    std::vector<double> y16, xl;        // C++ only, if keepSignals: stage-1 signal, low-passed source-rate signal
    std::vector<double> probeR;         // C++ only: probeFrames.size () x (thi - tdet + 1) NCCF rows (0 if out of range)

    // ---- wall-clock time of the stages (ms; C++ only, for the speed report)
    double msPrepare = 0, msResample = 0, msStage1 = 0, msViterbi = 0, msFir = 0, msStage2 = 0, msGap = 0, msChirp = 0, msVoicing = 0;

    // ---- derived constants (C++ only; the parity script compares them with the Python expressions)
    double cTol = 0, cRatio = 0, cRatio2 = 0, cGapRatio = 0, cAlpha = 0, cSil = 0, cMaxT = 0;
    int64_t cW1 = 0, cTlo = 0, cTdet = 0, cThi = 0, cPadA = 0, cPad = 0, cFirTaps = 0;
};

enum class AnalysisStatus
{
    ok = 0,
    badLayout,          // f0.mono_checked's ValueError: more than 16 channels and more channels than samples
    outOfMemory,
    invalidArgument,    // checkTrackArgs / checkMarksArgs give the reason
    cancelled           // RunOptions::cancel read true
};

const char* toString (AnalysisStatus) noexcept;

/** How a call runs. The result never depends on these (only how long it takes and whether it finishes). */
struct RunOptions
{
    /** Threads that work on the call, the calling thread included. 1 (the default) runs everything on the caller and
        starts no thread, which is what a job on a shared pool wants (DESIGN.md section 8: the pool already has 2-4
        threads); 0 = std::thread::hardware_concurrency (stand-alone tools). The worker threads take over the caller's
        floating-point control state (rounding, flush-to-zero, denormals-are-zero), so a job under ScopedNoDenormals
        computes every frame in that mode, whatever thread computes it. */
    int numThreads = 1;
    /** Optional. Polled before every chunk of a frame loop (well under 1 ms of work each) and between the whole-take
        steps (mono mix, 16 kHz resampling, which are not split; measured latency in docs/port_f0.md section 6); once
        it reads true the call stops and returns AnalysisStatus::cancelled with an empty result. */
    const std::atomic<bool>* cancel = nullptr;

    bool isCancelled() const noexcept { return cancel != nullptr && cancel->load (std::memory_order_relaxed); }
};

/** The accepted sample rates: sr finite and Python's round (sr) in [1, kMaxSampleRate]. The Python accepts any sr
    whose round() is >= 1 (0 and below raise ZeroDivisionError / ValueError); the upper limit only keeps the C++
    conversion of round (sr) to int64 and every window derived from it defined. */
constexpr double kMaxSampleRate = 2147483647.0;
/** The lowest accepted fmin (Hz). The Python accepts any fmin > 0, but its stage-1 correlation costs about
    (16000 / fmin)^2 operations per frame, so below 1 Hz (2.6e8 per frame) a take would take hours; the limit also
    keeps every lag and window derived from sr / fmin far inside int64. */
constexpr double kMinFminHz = 1.0;

/** Why trackF0 refuses these arguments (AnalysisStatus::invalidArgument), or nullptr if it accepts them:
    numSamples < 0 or numChannels < 0; a null channel pointer while numSamples > 0; sr not finite or round (sr) outside
    [1, kMaxSampleRate]; fmin or fmax not finite, fmin < kMinFminHz or fmin > fmax. The F0Config is not checked (it is
    a set of program constants, like the Python's frozen DEFAULT_CONFIG; see docs/port_f0.md section 1). */
const char* checkTrackArgs (const double* const* channels, int numChannels, int64_t numSamples, double sr, double fmin,
                            double fmax) noexcept;

/** f0.track_debug (x, sr, fmin, fmax, config): F0 track of a take.
    channels: numChannels pointers to numSamples float64 samples each (one channel = Python's (n,), several = (channels,
    n); the mid is analysed). sr is rounded to whole Hz (Python round). debug: optional intermediate arrays. Never
    throws; on any status other than ok, out is empty. */
AnalysisStatus trackF0 (const double* const* channels, int numChannels, int64_t numSamples, double sr, F0Track& out,
                        const F0Config& config = {}, double fmin = dsp::kF0MinHz, double fmax = dsp::kF0MaxHz,
                        F0Debug* debug = nullptr, const RunOptions& run = {}) noexcept;

//==============================================================================
// Building blocks shared with Marks.cpp (they mirror f0.py functions that marks.py imports), and the two rules of the
// tracker that the parity test calls alone.
namespace f0detail
{
    /** f0.mono_checked: common.mono (mean over channels, numpy's order) with non-finite samples set to 0. False for
        the layout Python rejects (more than 16 channels and more channels than samples). Allocates. */
    bool monoChecked (const double* const* channels, int numChannels, int64_t numSamples, std::vector<double>& out);

    /** f0.normalise_peak: scale to peak 1 by a power of two (in place; nothing for an all-zero signal). */
    void normalisePeak (std::vector<double>& x) noexcept;

    /** f0.lowpass_fir: odd-length Kaiser-window low-pass FIR, unit DC gain. Bit for bit (np.i0 = dsp::besselI0,
        np.sinc = dsp::npSinc, h.sum () = dsp::npSum). Allocates. */
    std::vector<double> lowpassFir (double sr, double passHz, double stopHz, double attenDb);

    /** f0._fir_same: y[i] = sum_k h[k] x[i + M - k] (k ascending, terms outside x skipped), zero-phase for symmetric
        h of odd length 2M + 1. Bit for bit (each output summed in the same order); split over threads by output.
        Returns false if cancelled (y incomplete) or if a worker failed (never for valid input). */
    bool firSame (const double* x, int64_t n, const double* h, int64_t taps, double* y, int numThreads,
                  const std::atomic<bool>* cancel) noexcept;

    /** Scratch of refine() (one per thread; grows as needed, may throw std::bad_alloc). */
    struct RefineScratch
    {
        std::vector<double> sAB, sB, sBB, w;
        std::vector<uint8_t> done;
    };

    struct RefineResult
    {
        double lag = 0.0, r = 0.0, sym = 0.0;
    };

    /** f0._refine (x, c, Lc, W, ratio, H, alpha, iters, max_moves, a_fixed): best normalised cross-correlation lag
        near Lc at frame centre c (indices into x, which must be padded as the Python pads it). Bit for bit. */
    RefineResult refine (const double* x, int64_t c, double Lc, int64_t W, double ratio, int H, double alpha, int iters,
                         int maxMoves, int64_t aFixed, RefineScratch& scratch);

    /** f0._level_reference: the RMS the level gates count from. The loudest frame, but at most refOverDb above the higher
        one of two levels: the one the take's steady frames reach for refHeldS in total and the one its steady pitched
        frames reach for refPitchS in total (steady: not fallen by more than refFallDb within refFallS). A take with fewer
        such frames keeps the loudest one (as does a config whose times round to 0 frames: the Python raises). */
    double levelReference (const std::vector<double>& frameRms, const std::vector<uint8_t>& pitched, const F0Config& cfg);

    /** f0._hold_tracked: voices a hole of 1 .. maxGap frames between two runs of >= minRun frames where the refined pitch
        goes on (no step above stepC between neighbouring frames, the sides at most sideC apart, open and pl >= plMin in
        every frame of the hole, pl >= plMean on average). Shorter runs are passed over: they do not become the left side
        of the next hole. Returns the number of frames voiced (n_hold). */
    int64_t holdTracked (std::vector<uint8_t>& voicedIo, const std::vector<double>& cents, const std::vector<double>& pl,
                         const std::vector<uint8_t>& open, int64_t maxGap, double stepC, double sideC, double plMean,
                         double plMin, int64_t minRun);

    /** Number of worker threads for numThreads (0 = std::thread::hardware_concurrency, at most 64, at least 1). */
    int resolveThreads (int numThreads) noexcept;

    /** The floating-point control state of a thread: on x86 the MXCSR control bits (rounding, exception masks,
        flush-to-zero, denormals-are-zero), on AArch64 the FPCR; elsewhere nothing (valid = false). */
    struct FpControl
    {
        uint64_t bits = 0;
        bool valid = false;
    };
    /** The calling thread's state. */
    FpControl captureFpControl() noexcept;
    /** Makes the calling thread's state c (keeps its own exception status flags). */
    void applyFpControl (const FpControl& c) noexcept;

    /** Runs body (begin, end) over [0, count) in chunks of 'grain' indices, claimed through an atomic counter by up to
        numThreads threads (the caller's thread included). The body must write only outputs owned by its indices, so
        the result does not depend on scheduling; the started threads take over the caller's floating-point control
        state first (captureFpControl), so every chunk is computed in the same mode, flush-to-zero included. Before
        each chunk the cancel flag (may be null) is polled; once it reads true no further chunk starts. Returns false
        if cancelled (the outputs are then incomplete) or if the body threw (std::bad_alloc) in any thread; if a thread
        cannot be started the remaining threads (at least the caller's) do its share. */
    template <typename Body>
    bool parallelFor (int64_t count, int64_t grain, int numThreads, const std::atomic<bool>* cancel,
                      Body&& body) noexcept
    {
        if (count <= 0)
            return ! (cancel != nullptr && cancel->load (std::memory_order_relaxed));
        grain = grain < 1 ? 1 : grain;
        const int64_t chunks = (count + grain - 1) / grain;
        int nt = resolveThreads (numThreads);
        if ((int64_t) nt > chunks)
            nt = (int) chunks;
        std::atomic<int64_t> next { 0 };
        std::atomic<bool> failed { false };
        auto worker = [&]() noexcept
        {
            try
            {
                for (;;)
                {
                    if (failed.load (std::memory_order_relaxed))
                        return;
                    if (cancel != nullptr && cancel->load (std::memory_order_relaxed))
                    {
                        failed = true;
                        return;
                    }
                    const int64_t b = next.fetch_add (grain);
                    if (b >= count)
                        return;
                    body (b, b + grain < count ? b + grain : count);
                }
            }
            catch (...)
            {
                failed = true;
            }
        };
        std::vector<std::thread> pool;
        if (nt > 1)
        {
            const FpControl fp = captureFpControl();
            auto started = [&fp, &worker]() noexcept
            {
                applyFpControl (fp);
                worker();
            };
            try
            {
                pool.reserve ((size_t) (nt - 1));
                for (int t = 1; t < nt; ++t)
                    pool.emplace_back (started);
            }
            catch (...)
            {
                // could not start more threads: the running ones (and the caller below) take the remaining chunks
            }
        }
        worker();
        for (auto& t : pool)
            t.join();
        return ! failed.load();
    }

    /** A zero-padded copy of a signal with extra zero 'slack' on both sides beyond the Python's padding: index i of
        data() is index i of the Python's padded array (valid for -slack <= i < size + slack), so a read that the
        Python's numba code would make just outside its array (it does not bound-check) stays inside this buffer. */
    struct PaddedSignal
    {
        std::vector<double> buffer;
        int64_t slack = 0, size = 0;
        /** size = n + 2 * pad, x[0 .. n) copied to [pad, pad + n). Allocates. */
        void assign (const double* x, int64_t n, int64_t pad, int64_t slackSamples);
        const double* data() const noexcept { return buffer.data() + slack; }
        double* data() noexcept { return buffer.data() + slack; }
    };
} // namespace f0detail

} // namespace nazori::analysis
