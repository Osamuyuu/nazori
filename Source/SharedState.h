// State shared between the message thread, the worker pool and the render threads, and the small lock-free tools
// that keep the render path real-time safe (research/runtime.md R3, research/ara.md 4.1-4.3):
//
//   Rcu           epoch-based reclamation: the audio thread reads immutable snapshots through raw pointers inside a
//                 ReadScope (two atomic increments, never blocks); replaced snapshots are released later, on a
//                 worker, once no reader can still see them. The last reference is never dropped on the audio thread.
//   Published<T>  an atomically published std::shared_ptr<const T> (MSVC's std::atomic<std::shared_ptr> is not
//                 lock-free): writers swap under a mutex, readers take the raw pointer.
//   EditGate      protects the ARA graph for renderers while the host edits it (willBeginEditing / didEndEditing):
//                 a renderer that finds the gate closed outputs silence instead of waiting. Renderers only copy
//                 inside the gate; a bounce does its missing work outside it (so an edit never waits for that work).
//   JobTicket     one unit of background work that a worker or (for a bounce) the render thread itself can claim.
//
// Snapshots per playback region:
//   corrected          the engine's output for the current inputs, at the source rate (CorrectedRender)
//   correctedCopies[]  that output converted to a playback rate, one slot per rate in use (RateCopy)
//   passCopies[]       the original audio converted to a playback rate, one slot per rate in use (RateCopy)
// Everything is keyed by a hash of its inputs. The correction's key does not contain the playback rate, so a render
// at one rate never invalidates the work done for another.
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include "../core/Archive.h"
#include "../core/Engine.h"
#include "../core/edit/EditCodec.h"

#if JUCE_INTEL
 #include <immintrin.h>
#endif

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

namespace nazori
{

//==============================================================================
class Rcu
{
public:
    Rcu() = default;
    ~Rcu();

    class ReadScope
    {
    public:
        explicit ReadScope (Rcu&) noexcept;
        ~ReadScope() noexcept;
        ReadScope (const ReadScope&) = delete;
        ReadScope& operator= (const ReadScope&) = delete;

    private:
        Rcu& rcu;
        int slot = 0;
    };

    /** Keeps 'p' alive until no reader that may have seen it is left (never called on the audio thread). */
    void retire (std::shared_ptr<const void> p);
    bool hasRetired() const;
    /** Releases what is safe to release. Waits for readers that started before the call: run it on a worker. */
    void reclaim();

private:
    std::atomic<uint32_t> epoch { 0 };
    std::atomic<int> readers[2] {};
    mutable std::mutex retiredMutex;
    std::mutex reclaimMutex;
    std::vector<std::shared_ptr<const void>> retired;
};

//==============================================================================
template <typename T>
class Published
{
public:
    /** The current object or nullptr. Only valid inside an Rcu::ReadScope of the Rcu passed to publish(). */
    const T* load() const noexcept { return raw.load (std::memory_order_acquire); }

    /** A counted reference (not for the audio thread: it locks). */
    std::shared_ptr<const T> get() const
    {
        const std::lock_guard<std::mutex> l (mutex);
        return owner;
    }

    void publish (std::shared_ptr<const T> p, Rcu& rcu)
    {
        std::shared_ptr<const T> old;
        {
            const std::lock_guard<std::mutex> l (mutex);
            old = std::move (owner);
            owner = std::move (p);
            raw.store (owner.get(), std::memory_order_release);
        }
        if (old != nullptr)
            rcu.retire (std::move (old));
    }

private:
    std::atomic<const T*> raw { nullptr };
    mutable std::mutex mutex;
    std::shared_ptr<const T> owner;
};

//==============================================================================
class EditGate
{
public:
    /** Render threads: false while the host edits the graph (then render silence and do not touch the graph). */
    bool tryEnterRender (bool rt = false) noexcept
    {
        active.fetch_add (1);
        if (editing.load() != 0 || (! rt && settling.load() != 0))
        {
            active.fetch_sub (1);
            return false;
        }
        return true;
    }
    void exitRender() noexcept { active.fetch_sub (1); }

    /** Real time: an edit cycle that only moves or renames something is over in ~0.1 ms, so a block that meets one waits
        for its end instead of dropping out: at most maxWaitUs, and at most kWaitUsPerEdit per edit cycle for all
        renderers together (a long edit costs the audio thread that much once). */
    bool enterRenderSoon (double maxWaitUs) noexcept
    {
        if (tryEnterRender (true))
            return true;
        const auto t0 = juce::Time::getHighResolutionTicks();
        const double perTick = 1.0e6 / (double) juce::Time::getHighResolutionTicksPerSecond();
        const double allowed = std::min (maxWaitUs, kWaitUsPerEdit - (double) waitedUs.load());
        for (;;)
        {
            const double us = (double) (juce::Time::getHighResolutionTicks() - t0) * perTick;
            if (us >= allowed)
            {
                waitedUs.fetch_add ((int) us + 1);
                return false;
            }
            for (int i = 0; i < 64; ++i)
                spinPause();
            if (tryEnterRender (true))
            {
                waitedUs.fetch_add ((int) us + 1);
                return true;
            }
        }
    }
    static constexpr double kWaitUsPerEdit = 1000.0;
    static void spinPause() noexcept            // (never Sleep / yield here: they can give the whole time slice away)
    {
       #if JUCE_INTEL
        _mm_pause();
       #endif
    }

    /** Message thread (willBeginEditing): closes the gate and waits for renders already inside to leave. A render
        stays inside only while it copies one block (the work a bounce has to do is done outside the gate). */
    void beginEdit() noexcept
    {
        settling.fetch_add (1);
        if (editing.fetch_add (1) == 0)
            waitedUs.store (0);
        for (int spins = 0; active.load() != 0; ++spins)
        {
            if (spins < 64)
                std::this_thread::yield();
            else
                std::this_thread::sleep_for (std::chrono::microseconds (50));
        }
    }
    /** The host's changes are done (the graph is consistent): real-time playback goes on. */
    void graphReady() noexcept { editing.fetch_sub (1); }
    /** What each event should play is decided too: bounces go on. */
    void endEdit() noexcept { settling.fetch_sub (1); }
    bool isEditing() const noexcept { return settling.load() != 0; }

private:
    std::atomic<int> editing { 0 }, settling { 0 }, active { 0 }, waitedUs { 0 };
};

//==============================================================================
/** The decoded audio of a part of one ARA audio source, at the source's own rate (immutable once published).
    Only the samples the source's playback regions need (plus a margin) are read, not the whole file. */
struct SourceCache
{
    uint64_t contentId = 0;             // the source's identity and content generation: same id, same samples
    uint64_t generation = 0;            // SourceShared::generation it was read in
    double sampleRate = 0.0;
    int64_t numSamples = 0;             // of the whole source
    int64_t start = 0;                  // first source sample held
    std::vector<std::vector<float>> channels;    // source samples [start, start + length())

