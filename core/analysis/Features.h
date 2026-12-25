// Alignment features and frame classes: the C++ port of features.py (DESIGN.md sections 3.3, 3.4).
//
//   computeFeatures (x, sr, f0)  mirrors features.compute (x, sr, f0track)  -> Features of ONE take, 10 ms grid
//   computeFeaturesPart (...)    mirrors features.compute_part              -> the same of a take and of a part of it
//   takeFloor (level, bands, voiced, hop)  mirrors features.take_floor      -> the take's noise floor
//   pairFloor (ft, fr, mask)     mirrors features.pair_floor (ft, fr, mask) -> the noise floor a pair is read under
//   pairView (f, floor)          mirrors features.pair_view (f, floor)      -> Features as the alignment costs read them
//   coarsen (features)           mirrors features.coarsen (f)               -> Features on a 20 ms grid
//
// What computeFeatures returns: envelope = the 40 mel band powers relative to the take's reference power (linear,
// n x kNMels), energy = the frame LEVEL (1 + dB re the take's 95th percentile / kMinRangeDb; kEnergyDead for digital
// silence and frames with non-finite input), floor = the take's noise floor in the units of energy; onset, voiced,
// semitones, slope and classes from the take's own normalised energy (ownEnergy). The cepstral envelope (n x kNCeps)
// and the normalised energy are formed per pair by pairView, under the floor of the noisier take (pairFloor).
//
// The noise floor (takeFloor; the measurements behind it are in the module docstring of features.py): the 5th
// percentile of the live frames where the take holds a pause; the 5th percentile of the pause frames where the
// percentile sits in the voice although there is a pause; at most the bound of the minimum statistics (noiseBound)
// where there is no pause, and at least kFloorNoNoiseDb below the top where the quietest sound is voice.
//
// Frame k is centred at k * hop seconds of the take's own time; the number of frames is
// floor (duration / hop + 1e-9) + 1, independent of the sample rate. Units: seconds, Hz, semitones = MIDI note numbers
// (cents / 100), NaN = unvoiced. Every constant below carries its Python name.
//
// Parity with the Python (tools/parity/check_align.py, docs/port_align.md): the signal path up to the frames is the
// same arithmetic (common.resample, sosfilt, the mean, the periodic Hann window; bit for bit against resample_poly with
// the runtime's exp, within 9e-16 x max |x| of scipy); the frame energy and every percentile / median / mean / band
// sum are summed in numpy's order (bit for bit given the same frames). Three places cannot be bit for bit and carry a
// tolerance: the FFT (pocketfft's order, about 3e-16 relative), the mel and DCT matrix products and the slope
// regression's np.dot (numpy calls OpenBLAS: FMA and several accumulators; here plain sequential loops), and
// np.power in the mel edges (static UCRT pow vs the OS's, <= 1 ulp).
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

