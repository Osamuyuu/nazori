// Nazori engine API (namespace nazori, C++17, no JUCE).
//
// This header is the contract between the plug-in shell and the DSP engine (DESIGN.md section 2). The shell only
// talks to the engine through the types and functions declared here.
//
// Two implementations exist (docs/engine.md):
//   - the REAL engine (core/engine/*): the free functions below (analyse, align, plan, applyEdits, render,
//     makeCurves, correct): the C++ ports of the Python reference (analysis.py, f0.py, marks.py, features.py,
//     align.py, timemap.py, plan.py, render.py, chained as pipeline.correct does; parity: tools/parity/
//     check_engine.py, check_align.py, check_plan.py, check_render.py). It corrects the audio
//     (EngineImpl::rendersCorrections true). applyEdits is the seam for the user's manual edits: the note editor's
//     composition (core/edit, DESIGN_edit.md 7, docs/edit.md); renderRegion re-renders only the part of a take an
//     edit changed (DESIGN_edit.md 9, core/render/RenderRegion); segmentNotes / describeNotes / noteFreeRoom give the
//     note editor what it shows (docs/engine.md 15).
//   - the STUB engine (core/EngineStub.cpp, namespace nazori::stub): no analysis, identity everything, with test hooks
//     for the shell tests (tests/check_shell.py). The plug-in uses it only in builds with NAZORI_TEST_HOOKS when a
//     stub test variable is set in the environment (Source/DocumentController.cpp, activeEngine()).
//
// Units everywhere (DESIGN.md section 2): time in seconds (double), pitch in MIDI cents
// (6900 + 1200 * log2 (f / 440)), unvoiced = NaN, sample positions int64 at the take's own (source) rate.
//
// No function lets an exception escape: every entry point catches everything and returns a Status.
#pragma once