    int numChannels() const noexcept { return (int) channels.size(); }
    int64_t length() const noexcept { return channels.empty() ? 0 : (int64_t) channels[0].size(); }
    int64_t end() const noexcept { return start + length(); }
    /** True when every source sample of [a, b) that exists (0 <= n < numSamples) is held. */
    bool covers (int64_t a, int64_t b) const noexcept
    {
        a = std::max<int64_t> (a, 0);
        b = std::min (b, numSamples);
        return b <= a || (a >= start && b <= end());
    }
    size_t bytes() const noexcept { return (size_t) numChannels() * (size_t) length() * sizeof (float); }
};

using SampleRange = std::pair<int64_t, int64_t>;

/** What is held of one source: one immutable block per range the events need (the event +- margin), so two events far
    apart in a long recording cost two small blocks, not everything between them. Immutable once published: a new block
    makes a new list that shares the others. 'parts' is sorted by start and no block lies inside another one, so the
    ends are sorted too. */
struct SourceAudio
{
    uint64_t generation = 0;
    std::vector<std::shared_ptr<const SourceCache>> parts;

    /** The block that holds every existing source sample of [a, b), or nullptr. Real-time safe. */
    const std::shared_ptr<const SourceCache>* partFor (int64_t a, int64_t b) const noexcept
    {
        if (parts.empty())
            return nullptr;
        a = std::max<int64_t> (a, 0);
        // the last block that starts at or before a reaches furthest of those
        size_t lo = 0, hi = parts.size();
        while (lo < hi)
        {
            const size_t mid = (lo + hi) / 2;
            if (parts[mid]->start <= a)
                lo = mid + 1;
            else
                hi = mid;
        }
        const auto& p = parts[lo > 0 ? lo - 1 : 0];
        return p->covers (a, b) ? &p : nullptr;
    }
    std::shared_ptr<const SourceCache> part (int64_t a, int64_t b) const
    {
        const auto* p = partFor (a, b);
        return p != nullptr ? *p : nullptr;
    }
    bool covers (int64_t a, int64_t b) const noexcept { return partFor (a, b) != nullptr; }
    size_t bytes() const noexcept
    {
        size_t n = 0;
        for (const auto& p : parts)
            n += p->bytes();
        return n;
    }
};

/** Audio held as immutable chunks of kChunkSamples samples per channel (DESIGN_edit.md 9.1 step 5): a region patch
    makes a new snapshot that shares every chunk it does not touch with the published one. Immutable once published;
    read on the audio thread (read () copies, never allocates). */
struct ChunkedAudio
{
    static constexpr int64_t kChunkSamples = 32768;
    using Chunk = std::vector<float>;

    int64_t length = 0;                                                 // samples per channel
    std::vector<std::vector<std::shared_ptr<const Chunk>>> chunks;      // [channel][k]: samples [k, k + 1) x kChunkSamples

    int numChannels() const noexcept { return (int) chunks.size(); }
    bool empty() const noexcept { return length <= 0 || chunks.empty(); }
    static int64_t numChunksFor (int64_t n) noexcept { return n <= 0 ? 0 : (n + kChunkSamples - 1) / kChunkSamples; }
    /** Sample i of channel c (0 outside [0, length) or for a channel it does not have). */
    float at (int c, int64_t i) const noexcept;
    /** Samples [i, i + n) of channel c into out (0 outside [0, length)). Real-time safe. */
    void read (int c, int64_t i, int64_t n, float* out) const noexcept;
    /** The longest run of samples from i on that lies in one chunk (contiguous), at most n; nullptr outside. */
    const float* run (int c, int64_t i, int64_t n, int64_t& runLength) const noexcept;
    /** Cuts these channels into chunks (each channel's length must be equal). May throw std::bad_alloc. */
    static ChunkedAudio fromChannels (const std::vector<std::vector<float>>& channels);
    /** Bytes of the chunks (shared chunks counted once per snapshot). */
    size_t bytes() const noexcept;
};

/** The note editor's part of a render (DESIGN_edit.md 7, 9): the final plan WITH its automatic layers (what the
    render was made from), the take's notes, the reference's notes in the target's output time, the composition's
    report and the take's edits (take time, canonical) it was composed with. Immutable; null when the job kept no
    layers (no edits and not shown in the note editor). */
struct RenderEditState
{
    Plan plan;
    NoteList notes;
    std::vector<GhostNote> ghosts;
    EditReport report;
    TakeEdits edits;
};

/** What a region job (renderRegion) needs of the full correction a take's renders build on (DESIGN_edit.md 9.1 step
    2, "EditBase"): the take's samples and context exactly as the engine got them, the analyses, the alignment, the
    octave spans and the take's frozen references. Shared by every render of the same non-edit inputs (baseHash).
    Immutable. */
struct EditBase
{
    uint64_t baseHash = 0;                      // the non-edit inputs (CorrectSpec::baseHash)
    uint64_t refsKey = 0;                       // the take references' key (stable across reloads; DocumentController)
    std::shared_ptr<const SourceCache> source;  // holds the samples the pointers below point into
    double sampleRate = 0.0;
    int numChannels = 0;
    int64_t a = 0, b = 0, ctxA = 0, ctxB = 0;   // the take and what was read around it (source samples)
    int64_t start = 0;                          // the event's own start in it (a <= start: the take starts on a raster)
    std::vector<const float*> takePtrs, prePtrs, postPtrs;
    Analysis targetAnalysis, referenceAnalysis;
    Alignment alignment;
    std::vector<OctaveSpan> targetOctaveSpans;
    std::vector<OctaveSpan> referenceOctaveSpans;   // (P2 F5) the reference window's (suggestKey)
    RenderRefs refs;                            // the take's frozen references (JobResult::refs)
    bool noReference = false;                   // a manual-only job (Job::noReference)
    double offsetSeconds = 0.0;

