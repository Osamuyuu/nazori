// Band-limited evaluation of a sampled signal at arbitrary positions (Kaiser-windowed sinc), used for sample-rate
// conversion and sub-sample placement in the shell (source rate <-> playback rate, reference audio rendered onto a
// target's time window). C++17, no JUCE.
//
// Filter: windowed sinc with 64 zero crossings on each side at the lower of the two rates, Kaiser beta 12.3
// (about 120 dB stop-band and pass-band ripple around 1e-6), -6 dB point at 0.47 x the lower rate (pass band to
// about 0.44, stop band from about 0.50 of the lower rate). The kernel is tabulated at 2048 points per zero
// crossing and interpolated linearly (table error far below the filter's own ripple).
#pragma once

#include <cstdint>

namespace nazori
{

struct Resampler
{
    static constexpr int kHalfWidth = 64;            // zero crossings on each side (at the lower rate)
    static constexpr int kTableResolution = 2048;    // table points per zero crossing
    static constexpr double kCutoff = 0.94;          // -6 dB point, fraction of the lower Nyquist
    static constexpr double kBeta = 12.3;

    /** out[n] = x (firstPos + n * inRate / outRate) for n in [0, outLen), where x is the band-limited signal whose
        samples are in[k] (k in [0, inLen); zero outside) and positions are in input samples.
        When inRate == outRate and firstPos is a whole number this is an exact copy (bit-identical). */
    static void process (const float* in, int64_t inLen, double inRate,
                         float* out, int64_t outLen, double outRate, double firstPos) noexcept;

    /** The same with a short kernel (16 zero crossings a side: flat to 0.38 of the lower rate (-0.1 dB), -3 dB at
        0.425, images below -77 dB), a quarter of the work: for the audio thread while the full conversion is being
        made. No allocation once prepareLight() was called. */
    static void processLight (const float* in, int64_t inLen, double inRate,
                              float* out, int64_t outLen, double outRate, double firstPos) noexcept;
    static constexpr int kLightHalfWidth = 16;
    static int64_t lightSupport (double inRate, double outRate) noexcept;
    static void prepareLight();

    /** True (and the whole-sample offset in 'offset') when process() would be an exact copy. */
    static bool isExactCopy (double inRate, double outRate, double firstPos, int64_t& offset) noexcept;

    /** Number of input samples on each side of a position that contribute to it. */
    static int64_t support (double inRate, double outRate) noexcept;
};

} // namespace nazori