namespace nazori::analysis
{

// features.py constants
constexpr double kWinS = 0.025;                 // WIN_S: analysis window (s)
constexpr int kNFft = 512;                      // N_FFT at 16 kHz
constexpr int kNMels = 40;                      // N_MELS
constexpr double kMelFminHz = 80.0;             // MEL_FMIN_HZ
constexpr double kMelFmaxHz = 7600.0;           // MEL_FMAX_HZ
constexpr int kNCeps = 12;                      // N_CEPS: c1..c12
constexpr int kNOnsetBands = 3;                 // bands <1 kHz, 1-4 kHz, >4 kHz
constexpr int kOnsetLagFrames = 2;              // ONSET_LAG_FRAMES
constexpr double kOnsetDecayS = 0.100;          // ONSET_DECAY_S
constexpr double kOnsetBandEdgesHz[2] = { 1000.0, 4000.0 };   // ONSET_BAND_EDGES_HZ
constexpr double kHfSplitHz = 4000.0;           // HF_SPLIT_HZ
constexpr double kDigitalSilenceMs = 1e-20;     // DIGITAL_SILENCE_MS
constexpr double kFloorBelowTopDb = 100.0;      // FLOOR_BELOW_TOP_DB
constexpr double kDbEps = 1e-30;                // DB_EPS
constexpr double kMinRangeDb = 30.0;            // MIN_RANGE_DB
constexpr double kEnergyFloorPct = 5.0;         // ENERGY_FLOOR_PCT
constexpr double kEnergyTopPct = 95.0;          // ENERGY_TOP_PCT
constexpr double kSilenceE = 0.20;              // SILENCE_E
constexpr double kVoicedMinE = 0.08;            // VOICED_MIN_E
constexpr double kConsonantHfRatio = 0.35;      // CONSONANT_HF_RATIO
constexpr double kConsonantE = 0.60;            // CONSONANT_E
constexpr double kBurstOnset = 0.40;            // BURST_ONSET
constexpr double kVoicingThreshold = 0.5;       // VOICING_THRESHOLD
constexpr double kSlopeHalfS = 0.015;           // SLOPE_HALF_S
// per-pair floor (features.py module docstring)
constexpr double kMelFloorRel = 1e-7;           // MEL_FLOOR_REL: log-mel floor, 70 dB below the take's reference power
constexpr double kEnergyDead = -4.0;            // ENERGY_DEAD: Features::energy of digital silence / non-finite frames
constexpr double kEnergyLiveMin = -3.0;         // ENERGY_LIVE_MIN: frames above this level are live
constexpr double kNoiseMask = 4.0;              // NOISE_MASK: pair band floor = this x the band noise
constexpr double kNoiseRunS = 0.10;             // NOISE_RUN_S: noise frames come from silence runs of at least this ...
constexpr double kNoiseEdgeS = 0.02;            // NOISE_EDGE_S: ... without their first / last 20 ms
constexpr int kNoiseMinFrames = 6;              // NOISE_MIN_FRAMES: fewer noise frames: no noise estimate
// the take's noise floor and the bound of the minimum statistics
constexpr double kFloorVoicedShare = 0.3;       // FLOOR_VOICED_SHARE: more voiced frames at the floor: it sits in the voice
constexpr double kFloorNoNoiseDb = 40.0;        // FLOOR_NO_NOISE_DB: floor of a take whose quietest sound is voice
constexpr double kBoundFactor = 4.0;            // BOUND_FACTOR: noise bound = this x the lowest mean ...
constexpr int kBoundFrames = 5;                 // BOUND_FRAMES: ... of this many successive frames ...
constexpr int kBoundGuardFrames = 3;            // BOUND_GUARD_FRAMES: ... with no dead frame within this distance
constexpr double kLowestFloor = 1.0 - kFloorBelowTopDb / kMinRangeDb;   // LOWEST_FLOOR

/** features.HP_SOS: 4th-order Butterworth high-pass, 50 Hz at 16 kHz (b0, b1, b2, a0, a1, a2) per section. */
extern const double kHpSos[2][6];

/** A read-only view of an F0 track (common.F0Track): one value per frame, frame k centred at k * hopS.
    Only f0_cents and voicing_prob are read (periodicity is not used by the features or the alignment). */
struct F0View
{
    double hopS = 0.0025;
    const double* f0Cents = nullptr;        // NaN where unvoiced
    const double* voicingProb = nullptr;    // 0..1
    size_t size = 0;
};

/** A view of any track type with members hopS, f0Cents and voicingProb (std::vector<double>), e.g. the F0 port's
    analysis::F0Track; the track must outlive the view. */
template <typename Track>
F0View viewOf (const Track& t) noexcept
{
    F0View v;
    v.hopS = t.hopS;
    v.f0Cents = t.f0Cents.data();
    v.voicingProb = t.voicingProb.data();
    v.size = t.f0Cents.size() < t.voicingProb.size() ? t.f0Cents.size() : t.voicingProb.size();
    return v;
}

/** common.Features: alignment features of one take, all arrays with one entry (row) per frame. The meaning of
    envelope and energy depends on who made it:
      computeFeatures: envelope n x kNMels, row-major: mel band powers / the take's reference power (linear, >= 0);
                       energy: the frame level (1 = the take's 95th percentile, 0 = kMinRangeDb below it, negative
                       below that, kEnergyDead for dead frames)
      pairView:        envelope n x kNCeps: cepstral envelope c1..c12 under the pair floor, mean removed;
                       energy: normalised, 0 (floor) .. 1 (95th percentile), <= 1.5
    The envelope's width is envelope.size () / n. */
struct Features
{
    double hopS = 0.010;
    size_t n = 0;                           // number of frames
    std::vector<double> envelope;           // n x width, row-major (see above)
    std::vector<double> onset;              // n x kNOnsetBands, row-major: decayed onset strength
    std::vector<double> energy;             // n (see above)
    std::vector<uint8_t> voiced;            // n: 0 / 1
    std::vector<double> semitones;          // n: F0 in semitones (MIDI), NaN unvoiced
    std::vector<double> slope;              // n: F0 slope in semitones per frame, NaN unvoiced
    std::vector<int8_t> classes;            // n: dsp::FrameClass per frame
    double floor = std::numeric_limits<double>::quiet_NaN();   // computeFeatures: the take's noise floor (units of
                                            // energy); NaN in a pair view and in a coarse copy