    Take take() const noexcept
    {
        return { takePtrs.data(), numChannels, b - a, sampleRate };
    }
    RenderContext context() const noexcept
    {
        RenderContext c;
        c.pre = { prePtrs.data(), numChannels, a - ctxA, sampleRate };
        c.post = { postPtrs.data(), numChannels, ctxB - b, sampleRate };
        return c;
    }
};

/** The engine's output for one target playback region (immutable once published). */
struct CorrectedRender
{
    uint64_t hash = 0;                  // the correction's inputs (independent of the playback rate)
    uint64_t placementKey = 0;          // the target region's own placement and content (see RegionShared)
    bool identity = false;              // the plan was the identity: the original plays (bit-exact), no audio kept
                                        // (DESIGN.md 6: strength 0 = the input, bit for bit)
    int numChannels = 0;
    double sourceRate = 0.0;
    int64_t srcStart = 0;               // source samples [srcStart, srcStart + audio.length) (the 'audio' below)
    double songStart = 0.0;             // song time of srcStart
    double eventSongStart = 0.0;        // song time of the event's start: up to one raster step later, nothing before it plays
    /** What the corrected audio would continue with just before / after the take (kEdgeSamples per side and
        channel; zeros beyond the source): the source audio beyond the take, read through the plan's displacement
        at that edge (exact for a constant shift, the identity's own continuation for no shift). Only the rate
        conversion reads it (the filter reaches over the take's edges; the copy itself stays inside the event):
        without it the corrected audio near an edge would be filtered against digital zero. Empty for identity. */
    std::vector<std::vector<float>> edgePre, edgePost;
    /** Samples per side in edgePre / edgePost: Resampler::support for a rate 16 times lower (64 x 16 + 1 + 4);
        a conversion to an even lower rate treats what lies further out as zero. */
    static constexpr int64_t kEdgeSamples = 64 * 16 + 1 + 4;
    Curves curves;                      // for the editor
    double curvesSongStart = 0.0;       // song time of curve time 0
    // the take-level result (JobResult::state, Plan::matchedShare ...): not ok = gated, the original plays
    TakeState state = TakeState::ok;
    double matchedShare = std::numeric_limits<double>::quiet_NaN();
    double coveredShare = std::numeric_limits<double>::quiet_NaN();
    double soundSeconds = 0.0;
    /** Plan::octaveBelowShare / octaveAboveShare: how much of what it sings lies an octave (or more) under / over the
        reference; Plan::levelDb: how much louder the level match made it on the whole. */
    double octaveBelowShare = std::numeric_limits<double>::quiet_NaN();
    double octaveAboveShare = std::numeric_limits<double>::quiet_NaN();
    double levelDb = 0.0;
    /** Plan::headLostSeconds / tailLostSeconds: content the plan moved before the event's start / after its end,
        which the render (the event's own samples) does not play: the editor asks to extend the event. */
    double headLostSeconds = 0.0, tailLostSeconds = 0.0;
    /** How far the event as a whole sings from the reference (seconds, + = before it) where that is more than
        Params::maxShiftMs lets the correction move it: the editor asks to move the event. 0: within reach. */
    double offBySeconds = 0.0;
    /** The analyses this correction was made from, as the ARA archive stores them (target take, reference window;
        DESIGN.md 8); null when there is nothing to store (the stub analyses nothing). Shared with the next render
        of the same takes (a parameter change re-uses it). */
    std::shared_ptr<const std::vector<AnalysisItem>> archiveItems;
    uint64_t referenceKey = 0, targetKey = 0;      // the two takes (AnalysisCache keys)
    uint64_t refsKey = 0;                          // of its frozen references (ModificationShared)

    // ---- the note editor (DESIGN_edit.md 9)
    /** The corrected audio in chunks (DESIGN_edit 9.1 step 5): source samples [srcStart, srcStart + audio.length).
        Empty for identity. */
    ChunkedAudio audio;
    /** A full correction (true), or region patches spliced into one (false; DESIGN_edit 9.1 steps 5, 7): real time
        plays either, a bounce takes only a consolidated render of the wanted hash (step 8). */
    bool consolidated = true;
    uint64_t baseHash = 0;              // the non-edit inputs (CorrectSpec::baseHash); hash = baseHash with no edits
    uint64_t editsHash = 0;             // TakeEdits::hash () of the take edits it was made with (0 = none)
    uint64_t revision = 0;              // the modification's edits revision it shows
    uint32_t previewSerial = 0;         // the preview command it shows composed (0: the committed edits)
    bool automaticOnly = false;         // the 자동 compare render (TakeEdits::automaticPart, DESIGN_edit 8.6)
    bool manualOnly = false;            // a target without a reference, analysed alone (Job::noReference), corrected by hand only

    // ---- the harmony (docs/harmony.md)
    std::shared_ptr<const harmony::Harmony> harmony;        // Plan::harmony (null: the track is a double)
    bool pitchOnly = false;             // Plan::pitchOnly
    bool alone = false;                 // a harmony voice with no reference under it, corrected in the song's keys
    double referenceSongStart = 0.0;    // song time of the reference window's start
    /** The notes of the two takes, each in its own take's time, from which the song's keys are found (null: none). Shared with the
        next render of the same takes. */
    std::shared_ptr<const std::vector<harmony::KeyNote>> targetNotes, referenceNotes;
    std::shared_ptr<const RenderEditState> edit;    // plan with layers, notes, ghosts, report, edits; null: none kept
    std::shared_ptr<const EditBase> base;           // what region jobs need; null when no layers were kept
    /** What the next correction needs of this one when only the edits of the reference (or its own) differ from it
        (Job::published): its final plan (edit->plan when that is kept), its references and the inputs but those edits
        (CorrectSpec::followKey; 0: a take without a reference). null: an identity. */
    std::shared_ptr<const Plan> plan;
    RenderRefs refs;
    uint64_t followKey = 0;

