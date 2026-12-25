// Constants and small helpers of the Python reference's common.py (proto/nazori/common.py), shared by every module
// of the port so they are defined once. Units (DESIGN.md section 2): seconds, MIDI cents (NaN = unvoiced), int64
// sample positions at the take's own rate; frame k of a hop-h grid is centred at k * h (the first one at t = 0).
#pragma once

#include "FloatingPoint.h"   // first: the port's floating-point model (no contraction) for the whole translation unit

#include <cstdint>
#include <vector>

namespace nazori::dsp
{

// common.py constants
constexpr int kAnalysisSr = 16000;          // ANALYSIS_SR: rate of the mono mix used for features / coarse F0
constexpr double kF0HopS = 0.0025;          // F0_HOP_S
constexpr double kFeatHopS = 0.010;         // FEAT_HOP_S (fine alignment features)
constexpr double kCoarseHopS = 0.020;       // COARSE_HOP_S
constexpr double kMapStepS = 0.001;         // MAP_STEP_S (dense time map / pitch-shift grid)
constexpr double kF0MinHz = 50.0;           // F0_MIN_HZ
constexpr double kF0MaxHz = 1100.0;         // F0_MAX_HZ

/** Frame classes on the 10 ms grid (common.CLS_*; int8 in Python). */
enum FrameClass : int8_t { kClsSilence = 0, kClsBreath = 1, kClsConsonant = 2, kClsVoiced = 3 };

/** common.hz_to_cents for one value: 6900 + 1200 * log2 (f / 440) where f > 0, else NaN (also for NaN f).
    Bit for bit (numpy's float64 log2 is the MSVC runtime's log2; check_infra.py checks it). */
double hzToCents (double f) noexcept;

/** common.cents_to_hz: 440 * 2 ^ ((c - 6900) / 1200) with std::pow; NaN in, NaN out. numpy calls the OS's
    ucrtbase pow, this build links the Windows SDK's static one: <= 2 ulp apart in ~0.1 % of values (check_infra). */
double centsToHz (double c) noexcept;

/** common.frame_times: centre time of frame k = k * hop (np.arange (n, dtype=float64) * hop). */
inline double frameTime (int64_t k, double hopSeconds) noexcept { return (double) k * hopSeconds; }

/** common.mono for (channels, n) input: x.mean (axis=0), i.e. per sample (0.0 + x0 + x1 + ...) / channels
    (numpy adds the rows in order); one channel is returned as is. float -> double conversion is exact.
    Allocates. */
std::vector<double> monoMix (const float* const* channels, int numChannels, int64_t numSamples);
std::vector<double> monoMix (const double* const* channels, int numChannels, int64_t numSamples);

/** monoMix of samples [first, first + count) written to out[0 .. count) (no allocation; per sample the same
    arithmetic as monoMix, so a take mixed in pieces equals the take mixed at once). */
void monoMixRange (const float* const* channels, int numChannels, int64_t first, int64_t count, double* out) noexcept;

} // namespace nazori::dsp
