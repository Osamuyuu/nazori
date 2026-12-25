// The automatic level match (레벨 맞춤, since 1.1.0): the target's loudness follows the reference's, phrase by phrase.
//
//   levelTrack   the K-weighted power (ITU-R BS.1770, the channels added up) and the sample peak of a take per 10 ms frame
//   levelMatch   the gain that brings the target's loudness to the reference's, over the plan's grid of target input time
//
// The gain is measured only where both takes sound (voiced frames and consonants; breaths follow the phrase beside them), in
// a Hann window of 0.8 s, and moves on in a straight line (in dB) across the pauses. Where little sound speaks for a value it
// stays near the take's median gain. On 435 pairs of real takes of one line the difference of loudness (0.4 s windows) that
// one gain per take leaves falls from 2.1 to 1.0 dB (the same singer) and from 3.0 to 1.3 dB (another one), the gain moving
// 3 dB per second at the median and 10 to 14 at the 95th percentile. What was changed by hand on the reference's own notes
// is followed as it is, note by note (a muted note is not: the target keeps the level beside it). The channels are added up as
// a DAW's stereo bus does: a mono channel comes in 3 dB down on each side.
#pragma once

#include "../Engine.h"

#include <atomic>
#include <cstdint>
#include <vector>

namespace nazori::engine
{

struct LevelTrack
{
    std::vector<double> power;      // mean K-weighted square per frame, all channels added
    std::vector<float> peak;        // the largest |sample| of the frame, as recorded
};

/** Frames centred at k * hopS, k = 0 .. frames - 1. False when cancelled. Samples that are not finite read as 0. */
bool levelTrack (const Take& take, double hopS, size_t frames, LevelTrack& out, const std::atomic<bool>* cancel = nullptr);

struct LevelMatchInput
{
    const LevelTrack* reference = nullptr;
    const LevelTrack* target = nullptr;
    const std::vector<int8_t>* referenceClasses = nullptr;  // dsp::FrameClass per frame of hopS
    const std::vector<int8_t>* targetClasses = nullptr;
    double hopS = 0.010;
    const std::vector<double>* tau = nullptr;               // Alignment::tau: reference time per grid point
    double step = 0.001;
    const ReferenceExtent* extent = nullptr;                // null or empty = the whole reference
    const ReferenceMoves* moves = nullptr;                  // the reference's own edits: its gain is added (null = none)
    double amount = 1.0;                                    // 레벨 맞춤: 0 .. 1 of the gain (in dB)
};

/** The gain per grid point, linear; empty where there is nothing to match, or nothing to change (all within 0.05 dB). At
    most 24 dB either way, at most about 12 dB away from the take's median; what the reference's own edits did to its level
    (moves) comes on top, as it is. A gain above 1 never lifts a sample peak of the recording above -1 dBFS. medianDb: the
    take's median gain times amount (0 when empty). */
std::vector<double> levelMatch (const LevelMatchInput& in, double* medianDb = nullptr);

} // namespace nazori::engine