    size_t bytes() const noexcept
    {
        size_t n = audio.bytes();
        for (const auto* e : { &edgePre, &edgePost })
            for (const auto& c : *e)
                n += c.size() * sizeof (float);
        if (archiveItems != nullptr)
            for (const auto& it : *archiveItems)
                n += it.blob.size();
        if (plan != nullptr && edit == nullptr)
            n += (plan->outTime.size() + plan->shiftCents.size() + plan->gainLin.size() + plan->formantCents.size()) * sizeof (double)
                 + plan->rigid.size();
        return n;
    }
};

/** A render (the correction or the original audio) converted to one playback rate (immutable once published). */
struct RateCopy
{
    uint64_t key = 0;                   // what it was made from, the rate included
    uint64_t placementKey = 0;          // corrected copies: CorrectedRender::placementKey
    double rate = 0.0;
    int64_t start = 0;                  // song samples [start, start + audio.length) at 'rate'
    /** In chunks (DESIGN_edit 9.1 step 5: a region patch re-converts only the blocks it touches, the other chunks are
        shared with the copy it was patched from). */
    ChunkedAudio audio;
    size_t bytes() const noexcept { return audio.bytes(); }
};

/** One audio modification's manual edits (DESIGN_edit.md 5.4): the TakeEdits fields in SOURCE time, the revision,
    and what the archive had when it could not be used. Immutable once made (the undo history keeps old ones). */
struct ModificationEdits
{
    edit::StoredEdits stored;           // edits (source seconds, canonical), revision, segmentation algorithm, rate
    std::vector<uint8_t> verbatim;      // a blob that is not used (newer format / unreadable): written back unchanged
                                        // until the user edits (then the new edits replace it)
    bool readOnly = false;              // the blob is of a newer Nazori (BlobStatus::newerFormat): not editable
    bool unreadable = false;            // the blob was corrupt: edits ignored (the editor says so once)
    /** (P2 F5) The key / scale of the note grid of the modification's track (a track's scale lives on each of its
        modifications, the one set last wins): part of this snapshot, so undo / redo restore it too. No audio. */
    NoteGridScale scale;

    bool empty() const noexcept { return stored.edits.empty(); }
};

/** Per audio modification, shared with workers: the frozen references of its takes (DESIGN_edit.md 9.1 step 7, kept
    with the edits in the archive). A take's references are those of the take's last full render made for its current
    non-edit inputs (key: the take's analyses, context and parameters); every later render of the take (region patches,
    consolidations, after a reload) uses them while that key holds. The sets of other inputs stay known for the session: a
    knob tried and put back, or an event whose neighbour turned out not to be corrected, finds the one it had. */
struct ModificationShared
{
    ModificationShared();
    const uint64_t uid;                          // unique per modification object (the undo history names it by this)

    /** The references stored under this key and made for this target (RenderRefs::fits), or invalid ones. */
    RenderRefs findRefs (uint64_t key, uint64_t targetContentHash);
    /** A full render made these. The archive holds them at once when it has none for the take, else from keepRefs on (while
        a song that was just opened is still working, the archive stays what it was). */
    void putRefs (uint64_t key, const RenderRefs& refs);
    /** The keys of the corrections that play now that every event of the modification has the one it keeps: the archive
        holds the references of these, and no others. */
    void keepRefs (const std::vector<uint64_t>& keys);
    /** The entries the archive holds (by key). */
    std::vector<std::pair<uint64_t, RenderRefs>> allRefs() const;
    void setAllRefs (const std::vector<std::pair<uint64_t, RenderRefs>>&);
    void copyRefsFrom (const ModificationShared&);
    std::atomic<bool> archiveChanged { false };  // keepRefs changed what the archive holds: the host may have to be told
    /** An event of it follows a reference that was edited by hand: the archive holds its references as it does those of a take
        with edits of its own (they were made before that edit). */
    std::atomic<bool> followsEdits { false };

    /** The edits the jobs render (the message thread sets them: the committed edits, or a drag's preview), readable
        by bounce threads that build their specs inside the edit gate. */
    struct Effective
    {
        std::shared_ptr<const ModificationEdits> edits;    // never null once set
        uint32_t previewSerial = 0;                          // 0: the committed edits
    };
    Effective effective() const;
    void setEffective (std::shared_ptr<const ModificationEdits>, uint32_t previewSerial);
    /** The committed edits alone: what the targets follow when an event of the reference track is edited (its render follows
        the drag, theirs the edit). Never null. */
    std::shared_ptr<const ModificationEdits> committed() const;

private:
    mutable std::mutex refsMutex;
    struct RefsEntry
    {
        RenderRefs refs;
        bool stored = false;                     // the archive holds it
        uint64_t used = 0;                       // refsClock when it was made or found last
    };
    // entries the archive does not hold: how many are kept for each one it does hold (at least for one per take), how many
    // more of takes it holds none for, and how many at most while it is not known which ones are in use (those made or
    // found since the last keepRefs)
    static constexpr size_t kEarlierPerUse = 4, kEarlierRefs = 64, kMostRefs = 4096;
    void dropOldRefs();                          // (refsMutex held)
    std::map<uint64_t, RefsEntry> refs;          // by key (which has the target take's content hash in it)
    uint64_t refsClock = 0, refsKept = 0;        // refsKept: refsClock at the last keepRefs
    mutable std::mutex effectiveMutex;
    Effective current;
    std::shared_ptr<const ModificationEdits> committedEdits;
};

enum class JobState : int
{
    idle = 0,           // nothing to do (reference, pass-through)
    reading,            // reading the audio from the host
    analysing,          // 분석 중
    aligning,           // 정렬 중
    rendering,          // 렌더링 중
    done,               // 완료
    error,              // 오류: the engine failed for these inputs (not retried until they change)
    noReference,        // target, but no reference audio overlaps it
    waiting,            // target waiting for audio (no sample access yet)
    readError,          // 오류: the host's audio could not be read (gave up after a few tries)
    tooLong,            // 오류: the parts of the source the events use are longer than the cache limit (nothing is read)
    longEvent,          // 오류: correcting this one event would take more memory than an event may
                        // (MemoryGate::eventLimit; RegionShared::maxEventMinutes): its original plays
    memoryLimit,        // 오류: a step of the correction would need more memory than one job may take
                        // (MemoryGate::callLimit): not tried again until the inputs change
    refused             // 오류: the engine does not take this audio (checkTake: channels, sample rate, length);
                        // RegionShared::refusedReason says which: not tried again until the inputs change
};

/** Why the engine refuses a take (checkTake), for the editor's text. */
enum class RefusedReason : int { other = 0, channels = 1, sampleRate = 2, length = 3 };

//==============================================================================
class JobTicket
{
public:
    enum State : int { queued = 0, running = 1, finished = 2 };
    enum Outcome : int { none = 0, published, failed, cancelled, superseded };

    JobTicket (uint64_t k, std::function<void (JobTicket&)> w) : key (k), work (std::move (w)) {}

