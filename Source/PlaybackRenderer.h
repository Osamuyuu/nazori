// ARA playback renderer: plays the regions assigned to this plug-in instance (DESIGN.md section 1).
//
// Real time: no blocking locks, no allocation, no host reads. For each region it copies
//   - the corrected snapshot, when the region is a target whose correction for the current inputs is published (at
//     another playback rate: its rate-converted copy);
//   - while a new correction is being made: the previous one, if it was made for the same placement of the region;
//   - otherwise the source audio unchanged from the plug-in's own source cache (bit-exact at the source rate; at
//     another playback rate the region's rate-converted copy, or, until that is made, converted in the block with a
//     short kernel: Resampler::processLight);
//   - otherwise silence.
// Not real time (Realtime::no: bounce / Render): before copying, the missing work for this block is listed inside the
// edit gate and done on the calling thread outside it (DocumentController::collectBounceWork / runBounceWork), so a
// bounce never contains uncorrected audio and a host edit never waits for that work. A bounce plays only a
// CONSOLIDATED correction (a full render; DESIGN_edit.md 9.1 step 8): region patches of the note editor are real time
// only, a bounce right after an edit makes the full correction itself.
// The compare mode (the editor's 원본 / 자동 / 최종, DESIGN_edit 8.6) applies to real-time playback only: 원본 plays
// the original, 자동 the automatic-only render (while it is not ready: the final one), 최종 the correction; a bounce
// always contains the correction.
// The switch crossfade (DESIGN_edit 9.1 step 6): whenever a region goes on with other audio than it played in the last
// block, real time crossfades over 5 ms: a snapshot replaced by a new one (a region patch, a consolidation, a parameter
// change; the old one is kept alive for 250 ms as RegionShared::fadeFrom), 원본 / 자동 / 최종, the first correction or
// the finished rate copy taking over from the original.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <limits>
#include <vector>

namespace nazori
{

class NazoriDocumentController;
class NazoriPlaybackRegion;
struct ChunkedAudio;
struct SourceAudio;
struct SourceCache;

class NazoriPlaybackRenderer : public juce::ARAPlaybackRenderer
{
public:
    explicit NazoriPlaybackRenderer (ARA::PlugIn::DocumentController* dc);
    ~NazoriPlaybackRenderer() override;

    void prepareToPlay (double sampleRate, int maximumSamplesPerBlock, int numChannels,
                        juce::AudioProcessor::ProcessingPrecision, AlwaysNonRealtime) override;
    void releaseResources() override;

    bool processBlock (juce::AudioBuffer<float>&, juce::AudioProcessor::Realtime,
                       const juce::AudioPlayHead::PositionInfo&) noexcept override;
    bool processBlock (juce::AudioBuffer<double>&, juce::AudioProcessor::Realtime,
                       const juce::AudioPlayHead::PositionInfo&) noexcept override;

private:
    template <typename Sample>
    bool render (juce::AudioBuffer<Sample>&, juce::AudioProcessor::Realtime, const juce::AudioPlayHead::PositionInfo&) noexcept;
    template <typename Sample>
    bool renderRegion (NazoriPlaybackRegion&, juce::AudioBuffer<Sample>&, int64_t blockStart, bool realtime, int compareMode,
                       bool add, bool& incomplete) noexcept;
    /** Bounce: does what the regions need for [blockStart, blockStart + numSamples) on this thread, outside the gate. */
    void prepareBounce (int64_t blockStart, int numSamples) noexcept;
    bool enterGateForBounce() noexcept;

    /** What one region played in the last real-time block, for the switch crossfade (audio thread only). */
    struct Played
    {
        const void* region = nullptr;
        const void* last = nullptr;         // the voice (Voice::id) played last
        const void* fadeOld = nullptr;      // fading from this one (while the region still holds it)
        int64_t fadeStart = 0;              // song sample where the fade began
        int64_t next = 0;                   // the song sample after the last block: a jump starts without a fade
        uint64_t used = 0;
    };
    Played& playedFor (const void* region) noexcept;
    /** One audio a region can play: the original (a block of its source, or its copy at the playback rate), a render at
        the source's rate, or a render's rate copy. */
    struct Voice
    {
        const void* id = nullptr;                                   // names it in Played (the original: the RegionShared)
        const ChunkedAudio* chunks = nullptr;
        const std::vector<std::vector<float>>* flat = nullptr;
        int64_t shift = 0;                                          // song sample n is its sample n + shift
        const SourceCache* live = nullptr;                          // converted in the block (no rate copy yet): song
        double livePos = 0.0, liveStep = 0.0;                       // sample n lies at livePos + n x liveStep in it
        double playRate = 0.0;
        int64_t lo = std::numeric_limits<int64_t>::min(), hi = std::numeric_limits<int64_t>::max();   // plays in [lo, hi)
    };
    template <typename Sample>
    static void putVoice (juce::AudioBuffer<Sample>&, int off, int count, int64_t from, const Voice&, bool add) noexcept;
    template <typename Sample>
    void putWithFade (juce::AudioBuffer<Sample>&, int off, int count, int64_t from, const Voice& now, const Voice* old,
                      int64_t fadeStart, bool add) noexcept;

    NazoriDocumentController& doc;
    double sampleRate = 44100.0;
    double registeredRate = 0.0;
    int maxBlock = 0, numChannels = 0;
    std::array<Played, 32> played {};                   // the regions of the last blocks, the least recent reused
    uint64_t playedClock = 0;
    juce::AudioBuffer<float> scratchOld, scratchNew;    // the crossfade's two sources (prepareToPlay sizes them)
};

} // namespace nazori