    size_t size() const noexcept { return n; }
    size_t envelopeWidth() const noexcept { return n > 0 ? envelope.size() / n : 0; }
};

/** features.PairFloor.info: what pairFloor measured (align's debug['noise']). NaN where the Python has None. */
struct PairFloorInfo
{
    double mask = 0.0;                      // mask
    int64_t noiseFramesTgt = 0, noiseFramesRef = 0;     // noise_frames_tgt / _ref
    double noiseDbTgt = 0.0, noiseDbRef = 0.0;          // noise_db_tgt / _ref (NaN: no noise estimate)
    double rangeDbTgt = 0.0, rangeDbRef = 0.0;          // range_db_tgt / _ref: (1 - view floor) x kMinRangeDb
    double pairRangeDb = 0.0;                           // pair_range_db (NaN: neither take has a noise estimate)
    double bandFloorDb = 0.0;                           // band_floor_db: 10 log10 of the band floor's sum
};

/** features.PairFloor: band: the floor added to the relative band powers before the log (one value per envelope
    column of computeFeatures); energy: the floor in the units of Features::energy (hasEnergy false: each take keeps
    its own). */
struct PairFloor
{
    std::vector<double> band;
    bool hasEnergy = false;
    double energy = 0.0;
    PairFloorInfo info;
};

/** What features.compute reports with its RuntimeWarning (non-finite input samples). */
struct FeatureInfo
{
    int64_t nonFiniteSamples = 0;   // NaN / +-inf input samples replaced by 0
    int64_t silencedFrames = 0;     // frames whose window touches one of them (forced to class silence)
};

/** features.n_frames_for: floor (n_samples / sr / hop + 1e-9) + 1. */
int64_t numFramesFor (int64_t numSamples, int64_t sr, double hopS) noexcept;

/** features.mel_filterbank (16 kHz, n_fft 512, 40 bands, 80 Hz - 7.6 kHz): triangular filters on the HTK mel scale,
    peak 1. weights: kNMels x (kNFft / 2 + 1) row-major; centres: kNMels values (Hz). Allocates. */
void melFilterbank (std::vector<double>& weights, std::vector<double>& centresHz);

/** features.dct_matrix (n_in, n_out): orthonormal DCT-II rows 0 .. n_out - 1, n_out x n_in row-major. Allocates. */
std::vector<double> dctMatrix (int nIn, int nOut);

/** features.periodic_hann (n): 0.5 - 0.5 cos (2 pi k / n). Allocates. */
std::vector<double> periodicHann (int n);

/** Bounds computeFeatures accepts for sr and hopS: both go through int (round (...)), which must stay defined. */
constexpr double kMaxFeatureSampleRate = 1e9;
constexpr double kMaxHopS = 1e3;

/** features.compute (x, sr, f0track, hop_s) on a mono signal (use dsp::monoMix first for several channels: Python's
    common.mono). sr is rounded to whole Hz as Python's int (round (sr)) does. Returns false (out untouched) only for
    an unusable argument (sr not in (0, kMaxFeatureSampleRate], hopS not in (0, kMaxHopS] or not a positive multiple of
    1 / 16000 s, an F0 hop that is not > 0, f0 with null arrays and size > 0), or when 'cancel' (optional) was set:
    it is polled between the stages and every 2048 frames of the FFT loop (the engine's Progress, docs/engine.md 4).
    Allocates (std::bad_alloc is the only exception that can leave here). */
bool computeFeatures (const double* x, int64_t numSamples, double sr, const F0View& f0, Features& out,
                      FeatureInfo* info = nullptr, double hopS = 0.010, const std::atomic<bool>* cancel = nullptr);

/** features.compute_part (x, sr, f0track, first, n): 'whole' = computeFeatures of the take; 'part' = the Features of
    its frames first .. first + count - 1 as a take of its own whose audio goes on at both ends: the level scale, the
    noise floor, the onset scale and the classes come from those frames only, whatever is louder or softer beside them
    (the frames are clipped to the take's, as a Python slice). Returns, cancels and allocates like computeFeatures;
    whole and part are untouched when it returns false. */
bool computeFeaturesPart (const double* x, int64_t numSamples, double sr, const F0View& f0, int64_t first,
                          int64_t count, Features& whole, Features& part, FeatureInfo* info = nullptr,
                          double hopS = 0.010, const std::atomic<bool>* cancel = nullptr);

/** features.coarsen (f): 20 ms copy, coarse frame j centred at fine frame 2j (align coarsens the pair views).
    Allocates. */
Features coarsen (const Features& f);

/** features.energy_floor (level): the 5th percentile of the live frames' level in the units of Features::energy
    (computeFeatures'; live: level > kEnergyLiveMin; all frames when fewer than max (10, 5 %) are live), never below
    kLowestFloor (also the result for no frames): the noise floor of a take that has pauses (takeFloor decides). */
double energyFloor (const double* level, size_t n);

/** features.noise_bound (bands, level): what the stationary noise of a take cannot exceed, per band (relative power;
    bands: n x width, row-major): kBoundFactor x the lowest mean of kBoundFrames successive frames. Frames read: live,
    without a dead one within +-kBoundGuardFrames (the frames outside the take count as dead), in time order with the
    others left out; fewer than kBoundFrames of those: the live frames; fewer again: kBoundFactor x their mean (0
    without any). Allocates. */
std::vector<double> noiseBound (const double* bands, size_t width, const double* level, size_t n);

/** features.take_floor (level, bands, voiced, hop_s): the noise floor of a take in the units of Features::energy (the
    rule: head of this file). voiced: the F0 track's voicing per frame, before any level test. Allocates. */
double takeFloor (const double* level, const double* bands, size_t width, const uint8_t* voiced, size_t n, double hopS);

/** features.floor_of (f): the stored noise floor (energyFloor for Features that carry none). */
double floorOf (const Features& f);

/** features.view_floor (f): the floor a take is read on in a pair: its own, at most the level of its noise bound. */
double viewFloor (const Features& f);

/** features._normalise_energy: clip ((level - floor) / max (1 - floor, 1), 0, 1.5) into out (n values; may alias). */
void normaliseEnergy (const double* level, size_t n, double floor, double* out) noexcept;

/** features.own_energy (f): the normalised energy of a computeFeatures result on its own floor. Allocates. */
std::vector<double> ownEnergy (const Features& f);

/** features._onset_strength (lm, energy, hop_s): (raw, decayed) 3-band onset strength of the log-mel frames lm
    (n x kNMels, row-major); energy: the normalised energy of the same frames. raw / onset: n x kNOnsetBands.
    Allocates. */
void onsetStrength (const double* lm, const double* energy, size_t n, double hopS, std::vector<double>& raw,
                    std::vector<double>& onset);

/** features.noise_frames (f): 1 per frame of the take's stationary noise: inside runs of class silence of at least
    floor (kNoiseRunS / hop + 0.5) frames, without floor (kNoiseEdgeS / hop + 0.5) frames at either end, and live
    (energy > kEnergyLiveMin). Allocates. */
std::vector<uint8_t> noiseFrames (const Features& f);

/** features.noise_profile (f): the band noise (one value per envelope column, relative to the take's reference power:
    the per-column median over the noise frames, at most the noise bound; all 0 with fewer than kNoiseMinFrames of
    them), the take's view floor and the number of noise frames. Allocates. */
void noiseProfile (const Features& f, std::vector<double>& bandNoise, double& viewFloorOut, int64_t& count);

/** features.pair_floor (ft, fr, mask): the floor both takes of a pair are read under; symmetric in ft / fr. mask <= 0:
    every take on its own floor. Both must be computeFeatures results of one envelope width. Allocates. */
PairFloor pairFloor (const Features& ft, const Features& fr, double mask = kNoiseMask);

/** features.pair_view (f, floor): take f (a computeFeatures result) as the alignment costs read it under the pair's
    floor: cepstral envelope c1..c12 of log (envelope + floor.band), mean over the active frames removed; energy
    normalised on max (its view floor, floor.energy); onset strength of that log-mel; voiced only where the energy is
    at least kVoicedMinE; silence where not voiced and below kSilenceE, else the take's own class, breath for a frame
    whose own class is silence (soft sound that the lower view floor brings back); semitones and slope NaN where not
    voiced. False (out untouched) if floor.band does not match the envelope's width. Allocates. */
bool pairView (const Features& f, const PairFloor& floor, Features& out);

/** features._sample_f0 (f0track, n_frames, hop_s): voicing, semitones and slope at the feature frame centres
    (exposed for the parity test). Allocates. */
void sampleF0 (const F0View& f0, size_t numFrames, double hopS, std::vector<uint8_t>& voiced,
               std::vector<double>& semitones, std::vector<double>& slope);

} // namespace nazori::analysis