    /** Whoever succeeds runs the work: a worker, or a render thread doing a bounce. */
    bool tryClaim() noexcept
    {
        int expected = queued;
        return state.compare_exchange_strong (expected, running);
    }
    void run() noexcept;
    /** For a ticket claimed only to drop it (never run): finished, cancelled. */
    void finishUnrun() noexcept
    {
        outcome.store (cancelled);
        state.store (finished);
    }
    bool isCancelled() const noexcept { return cancelFlag.load (std::memory_order_relaxed); }
    void cancel() noexcept { cancelFlag.store (true); }
    int getState() const noexcept { return state.load(); }
    bool isPending() const noexcept { return state.load() != finished; }
    void setOutcome (Outcome o) noexcept { outcome.store (o); }
    Outcome getOutcome() const noexcept { return (Outcome) outcome.load(); }

    const uint64_t key;

private:
    std::function<void (JobTicket&)> work;
    std::atomic<int> state { queued }, outcome { none };
    std::atomic<bool> cancelFlag { false };
};

/** Submits tickets to one process-wide juce::ThreadPool (normal priority, 2-4 threads, created on the first job). */
class JobRunner
{
public:
    JobRunner();
    ~JobRunner();

    /** 'quick': reads and rate copies, which decide whether an event sounds at all. They run on two threads of their
        own (process-wide), never behind the analyses of other events. */
    void submit (std::shared_ptr<JobTicket>, bool quick = false);
    /** Tickets that have not started are dropped (never run, whatever else is queued in the shared pool before them);
        running ones are cancelled and waited for, at most timeoutMs. */
    void cancelAllAndWait (int timeoutMs);
    /** Submitted tickets that have not finished (queued or running). */
    int outstanding() const noexcept;

private:
    struct Shared;
    std::shared_ptr<Shared> shared;
    std::shared_ptr<juce::ThreadPool> pool, quickPool;
};

/** The interactive lane (DESIGN_edit.md 9.1 step 2): ONE dedicated worker thread per process (normal priority) for
    the note editor's region jobs, so an edit's re-render never waits behind analyses on the JobRunner's pool. Jobs
    run in the order submitted; a job submitted for an owner (a region) cancels that owner's job that is queued or
    running (a newer edit makes the older one useless). The thread is created on the first job and ends when the last
    user (document) releases the lane. */
class InteractiveLane
{
public:
    InteractiveLane();
    ~InteractiveLane();

    /** Queues 't' for 'owner' (cancelling the owner's earlier job) on behalf of document 'doc'. */
    void submit (std::shared_ptr<JobTicket> t, const void* owner, const void* doc);
    /** The document's jobs: queued ones dropped, a running one cancelled and waited for (at most timeoutMs). */
    void cancelAllAndWait (const void* doc, int timeoutMs);
    /** The document's jobs that have not finished (queued or running). */
    int outstanding (const void* doc) const;

    struct Impl;                        // SharedState.cpp (the process-wide thread and queue)

private:
    std::shared_ptr<Impl> impl;
};

//==============================================================================
/** Analyses by the hash of the take they were made from (DESIGN.md 2: "per take, cached by content hash"), shared by
    every job of a document, so a reference window that several targets share is analysed once, and a change of the
    parameters re-runs only plan + render. Workers and bounce threads (not the audio thread).
    Bounded by bytes (Analysis::memoryBytes; a real analysis holds ~26 KB per second of its window) and by count, least
    recently used first (the newest entry is always kept). Every entry lists the sources (SourceShared::uid) its take
    was made from; dropSource () removes them when a source changes, is deactivated or goes away. */
class AnalysisCache
{
public:
    bool find (uint64_t key, Analysis& out);
    bool contains (uint64_t key) const;
    void put (uint64_t key, const Analysis&, const std::vector<uint64_t>& sources);
    void clear();
    size_t size() const;
    size_t bytes() const;
    /** Removes every analysis made (in part) from this source. */
    void dropSource (uint64_t sourceUid);

    /** One analysis per key at a time: 'found' (out is set), 'compute' (the caller makes it and must call finish()),
        or 'busy' (another job is making it: wait() for it, or make it unclaimed). */
    enum class Claim { found, compute, busy };
    Claim claim (uint64_t key, Analysis& out);
    /** Ends a 'compute' claim: the analysis (cached and handed to waiters), or nullptr when it failed / was cancelled. */
    void finish (uint64_t key, const Analysis* result, const std::vector<uint64_t>& sources);
    /** Workers only: waits until a busy key is finished. True with the analysis; false if it failed or 'cancelled'. */
    bool wait (uint64_t key, Analysis& out, const std::function<bool()>& cancelled);

    static constexpr size_t kMaxEntries = 1024;
    static constexpr size_t kMaxBytes = size_t (256) << 20;

private:
    struct Entry
    {
        uint64_t key = 0;
        Analysis analysis;
        size_t bytes = 0;
        std::vector<uint64_t> sources;
    };
    bool findLocked (uint64_t key, Analysis& out);
    void putLocked (uint64_t key, const Analysis&, const std::vector<uint64_t>& sources);

    mutable std::mutex mutex;
    std::condition_variable cv;
    std::list<Entry> entries;               // most recently used first
    size_t totalBytes = 0;
    std::vector<uint64_t> inFlight;
};

/** A process-wide budget for the memory of concurrent jobs (every document, every pool worker): a job that is
    going to analyse acquires its estimate first (about 48 bytes per sample of its window for the analysis, plus the
    reference it renders), and the engine asks again before each of its octave checks and before the render
    (EngineBudget below: the renderer's own estimates, render::estimate*Bytes); each waits while others hold the
    budget. A request alone always runs (nothing waits forever) if it is within callLimit (); a request above it is
    refused outright (the engine then reports Status::memoryLimit: the event is too long for this machine). Bounce
    threads count their use but never wait (a bounce never waits for a worker). A job holds at most one request at a
    time (its analysis hold is given back before the engine runs), so two jobs never wait for each other. */
class MemoryGate
{
public:
    static MemoryGate& instance();

    class Hold
    {
    public:
        Hold() = default;
        ~Hold() { release(); }
        Hold (const Hold&) = delete;
        Hold& operator= (const Hold&) = delete;
        void release() noexcept;
        size_t held() const noexcept { return bytes; }

    private:
        friend class MemoryGate;
        size_t bytes = 0;
    };