// the note editor's data model (Note, NoteList, GhostNote, NoteProp, NoteEdit, BoundaryEdit, ProtectedArea,
// TakeEdits, EditReport, AutomaticLayers): plain data, no JUCE (it brings core/plan/Planner.h and core/dsp/Common.h,
// whose floating-point pragma turns contraction off in the including file: harmless for the shell)
#include "edit/EditTypes.h"
// (P2) the commands and options of the note editor (edit::transitionCommand, editNoteCommand, PitchMacro, AttackRange)
// and the scales / keys (edit::scaleSnap, snapCentre, scaleMask, KeySuggestion): plain functions on plain data, no JUCE
#include "edit/Compose.h"
#include "edit/Scales.h"
// the keys of a song and the harmony of a take (docs/harmony.md): plain functions on plain data, no JUCE
#include "harmony/Harmony.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace nazori
{

//==============================================================================
// Results

enum class Status : int
{
    ok = 0,
    cancelled = 1,          // Progress::isCancelled() returned true
    invalidArgument = 2,    // a Take / Params / Plan that cannot be processed (no channels, no rate, size mismatch ...)
    outOfMemory = 3,        // an allocation failed (other work may have held the memory: worth another try later)
    internalError = 4,      // anything else that was caught
    /** correct () did not start a step because it would need more memory than Job::memory allows (MemoryBudget::
        acquire said no; JobResult::memoryNeededBytes / memoryStage say how much and where). It depends on the size of
        the takes (length, sample rate, channels), not on what else runs: the same inputs are refused again. */
    memoryLimit = 5,
    /** This engine does not implement the call (the stub's note-editor functions: it has no F0 track to segment). */
    notSupported = 6
};

const char* toString (Status) noexcept;

/** What became of a take as a whole (pipeline.correct's debug['state'], the strings of toString; pipeline.STATES).
    Everything but ok means the plan is the identity: the output is the input, bit for bit (DESIGN.md 5, take-level
    gate). plan() sets the first four (plan.build_plan); correct() refines them as pipeline.correct does
    (refineTakeState; the Iteration 2b states from the alignment first, then the 2a ones from the take). */
enum class TakeState : uint8_t
{
    ok = 0,                     // 'ok': corrected (as far as the strengths say)
    referenceMismatch = 1,      // 'reference does not match': matched share < PlanConfig::gateShare (0 by default: never)
    referenceNotCovering = 2,   // 'reference does not cover the target': none of its sound on the reference's extent
    targetSilent = 3,           // 'target is silent': no sound at all
    targetTooShort = 4,         // 'target too short to match': referenceMismatch, shorter than kMinMatchSeconds, sound
    midMixSilent = 5,           // 'target mid mix is silent': targetSilent in a take of two or more channels with one
                                // sample that is not 0: anti-phase channels, but just as well room tone or noise
                                // without a sound frame (pipeline.correct does not tell them apart)
    referenceSilent = 6,        // 'reference is silent' (Iteration 2b): referenceMismatch or referenceNotCovering, and
                                // align found no reference sound at all or none within reach of the target's sound
                                // (Alignment::referenceSilent)
    referenceTooNoisy = 7       // 'reference too noisy' (Iteration 2b): referenceMismatch, and more than
                                // kNoisyBelowFloor of the target's sound lies below the pair's noise floor
                                // (Alignment::noise.targetSoundBelowFloor): the reference's noise hides that much of
                                // the target, so the match could not be judged
};
const char* toString (TakeState) noexcept;      // the Python's strings ("reference does not match" ...)

constexpr double kMinMatchSeconds = 0.5;        // pipeline.MIN_MATCH_S
constexpr double kNoisyBelowFloor = 0.25;       // pipeline.NOISY_BELOW_FLOOR (= align's noise warning threshold)

//==============================================================================
// Audio in

/** A read-only view of one take: numChannels pointers to numSamples floats at sampleRate. */
struct Take
{
    const float* const* channels = nullptr;
    int numChannels = 0;
    int64_t numSamples = 0;
    double sampleRate = 0.0;

    /** Structurally usable: channels present, numChannels > 0, numSamples >= 0, sampleRate finite and > 0. The real
        engine checks more (rates, lengths, channel counts): see checkTake(). */
    bool isValid() const noexcept;
    double duration() const noexcept { return sampleRate > 0.0 ? (double) numSamples / sampleRate : 0.0; }
};

/** Limits of what the real engine analyses (checkTake). */
constexpr int kMaxEngineChannels = 64;
constexpr double kMinEngineSampleRate = 1000.0, kMaxEngineSampleRate = 1536000.0;
constexpr double kMaxEngineTakeSeconds = 3.0 * 3600.0;

/** Why the real engine refuses this take (Status::invalidArgument), or nullptr: no channel pointer or a null channel,
    numChannels outside [1, kMaxEngineChannels], numSamples < 0, sampleRate not finite or outside
    [kMinEngineSampleRate, kMaxEngineSampleRate], longer than kMaxEngineTakeSeconds. The engine itself calls it with
    checkSamples = false: like the Python reference (analysis.py, DESIGN.md 9), it reads NaN / infinite samples as 0
    (the analysis also treats the feature frames that touch them as silence, and render () writes 0 for them).
    checkSamples = true additionally reports a NaN or infinite sample, for a caller that wants to refuse such takes
    (one pass over the samples). */
const char* checkTake (const Take& take, bool checkSamples = false) noexcept;

/** Source audio around the target take: pipeline.correct's tgt_context_pre / tgt_context_post (render.py's
    context_pre / context_post), e.g. the ARA audio source just before / after the event. render () reads it wherever
    the time map points before the take's first sample or after its last one, so where content moved inwards at an
    edge that lies inside sound the output carries the real audio instead of stepping to digital zero (and fades over
    Plan::edgeFadeSeconds only where the source runs out too). With AnalyseOptions::context the first
    kAnalysisContextSeconds on either side of the take are analysed with it.
    pre ends exactly at the take's first sample, post starts right after its last one. An empty side (numSamples 0 or
    no channels) means "the source has nothing there". A side that is not empty must have the target's sample rate
    and channel count (else invalidArgument). */
struct RenderContext
{
    Take pre, post;

    bool hasPre() const noexcept { return pre.numSamples > 0 && pre.numChannels > 0; }
    bool hasPost() const noexcept { return post.numSamples > 0 && post.numChannels > 0; }
    /** Why this context does not fit the target (rate, channels, null pointers), or nullptr. */
    const char* check (const Take& target) const noexcept;
};

/** A span of target time in seconds, t0 <= t1. */
struct TimeSpan
{
    double t0 = 0.0, t1 = 0.0;
};

/** How much of the recording beside a take analyse () reads with AnalyseOptions::context, on either side
    (analysis.CONTEXT_S). */
constexpr double kAnalysisContextSeconds = 0.75;

/** Samples per step of the analysis raster (analysis.raster): the smallest whole number of 10 ms feature frames that is
    a whole number of samples (441 at 44.1 kHz, 480 at 48 kHz, 441 = 20 ms at 22.05 kHz). A take cut out of a recording
    should start on it, counted from the recording's first sample: every frame of its analysis then sits at the same
    place of the recording wherever the event's edges are, so moving an edge by a millisecond leaves the correction
    alone (analysis.analyse_event). 1 for a rate the engine does not take. */
int64_t analysisRaster (double sampleRate) noexcept;

/** Where the reference has material, in TARGET time (seconds from the target take's start), for a reference assembled
    from several events: align.align's and plan.build_plan's ref_events. align () takes sound of the target that no
    reference event covers out of the match; plan () counts the target's sound for the take-level gate only inside the
    union (Plan::coveredShare; none of it inside -> referenceNotCovering). Empty = None: the reference take is one event
    of its own length (NazoriCli). The plug-in passes the playback ranges of the reference events under its reference
    window: that window is a song-time take that is silent where no reference event plays. Spans may overlap and come in
    any order. */
struct ReferenceExtent
{
    std::vector<TimeSpan> spans;
    static constexpr size_t kMaxSpans = size_t (1) << 16;

    bool empty() const noexcept { return spans.empty(); }
    /** t lies in one of the spans (t0 <= t <= t1, plan.timing_weights' comparison). False when empty. */
    bool contains (double t) const noexcept;
    /** Seconds of [from, to] inside the union of the spans (0 when empty). */
    double overlap (double from, double to) const noexcept;
    /** Why these spans cannot be used (a non-finite bound, t0 > t1, more than kMaxSpans), or nullptr. */
    const char* check() const noexcept;
};

//==============================================================================
// Parameters (DESIGN.md section 7). Amounts are fractions (0..1) here; the UI shows them as percent.

enum class OctaveMode : uint8_t { automatic = 0, keep = 1 };          // 옥타브: 자동 / 그대로
enum class MatchMode : uint8_t { all = 0, unisonOnly = 1 };           // 매칭: 전부 / 유니즌만
enum class Flexibility : uint8_t { narrow = 0, normal = 1, wide = 2 }; // 늘이기 범위: 좁게 / 보통 / 넓게

struct Params
{
    double timingAmount = 1.0;          // timingAmount  박자 강도      0..1          s_T
    double pitchAmount = 1.0;           // pitchAmount   음정 강도      0..1          s_P
    bool link = true;                   // link          연동           moving one amount moves the other by the same delta
    double detail = 0.0;                // detail        디테일         0..1          D
    OctaveMode octave = OctaveMode::automatic;
    int transpose = 0;                  // transpose     조옮김         -12..+12 semitones
    MatchMode matchMode = MatchMode::all;
    double maxShiftMs = 250.0;          // maxShift      최대 이동      20..500 ms
    double timingTolMs = 15.0;          // timingTol     박자 허용 오차 0..100 ms   (DESIGN.md 7, common.Params: 15 ms)
    double pitchTolCents = 10.0;        // pitchTol      음정 허용 오차 0..50 cents (DESIGN.md 7, common.Params: 10 c)
    Flexibility flexibility = Flexibility::normal;
    bool protect = true;                // protect       자음·숨 보호
    double fineCents = 0.0;             // fineTune      미세 조율      -100..100 cents, on top of everything else
    double levelAmount = 1.0;           // levelAmount   레벨 맞춤      0..1          how far the target's loudness follows the
                                        //                              reference's (core/engine/LevelMatch.h)

    static constexpr double kMinMaxShiftMs = 20.0, kMaxMaxShiftMs = 500.0;
    static constexpr double kMaxTimingTolMs = 100.0, kMaxPitchTolCents = 50.0;
    static constexpr int kMaxTranspose = 12;
    static constexpr double kMaxFineCents = 100.0;

    /** Every value inside its range; NaN or infinite values replaced by the default. */
    Params clamped() const noexcept;

    double maxShiftSeconds() const noexcept { return maxShiftMs * 0.001; }
    double maxPitchShiftCents() const noexcept { return matchMode == MatchMode::unisonOnly ? 100.0 : 700.0; }
    void slopeLimits (double& lo, double& hi) const noexcept;

    bool operator== (const Params&) const noexcept;
    bool operator!= (const Params& o) const noexcept { return ! operator== (o); }
};

/** Stable numeric IDs for every parameter (archives store (id, value) pairs, so fields can be added later). */
enum class ParamId : uint16_t
{
    timingAmount = 1, pitchAmount = 2, link = 3, detail = 4, octave = 5, transpose = 6, matchMode = 7,
    maxShift = 8, timingTol = 9, pitchTol = 10, flexibility = 11, protect = 12, fineTune = 13, levelAmount = 14
};

constexpr ParamId kAllParamIds[] = { ParamId::timingAmount, ParamId::pitchAmount, ParamId::link, ParamId::detail,
                                     ParamId::octave, ParamId::transpose, ParamId::matchMode, ParamId::maxShift,
                                     ParamId::timingTol, ParamId::pitchTol, ParamId::flexibility, ParamId::protect,
                                     ParamId::fineTune, ParamId::levelAmount };

/** The parameter as a double (enums and bools as their numeric value; maxShift / timingTol in ms). */
double getParam (const Params&, ParamId) noexcept;
/** Sets one parameter from a double; unknown IDs and non-finite values are ignored. The result is not clamped. */
void setParam (Params&, ParamId, double) noexcept;
const char* paramName (ParamId) noexcept;   // the English ID of DESIGN.md section 7 ("timingAmount" ...)

//==============================================================================
// Progress and cancellation

enum class Stage : int { analyse = 0, align = 1, plan = 2, render = 3 };
const char* toString (Stage) noexcept;

/** Implemented by the caller. Both functions are called from the thread that runs the engine call (the engine does
    its long steps on a thread of its own meanwhile, polls isCancelled() every ~10 ms and passes the result down as a
    flag the modules poll; the whole-take passes on the calling thread (hash, mid mix) poll it every 2^20 samples).
    Latency from a cancel to the return (docs/engine.md 4 has the measurements): about 10-60 ms; the longest steps that
    do not poll are F0's whole-take ones (the preparation, the resampling), which grow with the take. */
class Progress
{
public:
    virtual ~Progress() = default;
    /** Progress inside one stage, 0..1, non-decreasing within a stage. */
    virtual void report (Stage stage, double fraction) noexcept = 0;
    /** Polled often; true makes the running call return Status::cancelled (see above for how fast). */
    virtual bool isCancelled() const noexcept = 0;
};

//==============================================================================
// Engine results

struct AnalysisData;   // core/engine/AnalysisData.h; the shell never looks inside

/** Everything known about one take that depends neither on the other take nor on the parameters.
    Opaque to the shell: it is copied (cheaply, shared immutable data), cached, and (de)serialised. */
class Analysis
{
public:
    Analysis() = default;

    double sampleRate() const noexcept;
    int64_t numSamples() const noexcept;
    bool isEmpty() const noexcept;           // true for a default-constructed analysis

    /** Hash of the analysed take's content (samples, rate, channel count, analysis code version; with
        AnalyseOptions::context also the audio read beside the take and the take's place in it); 0 when empty or made by
        the stub. Equal hashes = the same analysis for every practical purpose (64 bits). See contentHash (). */
    uint64_t contentHash() const noexcept;
    /** F0 track, pitch marks and features present (a real analysis). False for an empty or stub analysis and for one
        restored by deserialise() until analyse() completed it (AnalyseOptions::reuse). */
    bool isComplete() const noexcept;
    /** The F0 track and pitch marks came from an archive (quantised, see serialise()). */
    bool isFromArchive() const noexcept;
    /** Bytes of memory the analysis holds (its arrays; shared between copies). For cache budgets. */
    size_t memoryBytes() const noexcept;

    /** Compact serialised form for ARA archives (DESIGN.md section 8; format in docs/engine.md): the F0 track
        (cents to 0.1 cent, voicing and periodicity to 8 bits, the voiced / unvoiced decision exact) and the pitch
        marks (integer marks exact, fractional ones to 1/256 sample), of the audio read beside the take too; the
        features are not stored (analyse() recomputes them from the audio, AnalyseOptions::reuse). Versioned and
        checksummed. Empty when isEmpty(). */
    std::vector<uint8_t> serialise() const;
    /** Strictly bounds-checked; on any problem (corrupt, truncated, another format or analysis code version) returns
        invalidArgument and leaves 'out' empty: the caller analyses the take again. The result is not complete: pass
        it to analyse() as AnalyseOptions::reuse together with the take's audio. */
    static Status deserialise (const uint8_t* data, size_t size, Analysis& out) noexcept;

    std::shared_ptr<const AnalysisData> data;
};

/** How analyse() runs. The result never depends on numThreads. */
struct AnalyseOptions
{
    /** Threads that work on one call (1 = one thread; the plug-in's jobs run on a shared pool of 2-4 workers, so a
        job uses 1 unless the caller knows better). 0 = all hardware threads (stand-alone tools only). Every thread
        the engine starts runs with denormals flushed to zero, like the calling job (DESIGN.md section 8). */
    int numThreads = 1;
    /** Optional: an analysis restored by Analysis::deserialise(). If it was made from this take and this context (same
        content hash, which covers the samples, rate and channel count) its F0 track and pitch marks are used and only
        the features are computed from the audio; otherwise it is ignored and the take is analysed from scratch. */
    const Analysis* reuse = nullptr;
    /** Optional (null: the take alone): the recording beside the take, analysis.analyse_event. The last whole
        analysisRaster() steps of its 'pre' and the start of its 'post', at most kAnalysisContextSeconds of each, are
        analysed together with the take; the Analysis is the take's own part (numSamples() is the take's; F0, marks and
        band powers the same numbers, the level scale, the noise floor and the classes the take's own) and carries the
        analysis of the whole stretch for align(). A context without samples gives the analysis of the take alone.
        invalidArgument when it does not fit the take (RenderContext::check). */
    const RenderContext* context = nullptr;
};

enum class AlignMethod : uint8_t { elastic = 0, soens = 1 };   // align.py method "elastic" (default) / "soens"
const char* toString (AlignMethod) noexcept;

/** The parameters align() depends on (align.py: method, Params.slope_limits(), Params.protect). Changing them means
    aligning again; every other parameter only re-runs plan + render. */
struct AlignOptions
{
    AlignMethod method = AlignMethod::elastic;
    Flexibility flexibility = Flexibility::normal;
    bool protect = true;

    static AlignOptions fromParams (const Params& p, AlignMethod m = AlignMethod::elastic) noexcept
    {
        AlignOptions o;
        o.method = m;
        o.flexibility = p.clamped().flexibility;
        o.protect = p.protect;
        return o;
    }
    bool operator== (const AlignOptions& o) const noexcept
    {
        return method == o.method && flexibility == o.flexibility && protect == o.protect;
    }
    bool operator!= (const AlignOptions& o) const noexcept { return ! operator== (o); }
};

/** One phrase of the alignment (a run of non-silent target frames; align.py debug['phrases']). */
struct AlignPhrase
{
    double t0 = 0.0, t1 = 0.0;          // target time (s) of its first frame centre and one frame past its last
    double confidence = 0.0;            // 0..1
    double soundSeconds = 0.0;          // seconds of its sound that the path maps (sound_s)
    double displacement = 0.0;          // median displacement tau - t of its matched frames (s; NaN if none)
};

/** align.py's debug['noise'] (Iteration 2b): the noise floor both takes were compared under (features.pair_floor's
    info) and the share of the target's sound below it. present = false where the Python has None: align stopped
    before its step 0 (a silent take, or no reference sound within reach of the target's). NaN where the Python's
    value is None. dB values are relative to the take's top (95th percentile frame level). */
struct AlignNoise
{
    bool present = false;
    double mask = 0.0;                                  // mask: AlignConfig.noise_mask (0 = each take on its own floor)
    int64_t noiseFramesTarget = 0, noiseFramesReference = 0;     // noise_frames_tgt / _ref
    double noiseDbTarget = std::numeric_limits<double>::quiet_NaN();     // noise_db_tgt: the take's band noise (None:
    double noiseDbReference = std::numeric_limits<double>::quiet_NaN();  // noise_db_ref   no noise estimate)
    double rangeDbTarget = std::numeric_limits<double>::quiet_NaN();     // range_db_tgt: top to the take's energy floor
    double rangeDbReference = std::numeric_limits<double>::quiet_NaN();  // range_db_ref
    double pairRangeDb = std::numeric_limits<double>::quiet_NaN();       // pair_range_db (None: neither has an estimate)
    double bandFloorDb = std::numeric_limits<double>::quiet_NaN();       // band_floor_db
    /** target_sound_below_floor: share (0..1) of the target's own sound frames that are silence under the pair floor;
        correct () reports TakeState::referenceTooNoisy for a gated take above kNoisyBelowFloor. */
    double targetSoundBelowFloor = std::numeric_limits<double>::quiet_NaN();
};

/** tau maps target time t (seconds from the target take's start) to reference time (seconds from the reference
    take's start). Dense, monotone non-decreasing, on a step-second grid of target time covering [0, duration]
    (common.Alignment). */
struct Alignment
{
    double step = 0.001;
    std::vector<double> tau;
    std::vector<double> confidence;         // 0..1 per grid point (float64: plan.py thresholds it)
    double octaveOffsetCents = 0.0;         // global K found between the takes (multiple of 1200; target - reference)

    double offsetSeconds = 0.0;             // the offset align() was called with (the prior: tau(t) = t + offset)
    AlignOptions options;                   // method / flexibility / protect it was made with
    double pitchOffsetCents = 0.0;          // P: the global pitch difference target - reference (debug['pitch_offset_cents'])
    /** Per 1 ms cell (between grid points k and k + 1, size tau.size () - 1): a consonant or short breath that keeps
        its length (align.py debug['rigid_cells'], what plan.py reads when Params.protect is on).
        hasRigidCells is false for a prior map (debug['reason'] set), where plan.py takes the target's frame classes. */
    bool hasRigidCells = false;
    std::vector<uint8_t> rigidCells;
    std::vector<AlignPhrase> phrases;
    std::string reason;                     // set when the prior map was returned ("target is silent" ...)
    std::vector<std::string> warnings;
    /** debug['reference_silent'] (Iteration 2b): the prior map was returned because the reference has no sound at all
        or none within reach of the target's sound (lag scan + coarse band); correct () then reports
        TakeState::referenceSilent instead of referenceMismatch / referenceNotCovering. */
    bool referenceSilent = false;
    bool targetSilent = false;              // debug['target_silent']: the target has no sound (reason 'target is silent')
    AlignNoise noise;                       // debug['noise']

    double tauAt (double t) const noexcept;  // linear interpolation, clamped extrapolation with slope 1
    double confidenceAt (double t) const noexcept;  // linear interpolation, 0 outside the grid
};

//==============================================================================
// The note editor's data model (DESIGN_edit.md 5; core/edit/EditTypes.h, docs/edit.md). Plain data in TAKE time
// (seconds from the target take's start; the plan grid t_k = k * step) and MIDI cents, independent of the parameters.
//   Note / NoteList    the notes of a take (segmentNotes: derived, never stored)
//   GhostNote          a reference note in the target's OUTPUT time (u = reference time - offsetSeconds), centre + K
//   NoteEdit           the edit of one note: the bits of NoteProp it pins (centre, drift / vibrato %, output onset /
//                      end, per-note timing / pitch strength, gain / mute ...), bound to a note by its span t0 / t1
//   BoundaryEdit       a user split / merge / separation type; ProtectedArea: automatic correction off over [t0, t1)
//   TakeEdits          the edits of one take: empty () (no edit at all), hash () (0 = empty; the shell folds it into
//                      the correction's hash), canonical (), automaticPart () (the 자동 compare), shifted (dt) (source
//                      <-> take time), ==. Encoding, JSON and the archive blob: core/edit/EditCodec.h
//   EditReport         what a composition did with the edits: bound, orphans (kept, not applied), clamped anchors
//   AutomaticLayers    the planner's automatic layers at unit strength (Plan::layers): what the edits compose from
using edit::Note;
using edit::NoteList;
using edit::GhostNote;
using edit::NoteProp;
using edit::NoteEdit;
using edit::BoundaryEdit;
using edit::ProtectedArea;
using edit::EditReport;
using edit::AutomaticLayers;
// (P2, DESIGN_edit 2.3 F1-F7) the 음정 맞춤 macro's options, the reachable attack speeds, a key suggestion
using edit::PitchMacro;
using edit::AttackRange;
using edit::KeyCandidate;
using edit::KeySuggestion;

/** The reference as it plays after its own correction (the notes of the reference track edited by hand): what the targets are
    matched to. On a grid of reference take time tau_j = j * step (0, step, ...): where the recording's sound at tau_j plays
    now (tau_j + move[j]), how much higher it sounds (cents[j]) and how loud (gain[j], linear). The analysis and the
    alignment stay those of the recording: a target's note keeps its partner when that note is edited. */
struct ReferenceMoves
{
    double step = 0.001;
    std::vector<double> move, cents;        // one length, finite
    std::vector<double> gain;               // the same length, finite, >= 0; empty = 1 everywhere

    bool empty() const noexcept { return move.empty(); }
    /** Linear between the grid points, the first / last value outside. */
    double moveAt (double tau) const noexcept;
    double centsAt (double tau) const noexcept;
    double gainAt (double tau) const noexcept;
    /** Why this cannot be used (sizes, a value that is not finite, a time map that runs backwards), or nullptr. */
    const char* check() const noexcept;
    size_t memoryBytes() const noexcept { return (move.capacity() + cents.capacity() + gain.capacity()) * sizeof (double); }
};

struct Plan;
/** One event of the reference track with its final plan (correct () of the event with Job::noReference and its edits). */
struct EditedReference
{
    const Plan* plan = nullptr;
    double start = 0.0;                     // where the event's take begins, seconds of the reference take
    bool gain = true;                       // false: its gains are not followed (the target has the same edits itself, and
                                            // they add; a note's own pitch and time replace what it would follow)
};
/** Their plans as one curve over the reference take of this length (a later event wins where two overlap); null when none of
    them changes anything. */
std::shared_ptr<const ReferenceMoves> makeReferenceMoves (const std::vector<EditedReference>& events, double seconds);

/** Over [t0, t1) of target time the target sings in another octave than the rest of the take: 'cents' (a multiple of 1200) is
    added to Plan::referenceOffsetCents there. */
struct OctaveShift
{
    double t0 = 0.0, t1 = 0.0, cents = 0.0;
};

/** A 10 ms frame of a take's output (centred at frame * 10 ms) where the automatic level match alone would lift the rendered
    sound above -1 dBFS, and the gain (below 1) that keeps it there (docs/engine.md 17). */
struct LevelLimit
{
    int64_t frame = 0;
    double gain = 1.0;
};

/** What render() does to the target, on a step-second grid of target input time (common.Plan, made by
    plan.build_plan). outTime[k]: where the target content at input time k*step is placed in the output (strictly
    increasing). shiftCents[k]: pitch shift applied there (0 = none; float64, as the planner computes it and the
    renderer reads it). rigid[k]: slope forced to exactly 1 here. */
struct Plan
{
    double step = 0.001;
    std::vector<double> outTime;
    std::vector<double> shiftCents;
    std::vector<uint8_t> rigid;
    /** K of DESIGN.md 5: the reference's pitch + K is what the target is corrected towards (cents): plan.build_plan's
        K_cents, 1200 x round ((median of target - reference over the trusted grid points - transpose) / 1200) + 100 x
        transpose, on the tracks before the octave folds (the aligner's octave offset when fewer than 20 points are
        trusted; octave 'keep': transpose only). makeCurves draws the reference with it. */
    double referenceOffsetCents = 0.0;
    /** The stretches of the target sung in another octave than the rest (sorted, disjoint; usually none). */
    std::vector<OctaveShift> octaveShifts;
    /** referenceOffsetCents and the octave of the stretch t lies in. */
    double referenceOffsetAt (double t) const noexcept;
    /** Where the plan took the pitch track of the target / of the reference (at tau (t)) to be an octave off (OctaveSpan; sorted,
        disjoint, seconds of the target take; usually none) and what puts it right there: makeCurves draws the tracks with it.
        Without a reference (Job::noReference): the target's spans as the notes have them. */
    std::vector<OctaveShift> targetFolds, referenceFolds;
    /** The share (0..1) of the compared voiced sound the target sings an octave or more below / above the reference; NaN =
        not computed. */
    double octaveBelowShare = std::numeric_limits<double>::quiet_NaN();
    double octaveAboveShare = std::numeric_limits<double>::quiet_NaN();
    /** The reference's own edits this plan follows (Job::referenceMoves; null = none): the curves and the ghosts show them. */
    std::shared_ptr<const ReferenceMoves> referenceMoves;
    /** What the harmony search found (Job::harmony; null: it was off): the curves and the ghosts show it. */
    std::shared_ptr<const harmony::Harmony> harmony;
    /** The reference does not match or reach the take (or there is none), and its harmony notes were corrected all the same: state is
        ok, the timing the recording's. */
    bool pitchOnly = false;
    /** The automatic level match: the take's median gain in dB (0 = none). The curve itself is in gainLin and the layers. */
    double levelDb = 0.0;

    // ---- take-level results (plan.build_plan's debug)
    /** state (plan.build_plan: ok, referenceMismatch, referenceNotCovering or targetSilent). Not ok: the plan is the
        identity (outTime = t, no shift). */
    TakeState state = TakeState::ok;
    /** How sure the match is, 0..1: the covered sound's mean of smoothstep ((phrase confidence - 0.4) / 0.3)
        (PlanDebug::agreement; plan.py's matched_share while the confidence weighted the correction). For the display alone:
        since 1.1.0 every phrase is corrected in full whatever it says. NaN = not computed (an empty Plan). */
    double matchedShare = std::numeric_limits<double>::quiet_NaN();
    /** debug['covered_share']: the share of the target's sound frames that lie on the reference's extent (the
        ReferenceExtent plan () was given; the reference take's own extent when it is empty); 0 for a take without
        sound; NaN = not computed. */
    double coveredShare = std::numeric_limits<double>::quiet_NaN();
    /** Seconds of target sound the shares were counted over (sound frames x hop; 0 = unknown). */
    double soundSeconds = 0.0;
    /** Plan.edge_fade_s: where an edge could not be pinned (the take starts / ends inside sound), render () fades the
        content in / out over this many seconds where neither the take nor the RenderContext has audio; 0 = never. */
    double edgeFadeSeconds = 0.0;
    /** debug['edges'], after s_T and the clamp: headGapSeconds / tailGapSeconds = output time at the start / end
        that no target content reaches (filled from the RenderContext, else faded); headLostSeconds /
        tailLostSeconds = target content moved before the start / after the end (outside the take's output). */
    double headGapSeconds = 0.0, headLostSeconds = 0.0, tailGapSeconds = 0.0, tailLostSeconds = 0.0;
    /** debug['edges'] held_s: seconds of sound that a held edge (Job::holdHead, holdTail) kept from leaving the take
        there, in the automatic plan. */
    double headHeldSeconds = 0.0, tailHeldSeconds = 0.0;

    // ---- the note editor (DESIGN_edit.md 7.2, 7.6)
    /** The automatic plan's layers at unit strength (planner::PlanOptions::layers; for Job::noReference
        edit::referenceFreePlan's zero layers): what applyEdits composes the edits from, and renderRegion again for
        every later edit without planning again. Made by correct () when the job has edits or Job::keepLayers, null
        otherwise (plan () never makes them); applyEdits keeps them in the final plan. Shared, read only; about 70 bytes
        per grid point (21 MB for 5 minutes). */
    std::shared_ptr<const AutomaticLayers> layers;
    /** The gain per grid point, linear (1 = unchanged, 0 = muted; empty = none): the automatic level match
        (AutomaticLayers::level, Params::levelAmount) times the notes' gain and mute edits, edit::EditResult::gainLin. render () multiplies output sample q with it at the content's input time
        u^-1 (q / sr) (edit::applyGain, DESIGN_edit.md 7.7: no render change). Linear, not dB (a muted note is -inf dB).
        Once correct () or renderRegion has rendered the plan, the level match in it is held back by levelLimits. */
    std::vector<double> gainLin;
    /** Where the level match is held back so that it never lifts the rendered sound above -1 dBFS (in order; usually empty).
        Found on the render, so empty in a plan that was not rendered (plan (), applyEdits, Job::planOnly). */
    std::vector<LevelLimit> levelLimits;
    /** (P2 F2) The notes' formant shift per grid point, cents (0 = none; EMPTY = no formant edit, the default):
        edit::EditResult::formantCents (edit.formant_curve: the pin clipped to +-700 c over the note's voiced span, 20 ms
        ramps). render () resamples each PSOLA grain by it (core/render PlanView::formantCents, docs/port_render.md 12);
        an all-zero curve renders as none. */
    std::vector<double> formantCents;

    /** common.Plan.is_identity () (no shift, outTime = k * step), no gain curve or one that is 1 everywhere, and (P2) no
        formant curve or one that is 0 everywhere (edit.plan_is_identity). */
    bool isIdentity() const noexcept;
};

/** Data for the editor's pitch / timing view: all curves on one grid of target input time
    (index k <-> t = start + k * step, seconds from the target take's start). NaN = unvoiced / unknown.
    The real engine uses step = Job::curveStep (10 ms in the plug-in): 100 points per second, at least one per pixel
    column for any view narrower than 100 px per second; the view draws min / max per column. */
struct Curves
{
    double step = 0.01;
    double start = 0.0;
    std::vector<float> reference;       // reference pitch (cents) at tau(t), plus Plan::referenceOffsetCents; both tracks
    std::vector<float> target;          // target pitch (cents)              with the plan's octave folds in them
    std::vector<float> corrected;       // target pitch + plan shift (cents); drawn at t + applied
    std::vector<float> displacement;    // seconds: the alignment's wanted displacement tau(t) - t - offset
    std::vector<float> confidence;      // 0..1: the alignment's confidence at t
    std::vector<float> applied;         // seconds: what the plan does, outTime(t) - t (0 while the plan is identity)
    std::vector<float> followed;        // seconds of 'displacement' that are the reference's own edits (Job::referenceMoves),
                                        // which the plan follows whatever the largest shift is; empty = none

    size_t size() const noexcept { return target.size(); }
    bool empty() const noexcept { return target.empty(); }
};

/** One run of the renderer's octave check (render.octave_spans): where a take's F0 track is an octave off by the
    waveform's periodicity. correct () makes them for both takes (the target's with Job::context) before the plan,
    which folds those F0 frames (plan.build_plan's ref_octave / tgt_octave). */
struct OctaveSpan
{
    double t0 = 0.0, t1 = 0.0;          // seconds of the take: its first / last mark of the run
    double periodS = 0.0;               // the waveform's period there
    double foldCents = 0.0;             // -1200 (half-period marks: the track is an octave too high) or +1200
};

/** The caller's budget for the engine's largest working sets (Job::memory, docs/engine.md 5): before the renderer's
    octave check (render::octaveSpans) of each take and before the render itself (render::render), correct () asks
    for the bytes the call will hold at its peak beyond its inputs (render::estimateOctaveSpansBytes /
    estimateRenderBytes of the very input and thread count of the call, plus the float output and the marks array
    correct () makes for it), and gives them back when the call has returned. The plug-in passes its process-wide
    MemoryGate (Source/SharedState.h); NazoriCli none, or a fixed limit (--memory-limit-mb). */
class MemoryBudget
{
public:
    virtual ~MemoryBudget() = default;
    /** Holds 'bytes' for the step about to run (stage plan: an octave check; render: the render), waiting while
        others hold the budget if this budget waits. false: not granted (more than the budget ever allows, or
        cancelled while waiting): correct () then returns Status::memoryLimit (Status::cancelled if the Progress
        asks to cancel) without starting the step. */
    virtual bool acquire (Stage stage, int64_t bytes) noexcept = 0;
    /** Gives back what the last acquire () that returned true holds. */
    virtual void release() noexcept = 0;
};

/** The user's manual edits of one target take (DESIGN_edit.md 5.2; core/edit/EditTypes.h): plain data in target time
    (seconds from the target take's start) and cents, independent of the parameters, hashable: the shell folds hash ()
    into the correction's hash, so a change of the edits makes a new correction. empty (): no edit at all, the plan
    stays as plan () made it, bit for bit. The shell keeps them per audio modification in SOURCE time and converts
    (TakeEdits::shifted (-a / F)) for every job (DESIGN_edit.md 5.2, 5.4). */
using edit::TakeEdits;

/** The take-wide references of a full render (DESIGN_edit.md 9.1 step 7, docs/port_render.md 11.2): the burst list of
    the renderer's burst detector, the detector's reference level and the N layer's widest frame half (render.py 'Hm'),
    and the voiced intervals of the render (with the marks it added past the spans' ends: renderRegion cuts outside them).
    The full renderer makes the first three choices from the whole take, so an edit anywhere could change them and with
    them the render far from the edit (docs/port_render.md 11.6: 49 of 933 edits, up to 0.38 of the peak). Every
    render of a take that has edits (the patches of renderRegion and the full renders of correct ()) therefore gets
    the references of the take's last full render that a NON-edit input made (reference, knobs, analysis, event
    window): Job::refs / RegionJob::refs. JobResult::refs returns the references a render used or made. The shell
    stores them with the take's edits (serialise ()), so a reloaded song renders exactly what was heard before saving.
    A take whose render was an identity copy has none (valid false): its first edit renders in full (renderRegion says
    fullRenderNeeded) and that render makes them. */
struct RenderRefs
{
    bool valid = false;                 // made by a render that ran the renderer (an identity copy makes none)
    uint64_t targetHash = 0;            // Analysis::contentHash () of the target take they were made for
    double burstLevelDb = std::numeric_limits<double>::quiet_NaN();   // render::RenderInfo::burstLevelDb (NaN: none)
    int64_t widestFrameHalf = 0;        // render::RenderInfo::widestFrameHalf (samples; 0: the render's own)
    std::vector<int64_t> bursts;        // render::RenderInfo::bursts (take samples)
    std::vector<std::pair<double, double>> voiced;   // render::RenderInfo::voicedIv (first and last take sample)

    /** valid and made for the take with this content hash (correct () and renderRegion use only such references;
        others are ignored). */
    bool fits (uint64_t targetContentHash) const noexcept
    {
        return valid && targetContentHash != 0 && targetHash == targetContentHash;
    }
    /** Hash of every field (0 when not valid): the render depends on them, so the shell can fold it into the
        correction's hash. */
    uint64_t hash() const noexcept;
    /** Field by field, the doubles by their bits. */
    bool operator== (const RenderRefs& o) const noexcept;
    bool operator!= (const RenderRefs& o) const noexcept { return ! operator== (o); }

    static constexpr size_t kMaxBursts = size_t (1) << 22;
    /** The archive form (docs/engine.md 15): "NZRR" | u32 format 2 | u64 targetHash | f64 burstLevelDb |
        i64 widestFrameHalf | u32 n | u32 m | n x i64 bursts | m x 2 f64 voiced | u64 checksum (of everything before it);
        little-endian. Empty for references that are not valid. May throw std::bad_alloc. */
    std::vector<uint8_t> serialise() const;
    /** Strictly bounds-checked (magic, format, sizes, at most kMaxBursts each, checksum, nothing after it); on any problem
        invalidArgument and out = RenderRefs () (not valid): the take's next full render makes new ones. An empty blob
        gives ok and references that are not valid. */
    static Status deserialise (const uint8_t* data, size_t size, RenderRefs& out) noexcept;
};

/** Scratch memory of the edit composition (edit::ComposeWorkspace + edit::EditResult, docs/edit.md 3) that a caller
    keeps between calls: the take-sized arrays keep their pages and the edit-independent half of every note's pitch
    decomposition is reused, so a repeated composition of a take is about twice as fast as the first (docs/edit.md 5).
    Job::workspace (correct () also prepares it for the take, edit::prepareWorkspace, when its plan keeps the layers)
    and RegionJob::workspace. Results are the same bit for bit with, without or with another take's workspace. Used by
    ONE call at a time (never by two threads at once). Holds about 125 bytes per grid point of the last take it
    composed (about 37 MB for 5 minutes) until clear () or its destruction. */
class EditWorkspace
{
public:
    EditWorkspace() noexcept;
    ~EditWorkspace();
    EditWorkspace (const EditWorkspace&) = delete;
    EditWorkspace& operator= (const EditWorkspace&) = delete;

    /** Bytes it holds (the arrays' capacities and the decomposition cache; 0 before the first use). */
    size_t memoryBytes() const noexcept;
    /** Gives back everything it holds (the next composition is cold again). */
    void clear() noexcept;

    struct Impl;                        // core/engine/EngineEdits.cpp; made on first use
    std::unique_ptr<Impl> impl;
};

//==============================================================================
// Stages (DESIGN.md section 2). All are noexcept; all honour Progress (may be nullptr).

/** Analysis of one take (pitch, voicing, pitch marks, alignment features): analysis.analyse of the Python, or
    analysis.analyse_event with AnalyseOptions::context. */
Status analyse (const Take& take, Analysis& out, Progress* progress = nullptr, const AnalyseOptions& options = {}) noexcept;

/** Alignment of the target to the reference: align.align of the Python. offsetSeconds = the reference time that
    coincides with target time 0 on the song timeline (the song-time prior: tau(t) is expected near t + offsetSeconds).
    extent: align's ref_events (ReferenceExtent; empty = None); invalidArgument when extent.check () fails. A target
    analysed with AnalyseOptions::context is aligned alone and with the recording beside it, and the alignment that has
    the stronger evidence inside the take is returned. */
Status align (const Analysis& reference, const Analysis& target, double offsetSeconds, Alignment& out,
              Progress* progress = nullptr, const AlignOptions& options = {}, const ReferenceExtent& extent = {}) noexcept;

/** Time map and pitch-shift curve from the alignment and the parameters (cheap: re-run on parameter changes):
    plan.build_plan (core/plan, docs/port_plan.md) with the parameters validated as common.validate_params does.
    extent: where the reference has material (ReferenceExtent; empty = the reference take's own extent, as
    plan.build_plan computes it); invalidArgument when extent.check () fails. holdHead / holdTail: build_plan's
    hold_edges (Job::holdHead). Without the audio this function has no octave spans: it is build_plan (..., ref_octave =
    None, tgt_octave = None); correct () makes the spans of both takes (render.octave_spans) and folds with them, as
    pipeline.correct does. */
Status plan (const Analysis& reference, const Analysis& target, const Alignment& alignment, const Params& params,
             Plan& out, Progress* progress = nullptr, const ReferenceExtent& extent = {}, bool holdHead = false,
             bool holdTail = false) noexcept;

/** THE SEAM FOR MANUAL EDITS (docs/engine.md 14.1, 15; DESIGN_edit.md 7.8): applies the user's edits of this target
    take to its plan, between plan () and render (): edit::applyEdits, the composition of DESIGN_edit.md 7.3-7.6 on the
    plan's layers. In: the plan as correct () made it (the automatic correction, with Plan::layers), the analyses and
    the alignment it was made from, the edits. Out: the plan render () gets and makeCurves () draws: outTime,
    shiftCents and gainLin may change, and the four edge fields (head / tail gap / lost seconds) are recomputed from
    the final map as plan.build_plan computes them (DESIGN_edit.md 7.8 item 4); never the grid (step, size), rigid,
    the layers nor the other take-level fields (state, shares, K, edgeFadeSeconds: the automatic plan's). The result
    is a plan render () accepts (finite, outTime strictly increasing). Empty edits leave the plan exactly as it is
    (also without layers). Edits that are not empty need the plan's layers (invalidArgument without them: plan () does
    not make them) and finite values (edit::checkEdits). The reference may be empty when the layers are reference-free
    (Job::noReference). invalidArgument for a plan or alignment of another take. */
Status applyEdits (const Analysis& reference, const Analysis& target, const Alignment& alignment,
                   const TakeEdits& edits, Plan& plan) noexcept;
/** The same with the composition's report (null: not wanted; set to an empty report for empty edits), the target's
    notes for these edits (segmentNotes; null: segmented here WITHOUT octave spans, as plan () plans without them;
    correct () passes the notes it made with the target's octave spans) and a workspace (null: a temporary one). */
Status applyEdits (const Analysis& reference, const Analysis& target, const Alignment& alignment,
                   const TakeEdits& edits, Plan& plan, EditReport* report, const NoteList* notes = nullptr,
                   EditWorkspace* workspace = nullptr) noexcept;

/** Renders the corrected target (render.render, core/render, docs/port_render.md): out[c] must point to
    target.numSamples floats for every target channel (the output window is the take's own). An identity plan copies
    the take bit for bit. Input samples outside [keepStart, keepEnd) are muted before the render (their sound does
    not appear in the output; the analysis was made of the whole take); keepEnd < 0 means "to the end" (the plug-in
    passes the whole take: its take is the event itself, and the audio beyond the event comes as 'context').
    context: the source audio before / after the take (RenderContext; render.py's context_pre / context_post), read
    where the map points outside the take. Non-finite input samples come out as 0 (DESIGN.md 9: the output is
    finite; the oracle keeps them on its identity path, docs/port_render.md 7 item 1). The take's samples are read
    during the whole call. outOfMemory (nothing written) if an allocation fails. */
Status render (const Take& target, const Analysis& targetAnalysis, const Plan& plan, float* const* out,
               int64_t keepStart = 0, int64_t keepEnd = -1, Progress* progress = nullptr,
               const RenderContext& context = {}) noexcept;

/** pipeline.correct's refinement of a plan's state, for this target take, its analysis and the alignment the plan
    was made from, in the Python's order (the first that applies):
      1. referenceMismatch or referenceNotCovering, and alignment.referenceSilent -> referenceSilent;
      2. referenceMismatch, and alignment.noise.targetSoundBelowFloor > kNoisyBelowFloor -> referenceTooNoisy;
      3. targetSilent, the take has two or more channels and one sample that is not 0 (NaN counts as 0, as
         np.nan_to_num does) -> midMixSilent;
      4. referenceMismatch, the take is shorter than kMinMatchSeconds (the analysis' duration, n / round (sr)) and one
         of its 10 ms frames is not silence -> targetTooShort.
    Every other state is returned unchanged. correct () applies it (JobResult::state). */
TakeState refineTakeState (TakeState planState, const Take& target, const Analysis& targetAnalysis,
                           const Alignment& alignment) noexcept;
/** The same without an alignment (one that has neither flag): rules 3 and 4 only (the Iteration 2a refinement). */
TakeState refineTakeState (TakeState planState, const Take& target, const Analysis& targetAnalysis) noexcept;

/** Curves for the editor on a grid of 'step' seconds over the target take. The alignment must be the target's (its
    grid size); the plan too, or empty (then the reference is drawn with the aligner's octave offset). The reference
    may be an empty Analysis when the plan's layers are reference-free (Job::noReference): the reference curve is then
    NaN, displacement and confidence 0. */
Status makeCurves (const Analysis& reference, const Analysis& target, const Alignment& alignment, const Plan& plan,
                   double step, Curves& out) noexcept;

/** Content hash as Analysis::contentHash() reports it for the analysis analyse () makes of this take with this context
    (AnalyseOptions::context; null: the take alone). 0 if the take is not valid or the context does not fit it. */
uint64_t contentHash (const Take& take, const RenderContext* context = nullptr) noexcept;

//==============================================================================
// Caching (DESIGN.md section 2: analyses per take by content hash, alignments by both takes + offset + AlignOptions +
// the reference events)

/** Analyses, alignments and octave spans for correct(), so a change of a parameter other than flexibility / protect
    re-runs only plan + render. Owned by the caller (the engine has no global state); thread-safe; bounded by count and
    by bytes: the least recently used entries are dropped (a maximum of 0 keeps none of that kind; maxBytes 0 = no
    byte limit; the newest entry is always kept). Analyses restored from an archive (isFromArchive) are not cached, and
    correct() caches an alignment (and the octave spans) made from one under keys of its own (never the fresh one's):
    what correct() computes never depends on whether a quantised analysis passed through the cache before. The octave
    spans (render.octave_spans of one take, a few runs each) are kept by a key correct () makes of the take's analysis
    and its context audio, up to kMaxOctaveSpanEntries. */
namespace engine { struct LevelTrack; }

class EngineCache
{
public:
    explicit EngineCache (size_t maxAnalyses = 16, size_t maxAlignments = 32, size_t maxBytes = size_t (512) << 20);
    ~EngineCache();
    EngineCache (const EngineCache&) = delete;
    EngineCache& operator= (const EngineCache&) = delete;

    bool findAnalysis (uint64_t contentHash, Analysis& out) const noexcept;
    void putAnalysis (const Analysis& a) noexcept;      // complete, not from an archive; others are ignored
    /** extent: the reference events the alignment was made with (align ()'s; the spans as given, in their order). */
    bool findAlignment (uint64_t referenceHash, uint64_t targetHash, double offsetSeconds, const AlignOptions& o,
                        const ReferenceExtent& extent, Alignment& out) const noexcept;
    void putAlignment (uint64_t referenceHash, uint64_t targetHash, double offsetSeconds, const ReferenceExtent& extent,
                       const Alignment& a) noexcept;
    bool findOctaveSpans (uint64_t key, std::vector<OctaveSpan>& out) const noexcept;
    void putOctaveSpans (uint64_t key, const std::vector<OctaveSpan>& spans) noexcept;
    /** The level of a take per frame (engine/LevelMatch.h), by its analysis' content hash; null when it is not held. */
    std::shared_ptr<const engine::LevelTrack> findLevel (uint64_t contentHash) const noexcept;
    void putLevel (uint64_t contentHash, std::shared_ptr<const engine::LevelTrack> level) noexcept;
    void clear() noexcept;

    static constexpr size_t kMaxOctaveSpanEntries = 64, kMaxLevelEntries = 64;

    struct Stats
    {
        uint64_t analysisHits = 0, analysisMisses = 0, alignmentHits = 0, alignmentMisses = 0;
        uint64_t octaveSpanHits = 0, octaveSpanMisses = 0;
        size_t analyses = 0, alignments = 0, octaveSpanEntries = 0;
        size_t bytes = 0;                   // memory the cached entries hold
    };
    Stats stats() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

//==============================================================================
// Convenience: everything for one target.

/** The new audio of one region, for output samples [outStart, outStart + length) of the take's output axis (= the
    sample index of the published render, JobResult::audio). */
struct RegionPatch
{
    int64_t outStart = 0;
    std::vector<std::vector<float>> audio;      // numChannels x length (the gain curve applied, as in a full render)
    int64_t fadeIn = 0, fadeOut = 0;            // raised-cosine crossfade lengths at its ends (0 at the take's edges,
                                                // and both 0 for a gain-only patch of a plan the renderer copies)

    int64_t length() const noexcept { return audio.empty() ? 0 : (int64_t) audio.front().size(); }
};

/** The target as a harmony voice (docs/harmony.md). */
struct HarmonyJob
{
    harmony::Mode mode = harmony::Mode::off;
    /** The song's keys in the target's take time (KeyMap::from); null: found from these two takes alone. */
    std::shared_ptr<const harmony::KeyMap> keys;
    /** harmony::Input::prior: what the rest of the track says about lines without a reference under them. */
    double prior = 0.0;
};

struct Job
{
    Take reference;
    Take target;
    double offsetSeconds = 0.0;             // see align()
    Params params;
    int64_t keepStart = 0, keepEnd = -1;    // see render()
    /** pipeline.correct's tgt_context_pre / tgt_context_post (see RenderContext): passed to render (). */
    RenderContext context;
    /** pipeline.correct's analyse_context: the target is analysed with 'context' (AnalyseOptions::context). Not read when
        targetAnalysis is given: that analysis is used as it was made. */
    bool analyseContext = false;
    /** Where the reference has material, in target time (pipeline.correct's ref_events, see ReferenceExtent; empty = the
        reference take is one event): passed to align () and plan (). */
    ReferenceExtent referenceExtent;
    /** The reference's own edits (null = none): 'reference' is the recording, this what the notes of the reference track
        were moved by. The target follows them. */
    std::shared_ptr<const ReferenceMoves> referenceMoves;
    HarmonyJob harmony;
    /** pipeline.correct's hold_edges: the sound may not leave the take at its start / end. Where the time map would move
        content past such an edge, it starts (ends) exactly there and catches up inside the take
        (Plan::headHeldSeconds). For every edge beyond which no other corrected event goes on with the same recording. */
    bool holdHead = false, holdTail = false;
    double curveStep = 0.01;                // makeCurves' step: finite, > 0, at most 2e7 points (else invalidArgument)
    /** Optional: analyses computed earlier for exactly these takes (skips analyse()). */
    const Analysis* referenceAnalysis = nullptr;
    const Analysis* targetAnalysis = nullptr;
    AlignMethod method = AlignMethod::elastic;
    /** AnalyseOptions::numThreads of the analyses correct() runs, and the threads of the octave check and the render
        (analysis::RunOptions::numThreads; the result never depends on it). */
    int numThreads = 1;
    /** Optional: analyses (by content hash), alignments and octave spans are looked up here first and stored here
        after. */
    EngineCache* cache = nullptr;
    /** false: when the plan is the identity, render () is not run and JobResult::audio stays empty (the caller plays
        the original, as the plug-in does; saves a copy of the target). true (default): audio is always rendered. */
    bool renderIdentity = true;
    /** Optional: asked before each octave check and before the render (MemoryBudget); null = no limit. */
    MemoryBudget* memory = nullptr;
    /** The user's manual edits of this target take, applied to the plan before the render (applyEdits). Not empty:
        the plan keeps its layers and JobResult has the notes, the ghosts and the edit report. */
    TakeEdits edits;

    // ---- the note editor (DESIGN_edit.md 7.8, 7.9, 9.1)
    /** Keep Plan::layers and make JobResult::notes / referenceNotes also without edits (the note editor shows this
        event, or it is about to be edited): the next edits then compose with renderRegion without planning again. */
    bool keepLayers = false;
    /** The target without a reference (DESIGN_edit.md 3.5, 7.9): reference, offsetSeconds, referenceExtent, holdHead,
        holdTail, referenceAnalysis and method are not read. The target's analysis is the one it has with a reference
        (analyseContext applies). The plan is edit::referenceFreePlan's identity
        (state referenceNotCovering, K 0, zero layers, so nothing treats it as corrected automatically), the alignment
        the identity on the target's grid (tau = t, confidence 0, Alignment::reason "no reference"), and the manual
        edits apply as usual (the plan keeps its layers by the same rule as with a reference: edits or keepLayers).
        JobResult has an empty reference analysis, no reference octave spans, no ghosts, and the reference curve is
        NaN. */
    bool noReference = false;
    /** The take's frozen references (RenderRefs, DESIGN_edit.md 9.1 step 7): the render uses them when they fit this
        target (RenderRefs::fits its content hash), else they are ignored and the render makes its own (today's
        behaviour, what pipeline.correct does: the oracle parity of edited renders runs without them). */
    RenderRefs refs;
    /** Optional, used by this call only while it runs: the composition's scratch memory. When the plan keeps its
        layers, correct () prepares it for this take (edit::prepareWorkspace, ~15 ms per 5 minutes), so the region
        jobs that get it next (RegionJob::workspace) compose warm. Null: a temporary one. */
    EditWorkspace* workspace = nullptr;
    /** Stop after the plan (with its edits): no audio, no curves, no references. For an edited event of the reference track,
        whose plan is what the targets follow (makeReferenceMoves). */
    bool planOnly = false;
    /** Optional: the final plan of a render of this very take, made with 'refs', whose audio the caller holds. Where the new
        final plan is the same that audio stays right: only the stretches that differ are rendered (JobResult::patched). When
        that is not possible or not worth it (refs that do not fit, a stretch longer than maxRegionSeconds, more than
        kMaxPatchedShare of the take) the whole take is, as without it. For a target that follows an edit of the reference. */
    const Plan* published = nullptr;
    double maxRegionSeconds = 10.0;
    static constexpr double kMaxPatchedShare = 0.6;
};

struct JobResult
{
    Analysis referenceAnalysis, targetAnalysis;
    Alignment alignment;
    Plan plan;                              // after applyEdits: what was rendered
    Curves curves;
    std::vector<std::vector<float>> audio;  // corrected target: target.numChannels x target.numSamples (empty if
                                            // Job::renderIdentity is false and the plan is the identity)
    /** The take-level state (pipeline.correct's debug['state']): plan.state refined by refineTakeState. Not ok: the
        plan is the identity, the output (or the original the caller plays) is the input bit for bit. The shares are
        in plan (matchedShare, coveredShare). */
    TakeState state = TakeState::ok;
    /** render.octave_spans of each take (the plan folded with them). */
    std::vector<OctaveSpan> referenceOctaveSpans, targetOctaveSpans;

    /** Status::memoryLimit: the bytes the step that was not started asked Job::memory for, and the step (plan: an
        octave check; render: the render). 0 otherwise. */
    int64_t memoryNeededBytes = 0;
    Stage memoryStage = Stage::render;

    /** What was not computed by this call: given in the Job or found in Job::cache. */
    struct Reused
    {
        bool referenceAnalysis = false, targetAnalysis = false, alignment = false;
        bool referenceOctaveSpans = false, targetOctaveSpans = false;
    } reused;

    /** Wall-clock milliseconds of each part of this call (0 for a part that was reused or not run). */
    struct Timings
    {
        double analyse = 0.0, align = 0.0, octaveSpans = 0.0, plan = 0.0, edits = 0.0, render = 0.0, curves = 0.0;
        double total = 0.0;
        double notes = 0.0;                 // segmentation, ghosts and the workspace's preparation (inside 'edits')
    } ms;

    // ---- the note editor (DESIGN_edit.md 7.9, 9.1)
    /** The target's notes (segmentNotes with targetOctaveSpans and Job::edits) and the reference's notes in
        the target's OUTPUT time (edit::ghostNotes: reference time - offsetSeconds, centre + plan.referenceOffsetCents;
        none with noReference). Made when the plan keeps its layers (Job::edits not empty, or keepLayers), else empty. */
    NoteList notes;
    std::vector<GhostNote> referenceNotes;
    /** applyEdits' report: the edits bound to notes, the orphans (kept, not applied), the explicit anchors moved. */
    EditReport editReport;
    /** The take's references for its later renders (RenderRefs, DESIGN_edit.md 9.1 step 7): Job::refs when they fit
        this target (refsFrozen true: the render used them, or would have), else those of the render this call made
        (render::RenderInfo); not valid when nothing ran the renderer (an identity copy, or no render). What the
        caller keeps with the take for its region jobs (RegionJob::refs) and stores with its edits. */
    RenderRefs refs;
    bool refsFrozen = false;
    /** Job::published served: 'patches' go into its audio (splicePatch; none: it is right as it is) and 'audio' stays empty.
        What comes of it is the full render with the same references, bit for bit outside the patches and within -80 dB of the
        peak inside them (as renderRegion's). */
    bool patched = false;
    std::vector<RegionPatch> patches;
};

/** analyse (both, unless given) -> align -> octave spans of both takes -> plan -> applyEdits -> render -> makeCurves
    (pipeline.correct, plus the edits). Progress stages are reported in order (the octave spans and the edits as part
    of the plan stage). On any status but ok, result is empty except memoryNeededBytes / memoryStage (memoryLimit).
    With edits or keepLayers the plan keeps its layers and the notes, ghosts and edit report are made (segmentation,
    ghosts and the workspace's preparation in the plan stage); with noReference the target alone (Job::noReference);
    the render uses Job::refs when they fit and JobResult::refs returns the take's references (RenderRefs). */
Status correct (const Job& job, JobResult& result, Progress* progress = nullptr) noexcept;

//==============================================================================
// The note editor (DESIGN_edit.md 6-9; docs/engine.md 15)

/** The notes of one take (edit.segment_notes, DESIGN_edit.md 6): from its analysis (complete), its octave spans
    (JobResult::targetOctaveSpans / referenceOctaveSpans; empty = none: an octave error of the F0 track may then split
    a note) and its edits: the boundary edits (TakeEdits::boundaries) and the spans of the note edits, which stay whole
    notes (edit::keptSpans; empty edits for a reference). So notes belong to a set of (boundaries, t0 and t1 of the note
    edits): with the same ones they need no new segmentation. Deterministic: the same analysis, spans and edits give the
    same notes bit for bit. About 2 ms per minute of audio. invalidArgument for an incomplete or stub analysis or
    unusable spans. */
Status segmentNotes (const Analysis& take, const std::vector<OctaveSpan>& octaveSpans, const TakeEdits& edits,
                     NoteList& out) noexcept;

/** What the note editor shows of one note besides the Note itself (DESIGN_edit.md 8.4, 8.8), from a final plan with
    its layers (JobResult::plan, RegionResult::plan) and the edits it was composed with. */
struct NoteState
{
    double u0 = 0.0, u1 = 0.0;              // output time of the voiced span's ends in the final plan (outTime at t0, t1)
    double autoU0 = 0.0, autoU1 = 0.0;      // ... in the automatic layer (u^A: the strengths, no pins; DESIGN_edit 7.4)
    double centre = std::numeric_limits<double>::quiet_NaN();       // final centre (cents): the centre rule (DESIGN_edit
                                            // 6 step 8) on the folded target pitch + the final shift, without what the
                                            // note's own drift and vibrato amounts add: a pinned centre shows as pinned
    double autoCentre = std::numeric_limits<double>::quiet_NaN();   // ... + the automatic layer's shift (shift^A)
    int64_t edit = -1;                      // the edit bound to it: index into edits.canonical ().notes, -1 = none
    uint32_t pinned = 0;                    // that edit's NoteProp bits (0 = none: every property follows)
    /** Where a first drift / vibrato edit starts (DESIGN_edit.md 4.3): the % p of the RECORDING's drift / vibrato whose
        pin changes the note's curve least. The composition's own decomposition (per-note Hann smoother S, centre P,
        drift D = S - P, vibrato M = f - S, of the automatic curve and of the recording) replaces on the note's body
        (mask b) the current component (D^A, the automatic layer's) by p D_rec: least squares, p = 100 sum b^2 D_rec
        D^A / sum b^2 D_rec^2, clipped to 0..200 (the same for vibrato); 100 where the recording has none (< 0.01 c
        RMS). An already pinned property gives its pinned %. Exactly 100 for a note the automatic layer leaves as
        recorded (knobs at 0 %). Only the slider's start: the composition takes a pinned % as given. */
    double driftStartPct = 100.0, vibratoStartPct = 100.0;
    // ---- (P2, DESIGN_edit 2.3) the note's P2 properties as the composition takes them: the bound edit's pin clipped
    // to its range, else the neutral value
    bool transitionAvailable = false;       // a transition speed into the note changes something (edit::speedApplies)
    double transitionIn = 1.0;              // speed kappa of the transition INTO the note, 0.25 .. 4 (1 = as recorded)
    double attackSpeed = 1.0;               // attack speed alpha, 0.5 .. 2 (F6; 2 = the attack in half the time)
    double formantCents = 0.0;              // formant shift over the voiced span, -700 .. +700 c (F2)
    double gainDb = 0.0;                    // gain, -60 .. +12 dB (F1)
    bool muted = false;                     // mute (F1: wins over the gain)
    bool macroPitch = false;                // the pitch pins were written by the 음정 맞춤 macro, not by hand (F4)
};

/** One NoteState per note (out[i] for notes.notes[i]). The plan must carry its layers and be composed from these edits
    (the same notes and edits as the call that made it). invalidArgument otherwise. Cost: every note's decomposition and
    centres, about 20 ms for 5 minutes (docs/edit.md 5). */
Status describeNotes (const Plan& plan, const NoteList& notes, const TakeEdits& edits,
                      std::vector<NoteState>& out) noexcept;

/** What ends a note's free room on one side (NoteRoom). The editor's ui::RoomLimit has the same values. */
enum class RoomKind : uint8_t
{
    none = 0,               // nothing on that side limits it but the event's edge (no note there)
    neighbourFull = 1,      // the gap and the unedited neighbour on that side gave all they can (their slope bounds)
    neighbourPinned = 2,    // the neighbour on that side has timing edits: it is never moved
    stretch = 3,            // the note itself cannot be stretched / squeezed further (its voiced steps' 0.5x - 2x)
    held = 4                // a protected area or a note with its own timing strength would begin to give way
};

/** Where a whole-note time move of one note can go (DESIGN_edit.md 7.4 and owner decision 5, 8.3; edit.note_free_room):
    output times of its onset. */
struct NoteRoom
{
    double onset = 0.0;                     // output time of its onset now
    double ownEarliest = 0.0, ownLatest = 0.0;              // every neighbour's anchor fixed (a gap absorbs the move)
    double releasedEarliest = 0.0, releasedLatest = 0.0;    // the unedited immediate neighbours released (they make room)
    bool hasPrevious = false, hasNext = false;              // a note on that side
    bool previousPinned = false, nextPinned = false;        // ... with timing edits: never released (RoomLimit pinned)
    // ---- (added) what ends the whole move, and the stretches: one edge moves, the other stays where it plays
    // (DESIGN_edit.md 8.2 front / back edge), from the same composition and sums as the whole move
    double end = 0.0;                       // output time of its end (t1) now
    RoomKind earliestWhy = RoomKind::none, latestWhy = RoomKind::none;     // what ends releasedEarliest / releasedLatest
    double onsetEarliest = 0.0, onsetLatest = 0.0;          // the onset with the end fixed (output time)
    double endEarliest = 0.0, endLatest = 0.0;              // the end with the onset fixed
    RoomKind onsetEarliestWhy = RoomKind::none, onsetLatestWhy = RoomKind::none;
    RoomKind endEarliestWhy = RoomKind::none, endLatestWhy = RoomKind::none;
};

/** The free room of note 'note' (index into notes.notes) under these edits, on a plan with layers (as describeNotes).
    Three compositions of the timing (docs/edit.md 5). invalidArgument for an index that is not a note. */
Status noteFreeRoom (const Plan& plan, const NoteList& notes, const TakeEdits& edits, int64_t note,
                     NoteRoom& out) noexcept;

//==============================================================================
// (P2, DESIGN_edit 2.3 F1-F7) The note editor's P2 commands that need the engine's data (the plan's layers and final
// map, the reference's analysis). The others are plain functions of core/edit (Compose.h, Scales.h, included above):
// edit::editNoteCommand (pins: transitionIn, attack, formant, gain, mute ...), edit::transitionCommand, edit::resetNote,
// edit::scaleMask / scaleSnap / snapCentre / findScale / keyName.

/** (F4 음정 맞춤, Melodyne's Correct Pitch) edit::correctPitchCommand on a take: writes centre / drift / transition pins
    (with the macroPitch flag) for the selected notes (null: all), towards the semitone grid, a scale (PitchMacro::mask)
    or the ghost notes (JobResult::referenceNotes). The automatic centres P^A come from the plan's layers with these
    edits' strength fields, the ghost overlap from the plan's final map. plan: a final plan with layers composed from
    'edits' (JobResult::plan, RegionResult::plan); selection: note indices (those that are not notes are skipped, as
    edit.correct_pitch_command does); out: the new edits (canonical; compose them with renderRegion). invalidArgument
    for a plan without layers or edits that edit::checkEdits refuses. */
Status correctPitch (const Plan& plan, const NoteList& notes, const TakeEdits& edits, const PitchMacro& macro,
                     const std::vector<int64_t>* selection, const std::vector<GhostNote>* ghosts,
                     TakeEdits& out) noexcept;

/** (F6, owner decision 2026-12-23) The slowest and the fastest attack speed that note 'note' can play, the other edits
    as they are (edit::attackRange: the inspector's reachable range; the same inputs as noteFreeRoom). out.available
    false: no speed changes its attack; attackEarliest / attackLatest: the attack end's output time at alphaMax /
    alphaMin. One composition of the timing (docs/edit.md 5). invalidArgument for an index that is not a note or a plan
    without layers. */
Status attackRange (const Plan& plan, const NoteList& notes, const TakeEdits& edits, int64_t note,
                    AttackRange& out) noexcept;

/** (F6 time handles) edit::timeHandleCommand: a time handle on note 'note' at take time tIn (strictly inside it) placed
    at output time uOut (NaN: where tIn plays now); the note's onset and end are pinned where they play now when they
    are not pinned yet (the final map of 'plan', composed from 'edits'). out: the new edits (canonical; unchanged
    outside the note). */
Status addTimeHandle (const Plan& plan, const NoteList& notes, const TakeEdits& edits, int64_t note, double tIn,
                      double uOut, TakeEdits& out) noexcept;

/** (F5 기준에서 찾기) The key the reference suggests for an event: edit::ghostKey of its ghost notes (JobResult::
    referenceNotes) weighted by duration x edit::noteStability of the reference's notes (segmentNotes of the reference
    with its octave spans: the same notes as the ghosts, in their order). out.top holds the best three with their
    scores (owner decision: the editor shows three), out.ranking all 24 (empty: no usable note, out otherwise default).
    invalidArgument for an incomplete reference analysis or ghosts that are not this reference's (another count). */
Status suggestKey (const Analysis& reference, const std::vector<OctaveSpan>& referenceOctaveSpans,
                   const std::vector<GhostNote>& ghosts, KeySuggestion& out) noexcept;

//==============================================================================
// Region rendering (DESIGN_edit.md 9; core/render/RenderRegion, docs/port_render.md 11): an edit re-renders only the
// part of the take it changed, as sub-takes of a few seconds whose patches the shell splices into the published render.

/** One edit of a take whose full correction is published: its inputs come from that correction's JobResult. */
struct RegionJob
{
    Take target;                                // the take the published render was made from (the very samples)
    RenderContext context;                      // its Job::context
    const Analysis* targetAnalysis = nullptr;   // JobResult::targetAnalysis (required, complete)
    const Analysis* referenceAnalysis = nullptr;    // JobResult::referenceAnalysis: the curves' reference (null:
                                                    // none, as with Job::noReference)
    const Alignment* alignment = nullptr;       // JobResult::alignment (required: the curves)
    /** The published render's final plan WITH its layers (JobResult::plan of a job with edits or keepLayers, or the
        previous RegionResult::plan): the old plan the regions are diffed against and the layers the new edits compose
        from. No layers: fullRenderNeeded. */
    const Plan* previous = nullptr;
    std::vector<OctaveSpan> targetOctaveSpans;  // JobResult::targetOctaveSpans (the segmentation)
    /** The target's notes for these edits when the caller has them (JobResult::notes / RegionResult::notes made with
        the same boundary edits AND the same spans t0, t1 of the note edits: segmentNotes); null: segmented here (~10 ms
        for 5 minutes). */
    const NoteList* notes = nullptr;
    TakeEdits edits;                            // the new edits of the take
    /** The take's frozen references (JobResult::refs). Not valid or made for another take: fullRenderNeeded (a sub-take
        cannot make the take-wide choices itself), except (E4) for a change of the gain alone where the renderer copies
        the input for both plans (an identity plan: gated, knobs at 0, no reference): those patches are cut from the take
        times the new gain, no render and no references needed. */
    RenderRefs refs;
    double curveStep = 0.01;                    // makeCurves' step (Job::curveStep)
    double maxRegionSeconds = 10.0;             // a region longer than this (input time): fullRenderNeeded
    int numThreads = 1;                         // threads of each sub-take render (the result never depends on it)
    MemoryBudget* memory = nullptr;             // asked (Stage::render) before each sub-take render; null = no limit
    EditWorkspace* workspace = nullptr;         // optional, used by this call only while it runs (Job::workspace)
};

struct RegionResult
{
    Plan plan;                                  // the new final plan (the previous plan's layers, shared)
    Curves curves;                              // of the new plan (makeCurves)
    NoteList notes;                             // the target's notes for the edits (segmentNotes)
    EditReport report;                          // applyEdits' report
    /** Sorted by outStart, disjoint. Empty when the render does not change (the same final plan) or fullRenderNeeded.
        The splice of every patch into the published render (splicePatch) is the full render of the new plan with the
        same references, bit for bit outside the patches and within -80 dB of the peak inside them (docs/engine.md 15). */
    std::vector<RegionPatch> patches;
    /** Render the take in full instead (correct () with these edits and Job::refs = RegionJob::refs): no references,
        no layers, a region longer than maxRegionSeconds or covering the whole take, a sample rate without a sub-take
        grid (docs/port_render.md 11.3, 11.4). plan / curves / notes / report are the new ones all the same. */
    bool fullRenderNeeded = false;
    std::string reason;                         // why fullRenderNeeded
    int64_t memoryNeededBytes = 0;              // Status::memoryLimit: the refused sub-take render's request

    struct Timings
    {
        double notes = 0.0, edits = 0.0, regions = 0.0, render = 0.0, curves = 0.0, total = 0.0;
    } ms;
};

/** DESIGN_edit.md 9.1 steps 3-4: compose the new edits on the previous plan's layers (applyEdits), diff the new final
    plan against the published one, choose the regions (cut points in quiet frames where both plans agree), render
    each region's sub-take with the take's frozen references, and return the patches (the gain curve applied), the new
    plan, its curves and notes. Honours Progress (Stage::plan for the composition, Stage::render for the renders; with
    a Progress each sub-take render runs on a thread of its own while the calling thread polls, as in correct ();
    RegionJob::numThreads for the render itself) and asks RegionJob::memory before each sub-take render. On any status
    but ok, result is empty except memoryNeededBytes (memoryLimit). */
Status renderRegion (const RegionJob& job, RegionResult& result, Progress* progress = nullptr) noexcept;

/** Writes channel 'channel' of a patch over published audio: 'published' holds publishedLength samples of output
    samples [publishedStart, publishedStart + publishedLength) (the whole render or one chunk of it). Over the patch's
    first fadeIn and last fadeOut samples published = (1 - w) published + w patch with w = 0.5 - 0.5 cos (pi (i + 0.5)
    / F) (i counted from the patch's end inwards for the fade out, render::splice), in double, rounded to float; between
    them the patch's samples; nothing outside the patch or the published piece. A channel the patch does not have: no
    change. */
void splicePatch (float* published, int64_t publishedStart, int64_t publishedLength, const RegionPatch& patch,
                  int channel) noexcept;

/** The notes of a recording as the search for the song's keys reads them (harmony::findKeys), in its take time. */
Status keyNotes (const Analysis& analysis, const std::vector<OctaveSpan>& octaveSpans, std::vector<harmony::KeyNote>& out) noexcept;

/** Identifies the engine build; part of every cache key in the shell, so a new engine invalidates old renders. */
const char* engineVersion() noexcept;
bool engineIsStub() noexcept;

//==============================================================================
// The two implementations as tables (the plug-in picks one at run time, see the top of this file).

struct EngineImpl
{
    const char* name;                   // "real" / "stub"
    bool isStub;
    /** plan / render change the audio: true for the real engine; false for the stub, whose test hooks are not a
        correction (the editor then says that a test engine plays every event unchanged). */
    bool rendersCorrections;
    Status (*analyse) (const Take&, Analysis&, Progress*, const AnalyseOptions&) noexcept;
    Status (*align) (const Analysis&, const Analysis&, double, Alignment&, Progress*, const AlignOptions&,
                     const ReferenceExtent&) noexcept;
    Status (*plan) (const Analysis&, const Analysis&, const Alignment&, const Params&, Plan&, Progress*,
                    const ReferenceExtent&, bool, bool) noexcept;
    Status (*render) (const Take&, const Analysis&, const Plan&, float* const*, int64_t, int64_t, Progress*,
                      const RenderContext&) noexcept;
    Status (*makeCurves) (const Analysis&, const Analysis&, const Alignment&, const Plan&, double, Curves&) noexcept;
    Status (*correct) (const Job&, JobResult&, Progress*) noexcept;
    const char* (*version)() noexcept;
    // the note editor (the stub: no notes, notSupported for the note functions, every edit renders in full)
    Status (*segmentNotes) (const Analysis&, const std::vector<OctaveSpan>&, const TakeEdits&, NoteList&) noexcept;
    Status (*describeNotes) (const Plan&, const NoteList&, const TakeEdits&, std::vector<NoteState>&) noexcept;
    Status (*noteFreeRoom) (const Plan&, const NoteList&, const TakeEdits&, int64_t, NoteRoom&) noexcept;
    Status (*renderRegion) (const RegionJob&, RegionResult&, Progress*) noexcept;
    // (P2) the stub: notSupported
    Status (*correctPitch) (const Plan&, const NoteList&, const TakeEdits&, const PitchMacro&,
                            const std::vector<int64_t>*, const std::vector<GhostNote>*, TakeEdits&) noexcept;
    Status (*attackRange) (const Plan&, const NoteList&, const TakeEdits&, int64_t, AttackRange&) noexcept;
    Status (*addTimeHandle) (const Plan&, const NoteList&, const TakeEdits&, int64_t, double, double, TakeEdits&) noexcept;
    Status (*suggestKey) (const Analysis&, const std::vector<OctaveSpan>&, const std::vector<GhostNote>&,
                          KeySuggestion&) noexcept;
    Status (*keyNotes) (const Analysis&, const std::vector<OctaveSpan>&, std::vector<harmony::KeyNote>&) noexcept;
};

const EngineImpl& realEngine() noexcept;     // the free functions above
const EngineImpl& stubEngine() noexcept;     // namespace stub below

/** The stub engine (core/EngineStub.cpp): no analysis, identity alignment / plan, bit-exact render, with the test
    hooks the shell tests use (NAZORI_STUB_* environment variables, see that file). */
namespace stub
{
    Status analyse (const Take&, Analysis&, Progress* = nullptr, const AnalyseOptions& = {}) noexcept;
    Status align (const Analysis&, const Analysis&, double, Alignment&, Progress* = nullptr, const AlignOptions& = {},
                  const ReferenceExtent& = {}) noexcept;
    Status plan (const Analysis&, const Analysis&, const Alignment&, const Params&, Plan&, Progress* = nullptr,
                 const ReferenceExtent& = {}, bool = false, bool = false) noexcept;
    Status render (const Take&, const Analysis&, const Plan&, float* const*, int64_t = 0, int64_t = -1,
                   Progress* = nullptr, const RenderContext& = {}) noexcept;
    Status makeCurves (const Analysis&, const Analysis&, const Alignment&, const Plan&, double, Curves&) noexcept;
    Status correct (const Job&, JobResult&, Progress* = nullptr) noexcept;
    const char* engineVersion() noexcept;
    /** ok with no notes (a stub analysis has no F0 track). */
    Status segmentNotes (const Analysis&, const std::vector<OctaveSpan>&, const TakeEdits&, NoteList&) noexcept;
    /** notSupported (no notes to describe). */
    Status describeNotes (const Plan&, const NoteList&, const TakeEdits&, std::vector<NoteState>&) noexcept;
    Status noteFreeRoom (const Plan&, const NoteList&, const TakeEdits&, int64_t, NoteRoom&) noexcept;
    /** ok with fullRenderNeeded (reason "stub engine"): the shell renders every edit in full with correct (). */
    Status renderRegion (const RegionJob&, RegionResult&, Progress* = nullptr) noexcept;
    /** (P2) notSupported (no notes, no layers). */
    Status correctPitch (const Plan&, const NoteList&, const TakeEdits&, const PitchMacro&, const std::vector<int64_t>*,
                         const std::vector<GhostNote>*, TakeEdits&) noexcept;
    Status attackRange (const Plan&, const NoteList&, const TakeEdits&, int64_t, AttackRange&) noexcept;
    Status addTimeHandle (const Plan&, const NoteList&, const TakeEdits&, int64_t, double, double, TakeEdits&) noexcept;
    Status suggestKey (const Analysis&, const std::vector<OctaveSpan>&, const std::vector<GhostNote>&,
                       KeySuggestion&) noexcept;
    Status keyNotes (const Analysis&, const std::vector<OctaveSpan>&, std::vector<harmony::KeyNote>&) noexcept;
}

} // namespace nazori
