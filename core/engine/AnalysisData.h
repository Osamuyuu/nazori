// What an nazori::Analysis holds (core/Engine.h). The plug-in shell never looks inside; the engine, its tools
// (NazoriCli) and the stub do.
//
// Mirrors common.Analysis of the Python reference (nazori/common.py): sr, n_samples, f0 (F0Track, with the marks'
// period fixes folded in), marks (int64 pitch marks), features (10 ms grid), duration_s; plus the fractional pitch
// marks (marks.pitch_marks_frac, which render.py takes as given when passed instead of the integer ones), the take's
// content hash and, for a take analysed with the recording beside it, what analysis.analyse_event returns besides the
// event's own Analysis (wide, first).
#pragma once

#include "../Engine.h"
#include "../analysis/F0.h"
#include "../analysis/Features.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace nazori
{

struct AnalysisData
{
    bool stub = false;                  // made by the stub engine: only sampleRate / numSamples are set

    // ---- the take
    double sampleRate = 0.0;            // the take's rate as given
    int64_t sr = 0;                     // Python's int (round (sr)): what every module works with (common.Analysis.sr)
    int64_t numSamples = 0;             // n_samples
    int numChannels = 0;
    double durationS = 0.0;             // duration_s = n_samples / float (sr)
    uint64_t contentHash = 0;           // engine::hashStretch (samples, rate, channels, kAnalysisVersion; with the
                                        // recording beside the take: that audio and the take's place in it too)

    // ---- results
    analysis::F0Track f0;               // f0.track: 2.5 ms frames, MIDI cents (NaN unvoiced), voicing_prob, periodicity
    std::vector<double> marksFrac;      // marks.pitch_marks_frac: fractional source-rate positions, sorted
    std::vector<int64_t> marks;         // marks.pitch_marks: floor (frac + 0.5), sorted, unique
    analysis::Features features;        // features.compute (compute_part with 'wide'): 10 ms grid
    analysis::FeatureInfo featureInfo;  // non-finite input samples read as 0, frames forced to silence for them
    bool hasFeatures = false;           // false for an analysis restored from an archive until analyse() completes it
    bool fromArchive = false;           // f0 / marks came from Analysis::deserialise (quantised)

    // ---- the recording beside the take (analysis.analyse_event, AnalyseOptions::context)
    /** The analysis of the whole stretch, the take with the audio before and after it; read by align () only. Null: the
        take was analysed alone (or nothing of the context is read). f0, marks and marksFrac above are its part inside
        the take, times and samples counted from the take's start; the level scale, the noise floor and the classes of
        'features' are the take's own. Its contentHash is 0 (no take of its own). */
    std::shared_ptr<const AnalysisData> wide;
    int64_t wideStart = 0;              // n_pre: samples of the stretch before the take, whole analysisRaster () steps
    int64_t wideFirst = 0;              // first: feature frames of the stretch before the take

    bool complete() const noexcept { return ! stub && hasFeatures; }
};

namespace engine
{
    /** Version of the analysis code (F0, marks, features and their configs). Part of every content hash and of the
        archive: an archived analysis of other code is not reused (Analysis::deserialise refuses it, the take is
        analysed again). Increase when any of them changes its results.
          1  Iteration 2a (oracle_2a)
          2  Iteration 2b (oracle_2b; analysis.ANALYSIS_FORMAT_VERSION 2): the F0 rules (subharm residual, harm),
             the marks' period check and the period-fix fold into the track, Features.envelope = 40 relative mel band
             powers and Features.energy = the frame level
          3  analysis.ANALYSIS_FORMAT_VERSION 3: another F0 tracker and marks, Features.floor and the classes made
             with it, a take analysed with the recording beside it */
    constexpr uint32_t kAnalysisVersion = 3;

    /** f0._n_frames: frames centred at k * F0_HOP_S for 0 <= k * hop <= duration (round (sr) as the modules use). */
    int64_t f0FrameCount (int64_t numSamples, int64_t sr) noexcept;

    /** The checksum Analysis::serialise () writes over its payload (exposed for the archive fuzz test in NazoriCli). */
    uint64_t archiveChecksum (const uint8_t* payload, size_t size) noexcept;
}

} // namespace nazori