    /** Holds 'bytes' in 'out' (waiting while the budget is taken, if mayWait); false (nothing held) if 'cancelled'
        became true while waiting. */
    bool acquire (size_t bytes, bool mayWait, const std::function<bool()>& cancelled, Hold& out);
    /** As acquire (), but refuses (false, nothing held, counted) a request above callLimit () at once. */
    bool acquireWithinLimit (size_t bytes, bool mayWait, const std::function<bool()>& cancelled, Hold& out);
    size_t inUse() const;
    /** The most one request may ask for: half of the machine's physical memory, at least 1 GB (a render of 3 hours
        of mono 44.1 kHz audio needs about 18 GB: such an event is refused, not tried). In a build with
        NAZORI_TEST_HOOKS, NAZORI_TEST_MEMORY_LIMIT_MB=M sets M MB. */
    size_t callLimit() const noexcept { return limit; }
    /** What the whole correction of ONE event may take at its peak: a third of the machine's physical memory, at least
        the budget. A longer event is not corrected (JobState::longEvent): on a machine with 32 GB above about 63
        minutes of mono at 44.1 kHz or 31 of stereo at 48 kHz, with 16 GB above half of that. In a build with
        NAZORI_TEST_HOOKS, NAZORI_TEST_EVENT_LIMIT_MB=M sets M MB. */
    size_t eventLimit() const noexcept { return perEvent; }

    struct Stats
    {
        size_t budget = 0, used = 0, peak = 0;      // peak: the most held at once since the process started
        uint64_t acquired = 0, waited = 0;          // acquisitions, and those that had to wait
        size_t limit = 0;                           // callLimit ()
        uint64_t refused = 0;                       // requests above the limit
    };
    Stats stats() const;

    /** 2 GB; in a build with NAZORI_TEST_HOOKS, NAZORI_TEST_MEMORY_BUDGET_MB=M sets M MB (tests/check_engine.py). */
    static constexpr size_t kBudgetBytes = size_t (2) << 30;

private:
    MemoryGate();
    void giveBack (size_t bytes) noexcept;
    mutable std::mutex mutex;
    std::condition_variable cv;
    size_t budget = kBudgetBytes, used = 0, peak = 0, limit = size_t (1) << 30, perEvent = kBudgetBytes;
    uint64_t acquired = 0, waited = 0, refused = 0;
};

/** The engine's MemoryBudget (core/Engine.h Job::memory) on the MemoryGate: a request above the gate's call limit is
    refused (the engine reports Status::memoryLimit and the bytes it asked for), else held as any other (waiting while
    others hold the budget, unless on a bounce thread). */
class EngineBudget final : public MemoryBudget
{
public:
    EngineBudget (bool mayWaitIn, std::function<bool()> cancelledIn)
        : mayWait (mayWaitIn), cancelled (std::move (cancelledIn)) {}
    bool acquire (Stage, int64_t bytes) noexcept override;
    void release() noexcept override { hold.release(); }

private:
    const bool mayWait;
    const std::function<bool()> cancelled;
    MemoryGate::Hold hold;
};

/** The engine the plug-in runs: the real one (core/Engine.h), or in a build with NAZORI_TEST_HOOKS the stub
    (core/EngineStub.cpp) when NAZORI_ENGINE=stub or a stub hook (NAZORI_STUB_DELAY_MS, _NO_IDENTITY, _GAIN, _FAIL,
    _COUNT, _STATE, _SHARE, _SHIFT_MS) is set in the environment, for tests/check_shell.py. Decided once per process. */
const EngineImpl& activeEngine() noexcept;

/** Analyses restored from ARA archives (DESIGN.md 8), kept compact (the serialised bytes) by the content hash of the
    take they were made from. A job whose take hashes to one of them gives it to analyse () as AnalyseOptions::reuse,
    which takes over its F0 track and pitch marks and computes only the features; a take whose audio changed since
    the song was saved hashes differently and is analysed again (the validation against the source audio, done by
    the job once the audio is read, i.e. after the host enabled sample access). Restore (message thread) adds, jobs
    (workers, bounce threads) look up. Kept while the document lives (a few hundred KB per 5 minutes of target). */
class RestoredAnalyses
{
public:
    /** Indexes every item of a restored bundle by its take hash (the list is shared, not copied). */
    void add (const std::shared_ptr<const std::vector<AnalysisItem>>& items);
    bool empty() const noexcept { return count.load() == 0; }
    /** The restored analysis of this take, analysed with 'context' (null: alone): deserialised, incomplete, for
        AnalyseOptions::reuse; or false. Hashes the samples (one pass) only when something was restored. */
    bool find (const Take& take, const RenderContext* context, Analysis& out) const;
    size_t size() const;
    size_t bytes() const;

private:
    mutable std::mutex mutex;
    std::map<uint64_t, std::pair<std::shared_ptr<const std::vector<AnalysisItem>>, size_t>> index;
    std::atomic<size_t> count { 0 };
};

/** Per document, shared with workers (a job that outlives the document controller still has it). */
/** The plans of the reference track's edited events (Job::planOnly), by what they are made from: every target under such an
    event follows the same one. The ones used last stay, 32 or 64 MB at most. */
class EditedPlans
{
public:
    std::shared_ptr<const Plan> find (uint64_t key);
    void put (uint64_t key, std::shared_ptr<const Plan>);

private:
    std::mutex mutex;
    std::list<std::pair<uint64_t, std::shared_ptr<const Plan>>> plans;      // most recently used first
};

struct DocShared
{
    Rcu rcu;
    AnalysisCache analyses;
    EditedPlans editedPlans;
    /** The engine's alignment cache (core/Engine.h EngineCache): a parameter change other than flexibility / protect
        re-runs only plan + render (analyses are cached above, by the shell's own keys, so none here). 16 alignments,
        128 MB at most (an alignment holds ~17 KB per second of target). */
    EngineCache engineCache { 0, 16, size_t (128) << 20 };
    RestoredAnalyses restored;                         // from the song's ARA archive
    // analyses the jobs obtained: from scratch, and completed from a restored one (F0 / marks not computed again)
    std::atomic<uint64_t> analysesFull { 0 }, analysesFromArchive { 0 };
    std::atomic<bool> rebuildRequested { false };     // workers: "something finished, run scheduleWork again"

    /** The takes (CorrectSpec::keyedId) whose correction depends on the song's keys, as the jobs found: their hashes count the
        keys, so another key map makes these again and leaves every double alone. */
    class KeyedTakes
    {
    public:
        bool contains (uint64_t id) const
        {
            const std::lock_guard<std::mutex> l (mutex);
            return ids.count (id) != 0;
        }
        void add (uint64_t id)
        {
            const std::lock_guard<std::mutex> l (mutex);
            ids.insert (id);
        }
    private:
        mutable std::mutex mutex;
        std::set<uint64_t> ids;
    };
    KeyedTakes keyed;
    std::atomic<bool> reclaimPending { false };
    /** The earliest time (juce::Time::getMillisecondCounterHiRes) a correction that ran out of memory is tried again;
        0 = none waiting. The timer runs scheduleWork then. */
    std::atomic<double> nextRetryMs { 0.0 };

