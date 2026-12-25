// The automatic level match (레벨 맞춤, since 1.1.0): the target's loudness follows the reference's, phrase by phrase.
//
//   levelTrack   the K-weighted power (ITU-R BS.1770, the channels added up) and the sample peak of a take per 10 ms frame
//   soundLevel   how loud a take is where it sounds; heardWeight: what is so far below that that it is no singing of its own
//                but another voice or the backing in the headphones, or the room
//   levelMatch   the gain that brings the target's loudness to the reference's, over the plan's grid of target input time
//
// The gain is measured only where both takes sound (voiced frames and consonants; breaths follow the phrase beside them) and
// the target follows the reference, in a Hann window of 0.8 s, and moves on in a straight line (in dB) across the pauses. Where
// little sound speaks for a value, or none for longer than 0.8 s (a phrase that stays as it was recorded), it is the take's
// median gain or near it. On 435 pairs of real takes of one line the difference of
// loudness (0.4 s windows) that one gain per take leaves falls from 2.1 to 1.0 dB (the same singer) and from 3.0 to 1.3 dB
// (another one), the gain moving 3 dB per second at the median and 10 to 14 at the 95th percentile. What was changed by hand on
// the reference's own notes is followed as it is, note by note (a muted note is not: the target keeps the level beside it). The
// channels are added up as a DAW's stereo bus does: a mono channel comes in 3 dB down on each side. Where another event goes on
// with the same recording (a cut), both measure across the cut and come to the same gain there.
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
/** The same of the recording beside a take: the last frames before it (centred at -count .. -1 hops), the first ones after its
    own 'frames' (at frames .. frames + count - 1). At most 'most' frames, fewer where the context is shorter. */
LevelTrack levelBefore (const Take& pre, double hopS, size_t most);
LevelTrack levelAfter (const Take& take, const Take& post, double hopS, size_t frames, size_t most);

/** The level of a take where it sounds, in dB: 70 % of its frames' power^0.75 (without silence) lies in frames at least as loud. It is
    near the mean level of the singing, however much quiet bleed there is and however short a shout. -infinity without sound. */
double soundLevel (const LevelTrack& track, const std::vector<int8_t>& classes);
/** How much a frame that much below (dB, negative) such a level counts as sung: 1 down to -24, 0 from -30 on. */
inline double heardWeight (double db) noexcept { return db >= -24.0 ? 1.0 : db > -30.0 ? (db + 30.0) / 6.0 : 0.0; }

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
    /** Per grid point how much of the correction the phrase gets (followedConfidence): 0 .. 1. Null = 1. A phrase that stays as
        it was recorded is not measured: it gets the gain of the phrases beside it. */
    const std::vector<double>* follow = nullptr;
    /** The recording beyond the event's ends (levelBefore / levelAfter), where another event goes on with it. */
    const LevelTrack* before = nullptr;
    const LevelTrack* after = nullptr;
    double amount = 1.0;                                    // 레벨 맞춤: 0 .. 1 of the gain (in dB)
};

/** The gain per grid point, linear; empty where there is nothing to match, or nothing to change (all within 0.05 dB). At
    most 24 dB either way, at most about 12 dB away from the take's median (a passage that would need 20 more has other sound in
    it than the reference: it goes with those beside it); none where the whole take would need more than 33 dB: that is no
    recording of the same kind. What the reference's own edits did to its level (moves) comes on top, as it is. A gain above 1
    never lifts a sample peak of the recording above -1 dBFS. medianDb: the take's median gain times amount (0 when empty). */
std::vector<double> levelMatch (const LevelMatchInput& in, double* medianDb = nullptr);

} // namespace nazori::engine