    /** The last finished correction of this document (test command 'state', last_job=): what it reused and how long
        each part took (JobResult::ms), and the time from the job's start to its publication. */
    struct LastJob
    {
        JobResult::Timings ms;
        JobResult::Reused reused;
        double jobMs = 0.0;             // the job's own wall time: reading the reference window ... publication
        bool identity = false;
        uint64_t count = 0;             // corrections published so far
    };
    std::mutex lastJobMutex;
    LastJob lastJob;
};

//==============================================================================
/** Per audio source, shared with workers. */
struct SourceShared
{
    SourceShared();

    const uint64_t uid;                          // unique per source object (part of contentId)
    Published<SourceAudio> cache;

    // the host audio reader: created and destroyed on the message thread in the ARA call contexts that allow it,
    // used by workers and bounce threads one chunk at a time under readerMutex
    std::mutex readerMutex;
    std::unique_ptr<ARA::PlugIn::HostAudioReader> reader;
    std::atomic<bool> hasReader { false };       // mirrors reader != nullptr (the message thread reads this, not the mutex)

    // properties (message thread writes, workers read)
    std::atomic<double> sampleRate { 0.0 };
    std::atomic<int64_t> numSamples { 0 };
    std::atomic<int> numChannels { 0 };
    std::atomic<uint64_t> generation { 1 };      // bumped when the content changes: older reads are thrown away

    /** Audio of an older generation of the content (the samples changed since it was read). Real-time safe. */
    bool isStale (const SourceAudio* a) const noexcept { return a == nullptr || a->generation != generation.load(); }

    /** Identity + generation: equal ids mean equal samples (every job hash uses this, never a cache object). */
    uint64_t contentId() const noexcept;

    enum class ReadStatus : int { ok = 0, failed, tooLong };
    static constexpr int kMaxReadFailures = 3;

    std::mutex jobMutex;                         // guards the fields below (message thread, workers, bounce threads)
    std::vector<SampleRange> wants;              // the source ranges the events need (scheduleWork sets them; sorted,
                                                 // none inside another one)
    std::shared_ptr<JobTicket> readTicket;
    uint64_t readWantKey = 0;                    // the wants it was made for
    int readFailures = 0;                        // consecutive failed reads of the current (generation, range)
    uint64_t failureKey = 0;                     //   ... which (generation, range) they were for
    std::atomic<int> readStatus { (int) ReadStatus::ok };

    // analysis progress for the host (merged over every job that works on this source)
    std::atomic<int> activeJobs { 0 };
    std::atomic<uint32_t> jobsStarted { 0 };
    std::atomic<float> progress { 0.0f };

    enum class ReadResult { ok, cancelled, noReader, stale, failed, outOfMemory };
    /** Reads that ran out of memory, process-wide (diagnostics, reported by the test command "state"). With
        NAZORI_TEST_HOOKS and NAZORI_TEST_READ_BADALLOC set, every read's allocation fails (tests). */
    static std::atomic<int> outOfMemoryReads;
    /** Reads source samples [a, b) (clamped to the source): nullptr and the reason when it cannot. Never throws. */
    std::shared_ptr<const SourceCache> readRange (int64_t a, int64_t b, const std::function<bool()>& cancelled,
                                                  ReadResult& why, double progressFrom = 0.0, double progressTo = 1.0) noexcept;
    /** Publishes a finished read (unless it is stale) beside the blocks that are still of use. Call under jobMutex. */
    bool publishRead (std::shared_ptr<const SourceCache>, Rcu&);
    /** Drops the blocks no event uses any more. Call under jobMutex. */
    void dropUnused (Rcu&);
    /** The wanted ranges no block of the current generation holds. Call under jobMutex. */
    std::vector<SampleRange> missingWants() const;
    /** Sorts by start and removes the ranges that lie inside another one. */
    static void normalise (std::vector<SampleRange>&);
    /** Counts a failed read of the current (generation, range); after kMaxReadFailures the source is given up on until
        the range, the content or the sample access changes. Call under jobMutex. */
    void noteReadFailure() noexcept;
    void resetReadFailures() noexcept;           // under jobMutex
    uint64_t wantKey() const noexcept;           // (generation, wants); under jobMutex

private:
    /** The blocks of 'v' that are of use for the wanted ranges, in SourceAudio's order. */
    std::shared_ptr<const SourceAudio> assemble (std::vector<std::shared_ptr<const SourceCache>> v) const;
};

//==============================================================================
constexpr int kRateSlots = 3;           // playback rates kept at once per region (e.g. the song rate and an export rate)

using CopySlots = Published<RateCopy>[kRateSlots];

/** Per playback region, shared with workers (outlives the region while a job still holds it). */
struct RegionShared
{
    Published<CorrectedRender> corrected;
    CopySlots correctedCopies, passCopies;

    std::atomic<uint64_t> wantedCorrected { 0 };      // hash of the correction the current inputs ask for; 0 = none
    std::atomic<uint64_t> wantedPlacement { 0 };      // the region's own placement and content (see below)
    // the two takes the current inputs ask for (AnalysisCache keys): a render made from these holds the analyses the
    // archive stores for this region, whatever the parameters were (they change no analysis)
    std::atomic<uint64_t> wantedTargetKey { 0 }, wantedReferenceKey { 0 };
    std::atomic<uint64_t> failedCorrected { 0 };      // no correction for this hash: not run again for it
    std::atomic<int> failedState { (int) JobState::error };   // ... and why (error, longEvent, memoryLimit, refused)
    // out of memory is not a property of the inputs: the correction is tried again later (1, 2, 4, 8 s), and given up
    // on (failedCorrected) only after kMaxOutOfMemory attempts
    std::atomic<uint64_t> retryHash { 0 };            // the hash that ran out of memory
    std::atomic<double> retryAtMs { 0.0 };            // not before this time (juce::Time::getMillisecondCounterHiRes)
    int outOfMemoryCount = 0;                         // attempts for retryHash that ran out of memory (under jobMutex)
    static constexpr int kMaxOutOfMemory = 5;
    // for the editor's message: the bytes a step asked for and the limit (memoryLimit), the longest event of this
    // format that is corrected in whole minutes (longEvent), why the engine refuses the takes (refused: RefusedReason)
    std::atomic<int64_t> memoryNeeded { 0 }, memoryAllowed { 0 };
    std::atomic<int> maxEventMinutes { 0 };
    std::atomic<int> refusedReason { 0 };
    std::atomic<bool> correctionWanted { false };     // target with a reference: the corrected render is what plays
    std::atomic<bool> playsOriginal { false };        // its last correction was gated or failed, or left the timing (noteOutcome)
    std::atomic<bool> outcomeKnown { false };         // ... for the inputs wanted now
    std::atomic<int> wantedHold { 0 };                // the edges held in wantedCorrected (1 the start, 2 the end; with it, under jobMutex)
    std::atomic<uint64_t> wantedKeys { 0 };           // the song's keys all this was decided with (RoleTable::keysId; written last)
    std::atomic<uint64_t> edgesSettled { 0 };         // a bounce knows for this hash whether the events beside it are corrected
    std::atomic<uint64_t> songSettled { 0 };          // ... and here that the song's keys are the ones its takes have (settleSong)
    // a bounce must end: a correction it made this often in a row without its being the one wanted then is given up on
    // (the original plays, the bounce is marked as incomplete)
    std::atomic<uint64_t> bounceHash { 0 };
    std::atomic<int> bounceTries { 0 };
    static constexpr int kMaxBounceTries = 8;
    std::atomic<double> headTail { 0.0 };             // seconds, reported to the host
    std::atomic<int> state { (int) JobState::idle };
    std::atomic<float> progress { 0.0f };
    std::atomic<bool> notifyHost { false };           // a new render was published: tell the host (message thread)

    // In real time, while a new correction is being made, the previous one keeps playing if it was made for the
    // same placement of this region (only the parameters or the reference changed): wantedPlacement must match the
    // render's placementKey. If the region itself moved or its audio changed, the original plays until it is ready.

    std::mutex jobMutex;                              // guards the tickets, the slots' stamps, and publishing
    std::shared_ptr<JobTicket> correctTicket;
    std::vector<std::shared_ptr<JobTicket>> copyTickets;      // rate copies (corrected and original), by key
    uint64_t stampCounter = 0;
    uint64_t correctedStamps[kRateSlots] {}, passStamps[kRateSlots] {};

    // ---- the note editor (DESIGN_edit.md 8.6, 9)
    /** The 자동 compare render (compare mode 1: TakeEdits::automaticPart of the take's edits), made on demand while
        that mode is selected; null when not wanted or when it equals the final render (wantedAutomatic 0). */
    Published<CorrectedRender> automatic;
    CopySlots automaticCopies;
    uint64_t automaticStamps[kRateSlots] {};
    std::atomic<uint64_t> wantedAutomatic { 0 };
    std::shared_ptr<JobTicket> automaticTicket;       // under jobMutex
    /** The swap crossfade (9.1 step 6): the corrected snapshot replaced last and its rate copies, kept alive until
        fadeFromUntilMs (kFadeKeepMs after the swap) so a renderer that played it crossfades to the new one. */
    Published<CorrectedRender> fadeFrom;
    CopySlots fadeFromCopies;
    std::atomic<double> fadeFromUntilMs { 0.0 };
    static constexpr double kFadeKeepMs = 250.0;
    /** The region job on the interactive lane (under jobMutex): its key is the hash it renders. */
    std::shared_ptr<JobTicket> regionTicket;
    std::atomic<double> lastEditMs { 0.0 };           // when the take's edits last changed (consolidation 1.5 s later)
    std::atomic<uint64_t> fullNeededHash { 0 };       // renderRegion said fullRenderNeeded / failed for this hash
    std::atomic<uint64_t> applyFailedHash { 0 };      // an edit's render failed for this hash (the old audio plays)
    std::atomic<uint64_t> enrichedHash { 0 };         // a render with layers was asked once for this hash
    std::atomic<double> editAtMs { 0.0 };             // the edit command whose patch is awaited (test 'edit-state')
    std::atomic<double> editToPatchMs { -1.0 };       // ... and the time until its audio was published
    std::atomic<uint64_t> regionPatches { 0 }, regionFullRenders { 0 }, consolidations { 0 };   // counters
    std::atomic<uint64_t> followPatches { 0 };      // corrections after an edit of the reference made as patches (Job::published)
    std::atomic<uint64_t> lastRegionPatchSamples { 0 };
    std::vector<std::pair<int64_t, int64_t>> lastPatchSpans;    // the last region job's patches (take samples; jobMutex)
    /** The composition's scratch memory (EditWorkspace) of the event shown in the note editor: one call at a time. */
    std::mutex workspaceMutex;
    std::unique_ptr<EditWorkspace> workspace;

    /** Publishes a new corrected render (under jobMutex): a non-identity render of the same placement that it
        replaces, and that render's rate copies, become fadeFrom / fadeFromCopies for kFadeKeepMs. */
    void publishCorrected (std::shared_ptr<const CorrectedRender>, Rcu&);
    /** Drops fadeFrom once its time is over (message thread, timer). */
    void expireFade (Rcu&, double nowMs);

    /** The copy with this key, or nullptr (any thread; on the audio thread inside an Rcu::ReadScope). */
    static const RateCopy* find (const CopySlots&, uint64_t key) noexcept;
    /** The corrected copy at this rate made for this placement (an older correction), or nullptr. */
    const RateCopy* findStale (double rate, uint64_t placement) const noexcept;
    /** Puts a copy into a slot: the one with the same key or rate, else an empty one, else the oldest. Under jobMutex. */
    void publishCopy (bool correctedCopy, std::shared_ptr<const RateCopy>, Rcu&);
    /** The same for the automatic render's copies. Under jobMutex. */
    void publishAutomaticCopy (std::shared_ptr<const RateCopy>, Rcu&);
    /** Cancels every ticket and drops every snapshot (undo history, region going away). Under jobMutex. */
    void releaseAll (Rcu&);
    size_t bytes() const;
};

/** The keys of the rate copies (no allocation: usable on the audio thread). */
uint64_t correctedCopyKey (uint64_t correctionHash, double rate) noexcept;
uint64_t passCopyKey (uint64_t contentId, double rate, double startInPlaybackTime, double durationInPlaybackTime,
                      double startInModificationTime) noexcept;

} // namespace nazori
