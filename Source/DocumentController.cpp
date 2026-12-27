#include "DocumentController.h"

#include "PlaybackRenderer.h"

#include "../core/Resampler.h"
#include "../core/edit/Compose.h"       // the note editor's commands (bindEdits, splitCommand, mergeCommand)

#include <optional>
#include <utility>

#if NAZORI_TEST_HOOKS
 #include <juce_audio_formats/juce_audio_formats.h>     // the test hook NAZORI_TEST_DUMP_JOBS writes WAVs
#endif

#include <cmath>
#include <cstring>
#include <tuple>

namespace nazori
{

namespace
{
    /** EditView::eventId of a playback region (stable while the region lives; compared only). */
    uint64_t eventIdOf (const void* region) noexcept
    {
        Hash64 id;
        return id.add (std::string ("event")).add ((uint64_t) (uintptr_t) region).get();
    }

    // The source audio before / after the take that the engine gets with it (pipeline.correct's tgt_context_pre / post):
    // analysed with the event, and read where content moved inwards at an edge. The same for every parameter, so changing
    // the maximum shift re-runs only plan + render (DESIGN.md 2).
    constexpr double kContextSeconds = kAnalysisContextSeconds;
    static_assert (kContextSeconds >= Params::kMaxMaxShiftMs * 0.001 + 0.25,
                   "the render reads as far as the plan can move content, and grains and frames reach beyond that");
    // the REFERENCE window the take is aligned to: the take +- this much song time (no setting reaches further)
    constexpr double kWindowMarginSeconds = kContextSeconds;
    // read around every event (context + the take's lead + slack), so a small trim needs no new read
    constexpr double kCacheMarginSeconds = kContextSeconds + 0.05;
    // the parts of one source the events use are held in memory as float; more than this (the sum of the parts) is
    // refused (error state) instead of risking an allocation of several GB (research/runtime.md R3: "refuse or warn
    // above a clip length"): 30 minutes, or an eighth of the machine's memory if that holds more
    constexpr double kMaxCacheSeconds = 30.0 * 60.0;
    int64_t maxCacheSamples (double rate, int channels)
    {
        static const double eighth = (double) juce::SystemStats::getMemorySizeInMegabytes() * 1048576.0 / 8.0;
        return (int64_t) std::max (kMaxCacheSeconds * rate, eighth / (4.0 * (double) std::max (1, channels)));
    }
    /** The memory the correction of one event takes at its peak, bytes per sample of the event: the process's private
        bytes over events of 2.5 - 10 minutes of dense singing at 44.1 - 96 kHz (measured 2026-12-23: 168 MB per minute
        of mono at 44.1 kHz, 309 MB of stereo), both sources included. */
    constexpr double correctionBytesPerSample (int targetChannels, int referenceChannels) noexcept
    {
        return 11.0 + 44.0 * targetChannels + 12.0 * referenceChannels;
    }
    // the note editor (DESIGN_edit.md 9.1): region patches are consolidated by a full correction this long after the
    // last edit of an event (step 7); a drag re-renders its preview at most every kPreviewIntervalMs (step 1)
    constexpr double kConsolidateMs = 1500.0;
    /** harmony::KeyMap::evidence from which on the notes of a song are music (speech stays around 0 however long it is). */
    constexpr double kLeastMusic = 8.0;
    /** harmony::Input::prior on a track that sings a harmony wherever the reference sings with it (nats). */
    constexpr double kHarmonyPrior = 6.0;
    // an onset or a length this far from the one set by hand was not reached (EditNote::placeMissed, lengthMissed)
    constexpr double kMissedSeconds = 0.010;
    constexpr double kHeardCents = 5.0;             // a smaller difference in pitch is nothing to speak of
    constexpr double kPreviewIntervalMs = 100.0;

    int64_t samplePos (double seconds, double rate) noexcept { return ARA::samplePositionAtTime (seconds, rate); }

    /** Brings d.nextRetryMs forward to 'at' (0 there = nothing waiting). Any thread. */
    void armRetry (DocShared& d, double at) noexcept
    {
        double cur = d.nextRetryMs.load();
        while ((cur == 0.0 || at < cur) && ! d.nextRetryMs.compare_exchange_weak (cur, at)) {}
    }

    juce::String utf8 (const char* s) { return s != nullptr ? juce::String::fromUTF8 (s) : juce::String(); }

    uint64_t paramsHash (const Params& p) noexcept
    {
        Hash64 h;
        return h.add (p).get();
    }

    /** Identity of an analysis bundle (what the record's blob holds); 0 for none. */
    uint64_t bundleHash (const std::vector<AnalysisItem>& items) noexcept
    {
        if (items.empty())
            return 0;
        Hash64 h;
        h.add ((uint64_t) items.size());
        for (const auto& it : items)
            h.add ((uint64_t) it.kind).add (it.takeHash).add ((uint64_t) it.blob.size()).add (it.blob.data(), it.blob.size());
        return h.get();
    }

    /** The record's edits blob (DESIGN_edit.md 5.4): the committed edits (never a drag's preview), or the blob the
        song had when it could not be used (a newer format: kept verbatim; corrupt: kept until the user edits). */
    std::vector<uint8_t> editsBlobFor (const NazoriAudioModification& m)
    {
        if (! m.edits->verbatim.empty())
            return m.edits->verbatim;
        if (m.edits->stored.edits.empty())
            return {};
        return edit::encodeBlob (m.edits->stored);
    }

    /** The record's take references (DESIGN_edit.md 9.1 step 7): stored with edits only, its own or those of the reference it
        follows (an unedited take's next render makes the same references again from the same inputs). */
    std::vector<uint8_t> refsBlobFor (const NazoriAudioModification& m)
    {
        if (m.edits->stored.edits.empty() && m.edits->verbatim.empty() && ! m.shared->followsEdits.load())
            return {};
        std::vector<TakeRefsItem> items;
        for (const auto& [key, refs] : m.shared->allRefs())
            if (auto blob = refs.serialise(); ! blob.empty())
                items.push_back ({ key, std::move (blob) });
        return writeTakeRefsBundle (items);
    }

    /** What the host holds of a modification's stored state beyond roles and parameters: the analysis bundle's hash,
        mixed with the take references' when there are any (none: the bundle's hash as it always was). */
    uint64_t withRefs (uint64_t bundle, const NazoriAudioModification& m)
    {
        const auto refs = refsBlobFor (m);
        if (refs.empty())
            return bundle;
        Hash64 h;
        return h.add (std::string ("bundle+refs")).add (bundle).add (refs.data(), refs.size()).get();
    }

    /** (P2 F5) The editor's scale <-> the stored one (NoteGridScale has ui::EditScale's fields). */
    ui::EditScale toUiScale (const NoteGridScale& s) noexcept
    {
        ui::EditScale e;
        e.type = (ui::EditScale::Type) std::min<int> (s.type, ui::EditScale::kNumTypes - 1);
        e.key = s.key % 12;
        e.customDegrees = s.customDegrees;
        e.tuningCents = s.tuningCents;
        return e;
    }

    NoteGridScale toStoredScale (const ui::EditScale& e, uint64_t epoch) noexcept
    {
        NoteGridScale s;
        s.type = (uint8_t) juce::jlimit (0, ui::EditScale::kNumTypes - 1, (int) e.type);
        s.key = (uint8_t) (((e.key % 12) + 12) % 12);
        s.customDegrees = (uint16_t) ((e.customDegrees | 1u) & 0x0FFFu);
        s.tuningCents = std::isfinite (e.tuningCents) ? juce::jlimit (-50.0, 50.0, e.tuningCents) : 0.0;
        s.epoch = epoch;
        return s;
    }

    /** The shares and gated state of a finished render, short names for the test command. */
    const char* takeStateKey (TakeState s) noexcept
    {
        switch (s)
        {
            case TakeState::ok:                   return "ok";
            case TakeState::referenceMismatch:    return "mismatch";
            case TakeState::referenceNotCovering: return "nocover";
            case TakeState::targetSilent:         return "silent";
            case TakeState::targetTooShort:       return "short";
            case TakeState::midMixSilent:         return "midsilent";
            case TakeState::referenceSilent:      return "refsilent";
            case TakeState::referenceTooNoisy:    return "noisy";
        }
        return "?";
    }

    /** Which gated state a track shows when its events differ (lower = shown first). The Iteration 2b states sit next
        to the ones they refine: 'too noisy' after 'does not match', 'reference is silent' after 'does not cover'. */
    int takeStatePriority (TakeState s) noexcept
    {
        switch (s)
        {
            case TakeState::referenceMismatch:    return 0;
            case TakeState::referenceTooNoisy:    return 1;
            case TakeState::targetTooShort:       return 2;
            case TakeState::referenceNotCovering: return 3;
            case TakeState::referenceSilent:      return 4;
            case TakeState::midMixSilent:         return 5;
            case TakeState::targetSilent:         return 6;
            case TakeState::ok:                   return 9;
        }
        return 9;
    }

    /** Source samples a playback region plays (its modification range), clamped to the source. */
    void regionSamples (const juce::ARAPlaybackRegion& r, int64_t& ms, int64_t& me) noexcept
    {
        ms = r.getStartInAudioModificationSamples();
        me = r.getEndInAudioModificationSamples();
    }

    /** The take a job makes of an event: source samples [a, b). It starts on the analysis raster of the source
        (analysisRaster), at most one step before the event does, so every frame of the analysis sits at the same place of
        the recording wherever the event's edge is. The event itself starts at 'start'; what lies before it never plays. */
    struct TakeSamples
    {
        int64_t a = 0, start = 0, b = 0;
        bool empty() const noexcept { return b <= start; }
    };
    TakeSamples takeSamplesOf (const juce::ARAPlaybackRegion& r, double F, int64_t total) noexcept
    {
        int64_t ms = 0, me = 0;
        regionSamples (r, ms, me);
        const int64_t step = std::max<int64_t> (1, analysisRaster (F));
        TakeSamples t;
        t.start = std::min (std::max<int64_t> (0, ms), total);
        t.a = t.start / step * step;
        t.b = std::min (std::max (t.start, me), total);
        return t;
    }

    /** Asks found (x) of the other events of the track that go on with this event's recording right beyond one of its edges
        (the same source, the same place of the song within a sample) and have reference events over them, until one says
        yes; whether one did. */
    template <typename Found>
    bool anyBeyond (const NazoriPlaybackRegion& r, bool head, const juce::ARARegionSequence* reference, Found&& found)
    {
        const auto* src = r.getAudioModification()->getAudioSource();
        const auto* seq = r.getRegionSequence();
        if (src == nullptr || seq == nullptr || reference == nullptr)
            return false;
        const double sample = 1.0 / src->getSampleRate();
        const double edge = head ? r.getStartInPlaybackTime() : r.getEndInPlaybackTime();
        const double place = r.getStartInPlaybackTime() - r.getStartInAudioModificationTime();
        for (auto* x : seq->getPlaybackRegions<NazoriPlaybackRegion>())
        {
            if (x == &r || x->getAudioModification()->getAudioSource() != src || ! NazoriDocumentController::isActive (*x))
                continue;
            const double x0 = x->getStartInPlaybackTime(), x1 = x->getEndInPlaybackTime();
            const bool covers = head ? x0 < edge - sample && x1 > edge - 1.5 * sample
                                     : x1 > edge + sample && x0 < edge + 1.5 * sample;
            if (! covers || std::abs (x0 - x->getStartInAudioModificationTime() - place) > 1.5 * sample)
                continue;
            const auto range = x->getTimeRange();
            bool covered = false;
            for (const auto* rr : reference->getPlaybackRegions<NazoriPlaybackRegion>())
                covered = covered || (NazoriDocumentController::isActive (*rr) && rr->getTimeRange().intersects (range));
            if (covered && found (*x))
                return true;
        }
        return false;
    }

    /** An event that is corrected too goes on with this event's recording beyond the edge: what the correction moves over
        that edge plays there. Where none does, the engine keeps the sound inside the event (Job::holdHead / holdTail). */
    bool goesOnBeyond (const NazoriPlaybackRegion& r, bool head, const juce::ARARegionSequence* reference, bool* notKnownYet = nullptr)
    {
        bool goesOn = false;
        anyBeyond (r, head, reference, [&] (const NazoriPlaybackRegion& x)
        {
            goesOn = goesOn || ! x.shared->playsOriginal.load();
            if (notKnownYet != nullptr && ! x.shared->outcomeKnown.load())
                *notKnownYet = true;        // (set only)
            return false;
        });
        return goesOn;
    }

    /** Notes whether an event's correction left it as it is (gated, or failed): what a neighbour's correction moves over its
        edge to it would be heard nowhere (goesOnBeyond). False: not known yet for the inputs wanted now; the flag then stays.
        (Would it change while a result is being made, two events beside each other that both fail would give each other new
        inputs by turns, a job each time: simulated, up to 119 jobs for 4.) */
    bool noteOutcome (RegionShared& sh)
    {
        const auto cur = sh.corrected.get();
        const uint64_t wanted = sh.wantedCorrected.load();
        bool known = true;
        if (wanted != 0 && sh.failedCorrected.load() == wanted)
            sh.playsOriginal.store (true);
        else if (wanted != 0 && cur != nullptr && cur->hash == wanted)
            sh.playsOriginal.store (cur->state != TakeState::ok || cur->pitchOnly);
        else
            known = wanted == 0;
        sh.outcomeKnown.store (known && (wanted != 0 || ! sh.correctionWanted.load()));     // (0: not decided what it needs)
        return known;
    }

    //==========================================================================
    // The note editor's edits (DESIGN_edit.md 5.2, 5.4): a modification keeps them in SOURCE time; an event uses every
    // item that overlaps it (EventSpan), in the time of its take (shifted by -origin, TakeEdits::shifted: output times too).

    /** An event in source seconds: it plays [s0, s1); 'origin' is where its take's time 0 lies (TakeSamples::a). */
    struct EventSpan
    {
        double s0 = 0.0, s1 = 0.0, origin = 0.0;
    };
    EventSpan spanOf (const TakeSamples& t, double F) noexcept
    {
        return { (double) t.start / F, (double) t.b / F, (double) t.a / F };
    }

    /** The correction's hash: the non-edit inputs, and the take's edits when there are any (no edits: the hash of
        before the note editor, so nothing else changes for an unedited event). */
    uint64_t editedHash (uint64_t baseHash, uint64_t editsHash) noexcept
    {
        if (editsHash == 0)
            return baseHash;
        Hash64 h;
        return h.add (std::string ("edited")).add (baseHash).add (editsHash).get();
    }

    /** The key of a take's analysis (AnalysisCache): the same with a reference, without one, and as an event of the reference. */
    uint64_t takeKey (uint64_t contentId, int64_t a, int64_t b, double F)
    {
        Hash64 h;
        return h.add (std::string ("target")).add (std::string (activeEngine().version())).add (contentId).add (a).add (b).add (F).get();
    }

    /** The parameters of an event that is corrected by hand only: the strengths of the automatic correction change nothing
        there, so moving them makes nothing again (nor every target that follows an edited event of the reference). */
    Params manualParams (Params p) noexcept
    {
        const Params d;
        p.timingAmount = d.timingAmount;
        p.pitchAmount = d.pitchAmount;
        p.levelAmount = d.levelAmount;
        p.link = d.link;
        return p;
    }

    /** The key of a take's frozen references (DESIGN_edit.md 9.1 step 7): its non-edit inputs as they are after a
        reload too (the analyses' content hashes, the context audio, the parameters, the offset, where the reference
        plays, held edges; not the shell's per-session source identities), so a reloaded song finds the references it
        was saved with. The edits are not among them, neither the take's own nor the reference's (Job::referenceMoves): what they
        do not reach goes on sounding as it did. */
    uint64_t takeRefsKey (const Job& job, const Analysis& target, const Analysis& reference)
    {
        Hash64 h;
        h.add (std::string ("take refs")).add (std::string (activeEngine().version())).add (target.contentHash())
         .add (job.noReference ? (uint64_t) 0 : reference.contentHash())
         .add (contentHash (job.context.pre)).add (contentHash (job.context.post)).add (job.params)
         .add (job.noReference ? 0.0 : job.offsetSeconds).add ((int64_t) (job.noReference ? 1 : 0))
         .add ((int64_t) ((job.holdHead ? 1 : 0) + (job.holdTail ? 2 : 0)));
        if (! job.noReference)
            for (const auto& span : job.referenceExtent.spans)
                h.add (span.t0).add (span.t1);
        return h.get();
    }

    /** The source sample a conversion of an event counts its positions from: one that depends on what the event plays
        only. (Counted from the first sample held, a position's rounding, and so the last bit of a converted sample, would
        depend on how much of the source had been read before: another sound after a reload, if only by one unit in the last
        place.) Everything the filter reaches lies behind it. */
    int64_t conversionOrigin (const SourceCache& held, double startMod, double inRate, double outRate) noexcept
    {
        return juce::jlimit (held.start, held.end(), samplePos (startMod, inRate) - Resampler::support (inRate, outRate) - 4);
    }

    /** The window samples [n0, n1) at rate F that a reference event of another rate plays (converted, Resampler). */
    void convertedPiece (double startPB, double durPB, double windowSongStart, double F, int64_t windowLen,
                         int64_t& n0, int64_t& n1) noexcept
    {
        n0 = std::max<int64_t> (0, (int64_t) std::ceil ((startPB - windowSongStart) * F));
        n1 = std::min<int64_t> (windowLen, (int64_t) std::ceil ((startPB + durPB - windowSongStart) * F));
    }

    /** A note edit is an event's when as much of its note lies in the event's take as a note needs (SegConfig::minRunS, or half
        of a shorter one). Less than that is the rest of a note of the event beside it: its edit would find no note here and
        show as an orphan, and a reset here would take it away there. (The first note of an event that starts inside a note
        begins at its take's start, up to one raster step inside the event before it.) */
    bool isIn (const NoteEdit& e, const EventSpan& s) noexcept
    {
        const double needed = std::min (edit::SegConfig().minRunS, 0.5 * (e.t1 - e.t0));
        const double end = std::min (e.t1, s.s1);
        return end - std::max (e.t0, s.origin) >= needed - 1.0e-6 && end - std::max (e.t0, s.s0) > 0.5 * needed;
    }
    bool isIn (const BoundaryEdit& b, const EventSpan& s) noexcept { return b.t >= s.s0 && b.t < s.s1; }
    bool isIn (const ProtectedArea& a, const EventSpan& s) noexcept { return a.t1 > s.s0 && a.t0 < s.s1; }

    bool sameBits (double x, double y) noexcept { return std::memcmp (&x, &y, sizeof x) == 0; }

    /** Whether a take has the same notes with these edits: the separations changed by hand and the spans of the note
        edits (edit::keptSpans: they stay whole notes) are all that the segmentation reads of them. Both canonical. */
    bool sameNotes (const TakeEdits& a, const TakeEdits& b) noexcept
    {
        return std::equal (a.boundaries.begin(), a.boundaries.end(), b.boundaries.begin(), b.boundaries.end(),
                           [] (const BoundaryEdit& x, const BoundaryEdit& y) { return sameBits (x.t, y.t) && x.kind == y.kind; })
               && std::equal (a.notes.begin(), a.notes.end(), b.notes.begin(), b.notes.end(),
                              [] (const NoteEdit& x, const NoteEdit& y) { return sameBits (x.t0, y.t0) && sameBits (x.t1, y.t1); });
    }

    /** Whether the event's border has cut off the start / the end of the note this edit was made for (edit._cut: an edit
        keeps the span of the whole note, wherever the event ends). */
    std::pair<bool, bool> cutByBorder (const NoteEdit& e, const Note& n) noexcept
    {
        constexpr double tol = 0.5 * dsp::kMapStepS;         // half a step of the time map, as edit::detail::cutEnds
        return { n.t0 - e.t0 > tol, e.t1 - n.t1 > tol };
    }

    bool sameNoteEdit (const NoteEdit& a, const NoteEdit& b) noexcept
    {
        if (a.set != b.set || a.timeHandles.size() != b.timeHandles.size())
            return false;
        for (const auto& [x, y] : { std::pair<double, double> { a.t0, b.t0 }, { a.t1, b.t1 },
                                    { a.centreWhenEdited, b.centreWhenEdited }, { a.centre, b.centre },
                                    { a.driftPct, b.driftPct }, { a.vibratoPct, b.vibratoPct },
                                    { a.onsetOut, b.onsetOut }, { a.endOut, b.endOut },
                                    { a.timingStrength, b.timingStrength }, { a.pitchStrength, b.pitchStrength },
                                    { a.detail, b.detail }, { a.transitionIn, b.transitionIn }, { a.attack, b.attack },
                                    { a.gainDb, b.gainDb }, { a.formantCents, b.formantCents } })
            if (! sameBits (x, y))
                return false;
        for (size_t i = 0; i < a.timeHandles.size(); ++i)
            if (! sameBits (a.timeHandles[i].first, b.timeHandles[i].first)
                || ! sameBits (a.timeHandles[i].second, b.timeHandles[i].second))
                return false;
        return true;
    }

    /** One take's edits (take time, canonical) and, per item, the source item it came from: a command that leaves an
        item as it was gives back the very source item, so an untouched edit never drifts by a round trip through take
        time (its hash, and with it the audio, stay the same). */
    struct TakeView
    {
        TakeEdits take;
        std::vector<NoteEdit> srcNotes;             // srcNotes[i] made take.notes[i] (empty: no pairing)
        std::vector<BoundaryEdit> srcBoundaries;
        std::vector<ProtectedArea> srcAreas;
        bool paired = false;
    };

    TakeView takeViewOf (const TakeEdits& source, const EventSpan& s)
    {
        TakeView v;
        std::vector<std::pair<NoteEdit, NoteEdit>> notes;
        std::vector<std::pair<BoundaryEdit, BoundaryEdit>> bounds;
        std::vector<std::pair<ProtectedArea, ProtectedArea>> areas;
        for (const auto& e : source.notes)
            if (isIn (e, s))
            {
                TakeEdits one;
                one.notes.push_back (e);
                notes.push_back ({ one.shifted (-s.origin).notes.front(), e });
            }
        for (const auto& b : source.boundaries)
            if (isIn (b, s))
            {
                TakeEdits one;
                one.boundaries.push_back (b);
                bounds.push_back ({ one.shifted (-s.origin).boundaries.front(), b });
            }
        for (const auto& a : source.protectedAreas)
            if (isIn (a, s))
            {
                TakeEdits one;
                one.protectedAreas.push_back (a);
                areas.push_back ({ one.shifted (-s.origin).protectedAreas.front(), a });
            }
        for (const auto& p : notes)
            v.take.notes.push_back (p.first);
        for (const auto& p : bounds)
            v.take.boundaries.push_back (p.first);
        for (const auto& p : areas)
            v.take.protectedAreas.push_back (p.first);
        // the source is canonical and a shift keeps its order: the pairing holds unless the canonical form differs
        // (a rounding tie), then the take is made canonical and nothing is paired (new items are shifted back)
        const auto canon = v.take.canonical();
        if (canon == v.take)
        {
            v.paired = true;
            for (const auto& p : notes)
                v.srcNotes.push_back (p.second);
            for (const auto& p : bounds)
                v.srcBoundaries.push_back (p.second);
            for (const auto& p : areas)
                v.srcAreas.push_back (p.second);
        }
        else
            v.take = canon;
        return v;
    }

    /** The take's edits only (what a job renders). */
    TakeEdits takeEditsOf (const TakeEdits& source, const EventSpan& s)
    {
        if (source.empty())
            return {};
        return takeViewOf (source, s).take;
    }

    /** The source seconds a playback region plays; false when it plays none. */
    bool eventSpanOf (const juce::ARAPlaybackRegion& r, EventSpan& s) noexcept
    {
        const auto* src = r.getAudioModification()->getAudioSource();
        const double F = src != nullptr ? src->getSampleRate() : 0.0;
        if (! (F > 0.0))
            return false;
        const auto t = takeSamplesOf (r, F, src->getSampleCount());
        s = spanOf (t, F);
        return ! t.empty();
    }

    /** The edits the jobs of this region render (the effective edits over its take) are not empty. Message thread. */
    bool regionHasEdits (const NazoriPlaybackRegion& r)
    {
        const auto* mod = r.getAudioModification<NazoriAudioModification>();
        const auto& e = mod->effectiveEdits().stored.edits;
        EventSpan s;
        return ! e.empty() && eventSpanOf (r, s) && ! takeEditsOf (e, s).empty();
    }

    /** The render's notes and layers while they are of the event's present take. Null when the event was trimmed or its
        audio changed and the new take's render is not there yet: a time in the old take is another note in the new one. */
    const RenderEditState* editStateOf (const CorrectedRender* c, const NazoriPlaybackRegion& r) noexcept
    {
        if (c == nullptr || c->edit == nullptr)
            return nullptr;
        if (c->base == nullptr || c->base->source == nullptr)
            return c->edit.get();
        const auto* src = r.getAudioModification()->getAudioSource<NazoriAudioSource>();
        const auto t = takeSamplesOf (r, src->getSampleRate(), src->getSampleCount());
        return c->base->a == t.a && c->base->start == t.start && c->base->b == t.b
                       && c->base->source->contentId == src->shared->contentId() ? c->edit.get() : nullptr;
    }

    /** The source edits with the take's part replaced by takeNew (take time): items outside the take stay as they
        are; an item of takeNew equal to one of the view's take items becomes that item's source item again; new ones
        are shifted by + origin. Canonical. */
    TakeEdits mergeTake (const TakeEdits& source, const EventSpan& s, const TakeView& view, const TakeEdits& takeNew)
    {
        TakeEdits out;
        for (const auto& e : source.notes)
            if (! isIn (e, s))
                out.notes.push_back (e);
        for (const auto& b : source.boundaries)
            if (! isIn (b, s))
                out.boundaries.push_back (b);
        for (const auto& a : source.protectedAreas)
            if (! isIn (a, s))
                out.protectedAreas.push_back (a);
        TakeEdits fresh;
        for (const auto& e : takeNew.notes)
        {
            bool found = false;
            for (size_t i = 0; view.paired && i < view.take.notes.size() && ! found; ++i)
                if (sameNoteEdit (e, view.take.notes[i]))
                {
                    out.notes.push_back (view.srcNotes[i]);
                    found = true;
                }
            if (! found)
                fresh.notes.push_back (e);
        }
        for (const auto& b : takeNew.boundaries)
        {
            bool found = false;
            for (size_t i = 0; view.paired && i < view.take.boundaries.size() && ! found; ++i)
                if (sameBits (b.t, view.take.boundaries[i].t) && b.kind == view.take.boundaries[i].kind)
                {
                    out.boundaries.push_back (view.srcBoundaries[i]);
                    found = true;
                }
            if (! found)
                fresh.boundaries.push_back (b);
        }
        for (const auto& a : takeNew.protectedAreas)
        {
            bool found = false;
            for (size_t i = 0; view.paired && i < view.take.protectedAreas.size() && ! found; ++i)
                if (sameBits (a.t0, view.take.protectedAreas[i].t0) && sameBits (a.t1, view.take.protectedAreas[i].t1))
                {
                    out.protectedAreas.push_back (view.srcAreas[i]);
                    found = true;
                }
            if (! found)
                fresh.protectedAreas.push_back (a);
        }
        const auto back = fresh.shifted (s.origin);
        out.notes.insert (out.notes.end(), back.notes.begin(), back.notes.end());
        out.boundaries.insert (out.boundaries.end(), back.boundaries.begin(), back.boundaries.end());
        out.protectedAreas.insert (out.protectedAreas.end(), back.protectedAreas.begin(), back.protectedAreas.end());
        return out.canonical();
    }

    /** Why the note editor has no notes for an event in this state; empty while they are still on their way. */
    juce::String noNotesText (JobState state, bool reference, const RegionShared& sh)
    {
        switch (state)
        {
            case JobState::readError:   return juce::String::fromUTF8 ("오디오를 읽지 못했습니다");
            case JobState::tooLong:     return juce::String::fromUTF8 ("오디오가 너무 길어 읽지 못했습니다");
            case JobState::longEvent:
                return reference ? juce::String::fromUTF8 ("이벤트가 너무 길어 음을 보여 줄 수 없습니다")
                                 : juce::String::fromUTF8 ("이벤트가 너무 깁니다 — ") + juce::String (sh.maxEventMinutes.load())
                                       + juce::String::fromUTF8 ("분 이하로 나누면 보정됩니다");
            case JobState::memoryLimit: return juce::String::fromUTF8 ("메모리 부족");
            case JobState::refused:     return juce::String::fromUTF8 ("처리할 수 없는 오디오");
            case JobState::error:       return juce::String::fromUTF8 (reference ? "음을 찾지 못했습니다" : "보정 오류");
            case JobState::waiting:     return juce::String::fromUTF8 ("오디오 대기 중");
            case JobState::idle:
            case JobState::reading:
            case JobState::analysing:
            case JobState::aligning:
            case JobState::rendering:
            case JobState::done:
            case JobState::noReference:
                break;
        }
        return {};
    }

    /** Output time of take time t in a plan (linear between grid points, slope 1 beyond the grid). */
    double outputTimeAt (const Plan& p, double t) noexcept
    {
        const auto& o = p.outTime;
        if (o.empty() || ! (p.step > 0.0))
            return t;
        const double x = t / p.step;
        if (x <= 0.0)
            return o.front() + t;
        const auto last = (double) (o.size() - 1);
        if (x >= last)
            return o.back() + (t - last * p.step);
        const auto k = (size_t) x;
        const double f = x - (double) k;
        return o[k] + f * (o[k + 1] - o[k]);
    }

    /** Take time whose content plays at output time u (outTime is strictly increasing; slope 1 beyond the grid). */
    double inputTimeAt (const Plan& p, double u) noexcept
    {
        const auto& o = p.outTime;
        if (o.empty() || ! (p.step > 0.0))
            return u;
        if (u <= o.front())
            return u - o.front();
        if (u >= o.back())
            return (double) (o.size() - 1) * p.step + (u - o.back());
        const auto it = std::upper_bound (o.begin(), o.end(), u);
        const auto k = (size_t) (it - o.begin()) - 1;
        const double d = o[k + 1] - o[k];
        const double f = d > 0.0 ? (u - o[k]) / d : 0.0;
        return ((double) k + f) * p.step;
    }
}

//==============================================================================
NazoriAudioSource::NazoriAudioSource (juce::ARADocument* document, ARA::ARAAudioSourceHostRef hostRef)
    : juce::ARAAudioSource (document, hostRef) {}

NazoriAudioModification::NazoriAudioModification (juce::ARAAudioSource* source, ARA::ARAAudioModificationHostRef hostRef,
                                                  const NazoriAudioModification* toClone)
    : juce::ARAAudioModification (source, hostRef, toClone)
{
    if (toClone != nullptr)
    {
        role.store (toClone->role.load());
        roleEpoch.store (toClone->roleEpoch.load());
        storedParamsHash = toClone->storedParamsHash;
        restoredItems = toClone->restoredItems;     // the same audio: its analyses serve the copy too
        // "Separate Shared Copies" / "New Clip Version": the clone starts with the same edits and take references
        // (DESIGN_edit.md 3.2); from here on each has its own
        edits = toClone->edits;
        mix = toClone->mix;
        revisionCounter = toClone->revisionCounter;
        shared->copyRefsFrom (*toClone->shared);
    }
    shared->setEffective (edits, 0);
}

NazoriPlaybackRegion::NazoriPlaybackRegion (juce::ARAAudioModification* modification, ARA::ARAPlaybackRegionHostRef hostRef)
    : juce::ARAPlaybackRegion (modification, hostRef) {}

//==============================================================================
struct NazoriDocumentController::RoleTable
{
    struct Votes
    {
        uint64_t maxEpoch = 0;
        int unshared = 0, count = 0;
        bool any() const noexcept { return count > 0; }
        // later choice first, then the votes of events that are not shared with another track (a copy of another
        // track's event does not vote here); a tie is no win (the caller then takes "target")
        bool beats (const Votes& o) const noexcept
        {
            if (maxEpoch != o.maxEpoch) return maxEpoch > o.maxEpoch;
            return unshared > o.unshared;
        }
    };
    struct Seq
    {
        const juce::ARARegionSequence* seq = nullptr;
        Role explicitRole = Role::automatic;    // the track's claim from its events' stored roles
        Role resolved = Role::target;
        int order = 0;
        Votes ref, tgt;
        uint64_t claimEpoch = 0;
        bool remembered = false;                // the role is the track's own memory alone: nothing on it now has had or brought it
        uint64_t overruledEpoch = 0;            // the track's memory decided against the roles stored on its events: their age
        bool sharedEvents = false;              // shares a modification with a track of the other role
        TrackMix mix;                           // the track's own share of the correction (propagateMixes)
        bool harmony = false;                   // it sings a harmony wherever the reference sings with it (harmonyTracks)

        /** What it sings where the reference rests is corrected too: it is a harmony voice, set so or found to be one. */
        bool correctedAlone() const noexcept
        {
            return resolved == Role::target
                && (mix.harmony == harmony::Mode::on || (mix.harmony == harmony::Mode::automatic && harmony));
        }
    };
    std::vector<Seq> seqs;                              // sequences with active regions, by order index
    std::map<const void*, int> modTracks;               // modification -> number of tracks it plays on
    const juce::ARARegionSequence* reference = nullptr;
    bool anyExplicit = false;
    std::shared_ptr<const SongKeys> keys;               // the song's keys (null: not known)
    uint64_t keysFrom = 0;                              // the takes they were found from last (lookForKeys)
    uint64_t keysId = 0;                                // the keys and the harmony tracks: what the corrections of harmony voices count
    uint64_t serial = newSerial();                      // every decision (scheduleWork) and every change of the keys gives a new one
    static uint64_t newSerial() noexcept
    {
        static std::atomic<uint64_t> last { 0 };
        return last.fetch_add (1) + 1;
    }

    void setKeys (std::shared_ptr<const SongKeys> k, uint64_t from, const std::set<const juce::ARARegionSequence*>& harmonies)
    {
        keys = std::move (k);
        keysFrom = from;
        Hash64 h;
        h.add (std::string ("keys"));
        if (keys != nullptr)
        {
            h.add (keys->map.tuningCents).add (keys->map.evidence);
            for (const auto& s : keys->map.spans)
                h.add (s.t0).add ((int64_t) (s.scale + (s.minor ? 100 : 0))).add ((int64_t) s.other).add (s.margin);
        }
        for (auto& s : seqs)
        {
            s.harmony = harmonies.count (s.seq) != 0;
            h.add ((int64_t) (s.harmony ? 1 : 0));
        }
        keysId = h.get();
    }

    Role roleOf (const juce::ARARegionSequence* s) const noexcept
    {
        for (const auto& x : seqs)
            if (x.seq == s)
                return x.resolved;
        return Role::target;
    }
    TrackMix mixOf (const juce::ARARegionSequence* s) const noexcept
    {
        const auto* x = find (s);
        return x != nullptr ? x->mix : TrackMix();
    }
    const Seq* find (const juce::ARARegionSequence* s) const noexcept
    {
        for (const auto& x : seqs)
            if (x.seq == s)
                return &x;
        return nullptr;
    }
    bool isShared (const void* mod) const noexcept
    {
        const auto it = modTracks.find (mod);
        return it != modTracks.end() && it->second > 1;
    }
};

struct NazoriDocumentController::ReadSpec
{
    std::shared_ptr<DocShared> doc;
    std::shared_ptr<SourceShared> source;
    std::vector<SampleRange> ranges;       // read and published one after the other
};

struct NazoriDocumentController::CorrectSpec
{
    struct Ref
    {
        std::shared_ptr<SourceShared> source;
        std::shared_ptr<const SourceCache> cache;
        uint64_t contentId = 0;
        double startPB = 0.0, durPB = 0.0, startMod = 0.0;
        int64_t needA = 0, needB = 0;                     // source samples the window needs
    };
    /** An event of the reference track whose notes were changed by hand: the target follows them (Job::referenceMoves). The
        plan comes from its own take and the committed edits, so it needs no render of that event. */
    struct EditedRef
    {
        std::shared_ptr<SourceShared> source;
        std::shared_ptr<const SourceCache> cache;
        double F = 0.0;
        int64_t a = 0, b = 0, ctxA = 0, ctxB = 0;         // its take and what is read of the source (as below)
        TakeEdits edits;                                  // take time
        uint64_t targetKey = 0, key = 0;                  // of its analysis; of its plan
        double windowStart = 0.0;                         // where its take's time 0 lies in the reference window (s)
        bool gain = true;                                 // EditedReference::gain
    };
    struct Copy { double rate = 0.0; int64_t start = 0, len = 0; };
    struct Missing { std::shared_ptr<SourceShared> source; int64_t a = 0, b = 0; };

    std::shared_ptr<DocShared> doc;
    std::shared_ptr<RegionShared> region;
    std::shared_ptr<SourceShared> source;
    std::shared_ptr<const SourceCache> target;
    double F = 0.0;
    int64_t a = 0, start = 0, b = 0;       // the target take [a, b), the event's own start in it (TakeSamples)
    int64_t ctxA = 0, ctxB = 0;            // what is read from the source: the take with its context before / after
    int64_t songA = 0;                     // song sample (at the target's rate) of source sample a
    double windowSongStart = 0.0;          // songA in seconds
    double eventSongStart = 0.0;           // song time of source sample 'start'
    bool holdHead = false, holdTail = false;    // Job::holdHead / holdTail (goesOnBeyond)
    bool edgesOpen = false;                     // they may change: what an event beside it gets is not known yet
    int64_t refSongA = 0, refLen = 0;      // the reference window: song samples [refSongA, refSongA + refLen) at F
    double refWindowSongStart = 0.0;       // refSongA in seconds
    double offsetSeconds = 0.0;            // align ()'s offset: where target time 0 lies in the reference window
    std::vector<Ref> refs;
    // where reference events play inside the window, in target time (Job::referenceExtent: the alignment compares and the
    // gate counts sound only there; the window itself is silent elsewhere)
    ReferenceExtent referenceExtent;
    std::vector<EditedRef> editedRefs;     // in song order
    Params params;                         // the document's, as the track takes them (TrackMix)
    uint64_t hash = 0, placementKey = 0;
    uint64_t referenceKey = 0, targetKey = 0;   // the two takes (AnalysisCache keys)
    std::vector<Copy> copies;              // playback rates converted in the same job
    std::vector<Missing> missing;          // attachCaches: source ranges that are not read yet
    bool givenUp = false, tooLong = false; // a missing source cannot be read (failed / too long)

    // ---- the note editor (DESIGN_edit.md 5, 9)
    std::shared_ptr<ModificationShared> modification;     // the take references live there
    TakeEdits edits;                       // the take's edits (take time, canonical) the job renders
    uint64_t baseHash = 0;                 // the inputs but the edits (= hash when there are none)
    uint64_t editsHash = 0;                // edits.hash ()
    uint64_t revision = 0;                 // the modification's edits revision they come from
    uint32_t previewSerial = 0;            // a drag's preview (0: the committed edits)
    bool keepLayers = false;               // the event is shown in the note editor (Job::keepLayers)
    bool noReference = false;              // a target without a reference: manual edits only (Job::noReference)
    bool ofReference = false;              // an event of the REFERENCE track: analysed alone too, for its notes (the note
                                           // editor shows it) and its edits, which play and which the targets follow
    bool automaticOnly = false;            // the 자동 compare render (edits = TakeEdits::automaticPart)
    bool enrich = false;                   // a render of the published hash, made again to keep its layers
    bool consolidate = false;              // the full correction of region patches (DESIGN_edit 9.1 step 7)
    /** The inputs but the edits: the target's own and the reference's (0: no reference). */
    uint64_t followKey = 0;

    // ---- the target as a harmony voice (docs/harmony.md)
    HarmonyJob harmony;                    // Job::harmony
    bool alone = false;                    // no reference under it (noReference), but a harmony voice: corrected in the song's keys
    /** The takes in this mode (DocShared::keyed), and the hashes that count the song's keys: hash, baseHash and followKey are these
        once the takes are known to depend on the keys. A job that finds that out publishes under them. */
    struct Hashes { uint64_t hash = 0, baseHash = 0, followKey = 0; };
    uint64_t keyedId = 0;
    Hashes withKeys;
    uint64_t plainHash = 0;                // ... and 'hash' as long as nothing is known of these takes
    /** The render that plays while only edits differ from its inputs (the reference was edited, and the target follows): what
        is the same in both plans stays, the rest is rendered (Job::published); and that render's copies at the playback rates.
        null: the whole take. */
    std::shared_ptr<const CorrectedRender> from;
    std::vector<std::shared_ptr<const RateCopy>> fromCopies;
    /** The audio for these inputs already plays (consolidation, enrich, the automatic render): the job does not
        show itself in the region's state and progress. */
    bool quiet() const noexcept { return enrich || consolidate || automaticOnly; }
    /** The region's state once this correction is published. */
    JobState doneState() const noexcept
    {
        return ofReference ? JobState::idle : noReference && ! alone ? JobState::noReference : JobState::done;
    }
};

struct NazoriDocumentController::PassSpec
{
    std::shared_ptr<DocShared> doc;
    std::shared_ptr<RegionShared> region;
    std::shared_ptr<const SourceCache> cache;
    double startPB = 0.0, durPB = 0.0, startMod = 0.0;
    double playbackRate = 0.0;
    uint64_t key = 0;
};

struct NazoriDocumentController::CopySpec
{
    std::shared_ptr<DocShared> doc;
    std::shared_ptr<RegionShared> region;
    std::shared_ptr<const CorrectedRender> base;
    double rate = 0.0;
    int64_t start = 0, len = 0;
    uint64_t key = 0;
    bool automatic = false;                // a copy of the 자동 compare render (RegionShared::automaticCopies)
};

struct NazoriDocumentController::BounceWork
{
    enum class Kind { read, correct, copy, pass };
    Kind kind = Kind::read;
    std::shared_ptr<ReadSpec> read;
    std::shared_ptr<CorrectSpec> correct;
    std::shared_ptr<CopySpec> copy;
    std::shared_ptr<PassSpec> pass;
};

//==============================================================================
NazoriDocumentController::NazoriDocumentController (const ARA::PlugIn::PlugInEntry* entry,
                                                    const ARA::ARADocumentControllerHostInstance* instance)
    : juce::ARADocumentControllerSpecialisation (entry, instance)
{
    auto& rng = juce::Random::getSystemRandom();
    while (documentId == 0)
        documentId = (uint64_t) rng.nextInt64();
    startTimerHz (30);
}

NazoriDocumentController::~NazoriDocumentController()
{
    stopTimer();
    for (auto* c : std::vector<DocumentClient*> (clients))
        c->documentGoingAway();
    clients.clear();
    // queued work is dropped (never waits behind another document's jobs in the shared pool); running work is
    // cancelled (the engine polls every ~50 ms) and waited for, bounded
    lane.cancelAllAndWait (doc.get(), 3000);
    runner.cancelAllAndWait (3000);
    if (auto* d = getDocument())
        for (auto* s : d->getAudioSources<NazoriAudioSource>())
        {
            const std::lock_guard<std::mutex> l (s->shared->readerMutex);
            s->shared->reader.reset();
            s->shared->hasReader.store (false);
        }
}

//==============================================================================
// model object factories

juce::ARAAudioSource* NazoriDocumentController::doCreateAudioSource (juce::ARADocument* document, ARA::ARAAudioSourceHostRef hostRef)
{
    return new NazoriAudioSource (document, hostRef);
}

juce::ARAAudioModification* NazoriDocumentController::doCreateAudioModification (juce::ARAAudioSource* source,
                                                                                 ARA::ARAAudioModificationHostRef hostRef,
                                                                                 const juce::ARAAudioModification* toClone)
{
    auto* m = new NazoriAudioModification (source, hostRef, static_cast<const NazoriAudioModification*> (toClone));
    m->createdInCycle = editCycle;
    return m;
}

juce::ARAPlaybackRegion* NazoriDocumentController::doCreatePlaybackRegion (juce::ARAAudioModification* modification,
                                                                           ARA::ARAPlaybackRegionHostRef hostRef)
{
    return new NazoriPlaybackRegion (modification, hostRef);
}

juce::ARAPlaybackRenderer* NazoriDocumentController::doCreatePlaybackRenderer()
{
    return new NazoriPlaybackRenderer (getDocumentController());
}

void NazoriDocumentController::doGetPlaybackRegionHeadAndTailTime (const ARA::PlugIn::PlaybackRegion* region,
                                                                   ARA::ARATimeDuration* head, ARA::ARATimeDuration* tail)
{
    // any thread, cheap: an atomic set by applyRoleTable()
    const double t = static_cast<const NazoriPlaybackRegion*> (region)->shared->headTail.load();
    *head = t;
    *tail = t;
}

bool NazoriDocumentController::isActive (const juce::ARAPlaybackRegion& r) noexcept
{
    auto* mod = r.getAudioModification();
    return mod != nullptr && ! mod->isDeactivatedForUndoHistory() && mod->getAudioSource() != nullptr
        && ! mod->getAudioSource()->isDeactivatedForUndoHistory();
}

std::vector<NazoriPlaybackRegion*> NazoriDocumentController::allRegions() const
{
    std::vector<NazoriPlaybackRegion*> v;
    if (auto* d = const_cast<NazoriDocumentController*> (this)->getDocument())
        for (auto* s : d->getAudioSources<NazoriAudioSource>())
            for (auto* m : s->getAudioModifications<NazoriAudioModification>())
                for (auto* r : m->getPlaybackRegions<NazoriPlaybackRegion>())
                    v.push_back (r);
    return v;
}

std::shared_ptr<const NazoriDocumentController::RoleTable> NazoriDocumentController::currentRoles() const
{
    const std::lock_guard<std::mutex> l (rolesMutex);
    return roles;
}

bool NazoriDocumentController::isEstablished() const
{
    // a modification made in an earlier edit cycle: this document existed before (a restore now is a paste / import,
    // not the loading of a song)
    if (auto* d = const_cast<NazoriDocumentController*> (this)->getDocument())
        for (auto* s : d->getAudioSources<NazoriAudioSource>())
            for (auto* m : s->getAudioModifications<NazoriAudioModification>())
                if (m->createdInCycle < editCycle)
                    return true;
    return false;
}

uint64_t NazoriDocumentController::maxRoleEpoch() const
{
    uint64_t e = 0;
    if (auto* d = const_cast<NazoriDocumentController*> (this)->getDocument())
        for (auto* s : d->getAudioSources<NazoriAudioSource>())
            for (auto* m : s->getAudioModifications<NazoriAudioModification>())
                e = std::max (e, m->roleEpoch.load());
    return e;
}

/** A track's name as the mix blob holds it. */
static std::string trackName (const juce::ARARegionSequence& s)
{
    return utf8 (s.getName()).toStdString().substr (0, kMaxTrackName);
}

//==============================================================================
// editing, sample access, content changes

void NazoriDocumentController::willBeginEditing (juce::ARADocument*)
{
    editGate.beginEdit();      // renders already copying leave first; new ones see the gate closed
    takeKeysOfBounce();        // (its tracks may go in this edit)
    ++editCycle;
    paramsAdoptedThisCycle = false;
    // the resolved roles point at graph objects the host may now delete: nobody reads them until didEndEditing
    const std::lock_guard<std::mutex> l (rolesMutex);
    roles.reset();
}

void NazoriDocumentController::didEndEditing (juce::ARADocument*)
{
    // the graph is consistent again. What an event that was moved or trimmed played before does not fit it any more:
    // it plays its original until scheduleWork() has decided
    for (auto* r : allRegions())
    {
        const std::array<double, 3> now { r->getStartInPlaybackTime(), r->getDurationInPlaybackTime(), r->getStartInAudioModificationTime() };
        if (now != r->placed)
        {
            r->placed = now;
            r->shared->wantedPlacement.store (0);
            r->shared->wantedCorrected.store (0);
            r->shared->wantedAutomatic.store (0);
        }
    }
    editGate.graphReady();          // real-time playback goes on (the state it reads is made for concurrent changes)
    scheduleWork();
    editGate.endEdit();             // bounces: only now, with roles and jobs decided
}

void NazoriDocumentController::copySourceProperties (NazoriAudioSource& s)
{
    s.shared->sampleRate.store (s.getSampleRate());
    s.shared->numSamples.store (s.getSampleCount());
    s.shared->numChannels.store (s.getChannelCount());
}

void NazoriDocumentController::invalidateSource (NazoriAudioSource& s)
{
    auto& sh = *s.shared;
    doc->analyses.dropSource (sh.uid);          // made from the old samples: never looked up again
    const std::lock_guard<std::mutex> l (sh.jobMutex);
    sh.generation.fetch_add (1);
    if (sh.readTicket != nullptr)
        sh.readTicket->cancel();
    sh.readTicket.reset();
    sh.resetReadFailures();
    sh.cache.publish (nullptr, doc->rcu);
    requestRebuild();
}

void NazoriDocumentController::releaseSource (NazoriAudioSource& s)
{
    auto& sh = *s.shared;
    doc->analyses.dropSource (sh.uid);          // a source in the undo history keeps nothing (research/ara.md 4.6)
    {
        const std::lock_guard<std::mutex> l (sh.jobMutex);
        if (sh.readTicket != nullptr)
            sh.readTicket->cancel();
        sh.readTicket.reset();
        sh.wants.clear();
        sh.cache.publish (nullptr, doc->rcu);
    }
    for (auto* m : s.getAudioModifications<NazoriAudioModification>())
        for (auto* r : m->getPlaybackRegions<NazoriPlaybackRegion>())
        {
            const std::lock_guard<std::mutex> l (r->shared->jobMutex);
            r->shared->releaseAll (doc->rcu);
            r->shared->state.store ((int) JobState::idle);
        }
}

void NazoriDocumentController::didEnableAudioSourceSamplesAccess (juce::ARAAudioSource* source, bool enable)
{
    if (! enable)
        return;
    auto& s = *static_cast<NazoriAudioSource*> (source);
    {
        // the one place (besides endEditing) where ARA allows creating a reader for this source
        const std::lock_guard<std::mutex> l (s.shared->readerMutex);
        if (s.shared->reader == nullptr)
            s.shared->reader = std::make_unique<ARA::PlugIn::HostAudioReader> (source, false);
        s.shared->hasReader.store (s.shared->reader != nullptr);
    }
    {
        const std::lock_guard<std::mutex> l (s.shared->jobMutex);
        s.shared->resetReadFailures();         // new access: try again
    }
    requestRebuild();
}

void NazoriDocumentController::willEnableAudioSourceSamplesAccess (juce::ARAAudioSource* source, bool enable)
{
    if (enable)
        return;
    auto& s = *static_cast<NazoriAudioSource*> (source);
    {
        const std::lock_guard<std::mutex> l (s.shared->jobMutex);
        if (s.shared->readTicket != nullptr)
            s.shared->readTicket->cancel();
    }
    // blocks until a read that is running ends (one chunk at most), as ARA requires
    const std::lock_guard<std::mutex> l (s.shared->readerMutex);
    s.shared->reader.reset();
    s.shared->hasReader.store (false);
}

void NazoriDocumentController::doUpdateAudioSourceContent (juce::ARAAudioSource* source, juce::ARAContentUpdateScopes scope)
{
    if (scope.affectSamples())
        invalidateSource (*static_cast<NazoriAudioSource*> (source));
}

void NazoriDocumentController::willUpdateAudioSourceProperties (juce::ARAAudioSource* source,
                                                                juce::ARAAudioSource::PropertiesPtr p)
{
    auto& s = *static_cast<NazoriAudioSource*> (source);
    if (s.shared->numChannels.load() != 0
        && (p->sampleRate != s.getSampleRate() || p->sampleCount != s.getSampleCount() || p->channelCount != s.getChannelCount()))
        invalidateSource (s);
}

void NazoriDocumentController::didUpdateAudioSourceProperties (juce::ARAAudioSource* source)
{
    copySourceProperties (*static_cast<NazoriAudioSource*> (source));
    requestRebuild();
}

void NazoriDocumentController::willDestroyAudioSource (juce::ARAAudioSource* source)
{
    auto& s = *static_cast<NazoriAudioSource*> (source);
    doc->analyses.dropSource (s.shared->uid);
    {
        const std::lock_guard<std::mutex> l (s.shared->jobMutex);
        s.shared->wants.clear();
        if (s.shared->readTicket != nullptr)
            s.shared->readTicket->cancel();
        s.shared->cache.publish (nullptr, doc->rcu);
    }
    const std::lock_guard<std::mutex> l (s.shared->readerMutex);
    s.shared->reader.reset();
    s.shared->hasReader.store (false);
}

void NazoriDocumentController::willDestroyPlaybackRegion (juce::ARAPlaybackRegion* region)
{
    auto& r = *static_cast<NazoriPlaybackRegion*> (region)->shared;
    viewCaches.erase (static_cast<NazoriPlaybackRegion*> (region));
    windowMemory.state.places.erase (eventIdOf (region));
    for (auto it = windowMemory.lastEventOfTrack.begin(); it != windowMemory.lastEventOfTrack.end();)
        it = it->second == region ? windowMemory.lastEventOfTrack.erase (it) : std::next (it);
    const std::lock_guard<std::mutex> l (r.jobMutex);
    r.releaseAll (doc->rcu);
}

void NazoriDocumentController::willDestroyAudioModification (juce::ARAAudioModification* mod)
{
    modsToNotify.erase (static_cast<NazoriAudioModification*> (mod));
    modsToNotifyData.erase (static_cast<NazoriAudioModification*> (mod));
}

void NazoriDocumentController::willDestroyRegionSequence (juce::ARARegionSequence* seq)
{
    if (lastReference == seq)
        lastReference = nullptr;
    windowMemory.lastEventOfTrack.erase (seq);
    trackMixes.erase (seq);
    harmonyTracks.erase (seq);
    if (const auto it = trackRoles.find (seq); it != trackRoles.end())
    {
        if (it->second.role == Role::reference)
            goneReference = { trackName (*seq), it->second.epoch };
        trackRoles.erase (it);
    }
}

void NazoriDocumentController::didDeactivateAudioSourceForUndoHistory (juce::ARAAudioSource* source, bool deactivate)
{
    // research/ara.md 4.6: a source moved into the host's undo history keeps no job and no cache; brought back, it is
    // read and processed again
    if (deactivate)
        releaseSource (*static_cast<NazoriAudioSource*> (source));
    requestRebuild();
}

void NazoriDocumentController::didDeactivateAudioModificationForUndoHistory (juce::ARAAudioModification* mod, bool deactivate)
{
    if (deactivate)
        for (auto* r : mod->getPlaybackRegions<NazoriPlaybackRegion>())
        {
            const std::lock_guard<std::mutex> l (r->shared->jobMutex);
            r->shared->releaseAll (doc->rcu);
            r->shared->state.store ((int) JobState::idle);
        }
    requestRebuild();
}

//==============================================================================
// roles
//
// A role is stored on every audio modification (ARA persists nothing per track); a track's role is decided from the
// roles stored on its events. Every user choice gets a new, larger "epoch", so the latest choice wins when tracks
// disagree (an event moved or Ctrl-drag-copied onto another track carries its old role along). Within a track the
// latest choice decides, then the votes of events that are not shared with another track; ties go to "target" (a
// moved-in event must not steal the reference). Among tracks that claim the reference the latest choice wins, then
// the reference of the last resolution, then unshared votes, then the number of events, then the top-most track.
// With no choice anywhere, the top-most track is the reference (DESIGN.md 1). After resolving, the unshared events of
// a track with a chosen role store that role (a moved event takes its new track's role; a new event inherits it).
//
// That is how a song is opened. While it is open the track itself remembers its role (trackRoles), for its events may all be
// deleted, replaced or moved away: whatever is put on it takes its role. Only when nothing is left of what a track had and
// events of the reference came instead, they decide: the reference was dragged to another track (and is there, also when
// something else was put on the track it left). The events decide too when an archive was restored into those that were here.
// Where the track overrules them, its own events store its role with the age of theirs: the song opens as it was.

NazoriDocumentController::TrackRole& NazoriDocumentController::trackRoleOf (const juce::ARARegionSequence* seq)
{
    auto [it, isNew] = trackRoles.try_emplace (seq);
    auto& known = it->second;
    if (isNew)
    {
        known.id = ++lastTrackId;
        if (goneReference.has_value() && ! goneReference->first.empty() && goneReference->first == trackName (*seq))
        {
            known.role = Role::reference;
            known.epoch = goneReference->second;
            known.chosen = true;
            goneReference.reset();
        }
    }
    return known;
}

void NazoriDocumentController::forgetTrackRoles()
{
    for (auto& [seq, known] : trackRoles)
        for (auto* r : seq->getPlaybackRegions<NazoriPlaybackRegion>())
            if (isActive (*r))
            {
                known.role = Role::automatic;
                known.epoch = 0;
                known.chosen = false;
                break;
            }
}

void NazoriDocumentController::rememberTracks (const RoleTable& t)
{
    for (const auto& s : t.seqs)
    {
        auto& known = trackRoleOf (s.seq);
        if (s.explicitRole != Role::automatic)
        {
            known.role = s.resolved;
            known.epoch = std::max (known.epoch, s.claimEpoch);
            known.chosen = true;
        }
        else
            known.role = t.anyExplicit ? Role::target : Role::automatic;
        for (auto* r : s.seq->getPlaybackRegions<NazoriPlaybackRegion>())
            if (isActive (*r))
                r->lastTrack = known.id;
    }
}

std::shared_ptr<NazoriDocumentController::RoleTable> NazoriDocumentController::resolveRoles()
{
    auto t = std::make_shared<RoleTable>();
    auto* d = getDocument();
    if (d == nullptr)
        return t;

    for (auto* seq : d->getRegionSequences())
    {
        std::set<const void*> mods;
        for (auto* r : seq->getPlaybackRegions<NazoriPlaybackRegion>())
            if (isActive (*r))
                mods.insert (r->getAudioModification());
        for (auto* m : mods)
            ++t->modTracks[m];
    }

    for (auto* seq : d->getRegionSequences())
    {
        std::set<const NazoriAudioModification*> mods;
        for (auto* r : seq->getPlaybackRegions<NazoriPlaybackRegion>())
            if (isActive (*r))
                mods.insert (r->getAudioModification<NazoriAudioModification>());
        if (mods.empty())
            continue;
        RoleTable::Seq s;
        s.seq = seq;
        s.order = seq->getOrderIndex();
        for (auto* m : mods)
        {
            const Role role = m->getRole();
            if (role == Role::automatic)
                continue;
            auto& v = role == Role::reference ? s.ref : s.tgt;
            ++v.count;
            if (! t->isShared (m))
                ++v.unshared;
            v.maxEpoch = std::max (v.maxEpoch, m->roleEpoch.load());
        }
        if (s.ref.any() || s.tgt.any())
        {
            s.explicitRole = (s.ref.any() && (! s.tgt.any() || s.ref.beats (s.tgt))) ? Role::reference : Role::target;
            s.claimEpoch = s.explicitRole == Role::reference ? s.ref.maxEpoch : s.tgt.maxEpoch;
        }
        // the role the track has had, unless none of its events is left and those that came bring the reference
        const auto& known = trackRoleOf (seq);
        bool stayed = false;
        for (auto* r : seq->getPlaybackRegions<NazoriPlaybackRegion>())
            stayed = stayed || (isActive (*r) && r->lastTrack == known.id);
        if (known.role != Role::automatic && (known.chosen || s.explicitRole != Role::automatic)
            && (stayed || s.explicitRole != Role::reference))
        {
            if (s.explicitRole != Role::automatic && s.explicitRole != known.role)
                s.overruledEpoch = s.claimEpoch;
            s.explicitRole = known.role;
            s.claimEpoch = std::max (known.epoch, s.overruledEpoch);
            s.remembered = ! stayed;
        }
        t->anyExplicit = t->anyExplicit || s.explicitRole != Role::automatic;
        t->seqs.push_back (s);
    }
    std::stable_sort (t->seqs.begin(), t->seqs.end(), [] (const auto& x, const auto& y) { return x.order < y.order; });

    const RoleTable::Seq* best = nullptr;
    for (const auto& s : t->seqs)
    {
        if (s.explicitRole != Role::reference)
            continue;
        if (best == nullptr)
        {
            best = &s;
            continue;
        }
        if (s.claimEpoch != best->claimEpoch)           { if (s.claimEpoch > best->claimEpoch) best = &s; continue; }
        if (s.remembered != best->remembered)           { if (best->remembered) best = &s; continue; }
        const bool sl = s.seq == lastReference, bl = best->seq == lastReference;
        if (sl != bl)                                   { if (sl) best = &s; continue; }
        if (s.ref.unshared != best->ref.unshared)       { if (s.ref.unshared > best->ref.unshared) best = &s; continue; }
        if (s.ref.count > best->ref.count)              best = &s;      // equal count: the top-most (earlier) stays
    }
    if (best != nullptr)
        t->reference = best->seq;
    else if (! t->anyExplicit && ! t->seqs.empty())
        t->reference = t->seqs.front().seq;             // nothing chosen anywhere: the top-most track
    // (roles were chosen, but no track is the reference: nothing is corrected)
    for (auto& s : t->seqs)
        s.resolved = s.seq == t->reference ? Role::reference : Role::target;

    // tracks that share a modification with a track of the other role (shown in the editor)
    for (auto* seq : d->getRegionSequences())
    {
        auto* me = const_cast<RoleTable::Seq*> (t->find (seq));
        if (me == nullptr)
            continue;
        for (auto* r : seq->getPlaybackRegions<NazoriPlaybackRegion>())
        {
            if (! isActive (*r) || ! t->isShared (r->getAudioModification()))
                continue;
            for (auto* other : r->getAudioModification()->getPlaybackRegions<NazoriPlaybackRegion>())
                if (other->getRegionSequence() != seq && isActive (*other)
                    && t->roleOf (other->getRegionSequence()) != me->resolved)
                    me->sharedEvents = true;
        }
    }
    return t;
}

void NazoriDocumentController::applyRoleTable (const RoleTable& t)
{
    const Params p = getParams();
    auto* d = getDocument();
    if (d == nullptr)
        return;

    // song-time ranges of the reference regions
    std::vector<juce::Range<double>> refRanges;
    if (t.reference != nullptr)
        for (auto* r : t.reference->getPlaybackRegions<NazoriPlaybackRegion>())
            if (isActive (*r))
                refRanges.push_back (r->getTimeRange());

    for (const auto& s : t.seqs)
    {
        for (auto* r : s.seq->getPlaybackRegions<NazoriPlaybackRegion>())
        {
            if (! isActive (*r))
                continue;
            auto* mod = r->getAudioModification<NazoriAudioModification>();
            // a track whose role was chosen: its own (unshared) events store that role, so a new event inherits it
            // and an event moved in from another track takes the role of the track it is on now
            if (s.explicitRole != Role::automatic && ! t.isShared (mod)
                && (mod->getRole() != s.resolved || mod->roleEpoch.load() < s.overruledEpoch))
            {
                mod->role.store ((int) s.resolved);
                mod->roleEpoch.store (std::max (mod->roleEpoch.load(), s.claimEpoch));
                queueModificationNotify (mod);
            }
            bool wanted = false, manual = false;
            if (s.resolved == Role::target)
            {
                const auto range = r->getTimeRange();
                for (const auto& rr : refRanges)
                    wanted = wanted || rr.intersects (range);
                // a target without a reference under it is analysed alone when its edits need rendering or the note
                // editor shows it (DESIGN_edit.md 3.5: manual edits only); otherwise its original plays, as before
                if (! wanted)
                    manual = shownInEditor (*r) || regionHasEdits (*r) || s.correctedAlone();
            }
            else
                manual = regionHasEdits (*r);   // the reference plays its own edits, and its recording without any
            auto& sh = *r->shared;
            // (an event whose last edit was taken back while no editor shows it gets no render: the host hears of it here)
            if (sh.correctionWanted.exchange (wanted || manual) && ! (wanted || manual))
                if (const auto c = sh.corrected.get(); c != nullptr && ! c->identity)
                    sh.notifyHost.store (true);
            const double ht = wanted ? p.maxShiftSeconds() : 0.0;
            if (sh.headTail.exchange (ht) != ht)
                sh.notifyHost.store (true);     // the host asks for head / tail again on a region content change
        }
    }
}

void NazoriDocumentController::setTrackRole (juce::ARARegionSequence* seq, Role role)
{
    auto* d = getDocument();
    if (d == nullptr || seq == nullptr || role == Role::automatic)
        return;
    const auto& seqs = d->getRegionSequences();
    if (std::find (seqs.begin(), seqs.end(), seq) == seqs.end())
        return;                                 // a track that no longer exists (the editor's list was older)

    const uint64_t epoch = maxRoleEpoch() + 1;  // this choice is the latest
    auto set = [this, epoch] (NazoriAudioModification* m, Role r)
    {
        if (m->getRole() != r || m->roleEpoch.load() != epoch)
        {
            m->role.store ((int) r);
            m->roleEpoch.store (epoch);
            queueModificationNotify (m);
        }
    };
    std::set<NazoriAudioModification*> onSeq;
    for (auto* region : seq->getPlaybackRegions<NazoriPlaybackRegion>())
        onSeq.insert (region->getAudioModification<NazoriAudioModification>());
    if (role == Role::reference)
    {
        // every other track becomes a target; an event shared with the chosen track keeps the chosen role
        for (auto* other : seqs)
            if (other != seq)
            {
                for (auto* region : other->getPlaybackRegions<NazoriPlaybackRegion>())
                    if (auto* m = region->getAudioModification<NazoriAudioModification>(); onSeq.count (m) == 0)
                        set (m, Role::target);
                auto& known = trackRoleOf (other);
                known.role = Role::target;
                known.epoch = epoch;
                known.chosen = true;
            }
        lastReference = seq;
        goneReference.reset();
    }
    for (auto* m : onSeq)
        set (m, role);                          // written last: the chosen track always ends with the chosen role
    auto& known = trackRoleOf (seq);
    known.role = role;
    known.epoch = epoch;
    known.chosen = true;
    scheduleWork();
}

bool NazoriDocumentController::hasReference()
{
    auto t = currentRoles();
    return t != nullptr && t->reference != nullptr;
}

std::optional<juce::String> NazoriDocumentController::emptyReference()
{
    auto* d = getDocument();
    if (d == nullptr || hasReference())
        return {};
    for (auto* seq : d->getRegionSequences())
    {
        const auto known = trackRoles.find (seq);
        if (known == trackRoles.end() || ! known->second.chosen || known->second.role != Role::reference)
            continue;
        const auto regions = seq->getPlaybackRegions<NazoriPlaybackRegion>();
        if (std::none_of (regions.begin(), regions.end(), [] (const NazoriPlaybackRegion* r) { return isActive (*r); }))
            return juce::String::fromUTF8 (trackName (*seq).c_str());
    }
    return {};
}

//==============================================================================
// parameters, compare, rates

Params NazoriDocumentController::getParams() const
{
    const std::lock_guard<std::mutex> l (paramsMutex);
    return params;
}

void NazoriDocumentController::setParams (const Params& p)
{
    const Params c = p.clamped();
    {
        const std::lock_guard<std::mutex> l (paramsMutex);
        if (c == params)
            return;
        params = c;
    }
    paramsChosen = true;
    // document-level in v1, stored in every modification record: every modification's state changed
    const uint64_t h = paramsHash (c);
    if (auto* d = getDocument())
        for (auto* s : d->getAudioSources())
            for (auto* m : s->getAudioModifications<NazoriAudioModification>())
                if (m->storedParamsHash != h)
                {
                    m->storedParamsHash = h;
                    queueModificationNotify (m);
                }
    scheduleWork();
}

void NazoriDocumentController::changeParams (const Params& p, const juce::String& what, int gesture)
{
    const Params before = getParams();
    setParams (p);
    const Params after = getParams();
    if (before == after)
        return;
    if (gesture != 0 && redoSteps.empty() && ! undoSteps.empty() && undoSteps.back().params != nullptr
        && undoSteps.back().gesture == gesture)
    {
        // the same drag goes on; back where it began it was no step
        auto& s = undoSteps.back();
        if (s.params->first == after)
        {
            historyBytes -= std::min (historyBytes, s.bytes);
            undoSteps.pop_back();
        }
        else
            s.params = std::make_shared<const std::pair<Params, Params>> (s.params->first, after);
        return;
    }
    EditStep step;
    step.label = what;
    step.params = std::make_shared<const std::pair<Params, Params>> (before, after);
    step.gesture = gesture;
    pushHistory (std::move (step));
}

void NazoriDocumentController::setComparing (bool b) { setCompareMode (b ? 0 : 2); }

void NazoriDocumentController::setCompareMode (int mode)
{
    const int m = juce::jlimit (0, 2, mode);
    if (compareMode.exchange (m) != m)
        scheduleWork();
}

//==============================================================================
// the note editor (DESIGN_edit.md 5, 8, 9; message thread)

namespace
{
    /** The note a NoteChange names by its input span: exactly, else the one it overlaps most; -1 for none. */
    int64_t noteOf (const NoteList& notes, double t0, double t1) noexcept
    {
        int64_t best = -1;
        double bestOverlap = 0.0;
        for (size_t i = 0; i < notes.notes.size(); ++i)
        {
            const auto& n = notes.notes[i];
            if (sameBits (n.t0, t0) && sameBits (n.t1, t1))
                return (int64_t) i;
            const double ov = std::min (n.t1, t1) - std::max (n.t0, t0);
            if (ov > bestOverlap)
            {
                bestOverlap = ov;
                best = (int64_t) i;
            }
        }
        return best;
    }

    /** (F9) The recording's level over take time [t0, t1): the mean square of every channel, in dB re full scale
        (-200 for silence or an empty span). */
    double takeLevelDb (const Take& take, double t0, double t1) noexcept
    {
        if (take.channels == nullptr || take.numChannels <= 0 || ! (take.sampleRate > 0.0))
            return -200.0;
        const auto i0 = std::clamp<int64_t> ((int64_t) std::floor (t0 * take.sampleRate), 0, take.numSamples);
        const auto i1 = std::clamp<int64_t> ((int64_t) std::ceil (t1 * take.sampleRate), i0, take.numSamples);
        if (i1 <= i0)
            return -200.0;
        double sum = 0.0;
        for (int ch = 0; ch < take.numChannels; ++ch)
            if (const float* x = take.channels[ch]; x != nullptr)
                for (auto i = i0; i < i1; ++i)
                    sum += (double) x[i] * (double) x[i];
        const double meanSquare = sum / ((double) (i1 - i0) * take.numChannels);
        return meanSquare > 1.0e-20 ? 10.0 * std::log10 (meanSquare) : -200.0;
    }

    /** (tests) How the 음정 맞춤 commands were made: by the engine's macro, or from the editor's pins (an engine without it). */
    std::atomic<int> macroByEngine { 0 }, macroByEditor { 0 };

    /** (F6) EditNote::attackMin / attackMax from the engine's AttackRange (edit::attackRange): the reachable speeds
        [alphaMin, alphaMax]; [1, 1] when the note takes no attack anchor (available false: its attack cannot change); an
        EMPTY range (+inf, -inf) when none of its speeds is placed as asked (alphaMin / alphaMax NaN: 범위 없음). NaN
        stays 'not computed'. */
    void setAttackRange (ui::EditNote& n, const AttackRange& ar) noexcept
    {
        if (! ar.available)
            n.attackMin = n.attackMax = 1.0;
        else if (std::isfinite (ar.alphaMin) && std::isfinite (ar.alphaMax))
        {
            n.attackMin = ar.alphaMin;
            n.attackMax = ar.alphaMax;
        }
        else
        {
            n.attackMin = std::numeric_limits<double>::infinity();
            n.attackMax = -std::numeric_limits<double>::infinity();
        }
    }

    /** A NoteChange's values as a note edit (edit::editNoteCommand takes the fields of its set bits). */
    NoteEdit valuesOf (const ui::NoteChange& ch) noexcept
    {
        NoteEdit v;
        v.centre = ch.centre;
        v.driftPct = ch.driftPct;
        v.vibratoPct = ch.vibratoPct;
        v.onsetOut = ch.onsetOut;
        v.endOut = ch.endOut;
        v.timingStrength = ch.timingStrength;
        v.pitchStrength = ch.pitchStrength;
        v.detail = ch.detail;
        v.transitionIn = ch.transitionIn;
        v.attack = ch.attack;
        v.gainDb = ch.gainDb;
        v.formantCents = ch.formantCents;
        return v;
    }

    /** The changes of one note command through the oracle's commands (edit.reset_note, edit_note_command,
        transition_command): resets first, then the pins; a pitch pin set by hand clears the macro's flag; the transition
        INTO a note is the transition of its predecessor and the next one (nothing across a hard separation). */
    bool noteChangesOnTake (const std::vector<ui::NoteChange>& changes, const RenderEditState& es, TakeEdits& take,
                            uint32_t extraFlags = 0)
    {
        const auto& notes = es.notes.notes;
        // the values of all the notes in ONE command, on the plan the user sees: two notes that touch share a separation,
        // so one command per note gives other edits
        std::vector<edit::NotePins> values, flags;
        std::vector<std::pair<int64_t, double>> speeds;
        for (const auto& ch : changes)
        {
            const int64_t i = noteOf (es.notes, ch.t0, ch.t1);
            if (i < 0)
                return false;
            if ((ch.reset & NoteProp::kAll) != 0)
                take = edit::resetNote (take, notes, i, ch.reset & NoteProp::kAll);
            if (const uint32_t bits = ch.set & ui::prop::all & ~(uint32_t) (NoteProp::transitionIn | NoteProp::macroPitch); bits != 0)
                values.push_back ({ i, bits, valuesOf (ch) });
            if ((ch.set & NoteProp::transitionIn) != 0)
                speeds.emplace_back (i, ch.transitionIn);
            if (extraFlags != 0)
                flags.push_back ({ i, extraFlags & NoteProp::kFlags, NoteEdit() });
        }
        if (! values.empty())
            take = edit::editNotesCommand (take, notes, values, &es.plan.outTime, es.plan.step);
        for (const auto& [i, speed] : speeds)
            take = edit::transitionCommand (take, notes, i - 1, speed);
        if (! flags.empty())                    // (after the values: a pitch set by hand takes the macro's flag away)
            take = edit::editNotesCommand (take, notes, flags);
        return true;
    }

    /** One editor command on a take's edits (take time). es: the published render's edit state (notes, the final plan
        the command's output times are mapped through, the ghosts); scale: the track's key / scale (the macro's scale
        target), keys: the song's, for a track without one (EditView::songKeys). False when the command cannot apply to this take. The result is canonical. */
    bool commandOnTake (const ui::EditCommand& cmd, const RenderEditState* es, const EventSpan& event, TakeEdits& take,
                        const ui::EditScale& scale = {}, const std::vector<std::pair<double, ui::EditScale>>* keys = nullptr)
    {
        using K = ui::EditCommand::Kind;
        const NoteList* notes = es != nullptr ? &es->notes : nullptr;
        // output times of the command (where the user pointed) mapped through the final plan the view showed; the
        // command's own input times are the view's linear estimate
        auto inputOf = [es] (double u, double fallback)
        {
            return es != nullptr && std::isfinite (u) ? inputTimeAt (es->plan, u) : fallback;
        };
        switch (cmd.kind)
        {
            case K::none:
                return false;
            case K::notes:
                // each note keeps at most one edit (5.3): the oracle's commands bind, create and drop them
                if (es == nullptr || cmd.changes.empty() || ! noteChangesOnTake (cmd.changes, *es, take))
                    return false;
                break;
            case K::correctPitch:
            {
                // (F4 음정 맞춤) the engine's macro (edit.correct_pitch_command) from the command's options, on the
                // selection (the notes of 'changes') or every note; the scale target reads the track's scale
                if (es == nullptr || es->plan.layers == nullptr || notes == nullptr)
                    return false;
                edit::PitchMacro m;
                m.centrePct = cmd.macro.centrePct;
                m.driftReductionPct = cmd.macro.driftReductionPct;
                m.target = (edit::PitchMacro::Target) (uint8_t) cmd.macro.target;
                m.includeEdited = cmd.macro.includeEdited;
                m.transition = cmd.macro.transition;
                m.tuningCents = scale.isSet() ? scale.tuningCents : 0.0;
                m.hasMask = scale.isSet() && scale.type != ui::EditScale::Type::chromatic;
                m.mask = scale.mask();
                if (keys != nullptr)
                    for (const auto& k : *keys)
                        m.scales.push_back ({ k.first, k.second.mask(), k.second.tuningCents });
                std::vector<int64_t> selection;
                for (const auto& ch : cmd.changes)
                    if (const int64_t i = noteOf (*notes, ch.t0, ch.t1); i >= 0)
                        selection.push_back (i);
                TakeEdits out;
                const Status st = activeEngine().correctPitch (es->plan, *notes, take, m,
                                                               cmd.macro.selectionOnly ? &selection : nullptr, &es->ghosts, out);
                if (st == Status::ok)
                {
                    take = std::move (out);
                    ++macroByEngine;
                    return true;
                }
                // an engine without the macro (the stub): the pins the editor computed, flagged as the macro's
                if (st != Status::notSupported || cmd.changes.empty()
                    || ! noteChangesOnTake (cmd.changes, *es, take, NoteProp::macroPitch))
                    return false;
                ++macroByEditor;
                break;
            }
            case K::timeHandle:
            {
                // (F6) each note's handles become the command's list: its old handles go (its ends stay pinned, and so does
                // what the edit says beyond a border that cuts the note), each new one is placed by the engine
                // (edit.time_handle_command: the ends pinned where they play)
                if (es == nullptr || es->plan.layers == nullptr || notes == nullptr || cmd.changes.empty())
                    return false;
                for (const auto& ch : cmd.changes)
                {
                    const int64_t i = noteOf (*notes, ch.t0, ch.t1);
                    if (i < 0)
                        return false;
                    const auto bind = edit::bindEdits (notes->notes, take.notes);
                    if (const int64_t ei = bind.noteEdit[(size_t) i]; ei >= 0)
                    {
                        auto& e = take.notes[(size_t) ei];
                        const auto& nt = notes->notes[(size_t) i];
                        e.timeHandles.erase (std::remove_if (e.timeHandles.begin(), e.timeHandles.end(), [&nt] (const auto& h)
                        {
                            return h.first > nt.t0 && h.first < nt.t1;
                        }), e.timeHandles.end());
                        if (e.set == 0 && e.timeHandles.empty())
                            take.notes.erase (take.notes.begin() + ei);
                    }
                    for (const auto& [tIn, uOut] : ch.timeHandles)
                    {
                        TakeEdits out;
                        if (activeEngine().addTimeHandle (es->plan, *notes, take, i, tIn, uOut, out) != Status::ok)
                            return false;
                        take = std::move (out);
                    }
                }
                break;
            }
            case K::setScale:
                return false;           // (the track's key / scale: no take edit; applyEditImpl)
            case K::split:
            {
                if (es == nullptr || es->plan.layers == nullptr || notes == nullptr)
                    return false;
                const double t = inputOf (cmd.outTime, cmd.time);
                if (edit::noteAt (notes->notes, t) < 0)
                    return false;
                take = edit::splitCommand (take, notes->notes, t, es->plan.outTime, es->plan.shiftCents, *es->plan.layers,
                                           0.0025 /* the F0 hop */);
                return true;
            }
            case K::merge:
            {
                if (es == nullptr || es->plan.layers == nullptr || cmd.changes.empty())
                    return false;
                const int64_t i = noteOf (*notes, cmd.changes[0].t0, cmd.changes[0].t1);
                if (i < 0 || i + 1 >= (int64_t) notes->notes.size())
                    return false;
                take = edit::mergeCommand (take, notes->notes, i, es->plan.outTime, es->plan.shiftCents, *es->plan.layers);
                return true;
            }
            case K::separation:
            {
                double t = cmd.time;
                if (notes != nullptr && cmd.changes.size() >= 2)
                    if (const int64_t j = noteOf (*notes, cmd.changes[1].t0, cmd.changes[1].t1); j >= 0)
                        t = notes->notes[(size_t) j].t0;
                // one separation type per separation: an earlier soft / hard choice there is replaced
                auto& b = take.boundaries;
                b.erase (std::remove_if (b.begin(), b.end(), [t] (const BoundaryEdit& x)
                {
                    return (x.kind == BoundaryEdit::makeSoft || x.kind == BoundaryEdit::makeHard) && std::abs (x.t - t) <= 0.020;
                }), b.end());
                b.push_back ({ t, cmd.soft ? BoundaryEdit::makeSoft : BoundaryEdit::makeHard });
                break;
            }
            case K::protect:
            case K::resizeArea:
            {
                double t0 = inputOf (cmd.u0, cmd.t0), t1 = inputOf (cmd.u1, cmd.t1);
                if (t1 < t0)
                    std::swap (t0, t1);
                if (! (t1 > t0))
                    return false;
                // drawn inside the event it ends with the event, whatever the correction plays at its edges (the track view can
                // draw over the border, into the event beside it)
                const double from = event.s0 - event.origin, to = event.s1 - event.origin, eps = 0.001;
                if (cmd.u0 >= -eps)
                    t0 = std::max (t0, from);
                if (cmd.u1 <= to + eps)
                    t1 = std::min (t1, to);
                if (cmd.kind == K::resizeArea)
                {
                    if (cmd.area < 0 || cmd.area >= (int) take.protectedAreas.size())
                        return false;
                    // an end beyond the border is not in the event's view, which gives its own end for it: it stays where it is
                    const auto old = take.protectedAreas[(size_t) cmd.area];
                    if (old.t0 < from && std::abs (cmd.u0) <= eps)
                        t0 = old.t0;
                    if (old.t1 > to && std::abs (cmd.u1 - to) <= eps)
                        t1 = old.t1;
                    take.protectedAreas.erase (take.protectedAreas.begin() + cmd.area);
                }
                if (! (t1 > t0))
                    return false;
                take.protectedAreas.push_back ({ t0, t1 });
                break;
            }
            case K::unprotect:
                if (cmd.area < 0 || cmd.area >= (int) take.protectedAreas.size())
                    return false;
                take.protectedAreas.erase (take.protectedAreas.begin() + cmd.area);
                break;
            case K::resetBoundaries:
            {
                auto& b = take.boundaries;
                b.erase (std::remove_if (b.begin(), b.end(), [&cmd] (const BoundaryEdit& x)
                {
                    return x.t >= cmd.t0 && x.t <= cmd.t1;
                }), b.end());
                break;
            }
            case K::resetEvent:
            case K::resetTrack:
                take = {};
                break;
            case K::clearOrphans:
            {
                if (notes == nullptr)
                    return false;
                const auto bind = edit::bindEdits (notes->notes, take.notes);
                std::vector<NoteEdit> kept;
                for (size_t j = 0; j < take.notes.size(); ++j)
                    if (bind.editNote[j] >= 0)
                        kept.push_back (take.notes[j]);
                take.notes = std::move (kept);
                break;
            }
        }
        take = take.canonical();
        return true;
    }

    size_t approxBytes (const std::shared_ptr<const ModificationEdits>& e) noexcept
    {
        if (e == nullptr)
            return 0;
        size_t n = sizeof (ModificationEdits) + e->verbatim.size();
        for (const auto& x : e->stored.edits.notes)
            n += sizeof (NoteEdit) + x.timeHandles.size() * 16;
        n += e->stored.edits.boundaries.size() * sizeof (BoundaryEdit) + e->stored.edits.protectedAreas.size() * sizeof (ProtectedArea);
        return n;
    }
}

NazoriPlaybackRegion* NazoriDocumentController::findRegion (const juce::ARAPlaybackRegion* which) const
{
    if (which == nullptr)
        return nullptr;
    for (auto* r : allRegions())
        if (r == which)
            return isActive (*r) ? r : nullptr;
    return nullptr;
}

NazoriAudioModification* NazoriDocumentController::findModification (uint64_t uid) const
{
    if (auto* d = const_cast<NazoriDocumentController*> (this)->getDocument())
        for (auto* s : d->getAudioSources<NazoriAudioSource>())
            for (auto* m : s->getAudioModifications<NazoriAudioModification>())
                if (m->shared->uid == uid)
                    return m;
    return nullptr;
}

bool NazoriDocumentController::clearPreviews()
{
    hasPendingPreview = false;
    bool any = false;
    if (auto* d = getDocument())
        for (auto* s : d->getAudioSources<NazoriAudioSource>())
            for (auto* m : s->getAudioModifications<NazoriAudioModification>())
                if (m->preview != nullptr)
                {
                    m->preview = nullptr;
                    m->previewSerial = 0;
                    m->shared->setEffective (m->edits, 0);
                    editsChanged (*m, false);
                    any = true;
                }
    return any;
}

void NazoriDocumentController::dropPreviews()
{
    if (clearPreviews())
        scheduleWork();
}

void NazoriDocumentController::releaseEditor()
{
    editorOwner = nullptr;
    dropPreviews();                 // nobody ends a drag of the closed window any more
    if (editorEvent.load() != nullptr || trackViewOn.load())
        editorLeftMs = juce::Time::getMillisecondCounterHiRes();        // (timerCallbackImpl)
}

void NazoriDocumentController::rememberWindow (ui::WindowState s)
{
    // the places of events that are gone are dropped (the track view's belongs to none)
    std::set<uint64_t> live;
    for (auto* r : allRegions())
        live.insert (eventIdOf (r));
    for (auto it = s.places.begin(); it != s.places.end();)
        it = live.count (it->first) != 0 || it->first == ui::kTrackViewId ? std::next (it) : s.places.erase (it);
    windowMemory.state = std::move (s);
    windowMemory.any = true;
}

bool NazoriDocumentController::canRequestPlayPosition() noexcept
{
    return getDocumentController()->getHostPlaybackController() != nullptr;
}

bool NazoriDocumentController::requestPlayPosition (double songSeconds)
{
    auto* host = getDocumentController()->getHostPlaybackController();
    if (host == nullptr || ! std::isfinite (songSeconds))
        return false;
    host->requestSetPlaybackPosition (juce::jmax (0.0, songSeconds));
    return true;
}

bool NazoriDocumentController::requestPlaying (bool play)
{
    auto* host = getDocumentController()->getHostPlaybackController();
    if (host == nullptr)
        return false;
    if (play)
        host->requestStartPlayback();
    else
        host->requestStopPlayback();
    return true;
}

void NazoriDocumentController::setEditorEvent (const juce::ARAPlaybackRegion* r, const void* owner)
{
    editorLeftMs = 0.0;             // decided anew: a window took over, or the note editor is closed for good
    editorOwner = r != nullptr ? owner : nullptr;
    const bool changed = editorEvent.exchange (r) != r;
    if (changed)
        clearPreviews();            // a drag in the event shown before ends without a commit: its preview must not play on
    // the note editor went away (closed, or its window destroyed: the editor's destructor
    // calls this with nullptr): 자동 (mode 1) becomes 최종 (2), as its render is dropped and no window shows the switch
    // any more; 원본 (0) stays as the A/B toggle, 최종 stays (a bounce is 최종 anyway)
    int automatic = 1;
    const bool toFinal = r == nullptr && compareMode.compare_exchange_strong (automatic, 2);
    if (changed || toFinal)
    {
        viewCaches.clear();
        scheduleWork();             // its layers kept, its manual-only job, the 자동 renders of its track
    }
}

void NazoriDocumentController::editsChanged (NazoriAudioModification& m, bool committed)
{
    const double now = juce::Time::getMillisecondCounterHiRes();
    for (auto* r : m.getPlaybackRegions<NazoriPlaybackRegion>())
        r->shared->lastEditMs.store (now);      // the consolidation follows kConsolidateMs after the last edit
    editChangeMs = now;                         // scheduleWork stamps the regions whose correction this changes
    if (committed)
        queueModificationNotify (&m);           // the host: the modification's content changed, once per committed edit
    viewCaches.clear();
}

size_t NazoriDocumentController::bytesOf (const EditStep& s) noexcept
{
    size_t n = sizeof (EditStep) + (s.params != nullptr ? 2 * sizeof (Params) : 0);
    for (const auto& c : s.changes)
        n += approxBytes (c.before) + approxBytes (c.after);
    return n;
}

void NazoriDocumentController::pushHistory (EditStep&& s)
{
    s.bytes = bytesOf (s);
    for (const auto& r : redoSteps)
        historyBytes -= std::min (historyBytes, r.bytes);
    redoSteps.clear();                          // a new edit clears redo (5.5)
    historyBytes += s.bytes;
    undoSteps.push_back (std::move (s));
    while (undoSteps.size() > 1 && (undoSteps.size() > kMaxHistorySteps || historyBytes > kMaxHistoryBytes))
    {
        historyBytes -= std::min (historyBytes, undoSteps.front().bytes);
        undoSteps.erase (undoSteps.begin());
    }
}

namespace
{
    /** A split so near to an end of its note, in the recording's time, that the notes found next would take the note's end
        for the split (edit::finishSegmentation: nearer than 30 ms; the split is rounded to 2.5 ms). The editor allows a
        split 60 ms from the end as played, which is less of the recording where that is played slowly. */
    bool splitTooNear (const RenderEditState& es, const ui::EditCommand& cmd)
    {
        constexpr double kNearest = 0.0325;
        const double t = std::isfinite (cmd.outTime) ? inputTimeAt (es.plan, cmd.outTime) : cmd.time;
        const int64_t i = edit::noteAt (es.notes.notes, t);
        return i >= 0 && (t - es.notes.notes[(size_t) i].t0 < kNearest || es.notes.notes[(size_t) i].t1 - t < kNearest);
    }
}

ui::EditAnswer NazoriDocumentController::applyEditImpl (const juce::ARAPlaybackRegion* which, const ui::EditCommand& cmd,
                                                        bool preview)
{
    using K = ui::EditCommand::Kind;
    using A = ui::EditAnswer;
    auto* r = findRegion (which);
    auto table = currentRoles();
    if (r == nullptr || cmd.kind == K::none || table == nullptr || table->find (r->getRegionSequence()) == nullptr)
        return A::refused;
    // the track view (F8): an event of r's track named by its eventId (0: r itself)
    auto eventOf = [r] (uint64_t id) -> NazoriPlaybackRegion*
    {
        if (id == 0)
            return r;
        for (auto* x : r->getRegionSequence()->getPlaybackRegions<NazoriPlaybackRegion>())
            if (isActive (*x) && eventIdOf (x) == id)
                return x;
        return nullptr;
    };
    if (cmd.kind == K::setScale)
    {
        // (F5) the key / scale of the event's track: no take edit, one undo step
        auto* x = eventOf (cmd.eventId);
        return ! preview && x != nullptr ? setScaleOfTrack (*x, cmd.scale, cmd.label) : A::refused;
    }
    // the events the command changes, each with its part of it: the event named; every event of the track
    // (resetTrack; never in a preview); in the track view the event of each note (NoteChange::eventId)
    std::vector<std::pair<NazoriPlaybackRegion*, ui::EditCommand>> targets;
    bool perNote = false;
    for (const auto& ch : cmd.changes)
        perNote = perNote || ch.eventId != 0;
    if (cmd.kind == K::resetTrack && ! preview)
    {
        for (auto* x : r->getRegionSequence()->getPlaybackRegions<NazoriPlaybackRegion>())
            if (isActive (*x))
                targets.push_back ({ x, cmd });
    }
    else if (perNote && (cmd.kind == K::notes || cmd.kind == K::timeHandle || cmd.kind == K::correctPitch))
    {
        for (const auto& ch : cmd.changes)
        {
            auto* x = eventOf (ch.eventId != 0 ? ch.eventId : cmd.eventId);
            if (x == nullptr)
                return A::refused;              // an event that is gone (the view was older)
            auto it = std::find_if (targets.begin(), targets.end(), [x] (const auto& t) { return t.first == x; });
            if (it == targets.end())
            {
                ui::EditCommand part = cmd;
                part.changes.clear();
                targets.push_back ({ x, std::move (part) });
                it = targets.end() - 1;
            }
            it->second.changes.push_back (ch);
        }
    }
    else
    {
        auto* x = eventOf (cmd.eventId);
        if (x == nullptr)
            return A::refused;
        targets.push_back ({ x, cmd });
    }
    // per modification: its committed edits as the command changes them (a preview starts from them too)
    std::vector<std::pair<NazoriAudioModification*, TakeEdits>> work;
    for (auto& [x, part] : targets)
    {
        auto* mod = x->getAudioModification<NazoriAudioModification>();
        if (mod->edits->readOnly)
        {
            if (cmd.kind != K::resetTrack)
                return A::refused;              // edits of a newer Nazori: read only (5.4)
            continue;
        }
        auto it = std::find_if (work.begin(), work.end(), [mod] (const auto& w) { return w.first == mod; });
        if (it == work.end())
        {
            work.push_back ({ mod, mod->edits->stored.edits });
            it = work.end() - 1;
        }
        EventSpan span;
        if (! eventSpanOf (*x, span))
            continue;
        const auto view = takeViewOf (it->second, span);
        TakeEdits take = view.take;
        const auto c = x->shared->corrected.get();
        const auto* es = editStateOf (c.get(), *x);
        if (es == nullptr && c != nullptr && c->edit != nullptr && cmd.kind != K::resetEvent && cmd.kind != K::resetTrack)
            return A::refused;                  // (the event was just trimmed: the view shows its new notes in a moment)
        if (cmd.kind == K::split && es != nullptr && splitTooNear (*es, part))
            return A::tooNear;
        const auto keys = songKeysOf (*x);
        if (! commandOnTake (part, es, span, take, toUiScale (mod->edits->scale), &keys))
        {
            if (cmd.kind != K::resetTrack)
                return A::refused;
            continue;
        }
        if (! (take == view.take))
            it->second = mergeTake (it->second, span, view, take);
    }
    // edits the song could not store are not made: stored as nothing, the recording would lose every edit it has
    for (const auto& [mod, edits] : work)
    {
        if (edits == mod->edits->stored.edits)
            continue;
        if (edit::checkEdits (edits) != nullptr)
            return A::notStorable;
        if (! preview)
        {
            edit::StoredEdits stored = mod->edits->stored;
            stored.edits = edits;
            stored.sourceRate = mod->getAudioSource()->getSampleRate();
            if (edit::encodeBlob (stored).empty())
                return A::notStorable;
        }
    }

    if (preview)
    {
        // the drag's state: the committed edits with this command; the newest serial wins
        for (auto& [mod, edits] : work)
        {
            if (edits == mod->edits->stored.edits)
            {
                // back where the committed edits are: no preview
                if (mod->preview != nullptr)
                {
                    mod->preview = nullptr;
                    mod->previewSerial = 0;
                    mod->shared->setEffective (mod->edits, 0);
                    editsChanged (*mod, false);
                }
                continue;
            }
            auto pv = std::make_shared<ModificationEdits> (*mod->edits);   // (the committed revision: nothing committed yet)
            pv->stored.edits = std::move (edits);
            pv->verbatim.clear();
            pv->unreadable = false;
            mod->preview = pv;
            mod->previewSerial = cmd.serial;
            mod->shared->setEffective (std::move (pv), cmd.serial);
            editsChanged (*mod, false);
        }
        lastPreviewMs = juce::Time::getMillisecondCounterHiRes();
        scheduleWork();
        return A::applied;
    }

    // committed: one undo step over every modification it changed (5.5); the drag's preview ends
    EditStep step;
    step.label = cmd.label.isNotEmpty() ? cmd.label : juce::String::fromUTF8 ("편집");
    for (auto& [mod, edits] : work)
    {
        const bool hadPreview = mod->preview != nullptr;
        if (edits == mod->edits->stored.edits)
        {
            if (hadPreview)
            {
                mod->preview = nullptr;
                mod->previewSerial = 0;
                mod->shared->setEffective (mod->edits, 0);
                editsChanged (*mod, false);
            }
            continue;
        }
        // the snapshot with the new edits (the rest of it, e.g. the track's scale, as it was); a blob that could not be
        // used is replaced by the user's first edit (5.4)
        auto after = std::make_shared<ModificationEdits> (*mod->edits);
        after->verbatim.clear();
        after->unreadable = false;
        after->stored.edits = std::move (edits);
        after->stored.revision = ++mod->revisionCounter;
        after->stored.sourceRate = mod->getAudioSource()->getSampleRate();
        after->stored.algorithm = edit::kSegmentationAlgorithm;
        step.changes.push_back ({ mod->shared->uid, mod->edits, after });
        mod->edits = after;
        mod->preview = nullptr;
        mod->previewSerial = 0;
        mod->shared->setEffective (after, 0);
        editsChanged (*mod, true);
    }
    hasPendingPreview = false;                  // the commit supersedes a preview not applied yet
    if (step.changes.empty())
    {
        scheduleWork();
        return A::unchanged;
    }
    pushHistory (std::move (step));
    scheduleWork();
    return A::applied;
}

ui::EditAnswer NazoriDocumentController::applyEdit (const juce::ARAPlaybackRegion* which, const ui::EditCommand& cmd)
{
    auto answer = ui::EditAnswer::refused;
    try
    {
        answer = applyEditImpl (which, cmd, false);
    }
    catch (...) {}
    try
    {
        if (answer != ui::EditAnswer::applied)
            dropPreviews();         // the committed edits play, not the drag's last preview
    }
    catch (...) {}
    return answer;
}

void NazoriDocumentController::previewEdit (const juce::ARAPlaybackRegion* which, const ui::EditCommand& cmd)
{
    try
    {
        auto* r = findRegion (which);
        if (r == nullptr)
            return;
        if (cmd.kind == ui::EditCommand::Kind::none)
        {
            // the drag was cancelled (or ended where it started): the committed edits again
            dropPreviews();
            return;
        }
        // at most one re-render per kPreviewIntervalMs: a preview that comes sooner waits for the timer (the newest
        // one wins)
        if (juce::Time::getMillisecondCounterHiRes() - lastPreviewMs < kPreviewIntervalMs)
        {
            hasPendingPreview = true;
            pendingPreviewRegion = which;
            pendingPreview = cmd;
            armRetry (*doc, lastPreviewMs + kPreviewIntervalMs);
            return;
        }
        hasPendingPreview = false;
        applyEditImpl (which, cmd, true);
    }
    catch (...) {}
}

bool NazoriDocumentController::isInSong (uint64_t modification) const noexcept
{
    if (auto* m = findModification (modification))
        for (auto* r : m->getPlaybackRegions<NazoriPlaybackRegion>())
            if (isActive (*r))
                return true;
    return false;
}

const NazoriDocumentController::EditStep* NazoriDocumentController::nextStep (const std::vector<EditStep>& steps) const noexcept
{
    for (auto s = steps.rbegin(); s != steps.rend(); ++s)
    {
        if (s->params != nullptr || s->keysAfter != nullptr)
            return &*s;
        if (s->mixTrack != 0)
            for (const auto& [seq, known] : trackMixes)
                if (known.id == s->mixTrack)
                    for (auto* r : seq->getPlaybackRegions<NazoriPlaybackRegion>())
                        if (isActive (*r))
                            return &*s;
        for (const auto& ch : s->changes)
            if (isInSong (ch.modification))
                return &*s;
    }
    return nullptr;
}

bool NazoriDocumentController::canUndo() const noexcept { return nextStep (undoSteps) != nullptr; }
bool NazoriDocumentController::canRedo() const noexcept { return nextStep (redoSteps) != nullptr; }
juce::String NazoriDocumentController::getUndoLabel() const { const auto* s = nextStep (undoSteps); return s != nullptr ? s->label : juce::String(); }
juce::String NazoriDocumentController::getRedoLabel() const { const auto* s = nextStep (redoSteps); return s != nullptr ? s->label : juce::String(); }

bool NazoriDocumentController::stepHistory (bool undoing)
{
    auto& from = undoing ? undoSteps : redoSteps;
    auto& to = undoing ? redoSteps : undoSteps;
    const auto* next = nextStep (from);
    if (next == nullptr)
        return false;
    const auto at = from.begin() + (next - from.data());
    EditStep step = std::move (*at);
    // (5.5) a change of an event that was deleted, or is in the host's undo history, stays in the list: a step of its own that
    // can be taken once the event is back. (Not a key alone: that is its track's, whose other events are here)
    EditStep left;
    for (const auto& ch : step.changes)
        if (! isInSong (ch.modification))
        {
            ++skippedUndoChanges;
            if (! (ch.before->stored.edits == ch.after->stored.edits))
                left.changes.push_back (ch);
        }
    step.changes.erase (std::remove_if (step.changes.begin(), step.changes.end(), [this] (const auto& ch) { return ! isInSong (ch.modification); }),
                        step.changes.end());
    historyBytes -= std::min (historyBytes, step.bytes);
    if (left.changes.empty())
        from.erase (at);
    else
    {
        left.label = step.label;
        left.bytes = bytesOf (left);
        historyBytes += left.bytes;
        *at = std::move (left);
    }
    step.bytes = bytesOf (step);
    historyBytes += step.bytes;
    bool any = false;
    // the edits as they were before (undo) / after (redo) the step, each with a new revision
    for (size_t k = 0; k < step.changes.size(); ++k)
    {
        const auto& ch = step.changes[undoing ? step.changes.size() - 1 - k : k];
        auto* m = findModification (ch.modification);
        if (m == nullptr)
            continue;
        auto e = std::make_shared<ModificationEdits> (undoing ? *ch.before : *ch.after);
        e->stored.revision = ++m->revisionCounter;
        // (P2 F5) a restored key / scale is the track's latest choice: it wins over the copies the track's other
        // events took meanwhile (scheduleWork spreads it). A step that did not set the key leaves it as it is, and so does one
        // whose key is not there any more: the event is on another track now, or took another key since
        if (! (undoing ? ch.after : ch.before)->scale.sameScale (m->edits->scale) || ch.before->scale.sameScale (ch.after->scale))
            e->scale = m->edits->scale;
        else
            e->scale.epoch = maxScaleEpoch() + 1;
        m->edits = e;
        m->preview = nullptr;
        m->previewSerial = 0;
        m->shared->setEffective (std::move (e), 0);
        editsChanged (*m, true);
        any = true;
    }
    if (step.params != nullptr)
    {
        const auto& [before, after] = *step.params;
        Params now = getParams();
        for (auto id : kAllParamIds)
            if (getParam (before, id) != getParam (after, id))
                setParam (now, id, getParam (undoing ? before : after, id));
        setParams (now);
        step.gesture = 0;                       // (a drag that goes on now is a step of its own)
        any = true;
    }
    if (step.mixTrack != 0)
    {
        const auto it = std::find_if (trackMixes.begin(), trackMixes.end(),
                                      [&step] (const auto& x) { return x.second.id == step.mixTrack; });
        if (it != trackMixes.end())
        {
            TrackMix mix = undoing ? step.mixBefore : step.mixAfter;
            mix.epoch = maxMixEpoch() + 1;      // (the latest choice)
            it->second.mix = mix;
            for (auto* r : it->first->getPlaybackRegions<NazoriPlaybackRegion>())
                if (auto* m = r->getAudioModification<NazoriAudioModification>(); isActive (*r) && m->mix != mix)
                {
                    m->mix = mix;
                    queueModificationNotify (m);
                }
            any = true;
        }
        step.gesture = 0;
    }
    if (step.keysAfter != nullptr)
    {
        takeKeysOfBounce();
        const auto& was = undoing ? step.keysBefore : step.keysAfter;
        auto keys = std::make_shared<SongKeys> (was != nullptr ? *was : SongKeys());
        keys->epoch = (songKeys != nullptr ? songKeys->epoch : 0) + 1;
        // what was found then may be out of date: it is looked for again. The tuning is never set by hand, the last one found holds
        if (songKeys != nullptr && ! songKeys->map.empty() && ! keys->map.empty())
            keys->map.tuningCents = songKeys->map.tuningCents;
        keysFrom = 0;
        takeSongKeys (std::move (keys));
        any = true;
    }
    to.push_back (std::move (step));
    scheduleWork();
    return any;
}

bool NazoriDocumentController::undo()
{
    try { return stepHistory (true); }
    catch (...) { return false; }
}

bool NazoriDocumentController::redo()
{
    try { return stepHistory (false); }
    catch (...) { return false; }
}

const juce::ARAPlaybackRegion* NazoriDocumentController::stepEvent (const juce::ARAPlaybackRegion* from, int delta)
{
    auto* r = findRegion (from);
    if (r == nullptr || delta == 0 || r->getRegionSequence() == nullptr)
        return nullptr;
    std::vector<NazoriPlaybackRegion*> events;
    for (auto* x : r->getRegionSequence()->getPlaybackRegions<NazoriPlaybackRegion>())
        if (isActive (*x))
            events.push_back (x);
    std::stable_sort (events.begin(), events.end(), [] (const NazoriPlaybackRegion* a, const NazoriPlaybackRegion* b)
    {
        return a->getStartInPlaybackTime() < b->getStartInPlaybackTime();
    });
    const auto it = std::find (events.begin(), events.end(), r);
    const auto j = (int64_t) (it - events.begin()) + delta;
    return j >= 0 && j < (int64_t) events.size() ? events[(size_t) j] : nullptr;
}

namespace
{
    /** Values y_k placed at non-decreasing positions x_k, interpolated linearly onto start + j * step (j < n); NaN where
        a neighbour is NaN or outside the points. */
    void resampleOnto (const std::vector<double>& x, const std::vector<float>& y, double start, double step, size_t n,
                       std::vector<float>& out)
    {
        out.assign (n, std::numeric_limits<float>::quiet_NaN());
        const size_t m = std::min (x.size(), y.size());
        if (m == 0)
            return;
        size_t k = 0;
        for (size_t j = 0; j < n; ++j)
        {
            const double u = start + step * (double) j;
            if (u < x[0] || u > x[m - 1])
                continue;
            while (k + 1 < m && x[k + 1] <= u)
                ++k;
            if (k + 1 >= m)
            {
                out[j] = y[k];
                continue;
            }
            const float a = y[k], b = y[k + 1];
            if (! std::isfinite (a) || ! std::isfinite (b))
                continue;
            const double d = x[k + 1] - x[k];
            const double f = d > 0.0 ? (u - x[k]) / d : 0.0;
            out[j] = (float) ((double) a + f * ((double) b - (double) a));
        }
    }

    /** CorrectedRender::offBySeconds: the median displacement the alignment asks for, over the sung frames it is sure
        of, where more than half of them ask for more than the plan may move them. (Not what the reference's own edits add:
        the plan follows those however far they go.) */
    double beyondReach (const Curves& c, const Params& p)
    {
        if (p.timingAmount <= 0.0)
            return 0.0;
        const double reach = p.maxShiftSeconds() + 0.01;
        std::vector<float> wanted;
        size_t beyond = 0;
        for (size_t k = 0; k < std::min ({ c.size(), c.displacement.size(), c.confidence.size() }); ++k)
            if (const float d = c.displacement[k] - (k < c.followed.size() ? c.followed[k] : 0.0f);
                std::isfinite (c.target[k]) && std::isfinite (d) && c.confidence[k] >= 0.55f)
            {
                wanted.push_back (d);
                beyond += std::abs (d) > reach ? 1 : 0;
            }
        if ((double) wanted.size() * c.step < 0.3 || 2 * beyond <= wanted.size())
            return 0.0;
        std::nth_element (wanted.begin(), wanted.begin() + (std::ptrdiff_t) (wanted.size() / 2), wanted.end());
        const double median = wanted[wanted.size() / 2];
        return std::abs (median) > reach ? median : 0.0;
    }

    /** What the harmony search says of a note (nullptr: nothing): of the list it looked at the one that overlaps it most (a note may
        have been split or joined by hand since). */
    const harmony::HarmonyNote* harmonyOf (const harmony::Harmony* h, const Note& note)
    {
        const harmony::HarmonyNote* best = nullptr;
        double most = 0.0;
        if (h != nullptr)
            for (const auto& x : h->notes)
                if (const double both = std::min (x.t1, note.t1) - std::max (x.t0, note.t0); both > most)
                {
                    most = both;
                    best = &x;
                }
        return best;
    }

    /** ui::EditNote::autoWeight / autoLeftCents: what the plan left of a note's pitch correction (the
        median weight over the points of [t0, t1] with a correction of their own, or in a phrase that is not corrected
        because the reference has too little sound there), and how far from the reference's pitch the note stays at full
        strength. */
    std::pair<double, double> weightOfNote (const AutomaticLayers& L, double t0, double t1)
    {
        std::vector<double> weight, left;
        const auto from = (size_t) std::max (0.0, std::ceil (t0 / L.step)), to = std::min (L.n, (size_t) std::max (0.0, t1 / L.step) + 1);
        for (size_t k = from; k < to; ++k)
            if ((L.ok[k] != 0 || L.wp[k] <= 0.0) && std::isfinite (L.r[k]) && std::isfinite (L.c[k]))
            {
                weight.push_back (L.wp[k]);
                left.push_back (L.r[k] - L.c[k] - L.slow[k]);
            }
        if ((double) weight.size() * L.step < 0.03)
            return { 1.0, 0.0 };
        auto median = [] (std::vector<double>& v)
        {
            std::nth_element (v.begin(), v.begin() + (std::ptrdiff_t) (v.size() / 2), v.end());
            return v[v.size() / 2];
        };
        return { median (weight), median (left) };
    }

    /** The view's curves in OUTPUT time (ui::EditCurves) from a render's curves on the take's input grid: the
        recording's and the final pitch where the content plays (t + applied), the reference where it sings
        (t + displacement), the timing still between them (displacement - applied) and the confidence. */
    void outputCurves (const Curves& c, double length, bool noReference, ui::EditCurves& out)
    {
        const size_t m = c.size();
        out.start = 0.0;
        out.step = c.step > 0.0 ? c.step : 0.01;
        const auto n = (size_t) std::max (0.0, std::ceil (length / out.step)) + 1;
        std::vector<double> xo (m), xr (m);
        std::vector<float> off (m);
        for (size_t k = 0; k < m; ++k)
        {
            const double t = c.start + (double) k * c.step;
            const double applied = k < c.applied.size() ? (double) c.applied[k] : 0.0;
            const double disp = k < c.displacement.size() ? (double) c.displacement[k] : 0.0;
            xo[k] = t + applied;
            xr[k] = t + disp;
            off[k] = noReference ? std::numeric_limits<float>::quiet_NaN() : (float) (disp - applied);
        }
        for (size_t k = 1; k < m; ++k)          // (both are non-decreasing; guard against float rounding)
        {
            xo[k] = std::max (xo[k], xo[k - 1]);
            xr[k] = std::max (xr[k], xr[k - 1]);
        }
        resampleOnto (xo, c.target, out.start, out.step, n, out.original);
        resampleOnto (xo, c.corrected, out.start, out.step, n, out.corrected);
        resampleOnto (xr, c.reference, out.start, out.step, n, out.reference);
        resampleOnto (xo, off, out.start, out.step, n, out.offset);
        resampleOnto (xo, c.confidence, out.start, out.step, n, out.confidence);
        if (noReference)
            std::fill (out.confidence.begin(), out.confidence.end(), 0.0f);
    }
}

std::shared_ptr<const ui::EditView> NazoriDocumentController::getEditView (const juce::ARAPlaybackRegion* which)
{
    try
    {
        auto* r = findRegion (which);
        return r != nullptr ? buildEditView (*r) : nullptr;
    }
    catch (...)
    {
        return nullptr;
    }
}

void NazoriDocumentController::fillNoteLevels (const CorrectedRender& c, const NoteList& notes, std::vector<double>& out)
{
    out.assign (notes.notes.size(), 0.0);
    if (c.base == nullptr || c.base->baseHash == 0 || notes.notes.empty())
        return;
    // per take (the same samples whatever the edits): a note keeps its level until its span changes (split / merge)
    if (noteLevels.size() > 16 && noteLevels.find (c.base->baseHash) == noteLevels.end())
        noteLevels.clear();
    auto& cache = noteLevels[c.base->baseHash];
    const Take take = c.base->take();
    double loudest = -200.0;
    for (size_t i = 0; i < notes.notes.size(); ++i)
    {
        const auto span = std::make_pair (notes.notes[i].t0, notes.notes[i].t1);
        auto it = cache.find (span);
        if (it == cache.end())
            it = cache.emplace (span, takeLevelDb (take, span.first, span.second)).first;
        out[i] = it->second;
        loudest = std::max (loudest, it->second);
    }
    for (auto& db : out)
        db = loudest > -200.0 ? std::max (-100.0, db - loudest) : 0.0;
}

std::vector<NazoriPlaybackRegion*> NazoriDocumentController::eventsInOrder (const juce::ARARegionSequence* seq)
{
    std::vector<NazoriPlaybackRegion*> events;
    if (seq != nullptr)
        for (auto* x : seq->getPlaybackRegions<NazoriPlaybackRegion>())
            if (isActive (*x))
                events.push_back (x);
    std::stable_sort (events.begin(), events.end(), [] (const NazoriPlaybackRegion* a, const NazoriPlaybackRegion* b)
    {
        return a->getStartInPlaybackTime() < b->getStartInPlaybackTime();
    });
    return events;
}

std::vector<std::pair<double, ui::EditScale>> NazoriDocumentController::songKeysOf (NazoriPlaybackRegion& r) const
{
    std::vector<std::pair<double, ui::EditScale>> out;
    const auto table = currentRoles();
    if (songKeys == nullptr || table == nullptr)
        return out;
    EventSpan span;
    eventSpanOf (r, span);
    const double start = r.getStartInPlaybackTime() - (span.s0 - span.origin);          // (EditView::songStart)
    // what the track is corrected to lies this far from the song's own notes
    const auto c = r.shared->corrected.get();
    double onTop = 0.0;
    if (table->roleOf (r.getRegionSequence()) == Role::target && c != nullptr && ! c->manualOnly)
    {
        const auto p = getParams();
        onTop = 100.0 * p.transpose + p.fineCents;
    }
    const int semitones = (int) std::lround (onTop / 100.0);
    const double tuning = harmony::tuningOfSong (songKeys->map.tuningCents) + onTop - 100.0 * semitones;
    for (const auto& k : songKeys->map.spans)
    {
        ui::EditScale s;
        s.type = k.minor ? ui::EditScale::Type::naturalMinor : ui::EditScale::Type::major;
        s.key = ((k.tonic() + semitones) % 12 + 12) % 12;
        s.tuningCents = std::round (tuning * 10.0) / 10.0;
        out.push_back ({ std::isfinite (k.t0) ? k.t0 - start : -1.0e9, s });
    }
    return out;
}

std::shared_ptr<const ui::EditView> NazoriDocumentController::buildEditView (NazoriPlaybackRegion& r,
                                                                             std::optional<std::pair<int, int>> place)
{
    auto table = currentRoles();
    if (table == nullptr)
        return nullptr;
    auto& sh = *r.shared;
    auto* mod = r.getAudioModification<NazoriAudioModification>();
    auto* seq = r.getRegionSequence();
    const auto c = sh.corrected.get();
    const uint64_t wanted = sh.wantedCorrected.load();
    const auto state = (JobState) sh.state.load();
    const int mode = getCompareMode();
    // its place among the track's events (이전 / 다음)
    if (! place.has_value())
    {
        const auto events = eventsInOrder (seq);
        place = { (int) (std::find (events.begin(), events.end(), &r) - events.begin()), (int) events.size() };
    }
    const int index = place->first, count = place->second;
    const auto autoRender = sh.automatic.get();
    const bool automaticPending = mode == 1 && sh.wantedAutomatic.load() != 0
                                  && (autoRender == nullptr || autoRender->hash != sh.wantedAutomatic.load());
    // everything the view shows: the same view while none of it changed (the editor polls)
    Hash64 key;
    key.add ((uint64_t) (uintptr_t) &r).add ((uint64_t) (uintptr_t) c.get()).add ((uint64_t) (uintptr_t) mod->edits.get())
       .add ((uint64_t) (uintptr_t) mod->preview.get()).add ((int64_t) mod->previewSerial).add ((int64_t) state)
       .add ((int64_t) std::lround (sh.progress.load() * 100.0f)).add ((int64_t) (automaticPending ? 1 : 0))
       .add ((int64_t) (sh.applyFailedHash.load() == wanted ? 1 : 0)).add ((uint64_t) (uintptr_t) table.get())
       .add ((int64_t) index).add ((int64_t) count).add (r.getStartInPlaybackTime()).add (r.getDurationInPlaybackTime())
       .add (r.getStartInAudioModificationTime()).add (mod->getAudioSource<NazoriAudioSource>()->shared->contentId())
       .add (wanted).add (suggestionsVersion).add ((uint64_t) (uintptr_t) songKeys.get());
    if (const auto it = viewCaches.find (&r); it != viewCaches.end() && it->second.key == key.get() && it->second.view != nullptr)
        return it->second.view;

    ++viewsBuilt;
    auto v = std::make_shared<ui::EditView>();
    v->eventId = eventIdOf (&r);
    v->eventIndex = index;
    v->eventCount = count;
    v->length = r.getDurationInPlaybackTime();
    v->songStart = r.getStartInPlaybackTime();
    v->editsUnreadable = mod->edits->unreadable;
    v->automaticPending = automaticPending;
    v->applyFailed = wanted != 0 && sh.applyFailedHash.load() == wanted;
    v->progress = sh.progress.load();
    // a copy of the event that plays the same audio (another event of its modification over the same source span)
    EventSpan span;
    eventSpanOf (r, span);
    for (auto* x : mod->getPlaybackRegions<NazoriPlaybackRegion>())
    {
        EventSpan other;
        if (x != &r && isActive (*x) && eventSpanOf (*x, other) && other.s1 > span.s0 && other.s0 < span.s1)
            v->shared = true;
    }
    auto finish = [this, &r, &key, &v]
    {
        viewCaches[&r] = { &r, key.get(), v };
        return std::shared_ptr<const ui::EditView> (v);
    };
    const RenderEditState* es = editStateOf (c.get(), r);
    // the view's time 0 is the take's: up to one raster step before the event starts (also while its notes are on their way:
    // the track view's time 0 is that of its first event, whose notes may come later than the others')
    v->lead = span.s0 - span.origin;
    v->songStart -= v->lead;
    v->length += v->lead;
    v->ofReference = table->roleOf (seq) == Role::reference;
    if (es == nullptr)
    {
        v->message = noNotesText (state, v->ofReference, sh);
        v->mode = v->message.isEmpty() || state == JobState::waiting ? ui::EditMode::analysing     // (or its render is
                                                                     : ui::EditMode::unavailable;  // made again with its layers)
        v->noReference = ! v->ofReference && v->message.isEmpty() && (! sh.correctionWanted.load() || state == JobState::noReference);
        return finish();
    }
    v->mode = mod->edits->readOnly ? ui::EditMode::readOnly : ui::EditMode::editable;
    v->takeState = c->manualOnly && c->state == TakeState::referenceNotCovering ? TakeState::ok : c->state;
    v->noReference = c->manualOnly && ! v->ofReference;
    v->headLostSeconds = (float) c->headLostSeconds;
    v->tailLostSeconds = (float) c->tailLostSeconds;
    v->offBySeconds = (float) c->offBySeconds;
    v->reachSeconds = (float) getParams().maxShiftSeconds();
    // (F5) the track's key / scale, and the answer of 기준에서 찾기 for these analyses (synchronous: never pending)
    v->scale = toUiScale (mod->edits->scale);
    v->songKeys = songKeysOf (r);
    if (const auto it = suggestions.find (&r); it != suggestions.end() && it->second.baseHash == c->baseHash)
        v->suggestions = it->second.list;
    // (F9) the recording's level of each note; (F7) the knob's 디테일 where a note has none of its own
    std::vector<double> levels;
    fillNoteLevels (*c, es->notes, levels);
    const double knobDetail = es->plan.layers != nullptr ? es->plan.layers->params.detail : 0.0;
    // the notes: the take's notes, their output spans and centres in the final and the automatic plan, their edits
    std::vector<NoteState> states;
    const bool described = activeEngine().describeNotes (es->plan, es->notes, es->edits, states) == Status::ok
                           && states.size() == es->notes.notes.size();
    // the free room of every note only where that is cheap (two or three compositions each); the editor asks for the
    // notes it moves otherwise (getNoteRoom)
    const bool fillRoom = described && es->notes.notes.size() * es->plan.outTime.size() <= 400000;
    v->notes.reserve (es->notes.notes.size());
    for (size_t i = 0; i < es->notes.notes.size(); ++i)
    {
        const auto& note = es->notes.notes[i];
        ui::EditNote n;
        n.t0 = note.t0;
        n.t1 = note.t1;
        n.leadIn = note.leadIn;
        n.tail = note.tail;
        n.originalCentre = note.centre;
        n.softBefore = note.softBefore;
        n.softAfter = note.softAfter;
        n.splitBefore = i > 0 && note.softBefore && std::any_of (es->edits.boundaries.begin(), es->edits.boundaries.end(), [&note] (const BoundaryEdit& b)
        {
            return b.kind == BoundaryEdit::split && std::abs (b.t - note.t0) <= edit::kSplitTolS;       // (as edit::asSung)
        });
        n.origin = note.origin;
        if (described)
        {
            const auto& st = states[i];
            n.u0 = st.u0;
            n.u1 = st.u1;
            n.autoU0 = st.autoU0;
            n.autoU1 = st.autoU1;
            n.centre = st.centre;
            n.autoCentre = st.autoCentre;
            n.pinned = st.pinned;
            n.driftStartPct = st.driftStartPct;
            n.vibratoStartPct = st.vibratoStartPct;
            // P2: the values the composition takes (a pin clipped to its range, else the neutral value)
            n.muted = st.muted;
            n.gainDb = st.gainDb;
            n.formantCents = st.formantCents;
            n.transitionIn = st.transitionIn;
            n.transitionWorks = st.transitionAvailable || i == 0 || ! (es->notes.notes[i - 1].softAfter && note.softBefore);
            n.attack = st.attackSpeed;
            n.detail = knobDetail;
            if (st.edit >= 0 && st.edit < (int64_t) es->edits.notes.size())
            {
                const auto& e = es->edits.notes[(size_t) st.edit];
                n.driftPct = e.driftPct;
                n.vibratoPct = e.vibratoPct;
                n.pitchStrength = e.pitchStrength;
                n.timingStrength = e.timingStrength;
                if (e.has (NoteProp::detail))
                    n.detail = e.detail;
                // the edit is the whole note's: where the event's border has cut the note, the handle at the border and those
                // beyond it are not the user's to see, and the edit's own end is not where what is left ends
                for (const auto& h : e.timeHandles)
                    if (h.first > note.t0 && h.first < note.t1)
                        n.timeHandles.push_back (h);
                const auto [cutStart, cutEnd] = cutByBorder (e, note);
                if (e.has (NoteProp::onsetOut) && e.has (NoteProp::endOut) && ! cutStart)
                {
                    n.placeMissed = std::abs (st.u0 - e.onsetOut) > kMissedSeconds;
                    n.lengthMissed = ! cutEnd && std::abs ((st.u1 - st.u0) - (e.endOut - e.onsetOut)) > kMissedSeconds;
                }
            }
        }
        else
        {
            n.u0 = n.autoU0 = outputTimeAt (es->plan, note.t0);
            n.u1 = n.autoU1 = outputTimeAt (es->plan, note.t1);
            n.centre = n.autoCentre = note.centre;
        }
        n.levelDb = levels[i];
        if (const auto* h = harmonyOf (c->harmony.get(), note); h != nullptr && h->harmony)
        {
            n.harmony = true;
            n.harmonyAlone = h->reference == harmony::kNoSemitone;
            n.harmonySteps = n.harmonyAlone ? 0 : h->steps;
            n.harmonyUnsure = h->isUnsure();
        }
        if (es->plan.layers != nullptr && es->plan.layers->consistent() && ! c->manualOnly && c->state == TakeState::ok)
            std::tie (n.autoWeight, n.autoLeftCents) = weightOfNote (*es->plan.layers, note.t0, note.t1);
        if (fillRoom)
        {
            NoteRoom room;
            if (activeEngine().noteFreeRoom (es->plan, es->notes, es->edits, (int64_t) i, room) == Status::ok)
                ui::setNoteRoom (n, room);
            // (F6) the attack speeds it can reach (the same budget: short takes; else on request, getAttackRange)
            AttackRange ar;
            if (activeEngine().attackRange (es->plan, es->notes, es->edits, (int64_t) i, ar) == Status::ok)
                setAttackRange (n, ar);
        }
        v->notes.push_back (std::move (n));
    }
    // what the edits asked for and did not get (an attack speed or a transition without effect: attackMin .. attackMax,
    // transitionWorks)
    for (const auto& m : es->report.limits)
    {
        if (m.kind == edit::EditLimit::protectedArea)
            v->areaMissed = v->areaMissed || m.amount > kMissedSeconds;
        else if (m.note >= 0 && m.note < (int64_t) v->notes.size())
        {
            auto& n = v->notes[(size_t) m.note];
            if (m.kind == edit::EditLimit::centre && m.amount > kHeardCents)
                n.centreMissed = m.amount;
            if (m.kind == edit::EditLimit::timingStrength && m.amount > kMissedSeconds)
                n.strengthMissed = true;
        }
    }
    for (const auto& g : es->ghosts)
        v->ghosts.push_back ({ g.u0, g.u1, g.centre });
    for (const auto& a : es->edits.protectedAreas)
        v->protectedAreas.push_back ({ a.t0, a.t1, outputTimeAt (es->plan, a.t0), outputTimeAt (es->plan, a.t1) });
    for (const auto& o : es->report.orphans)
        v->orphans.push_back ({ o.t0, o.t1, o.centreWhenEdited, o.set });
    outputCurves (c->curves, v->length, c->manualOnly, v->curves);
    {
        auto sits = [] (double u0, double u1, double centre, double t0, double t1, float cents)
        {
            return u0 < t1 && u1 > t0 && std::abs (centre - (double) cents) < 350.0;
        };
        auto onNote = [&] (double t0, double t1, float cents)
        {
            return std::any_of (v->notes.begin(), v->notes.end(), [&] (const ui::EditNote& n) { return sits (n.u0, n.u1, n.centre, t0, t1, cents); });
        };
        auto& cv = v->curves;
        ui::hideStrays (cv.original, cv.start, cv.step, onNote);
        ui::hideStrays (cv.corrected, cv.start, cv.step, onNote);
        ui::hideStrays (cv.reference, cv.start, cv.step, [&] (double t0, double t1, float cents)
        {
            return std::any_of (v->ghosts.begin(), v->ghosts.end(), [&] (const ui::EditGhost& g) { return sits (g.u0, g.u1, g.centre, t0, t1, cents); });
        });
    }
    // revision / previewSerial (the editor's protocol): the committed revision once the composition shows the
    // committed edits (also when they equal the drag's last preview, which is then not rendered again); a preview's
    // serial while it shows that preview
    const TakeEdits committed = takeEditsOf (mod->edits->stored.edits, span);
    const bool shown = c->editsHash == committed.hash();
    v->revision = shown ? mod->edits->stored.revision : c->revision;
    v->pending = ! shown && ! v->applyFailed && ! (wanted != 0 && sh.failedCorrected.load() == wanted);
    if (v->pending && described)
    {
        const auto bound = edit::bindEdits (es->notes.notes, committed.notes, edit::ComposeConfig().bindMinRatio);
        for (size_t i = 0; i < v->notes.size(); ++i)
        {
            auto& n = v->notes[i];
            const NoteEdit* e = bound.noteEdit[i] >= 0 ? &committed.notes[(size_t) bound.noteEdit[i]] : nullptr;
            // what is left of a note that the event's border has cut goes as far as the whole note does
            const NoteEdit* whole = nullptr;
            if (e != nullptr && (cutByBorder (*e, es->notes.notes[i]).first || cutByBorder (*e, es->notes.notes[i]).second)
                && states[i].edit >= 0 && states[i].edit < (int64_t) es->edits.notes.size())
                whole = &es->edits.notes[(size_t) states[i].edit];
            // to the value set by hand; to the automatic one where it was set and is no more
            auto ahead = [e, whole, &n] (uint32_t bit, double NoteEdit::* value, double automatic, double now)
            {
                if (e != nullptr && e->has (bit) && whole != nullptr)
                    return whole->has (bit) ? e->*value - whole->*value : 0.0;
                return e != nullptr && e->has (bit) ? e->*value - now : (n.pinned & bit) != 0 ? automatic - now : 0.0;
            };
            n.aheadCents = ahead (NoteProp::centre, &NoteEdit::centre, n.autoCentre, n.centre);
            n.aheadOnset = ahead (NoteProp::onsetOut, &NoteEdit::onsetOut, n.autoU0, n.u0);
            n.aheadEnd = ahead (NoteProp::endOut, &NoteEdit::endOut, n.autoU1, n.u1);
        }
    }
    if (mod->preview != nullptr && c->editsHash == takeEditsOf (mod->preview->stored.edits, span).hash())
        v->previewSerial = mod->previewSerial;
    else
        v->previewSerial = c->previewSerial;
    return finish();
}

bool NazoriDocumentController::getNoteRoom (const juce::ARAPlaybackRegion* which, int noteIndex, ui::EditNote& out)
{
    try
    {
        auto* r = findRegion (which);
        const auto c = r != nullptr ? r->shared->corrected.get() : nullptr;
        const auto* es = r != nullptr ? editStateOf (c.get(), *r) : nullptr;
        if (es == nullptr || noteIndex < 0 || noteIndex >= (int) es->notes.notes.size())
            return false;
        NoteRoom room;
        if (activeEngine().noteFreeRoom (es->plan, es->notes, es->edits, noteIndex, room) != Status::ok)
            return false;
        const auto& note = es->notes.notes[(size_t) noteIndex];
        out.u0 = room.onset;
        out.u1 = room.end;
        out.softBefore = note.softBefore;
        out.softAfter = note.softAfter;
        ui::setNoteRoom (out, room);
        return true;
    }
    catch (...)
    {
        return false;
    }
}

//==============================================================================
// the note editor, P2 (DESIGN_edit.md 2.3 F1-F9)

uint64_t NazoriDocumentController::maxMixEpoch() const
{
    uint64_t e = 0;
    for (const auto& [seq, x] : trackMixes)
        e = std::max (e, x.mix.epoch);
    if (auto* d = const_cast<NazoriDocumentController*> (this)->getDocument())
        for (auto* s : d->getAudioSources<NazoriAudioSource>())
            for (auto* m : s->getAudioModifications<NazoriAudioModification>())
                e = std::max (e, m->mix.epoch);
    return e;
}

/** A track's mix from its events when it is new here (or was just restored), then its events' from it: an event that comes from
    another track, or was made later, takes the mix of the track it is on. */
void NazoriDocumentController::propagateMixes (RoleTable& t)
{
    for (auto& s : t.seqs)
    {
        std::vector<NazoriAudioModification*> mods, shared;     // (a copy that is on another track too decides only where no other can)
        for (auto* r : s.seq->getPlaybackRegions<NazoriPlaybackRegion>())
            if (isActive (*r))
            {
                auto* m = r->getAudioModification<NazoriAudioModification>();
                auto& list = t.isShared (m) ? shared : mods;
                if (std::find (list.begin(), list.end(), m) == list.end())
                    list.push_back (m);
            }
        auto latest = [&] (bool restoredOnly)
        {
            const NazoriAudioModification* best = nullptr;
            for (const auto* list : { &mods, &shared })
                for (const auto* m : *list)
                    if (best == nullptr || m->mix.epoch > best->mix.epoch)
                        if (! restoredOnly || (m->mixRestored && (m->mix.epoch > 0 || ! m->mix.sameMix (TrackMix()))))
                            if (list == &mods || mods.empty())
                                best = m;
            return best;
        };
        // what a copy that is on several tracks has stored for this one: by its name (of two tracks of one name by their places)
        auto entryOf = [&s] (const NazoriAudioModification& m)
        {
            const NamedTrackMix* found = nullptr;
            for (const auto& x : m.restoredMixes)
                if (x.track == trackName (*s.seq) && (found == nullptr || x.order == (uint32_t) s.order))
                    found = &x;
            return found;
        };
        // a track of nothing but shared copies: its own mix
        auto named = [&] (bool restoredOnly)
        {
            const NamedTrackMix* found = nullptr;
            if (mods.empty())
                for (const auto* m : shared)
                    if (! restoredOnly || m->mixRestored)
                        if (const auto* x = entryOf (*m); x != nullptr && (found == nullptr || x->order == (uint32_t) s.order))
                            found = x;
            return found;
        };
        auto [it, isNew] = trackMixes.try_emplace (s.seq);
        if (isNew)
            it->second.id = ++lastTrackId;
        if (isNew || it->second.mix.epoch == 0)
        {
            if (const auto* x = named (! isNew))
                it->second.mix = x->mix;
            else if (const auto* m = latest (! isNew))
                it->second.mix = m->mix;
        }
        s.mix = it->second.mix;
        // found to sing a harmony when it was stored (until its events are compared again: settleKeys)
        for (const auto* list : { &mods, &shared })
            for (const auto* m : *list)
                if (m->mixRestored)
                    if (const auto* x = entryOf (*m); x != nullptr ? x->singsHarmony : m->singsHarmony && m->restoredMixes.empty())
                        harmonyTracks.insert (s.seq);
        for (auto* m : mods)
            if (m->mix != s.mix)
            {
                m->mix = s.mix;
                queueModificationNotify (m);
            }
    }
    if (auto* d = getDocument())
        for (auto* s : d->getAudioSources<NazoriAudioSource>())
            for (auto* m : s->getAudioModifications<NazoriAudioModification>())
            {
                m->mixRestored = false;
                m->restoredMixes.clear();
            }
}

TrackMix NazoriDocumentController::getTrackMix (const juce::ARARegionSequence* seq) const
{
    const auto it = trackMixes.find (seq);
    return it != trackMixes.end() ? it->second.mix : TrackMix();
}

void NazoriDocumentController::setTrackMix (juce::ARARegionSequence* seq, const TrackMix& wanted, const juce::String& label, int gesture)
{
    const auto it = trackMixes.find (seq);
    if (it == trackMixes.end())
        return;                                 // a track that no longer exists, or has no events
    const TrackMix before = it->second.mix;
    TrackMix after = wanted.clamped();
    if (after.sameMix (before))
        return;
    after.epoch = maxMixEpoch() + 1;
    it->second.mix = after;
    // (scheduleWork gives it to the track's own events; the ones shared with another track store it here)
    for (auto* r : seq->getPlaybackRegions<NazoriPlaybackRegion>())
        if (auto* m = r->getAudioModification<NazoriAudioModification>(); isActive (*r) && m->mix != after)
        {
            m->mix = after;
            queueModificationNotify (m);
        }
    if (gesture != 0 && redoSteps.empty() && ! undoSteps.empty() && undoSteps.back().mixTrack == it->second.id
        && undoSteps.back().gesture == gesture)
    {
        // the same drag goes on; back where it began it was no step
        auto& s = undoSteps.back();
        if (s.mixBefore.sameMix (after))
        {
            historyBytes -= std::min (historyBytes, s.bytes);
            undoSteps.pop_back();
        }
        else
            s.mixAfter = after;
    }
    else
    {
        EditStep step;
        step.label = label.isNotEmpty() ? label : juce::String::fromUTF8 ("트랙 믹스");
        step.mixTrack = it->second.id;
        step.mixBefore = before;
        step.mixAfter = after;
        step.gesture = gesture;
        pushHistory (std::move (step));
    }
    scheduleWork();
}

void NazoriDocumentController::takeSongKeys (std::shared_ptr<const SongKeys> keys)
{
    songKeys = std::move (keys);
    // (they lie on every modification, as the settings do: the song that is saved differs from the one the host has)
    if (auto* d = getDocument())
        for (auto* s : d->getAudioSources<NazoriAudioSource>())
            for (auto* m : s->getAudioModifications<NazoriAudioModification>())
                modsToNotifyData.insert (m);
    requestRebuild();
}

void NazoriDocumentController::setSongKeys (const std::vector<harmony::KeySpan>& wanted, const juce::String& label)
{
    takeKeysOfBounce();
    constexpr double inf = std::numeric_limits<double>::infinity();
    auto keys = std::make_shared<SongKeys> (songKeys != nullptr ? *songKeys : SongKeys());
    keys->map.spans.clear();
    for (auto s : wanted)
    {
        if (s.scale < 0 || s.scale > 11 || keys->map.spans.size() >= kMaxKeySpans)
            continue;
        auto& spans = keys->map.spans;
        s.t0 = spans.empty() ? -inf : std::round (s.t0 * 1000.0) / 1000.0;      // (as it is stored)
        s.t1 = inf;
        s.other = -1;
        s.margin = inf;
        if (! spans.empty())
        {
            if (! (s.t0 > spans.back().t0) || ! std::isfinite (s.t0))
                continue;                       // (not after the one before it)
            if (spans.back().scale == s.scale && spans.back().minor == s.minor)
                continue;                       // the same key goes on
            spans.back().t1 = s.t0;
        }
        spans.push_back (s);
    }
    if (keys->map.spans.empty())
        return;
    keys->map.evidence = std::numeric_limits<double>::max();
    keys->map = keys->map.rounded();            // known for certain
    keys->byHand = true;
    if (songKeys != nullptr && songKeys->byHand && songKeys->map == keys->map)
        return;
    keys->epoch = (songKeys != nullptr ? songKeys->epoch : 0) + 1;
    EditStep step;
    step.label = label.isNotEmpty() ? label : juce::String::fromUTF8 ("곡의 조");
    step.keysBefore = songKeys;
    step.keysAfter = keys;
    pushHistory (std::move (step));
    takeSongKeys (std::move (keys));
    scheduleWork();
}

void NazoriDocumentController::findSongKeys()
{
    takeKeysOfBounce();
    if (songKeys == nullptr || ! songKeys->byHand)
        return;
    auto keys = std::make_shared<SongKeys> (*songKeys);
    keys->byHand = false;
    keys->epoch = songKeys->epoch + 1;
    EditStep step;
    step.label = juce::String::fromUTF8 ("곡의 조 자동으로");
    step.keysBefore = songKeys;
    step.keysAfter = keys;
    pushHistory (std::move (step));
    keysFrom = 0;
    takeSongKeys (std::move (keys));
    scheduleWork();
}

std::optional<NazoriDocumentController::KeysFound> NazoriDocumentController::lookForKeys (const RoleTable& t)
{
    // of takes that begin together the one that sings the most comes first (oneVoice prefers it), then by what they sing: the takes'
    // keys are other ones each time the song is opened
    struct Placed
    {
        double start = 0.0;
        uint64_t key = 0;
        std::shared_ptr<const std::vector<harmony::KeyNote>> notes;
        double sung = 0.0;
        uint64_t content = 0;

        Placed (double at, uint64_t k, std::shared_ptr<const std::vector<harmony::KeyNote>> v) : start (at), key (k), notes (std::move (v))
        {
            Hash64 h;
            for (const auto& n : *notes)
            {
                sung += n.t1 - n.t0;
                h.add (n.t0).add (n.t1).add (n.cents);
            }
            content = h.get();
        }
        bool operator< (const Placed& o) const noexcept
        {
            return std::tie (start, o.sung, content, key) < std::tie (o.start, sung, o.content, o.key);
        }
    };
    std::vector<Placed> lead, voices;
    KeysFound found { t.keys, t.keysFrom, {} };
    bool other = false;
    for (const auto& s : t.seqs)
    {
        if (s.resolved != Role::target)
            continue;
        double harmony = 0.0, twice = 0.0;
        for (auto* r : s.seq->getPlaybackRegions<NazoriPlaybackRegion>())
        {
            if (! isActive (*r))
                continue;
            const auto c = r->shared->corrected.get();
            if (c == nullptr || c->hash != r->shared->wantedCorrected.load())
                continue;                       // (no correction can be made of it)
            if (c->referenceNotes != nullptr)
                lead.push_back ({ c->referenceSongStart, c->referenceKey, c->referenceNotes });
            if (c->harmony == nullptr)
                continue;
            if (c->targetNotes != nullptr)
                voices.push_back ({ c->songStart, c->targetKey, c->targetNotes });
            if (c->referenceKey != 0)
            {
                harmony += c->harmony->harmonySeconds;
                twice += c->harmony->doubleSeconds;
            }
        }
        // one that sings a harmony wherever it is known; it stays one until it is a double for the most part
        const bool is = s.harmony ? harmony >= 2.0 && harmony >= twice : harmony >= 4.0 && harmony >= 3.0 * twice;
        if (is)
            found.tracks.insert (s.seq);
        other = other || is != s.harmony;
    }
    if (lead.empty() && voices.empty())
        return other ? std::make_optional (std::move (found)) : std::nullopt;
    Hash64 from;
    for (auto* list : { &lead, &voices })
    {
        std::sort (list->begin(), list->end());
        list->erase (std::unique (list->begin(), list->end(), [] (const Placed& a, const Placed& b)
                                  { return a.start == b.start && a.key == b.key; }), list->end());
        from.add ((uint64_t) list->size());
        for (const auto& p : *list)
            from.add ((int64_t) std::llround (p.start * 1000.0)).add (p.key);
    }
    if (from.get() == t.keysFrom)
        return other ? std::make_optional (std::move (found)) : std::nullopt;
    found.from = from.get();
    std::vector<std::vector<harmony::KeyNote>> takes;
    for (const auto* list : { &lead, &voices })
        for (const auto& p : *list)
        {
            takes.push_back (*p.notes);
            for (auto& n : takes.back())
            {
                n.t0 += p.start;
                n.t1 += p.start;
            }
        }
    harmony::KeyMap map;
    harmony::findKeys (harmony::oneVoice (takes), map);
    map = map.rounded();
    if (map.evidence < kLeastMusic)
        map = harmony::KeyMap();
    auto keys = std::make_shared<SongKeys> (t.keys != nullptr ? *t.keys : SongKeys());
    if (keys->byHand)                           // (the tuning is always found)
    {
        if (! map.empty() && std::fabs (keys->map.tuningCents - map.tuningCents) > 4.0)
            keys->map.tuningCents = map.tuningCents;
    }
    else if (! harmony::sameKeys (keys->map, map))
        keys->map = std::move (map);
    if (t.keys == nullptr ? ! keys->map.empty() : *keys != *t.keys)
        found.keys = std::move (keys);
    return found;
}

void NazoriDocumentController::takeKeysFound (KeysFound f)
{
    keysFrom = f.from;
    if (f.tracks != harmonyTracks)
    {
        harmonyTracks = std::move (f.tracks);
        requestRebuild();
    }
    if (f.keys != songKeys)
        takeSongKeys (std::move (f.keys));
}

bool NazoriDocumentController::replaceKeys (const std::shared_ptr<const RoleTable>& t, const KeysFound& f, bool byBounce)
{
    auto with = std::make_shared<RoleTable> (*t);
    with->setKeys (f.keys, f.from, f.tracks);
    with->serial = RoleTable::newSerial();
    const std::lock_guard<std::mutex> l (rolesMutex);
    if (roles != t)
        return false;
    if (byBounce)
        keysOfBounce = KeysOfBounce { keysOfBounce.has_value() ? keysOfBounce->before : t->keys, f };
    roles = std::move (with);
    return true;
}

void NazoriDocumentController::takeKeysOfBounce()
{
    std::optional<KeysOfBounce> k;
    {
        const std::lock_guard<std::mutex> l (rolesMutex);
        k.swap (keysOfBounce);
    }
    if (k.has_value() && k->before == songKeys)         // (else they were set by hand since: they are looked for again)
        takeKeysFound (std::move (k->found));
}

void NazoriDocumentController::settleKeys (const std::shared_ptr<const RoleTable>& t, bool busy)
{
    if (busy)
        return;
    if (auto found = lookForKeys (*t))
        if (replaceKeys (t, *found, false))             // (not when a bounce was quicker: what it found is taken first)
            takeKeysFound (std::move (*found));
}

uint64_t NazoriDocumentController::maxScaleEpoch() const
{
    uint64_t e = 0;
    if (auto* d = const_cast<NazoriDocumentController*> (this)->getDocument())
        for (auto* s : d->getAudioSources<NazoriAudioSource>())
            for (auto* m : s->getAudioModifications<NazoriAudioModification>())
                e = std::max (e, m->edits->scale.epoch);
    return e;
}

void NazoriDocumentController::propagateScales (const RoleTable& t)
{
    for (const auto& s : t.seqs)
    {
        // the scale set last on any of the track's events (modifications shared with another track neither decide nor
        // take it: as roles, a copy on another track does not drag this track's state along). An event that has just come
        // (moved or pasted here) decides only where none of the others has a scale
        const uint64_t id = trackRoleOf (s.seq).id;
        std::vector<std::pair<NazoriAudioModification*, bool>> mods;        // and whether it was here before
        for (auto* r : s.seq->getPlaybackRegions<NazoriPlaybackRegion>())
        {
            auto* m = r->getAudioModification<NazoriAudioModification>();
            if (! isActive (*r) || t.isShared (m))
                continue;
            auto it = std::find_if (mods.begin(), mods.end(), [m] (const auto& x) { return x.first == m; });
            if (it == mods.end())
                it = mods.insert (mods.end(), { m, false });
            it->second = it->second || r->lastTrack == id;
        }
        NoteGridScale winner;
        for (const bool before : { true, false })
            if (winner.epoch == 0)
                for (const auto& x : mods)
                    if (x.second == before && x.first->edits->scale.epoch > winner.epoch)
                        winner = x.first->edits->scale;
        if (winner.epoch == 0)
            continue;
        for (const auto& x : mods)
            if (auto* m = x.first; m->edits->scale != winner)
            {
                auto e = std::make_shared<ModificationEdits> (*m->edits);
                e->scale = winner;
                m->edits = e;
                if (m->preview == nullptr)
                    m->shared->setEffective (std::move (e), 0);
                modsToNotifyData.insert (m);       // stored state changed, nothing that plays
                viewCaches.clear();
            }
    }
}

ui::EditAnswer NazoriDocumentController::setScaleOfTrack (NazoriPlaybackRegion& r, const ui::EditScale& scale,
                                                          const juce::String& label)
{
    auto table = currentRoles();
    auto* seq = r.getRegionSequence();
    if (table == nullptr || seq == nullptr || table->find (seq) == nullptr)
        return ui::EditAnswer::refused;
    const NoteGridScale stored = toStoredScale (scale, maxScaleEpoch() + 1);
    std::vector<NazoriAudioModification*> mods;
    bool differs = false;
    for (auto* x : seq->getPlaybackRegions<NazoriPlaybackRegion>())
    {
        auto* m = x->getAudioModification<NazoriAudioModification>();
        if (! isActive (*x) || std::find (mods.begin(), mods.end(), m) != mods.end())
            continue;
        mods.push_back (m);
        differs = differs || ! m->edits->scale.sameScale (stored);
    }
    if (! differs)
        return ui::EditAnswer::unchanged;       // the track has this scale already
    EditStep step;
    step.label = label.isNotEmpty() ? label : juce::String::fromUTF8 ("스케일");
    for (auto* m : mods)
    {
        auto after = std::make_shared<ModificationEdits> (*m->edits);
        after->scale = stored;
        step.changes.push_back ({ m->shared->uid, m->edits, after });
        m->edits = after;
        if (m->preview == nullptr)
            m->shared->setEffective (std::move (after), 0);
        modsToNotifyData.insert (m);
    }
    viewCaches.clear();
    pushHistory (std::move (step));
    return ui::EditAnswer::applied;
}

uint32_t NazoriDocumentController::getEditFeatures() const noexcept
{
    // the real engine takes every P2 part (what its core/edit does not compose yet is stored and kept); the stub none
    return activeEngine().isStub ? 0u : ui::feature::all;
}

bool NazoriDocumentController::getAttackRange (const juce::ARAPlaybackRegion* which, int noteIndex, ui::EditNote& out)
{
    try
    {
        auto* r = findRegion (which);
        const auto c = r != nullptr ? r->shared->corrected.get() : nullptr;
        const auto* es = r != nullptr ? editStateOf (c.get(), *r) : nullptr;
        if (es == nullptr || noteIndex < 0 || noteIndex >= (int) es->notes.notes.size())
            return false;
        AttackRange ar;
        if (activeEngine().attackRange (es->plan, es->notes, es->edits, noteIndex, ar) != Status::ok)
            return false;
        setAttackRange (out, ar);
        return true;
    }
    catch (...)
    {
        return false;
    }
}

bool NazoriDocumentController::suggestScale (const juce::ARAPlaybackRegion* which)
{
    try
    {
        auto* r = findRegion (which);
        const auto c = r != nullptr ? r->shared->corrected.get() : nullptr;
        const auto* es = r != nullptr ? editStateOf (c.get(), *r) : nullptr;
        if (es == nullptr || c->base == nullptr)
            return false;
        // 기준에서 찾기 (F5): the key of the reference's notes under the event (its ghosts, weighted by their stability);
        // without a reference, of the take's own notes (their recorded centres weighted by duration)
        KeySuggestion out;
        bool found = false;
        if (c->manualOnly || c->base->noReference)
        {
            std::vector<double> centres, weights;
            for (const auto& n : es->notes.notes)
                if (std::isfinite (n.centre) && n.t1 > n.t0)
                {
                    centres.push_back (n.centre);
                    weights.push_back (n.t1 - n.t0);
                }
            found = ! centres.empty() && edit::suggestKey (centres.data(), weights.data(), centres.size(), out);
        }
        else
            found = activeEngine().suggestKey (c->base->referenceAnalysis, c->base->referenceOctaveSpans, es->ghosts, out)
                        == Status::ok;
        Suggestions s;
        s.baseHash = c->baseHash;
        if (found && ! out.ranking.empty())
            for (const auto& k : out.top)
            {
                if (! std::isfinite (k.score))
                    continue;
                ui::KeySuggestion u;
                u.scale.type = k.mode == 0 ? ui::EditScale::Type::major : ui::EditScale::Type::naturalMinor;
                u.scale.key = ((k.tonic % 12) + 12) % 12;
                u.scale.tuningCents = std::isfinite (out.tuningCents) ? juce::jlimit (-50.0, 50.0, out.tuningCents) : 0.0;
                u.score = k.score;
                s.list.push_back (u);
            }
        suggestions[r] = std::move (s);
        ++suggestionsVersion;
        return ! suggestions[r].list.empty();
    }
    catch (...)
    {
        return false;
    }
}

ui::EditScale NazoriDocumentController::getTrackScale (const juce::ARAPlaybackRegion* which) const
{
    auto* r = findRegion (which);
    return r != nullptr ? toUiScale (r->getAudioModification<NazoriAudioModification>()->edits->scale) : ui::EditScale();
}

bool NazoriDocumentController::setTrackScale (const juce::ARAPlaybackRegion* which, const ui::EditScale& scale,
                                              const juce::String& label)
{
    try
    {
        auto* r = findRegion (which);
        return r != nullptr && setScaleOfTrack (*r, scale, label) == ui::EditAnswer::applied;
    }
    catch (...)
    {
        return false;
    }
}

void NazoriDocumentController::setTrackView (bool on)
{
    // (F8) on: every event of the editor's track keeps its layers (and a target without a reference is analysed) so
    // its notes can be shown and edited; scheduleWork finds the track
    if (trackViewOn.exchange (on) != on)
    {
        viewCaches.clear();
        scheduleWork();
    }
}

std::vector<std::shared_ptr<const ui::EditView>> NazoriDocumentController::getTrackEditViews (const juce::ARAPlaybackRegion* which)
{
    std::vector<std::shared_ptr<const ui::EditView>> out;
    try
    {
        auto* r = findRegion (which);
        auto* seq = r != nullptr ? r->getRegionSequence() : nullptr;
        if (seq == nullptr)
            return out;
        const auto events = eventsInOrder (seq);
        for (size_t i = 0; i < events.size(); ++i)
            if (auto v = buildEditView (*events[i], std::make_pair ((int) i, (int) events.size())))
                out.push_back (std::move (v));
    }
    catch (...)
    {
        out.clear();
    }
    return out;
}

void NazoriDocumentController::addPlaybackRate (double rate)
{
    if (! (rate > 0.0))
        return;
    bool added = false;
    {
        const std::lock_guard<std::mutex> l (ratesMutex);
        added = ratesInUse[rate]++ == 0;
    }
    if (added)
        requestRebuild();
}

void NazoriDocumentController::removePlaybackRate (double rate)
{
    const std::lock_guard<std::mutex> l (ratesMutex);
    const auto it = ratesInUse.find (rate);
    if (it != ratesInUse.end() && --it->second <= 0)
        ratesInUse.erase (it);
}

void NazoriDocumentController::queueModificationNotify (NazoriAudioModification* m)
{
    if (m != nullptr)
        modsToNotify.insert (m);
}

std::vector<AnalysisItem> NazoriDocumentController::archiveItemsFor (const NazoriAudioModification& m) const
{
    // per target event the analyses of its current takes (the render made from them; the parameters change none),
    // without duplicates; an event of the reference stores its own only when it has edits (its windows are stored with the
    // targets that use them)
    std::vector<AnalysisItem> items;
    std::set<std::pair<int, uint64_t>> seen;
    // in the undo history (its renders are dropped): what it had when it was restored, if anything
    bool pending = m.isDeactivatedForUndoHistory() || m.getAudioSource() == nullptr
                   || m.getAudioSource()->isDeactivatedForUndoHistory();
    for (auto* r : m.getPlaybackRegions<NazoriPlaybackRegion>())
    {
        if (! isActive (*r) || ! r->shared->correctionWanted.load())
            continue;
        const auto& sh = *r->shared;
        const uint64_t tk = sh.wantedTargetKey.load(), rk = sh.wantedReferenceKey.load();
        const auto c = sh.corrected.get();
        if (tk == 0 || c == nullptr || c->targetKey != tk || c->referenceKey != rk)
        {
            pending = true;             // not worked on yet (loading, waiting for audio, no reference under it)
            continue;
        }
        if (c->archiveItems != nullptr)
            for (const auto& it : *c->archiveItems)
                if (seen.insert ({ (int) it.kind, it.takeHash }).second)
                    items.push_back (it);
    }
    // while an event is still being worked on, the analyses the song had stay as they were (a save in between keeps
    // them; once its jobs are done the bundle is theirs)
    if (pending && m.restoredItems != nullptr && ! m.restoredItems->empty())
        return *m.restoredItems;
    // in a fixed order (kind, take hash), not the order of the modification's regions (which can change after a
    // reload or an undo): the same analyses give the same bundle bytes and hash
    std::sort (items.begin(), items.end(), [] (const AnalysisItem& x, const AnalysisItem& y)
    {
        return x.kind != y.kind ? (int) x.kind < (int) y.kind : x.takeHash < y.takeHash;
    });
    return items;
}

void NazoriDocumentController::noteRenderBlockStart (bool realtime) noexcept
{
    if (realtime)
        return;
    // a bounce = non-real-time blocks with less than a second between the end of one and the start of the next
    // (the work a block does itself does not count); a new bounce clears the warning of the last one
    const double now = juce::Time::getMillisecondCounterHiRes();
    if (nonRealtimeBlocks.fetch_add (1) == 0 && now - lastNonRealtimeMs.load() > 1000.0)
        bounceIncomplete.store (false);
}

void NazoriDocumentController::noteRenderBlockEnd (bool realtime, bool incomplete) noexcept
{
    if (realtime)
        return;
    if (incomplete)
        bounceIncomplete.store (true);
    lastNonRealtimeMs.store (juce::Time::getMillisecondCounterHiRes());
    nonRealtimeBlocks.fetch_sub (1);
}

//==============================================================================
// specs (graph -> plain data); message thread, or a bounce thread inside the edit gate

bool NazoriDocumentController::shownInEditor (const NazoriPlaybackRegion& r) const noexcept
{
    return static_cast<const juce::ARAPlaybackRegion*> (&r) == editorEvent.load()
           || (r.getRegionSequence() != nullptr && r.getRegionSequence() == editorTrackSeq.load());
}

NazoriDocumentController::Built NazoriDocumentController::buildCorrectSpec (NazoriPlaybackRegion& r, const RoleTable& t,
                                                                            CorrectSpec& spec, bool attachCaches)
{
    spec = CorrectSpec();
    auto* src = r.getAudioModification()->getAudioSource<NazoriAudioSource>();
    auto* mod = r.getAudioModification<NazoriAudioModification>();
    const Params p = t.mixOf (r.getRegionSequence()).applyTo (getParams());
    const double F = src->getSampleRate();
    const int64_t total = src->getSampleCount();
    const double startPB = r.getStartInPlaybackTime(), durPB = r.getDurationInPlaybackTime();
    int64_t ms = 0, me = 0;
    regionSamples (r, ms, me);
    const auto margin = (int64_t) std::ceil (kWindowMarginSeconds * F);

    // the target take = the event from the raster step it starts in (pipeline.correct's tgt_audio); beyond it: context
    if (! (F > 0.0))
        return Built::noReference;
    const auto take = takeSamplesOf (r, F, total);
    if (take.empty())
        return Built::noReference;
    spec.F = F;
    spec.a = take.a;
    spec.start = take.start;
    spec.b = take.b;
    const auto context = (int64_t) std::ceil (kContextSeconds * F);
    spec.ctxA = std::max<int64_t> (0, spec.a - context);
    spec.ctxB = std::min<int64_t> (total, spec.b + context);
    spec.songA = samplePos (startPB, F) + (spec.a - ms);
    spec.windowSongStart = (double) spec.songA / F;
    spec.eventSongStart = (double) (spec.songA + (spec.start - spec.a)) / F;
    spec.keepLayers = shownInEditor (r);
    spec.ofReference = t.roleOf (r.getRegionSequence()) != Role::target;
    {
        // the note editor (DESIGN_edit.md 5.2): the modification's edits over the take, in take time (read through
        // ModificationShared: a bounce thread builds specs too)
        const auto eff = mod->shared->effective();
        spec.edits = takeEditsOf (eff.edits->stored.edits, spanOf (take, F));
        spec.editsHash = spec.edits.hash();
        spec.revision = eff.edits->stored.revision;
        spec.previewSerial = eff.previewSerial;
        spec.modification = mod->shared;
    }
    if (spec.ofReference || t.reference == nullptr)
        return buildManualSpec (r, t, spec, attachCaches);
    // the reference window: the take +- margin in song time, at the target's rate (zeros where no reference plays)
    spec.refSongA = spec.songA - margin;
    spec.refLen = (spec.b - spec.a) + 2 * margin;
    spec.refWindowSongStart = (double) spec.refSongA / F;
    spec.offsetSeconds = (double) (spec.songA - spec.refSongA) / F;
    const double windowEnd = spec.refWindowSongStart + (double) spec.refLen / F;

    for (auto* rr : t.reference->getPlaybackRegions<NazoriPlaybackRegion>())
    {
        if (! isActive (*rr))
            continue;
        const auto range = rr->getTimeRange();
        if (range.getEnd() <= spec.refWindowSongStart || range.getStart() >= windowEnd)
            continue;
        auto* rsrc = rr->getAudioModification()->getAudioSource<NazoriAudioSource>();
        CorrectSpec::Ref ref;
        ref.source = rsrc->shared;
        ref.contentId = rsrc->shared->contentId();
        ref.startPB = rr->getStartInPlaybackTime();
        ref.durPB = rr->getDurationInPlaybackTime();
        ref.startMod = rr->getStartInAudioModificationTime();
        const int64_t pad = Resampler::support (rsrc->getSampleRate(), F) + 4;
        int64_t rms = 0, rme = 0;
        regionSamples (*rr, rms, rme);
        ref.needA = std::max<int64_t> (0, rms - pad);
        ref.needB = std::min<int64_t> (rsrc->getSampleCount(), rme + pad);
        // its own edits (committed ones: a drag there is followed when it ends). Notes that are only split or joined move nothing
        const auto edited = rr->getAudioModification<NazoriAudioModification>()->shared->committed();
        if (const double Fr = rsrc->getSampleRate(); ! edited->stored.edits.empty() && Fr > 0.0)
        {
            const auto rt = takeSamplesOf (*rr, Fr, rsrc->getSampleCount());
            CorrectSpec::EditedRef er;
            er.edits = takeEditsOf (edited->stored.edits, spanOf (rt, Fr));
            if (! rt.empty() && ! (er.edits.automaticPart() == er.edits))
            {
                const auto ctx = (int64_t) std::ceil (kContextSeconds * Fr);
                er.source = rsrc->shared;
                er.F = Fr;
                er.a = rt.a;
                er.b = rt.b;
                er.ctxA = std::max<int64_t> (0, rt.a - ctx);
                er.ctxB = std::min<int64_t> (rsrc->getSampleCount(), rt.b + ctx);
                er.windowStart = (double) (samplePos (ref.startPB, Fr) + (rt.a - rms)) / Fr - spec.refWindowSongStart;
                er.gain = rr->getAudioModification() != r.getAudioModification();      // (a shared copy: one set of edits)
                er.targetKey = takeKey (ref.contentId, er.a, er.b, Fr);
                Hash64 ek;
                er.key = ek.add (std::string ("reference plan")).add (er.targetKey).add (er.edits.hash()).add (manualParams (p)).get();
                spec.editedRefs.push_back (std::move (er));
            }
        }
        spec.refs.push_back (std::move (ref));
    }
    std::sort (spec.editedRefs.begin(), spec.editedRefs.end(), [] (const auto& x, const auto& y)
    {
        return x.windowStart != y.windowStart ? x.windowStart < y.windowStart : x.key < y.key;
    });
    if (spec.refs.empty())
        return buildManualSpec (r, t, spec, attachCaches);

    spec.doc = doc;
    spec.region = r.shared;
    spec.source = src->shared;
    spec.params = p;
    spec.holdHead = ! goesOnBeyond (r, true, t.reference, &spec.edgesOpen);
    spec.holdTail = ! goesOnBeyond (r, false, t.reference, &spec.edgesOpen);

    const std::string version (activeEngine().version());
    const uint64_t contentT = src->shared->contentId();
    spec.targetKey = takeKey (contentT, spec.a, spec.b, F);
    Hash64 rf;
    // the audio of the window: what plays where IN it (as makeCorrectTicket renders it), not where the window lies in the
    // song, so events moved together keep their analysis
    rf.add (std::string ("reference")).add (version).add (F).add (spec.refLen);
    struct Piece { uint64_t content; int64_t n0, n1, from; };      // window samples [n0, n1) play source samples from 'from' on
    std::vector<Piece> pieces;
    std::vector<SampleRange> playing;           // the window samples a reference event plays, of every event
    for (const auto& ref : spec.refs)
    {
        const double Fr = ref.source->sampleRate.load();
        int64_t n0 = 0, n1 = 0;
        if (Fr == F)
        {
            const int64_t rsR = samplePos (ref.startPB, F), reR = samplePos (ref.startPB + ref.durPB, F);
            const int64_t msR = samplePos (ref.startMod, F), meR = samplePos (ref.startMod + ref.durPB, F);
            const int64_t end = std::min (reR, rsR + (meR - msR)) - spec.refSongA;
            // only the samples inside the window: a split or a longer reference event plays the same ones
            n0 = std::max<int64_t> (0, rsR - spec.refSongA);
            n1 = std::min (spec.refLen, end);
            if (n1 > n0)
                pieces.push_back ({ ref.contentId, n0, n1, spec.refSongA + n0 - rsR + msR });
        }
        else
        {
            convertedPiece (ref.startPB, ref.durPB, spec.refWindowSongStart, F, spec.refLen, n0, n1);
            rf.add (ref.contentId).add (Fr).add ((int64_t) std::llround ((ref.startPB - spec.refWindowSongStart) * 1.0e9))
              .add (ref.durPB).add (ref.startMod);
        }
        if (n1 > n0)
            playing.push_back ({ n0, n1 });
    }
    // in target time, sorted; events that touch or overlap are one span
    std::sort (playing.begin(), playing.end());
    const int64_t before = spec.songA - spec.refSongA;
    for (size_t i = 0; i < playing.size();)
    {
        const int64_t n0 = playing[i].first;
        int64_t n1 = playing[i].second;
        for (++i; i < playing.size() && playing[i].first <= n1; ++i)
            n1 = std::max (n1, playing[i].second);
        spec.referenceExtent.spans.push_back ({ (double) (n0 - before) / F, (double) (n1 - before) / F });
    }
    // an event split in two plays the same samples: pieces that continue each other are one (only when none overlap: a
    // sum of floats depends on the order)
    auto sorted = pieces;
    std::sort (sorted.begin(), sorted.end(), [] (const Piece& x, const Piece& y) { return x.n0 < y.n0; });
    bool overlap = false;
    for (size_t i = 1; i < sorted.size(); ++i)
        overlap = overlap || sorted[i].n0 < sorted[i - 1].n1;
    if (! overlap)
    {
        pieces.clear();
        for (const auto& x : sorted)
            if (! pieces.empty() && pieces.back().content == x.content && pieces.back().n1 == x.n0
                && pieces.back().from + (x.n0 - pieces.back().n0) == x.from)
                pieces.back().n1 = x.n1;
            else
                pieces.push_back (x);
    }
    for (const auto& x : pieces)
        rf.add (x.content).add (x.n0).add (x.n1).add (x.from);
    spec.referenceKey = rf.get();
    Hash64 h;
    h.add (std::string ("correct")).add (spec.targetKey).add (spec.referenceKey).add (spec.refSongA).add (spec.start)
     .add ((int64_t) ((spec.holdHead ? 1 : 0) + (spec.holdTail ? 2 : 0))).add (spec.params);
    addHarmony (r, t, spec, h);
    Hash64 pl;
    pl.add (std::string ("placement")).add (contentT).add (startPB).add (durPB).add (ms).add (me).add (F);
    spec.placementKey = pl.get();

    if (! attachCaches)
        return Built::ok;
    auto need = [&spec] (const std::shared_ptr<SourceShared>& s, int64_t a, int64_t b) -> std::shared_ptr<const SourceCache>
    {
        if (auto held = s->cache.get(); held != nullptr && held->generation == s->generation.load())
            if (auto c = held->part (a, b))
                return c;
        spec.missing.push_back ({ s, a, b });
        const auto st = (SourceShared::ReadStatus) s->readStatus.load();
        if (st != SourceShared::ReadStatus::ok)
        {
            spec.givenUp = true;
            spec.tooLong = spec.tooLong || st == SourceShared::ReadStatus::tooLong;
        }
        return nullptr;
    };
    spec.target = need (spec.source, spec.ctxA, spec.ctxB);
    for (auto& ref : spec.refs)
        ref.cache = need (ref.source, ref.needA, ref.needB);
    for (auto& er : spec.editedRefs)
        er.cache = need (er.source, er.ctxA, er.ctxB);
    return spec.missing.empty() ? Built::ok : Built::waitingAudio;
}

void NazoriDocumentController::addHarmony (const NazoriPlaybackRegion& r, const RoleTable& t, CorrectSpec& spec,
                                           const Hash64& inputs) const
{
    auto finish = [&spec] (Hash64 h, CorrectSpec::Hashes& out)
    {
        out.followKey = spec.noReference ? 0 : h.get();
        for (const auto& er : spec.editedRefs)
            h.add (std::string (er.gain ? "edited" : "edited, its own gain")).add (er.key).add ((int64_t) std::llround (er.windowStart * 1.0e9));
        out.baseHash = h.get();
        out.hash = editedHash (out.baseHash, spec.editsHash);
    };
    Hash64 h = inputs;
    const auto* track = t.find (r.getRegionSequence());
    if (track != nullptr && ! spec.ofReference && (! spec.noReference || spec.alone))
        spec.harmony.mode = track->mix.harmony;
    if (spec.harmony.mode != harmony::Mode::off)
        h.add (std::string ("harmony")).add ((int64_t) spec.harmony.mode);
    CorrectSpec::Hashes plain;
    finish (h, plain);
    spec.withKeys = plain;
    spec.plainHash = plain.hash;
    if (spec.harmony.mode != harmony::Mode::off)
    {
        spec.keyedId = Hash64().add (spec.targetKey).add (spec.referenceKey).add ((int64_t) spec.harmony.mode).get();
        Hash64 k = h;
        if (t.keys != nullptr && ! t.keys->map.empty())
        {
            // the keys around it, in its own time: takes that lie the same in the same keys are corrected the same
            const auto map = t.keys->map.window (spec.windowSongStart, spec.windowSongStart + (double) (spec.b - spec.a) / spec.F,
                                                 kWindowMarginSeconds);
            k.add (std::string ("keys")).add (map.tuningCents).add (map.evidence);
            for (const auto& s : map.spans)
                k.add (s.t0).add ((int64_t) (s.scale + (s.minor ? 100 : 0))).add ((int64_t) s.other).add (s.margin);
            spec.harmony.keys = std::make_shared<const harmony::KeyMap> (map);
        }
        if (track->harmony)
        {
            spec.harmony.prior = kHarmonyPrior;
            k.add (std::string ("a harmony track"));
        }
        finish (k, spec.withKeys);
    }
    // (on a track that sings a harmony any line may be one: every take of it is decided with that in mind)
    const auto& now = spec.keyedId != 0 && (track->harmony || doc->keyed.contains (spec.keyedId)) ? spec.withKeys : plain;
    spec.followKey = now.followKey;
    spec.baseHash = now.baseHash;
    spec.hash = now.hash;
}

NazoriDocumentController::Built NazoriDocumentController::buildManualSpec (NazoriPlaybackRegion& r, const RoleTable& t,
                                                                           CorrectSpec& spec, bool attachCaches)
{
    // DESIGN_edit.md 3.5, 7.9: a target with no reference under it, and an event of the reference track, is analysed alone
    // when its edits need rendering or the note editor shows it; its automatic layer is the identity, every manual edit
    // applies. A harmony voice is corrected there too, in the keys of the song
    const auto* track = t.find (r.getRegionSequence());
    spec.alone = track != nullptr && track->correctedAlone() && ! activeEngine().isStub;
    if (spec.edits.empty() && ! spec.keepLayers && ! spec.alone)
        return Built::noReference;
    auto* src = r.getAudioModification()->getAudioSource<NazoriAudioSource>();
    const Params p = spec.alone ? track->mix.applyTo (getParams()) : manualParams (getParams());
    const double F = spec.F;
    int64_t ms = 0, me = 0;
    regionSamples (r, ms, me);
    spec.noReference = true;
    spec.refs.clear();
    spec.editedRefs.clear();
    spec.referenceExtent = {};
    spec.refSongA = spec.refLen = 0;
    spec.refWindowSongStart = spec.offsetSeconds = 0.0;
    spec.doc = doc;
    spec.region = r.shared;
    spec.source = src->shared;
    spec.params = p;
    const uint64_t contentT = src->shared->contentId();
    spec.targetKey = takeKey (contentT, spec.a, spec.b, F);     // (as with a reference: the analysis of the take is shared)
    spec.referenceKey = 0;
    Hash64 h;
    // (where the event lies in the song is in it, as for one with a reference: its render's copies for other playback rates and
    // its curves have their place there)
    h.add (std::string ("manual")).add (spec.targetKey).add (spec.start).add (spec.songA).add (spec.params);
    addHarmony (r, t, spec, h);
    Hash64 pl;
    pl.add (std::string ("placement")).add (contentT).add (r.getStartInPlaybackTime()).add (r.getDurationInPlaybackTime())
      .add (ms).add (me).add (F);
    spec.placementKey = pl.get();
    if (! attachCaches)
        return Built::ok;
    if (auto held = spec.source->cache.get(); held != nullptr && held->generation == spec.source->generation.load())
        if (auto c = held->part (spec.ctxA, spec.ctxB))
        {
            spec.target = std::move (c);
            return Built::ok;
        }
    spec.missing.push_back ({ spec.source, spec.ctxA, spec.ctxB });
    const auto st = (SourceShared::ReadStatus) spec.source->readStatus.load();
    if (st != SourceShared::ReadStatus::ok)
    {
        spec.givenUp = true;
        spec.tooLong = st == SourceShared::ReadStatus::tooLong;
    }
    return Built::waitingAudio;
}

bool NazoriDocumentController::buildPassSpec (NazoriPlaybackRegion& r, double R, PassSpec& spec)
{
    auto* src = r.getAudioModification()->getAudioSource<NazoriAudioSource>();
    const double F = src->getSampleRate();
    if (! (R > 0.0))
        return false;
    spec = PassSpec();
    spec.doc = doc;
    spec.region = r.shared;
    spec.startPB = r.getStartInPlaybackTime();
    spec.durPB = r.getDurationInPlaybackTime();
    spec.startMod = r.getStartInAudioModificationTime();
    spec.playbackRate = R;
    spec.key = passCopyKey (src->shared->contentId(), R, spec.startPB, spec.durPB, spec.startMod);
    const auto held = src->shared->cache.get();
    int64_t ms = 0, me = 0;
    regionSamples (r, ms, me);
    const int64_t pad = Resampler::support (F, R) + 4;
    if (held == nullptr || held->generation != src->shared->generation.load())
        return false;
    spec.cache = held->part (ms - pad, me + pad);
    return spec.cache != nullptr;
}

bool NazoriDocumentController::buildCopySpec (NazoriPlaybackRegion& r, std::shared_ptr<const CorrectedRender> base,
                                              double R, CopySpec& spec)
{
    if (base == nullptr || base->identity || base->audio.empty() || ! (R > 0.0))
        return false;
    const Params p = getParams();
    const double startPB = r.getStartInPlaybackTime(), endPB = r.getEndInPlaybackTime();
    spec = CopySpec();
    spec.doc = doc;
    spec.region = r.shared;
    spec.rate = R;
    spec.start = samplePos (startPB - p.maxShiftSeconds(), R);
    spec.len = samplePos (endPB + p.maxShiftSeconds(), R) - spec.start;
    spec.key = correctedCopyKey (base->hash, R);
    spec.base = std::move (base);
    return spec.len > 0;
}

//==============================================================================
// jobs (workers, or a bounce thread): plain data in, snapshots out; never an ARA object

namespace
{
    /** Engine progress -> the region's state and progress, the source's host progress; cancellation from the ticket. */
    class JobProgress final : public Progress
    {
    public:
        JobProgress (JobTicket& t, RegionShared& r, SourceShared& s, uint64_t h, bool q = false)
            : ticket (t), region (r), source (s), hash (h), quiet (q) {}

        void report (Stage stage, double f) noexcept override
        {
            static constexpr double from[] = { 0.0, 0.60, 0.80, 0.85 }, to[] = { 0.60, 0.80, 0.85, 0.97 };
            const int i = juce::jlimit (0, 3, (int) stage);
            const auto overall = (float) (from[i] + (to[i] - from[i]) * juce::jlimit (0.0, 1.0, f));
            if (region.wantedCorrected.load() == hash && ! ticket.isCancelled() && ! quiet)
            {
                region.state.store ((int) (stage == Stage::analyse ? JobState::analysing
                                           : stage == Stage::render ? JobState::rendering : JobState::aligning));
                region.progress.store (overall);
            }
            source.progress.store (0.2f + 0.8f * overall);     // after the reading (SourceShared::readRange)
        }
        bool isCancelled() const noexcept override { return ticket.isCancelled(); }

    private:
        JobTicket& ticket;
        RegionShared& region;
        SourceShared& source;
        const uint64_t hash;
        const bool quiet;               // its audio already plays: no "analysing / rendering" for the region
    };

    /** A region job's progress (the interactive lane): cancellation only. */
    class LaneProgress final : public Progress
    {
    public:
        explicit LaneProgress (JobTicket& t) : ticket (t) {}
        void report (Stage, double) noexcept override {}
        bool isCancelled() const noexcept override { return ticket.isCancelled(); }

    private:
        JobTicket& ticket;
    };

    /** The reference's own analysis is the first part of the analysis stage; correct() reports the rest. */
    class StageSplit final : public Progress
    {
    public:
        StageSplit (Progress& o, double f, double t) : outer (o), from (f), to (t) {}
        void report (Stage stage, double f) noexcept override
        {
            outer.report (stage, stage == Stage::analyse ? from + (to - from) * juce::jlimit (0.0, 1.0, f) : f);
        }
        bool isCancelled() const noexcept override { return outer.isCancelled(); }

    private:
        Progress& outer;
        const double from, to;
    };

    // set while a bounce thread runs work: it never waits for a worker (it makes what it needs itself)
    thread_local bool onBounceThread = false;

   #if NAZORI_TEST_HOOKS
    /** NAZORI_TEST_DUMP_JOBS=DIR (with NAZORI_TEST_HOOKS): writes the inputs of a published correction as
        DIR/<hash>_ref.wav / _tgt.wav / _pre.wav / _post.wav (32-bit float, the job's rate) and DIR/<hash>.txt (offset,
        reference extent spans, parameters, the event's first source sample and song time), so a test can run NazoriCli
        on exactly what the plug-in's engine got. Failures are ignored (a test notices the missing files). */
    void dumpJob (const Job& job, uint64_t hash, int64_t srcStart, double songStart)
    {
        static const juce::String dir = juce::SystemStats::getEnvironmentVariable ("NAZORI_TEST_HOOKS", {}).isNotEmpty()
            ? juce::SystemStats::getEnvironmentVariable ("NAZORI_TEST_DUMP_JOBS", {}) : juce::String();
        if (dir.isEmpty())
            return;
        try
        {
            const juce::File d (dir);
            d.createDirectory();
            const auto base = juce::String::toHexString ((juce::int64) hash).paddedLeft ('0', 16);
            auto writeTake = [&d, &base] (const char* suffix, const Take& take)
            {
                if (take.numSamples <= 0 || take.numChannels <= 0 || take.channels == nullptr)
                    return;
                const auto f = d.getChildFile (base + suffix + ".wav");
                auto fos = std::make_unique<juce::FileOutputStream> (f);
                if (! fos->openedOk())
                    return;
                fos->setPosition (0);
                fos->truncate();                    // the same job published again: overwritten
                std::unique_ptr<juce::OutputStream> os = std::move (fos);
                juce::WavAudioFormat wav;
                auto w = wav.createWriterFor (os, juce::AudioFormatWriterOptions{}.withSampleRate (take.sampleRate)
                                                      .withNumChannels (take.numChannels)
                                                      .withBitsPerSample (32)
                                                      .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
                if (w == nullptr)
                    return;
                const int64_t block = 1 << 16;
                std::vector<const float*> p ((size_t) take.numChannels);
                for (int64_t pos = 0; pos < take.numSamples; pos += block)
                {
                    for (int c = 0; c < take.numChannels; ++c)
                        p[(size_t) c] = take.channels[c] + pos;
                    w->writeFromFloatArrays (p.data(), take.numChannels, (int) std::min (block, take.numSamples - pos));
                }
            };
            writeTake ("_ref", job.reference);
            writeTake ("_tgt", job.target);
            writeTake ("_pre", job.context.pre);
            writeTake ("_post", job.context.post);
            juce::String txt;
            txt << "rate " << juce::String (job.target.sampleRate, 6) << "\n";
            txt << "offset " << juce::String::formatted ("%.17g", job.offsetSeconds) << "\n";
            for (const auto& sp : job.referenceExtent.spans)
                txt << "extent " << juce::String::formatted ("%.17g %.17g", sp.t0, sp.t1) << "\n";
            for (auto id : kAllParamIds)
                txt << "param " << paramName (id) << " " << juce::String::formatted ("%.17g", getParam (job.params, id)) << "\n";
            txt << "src_start " << (juce::int64) srcStart << "\n";
            txt << "song_start " << juce::String::formatted ("%.17g", songStart) << "\n";
            txt << "threads " << job.numThreads << "\n";
            txt << "analyse_context " << (job.analyseContext ? 1 : 0) << "\n";
            txt << "hold " << (job.holdHead ? 1 : 0) << " " << (job.holdTail ? 1 : 0) << "\n";
            // the note editor (DESIGN_edit.md): the take's edits (TakeEdits JSON, take time) and the frozen references
            // the job got (NZRR), so NazoriCli correct --edits / --refs reproduces it
            txt << "keep_layers " << (job.keepLayers ? 1 : 0) << "\n";
            txt << "no_reference " << (job.noReference ? 1 : 0) << "\n";
            // the harmony (docs/harmony.md): NazoriCli correct --harmony --prior --keys --key-tuning --key-evidence
            txt << "harmony " << (job.harmony.mode == harmony::Mode::on ? "on" : job.harmony.mode == harmony::Mode::automatic ? "auto" : "off")
                << " " << juce::String::formatted ("%.17g", job.harmony.prior) << "\n";
            if (const auto* m = job.harmony.keys.get(); m != nullptr)
            {
                txt << "keys " << juce::String::formatted ("%.17g %.17g", m->tuningCents, m->evidence);
                for (const auto& k : m->spans)
                    txt << " " << juce::String::formatted ("%.17g:%d%s/%d/%.17g", std::isfinite (k.t0) ? k.t0 : -1.0e6, k.scale,
                                                            k.minor ? "m" : "", k.other, std::isfinite (k.margin) ? k.margin : 1.0e9);
                txt << "\n";
            }
            txt << "edits_hash " << juce::String::toHexString ((juce::int64) job.edits.hash()).paddedLeft ('0', 16) << "\n";
            txt << "refs_hash " << juce::String::toHexString ((juce::int64) job.refs.hash()).paddedLeft ('0', 16) << "\n";
            if (! job.edits.empty())
                d.getChildFile (base + "_edits.json").replaceWithText (juce::String (edit::toJson (job.edits)));
            if (const auto* m = job.referenceMoves.get(); m != nullptr && ! m->empty())
            {
                // step, number of points, move, cents, (0 or that many) gain: float64, for NazoriCli --ref-moves
                std::vector<double> v { m->step, (double) m->move.size() };
                v.insert (v.end(), m->move.begin(), m->move.end());
                v.insert (v.end(), m->cents.begin(), m->cents.end());
                v.push_back ((double) m->gain.size());
                v.insert (v.end(), m->gain.begin(), m->gain.end());
                d.getChildFile (base + "_moves.f64").replaceWithData (v.data(), v.size() * sizeof (double));
            }
            if (job.refs.valid)
            {
                const auto blob = job.refs.serialise();
                d.getChildFile (base + "_refs.nzrr").replaceWithData (blob.data(), blob.size());
            }
            d.getChildFile (base + ".txt").replaceWithText (txt);
        }
        catch (...) {}
    }
   #endif

    //==========================================================================
    // Rate copies of a corrected render (song samples [outStart, outStart + outLen) at outRate, silent outside the
    // event: the corrected audio plays inside the event only, as at the source rate). The filter reads the render's
    // continuation beyond the take's edges (CorrectedRender::edgePre / edgePost) instead of digital zero.
    // The outputs are computed in blocks on a FIXED grid of the copy (block j = outputs [j, j + 1) x kConvertBlock,
    // each from a gathered piece of the render that starts at a whole sample derived from the block alone), so a block
    // comes out the same bit for bit whether the whole copy is converted or only the blocks a region patch touches
    // (DESIGN_edit.md 9.1 step 5: "rate copies re-convert the patched spans").

    constexpr int64_t kConvertBlock = 4096;         // outputs per block (a chunk of the copy holds 8)
    static_assert (ChunkedAudio::kChunkSamples % kConvertBlock == 0, "blocks never straddle chunks");

    struct ConvertGrid
    {
        double inRate = 0.0, outRate = 0.0, step = 0.0;
        double P = 0.0;                     // input position (render axis: 0 = the take's first sample) of output 0
        int64_t outStart = 0, outLen = 0;
        int64_t n0 = 0, n1 = 0;             // outputs inside the event
        int64_t len = 0;                    // render samples
        int64_t S = 0;                      // input samples a position's filter reaches, + 2

        ConvertGrid (const CorrectedRender& r, double rate, int64_t start, int64_t length)
            : inRate (r.sourceRate), outRate (rate), outStart (start), outLen (std::max<int64_t> (0, length)),
              len (r.audio.length)
        {
            step = inRate / outRate;
            P = ((double) outStart / outRate - r.songStart) * inRate;
            // the event's song samples at outRate
            const int64_t evA = samplePos (r.eventSongStart, outRate);
            const int64_t evB = samplePos (r.songStart + (double) len / inRate, outRate);
            n0 = juce::jlimit<int64_t> (0, outLen, evA - outStart);
            n1 = juce::jlimit<int64_t> (n0, outLen, evB - outStart);
            S = Resampler::support (inRate, outRate) + 2;
        }
        double pos (int64_t n) const noexcept { return P + (double) n * step; }
        bool sameAs (const ConvertGrid& o) const noexcept
        {
            return inRate == o.inRate && outRate == o.outRate && outStart == o.outStart && outLen == o.outLen
                   && P == o.P && n0 == o.n0 && n1 == o.n1 && len == o.len;
        }
    };

    /** Render sample k of channel c, the edges beyond the take included (0 beyond them). */
    void gatherRender (const CorrectedRender& r, size_t c, int64_t b0, int64_t b1, float* out) noexcept
    {
        const int64_t len = r.audio.length;
        const int64_t i0 = std::max<int64_t> (b0, 0), i1 = std::min (b1, len);
        if (i1 > i0)
            r.audio.read ((int) c, i0, i1 - i0, out + (i0 - b0));
        for (int64_t k = b0; k < std::min (b1, (int64_t) 0); ++k)
            out[k - b0] = (c < r.edgePre.size() && -k <= (int64_t) r.edgePre[c].size())
                              ? r.edgePre[c][(size_t) ((int64_t) r.edgePre[c].size() + k)] : 0.0f;
        for (int64_t k = std::max (b0, len); k < b1; ++k)
            out[k - b0] = (c < r.edgePost.size() && k - len < (int64_t) r.edgePost[c].size())
                              ? r.edgePost[c][(size_t) (k - len)] : 0.0f;
    }

    /** Block j of the grid into dst (the outputs [j * kConvertBlock, ...) at dst[0]). */
    void convertBlock (const CorrectedRender& r, const ConvertGrid& g, int64_t j, std::vector<float>& tmp,
                       const std::vector<float*>& dst)
    {
        const int64_t ja = j * kConvertBlock;
        const int64_t na = std::max (ja, g.n0), nb = std::min (ja + kConvertBlock, g.n1);
        if (nb <= na)
            return;
        const int64_t b0 = (int64_t) std::floor (g.pos (na)) - g.S;
        const int64_t b1 = (int64_t) std::floor (g.pos (nb - 1)) + g.S + 2;
        tmp.resize ((size_t) (b1 - b0));
        for (size_t c = 0; c < dst.size(); ++c)
        {
            gatherRender (r, c, b0, b1, tmp.data());
            Resampler::process (tmp.data(), b1 - b0, g.inRate, dst[c] + (na - ja), nb - na, g.outRate,
                                g.pos (na) - (double) b0);
        }
    }

    /** The patches written into copies of the chunks they touch (32,768 samples per channel; splicePatch: 10 ms crossfades at
        their ends); every other chunk stays shared. changed: the samples they cover are added. false: cancelled. */
    bool spliceInto (ChunkedAudio& audio, const std::vector<RegionPatch>& patches, const JobTicket& t,
                     std::vector<std::pair<int64_t, int64_t>>& changed, uint64_t& patchSamples)
    {
        constexpr int64_t K = ChunkedAudio::kChunkSamples;
        std::map<std::pair<int, int64_t>, ChunkedAudio::Chunk*> copied;
        for (const auto& p : patches)
        {
            const int64_t a = std::max<int64_t> (0, p.outStart), b = std::min (audio.length, p.outStart + p.length());
            if (b <= a)
                continue;
            changed.push_back ({ a, b });
            patchSamples += (uint64_t) (b - a);
            for (int c = 0; c < audio.numChannels(); ++c)
                for (int64_t k = a / K; k <= (b - 1) / K; ++k)
                {
                    auto& slot = audio.chunks[(size_t) c][(size_t) k];
                    auto it = copied.find ({ c, k });
                    if (it == copied.end())
                    {
                        auto fresh = std::make_shared<ChunkedAudio::Chunk> (*slot);
                        it = copied.emplace (std::make_pair (c, k), fresh.get()).first;
                        slot = std::move (fresh);
                    }
                    splicePatch (it->second->data(), k * K, (int64_t) it->second->size(), p, c);
                }
            if (t.isCancelled())
                return false;
        }
        return true;
    }

    /** The render converted to (outRate, outStart, outLen). With 'old' (the copy of the render this one was patched
        from, on the same grid) only the blocks whose filter reads a changed input sample are converted again (the
        changed render samples: 'changed', sorted spans [from, to) on the render axis); the other chunks are shared
        with 'old'. nullptr when cancelled. */
    std::shared_ptr<RateCopy> convert (const CorrectedRender& r, double outRate, int64_t outStart, int64_t outLen,
                                       const JobTicket& t, const RateCopy* old = nullptr,
                                       const std::vector<std::pair<int64_t, int64_t>>* changed = nullptr)
    {
        auto out = std::make_shared<RateCopy>();
        out->rate = outRate;
        out->start = outStart;
        const ConvertGrid g (r, outRate, outStart, outLen);
        const size_t numCh = (size_t) r.audio.numChannels();
        auto& a = out->audio;
        a.length = g.outLen;
        a.chunks.assign (numCh, {});
        const int64_t numChunks = ChunkedAudio::numChunksFor (g.outLen);
        // the blocks to convert: all of them, or those a changed span reaches
        std::vector<uint8_t> want ((size_t) ChunkedAudio::numChunksFor (g.outLen) * (ChunkedAudio::kChunkSamples / kConvertBlock), 1);
        if (old != nullptr && changed != nullptr)
        {
            std::fill (want.begin(), want.end(), (uint8_t) 0);
            for (const auto& [from, to] : *changed)
            {
                // outputs whose position is within the filter's reach (+ 1 sample) of a changed input sample
                const auto nA = (int64_t) std::floor (((double) (from - g.S - 1) - g.P) / g.step) - 1;
                const auto nB = (int64_t) std::ceil (((double) (to + g.S + 1) - g.P) / g.step) + 1;
                const int64_t jA = std::max<int64_t> (0, nA / kConvertBlock);
                const int64_t jB = std::min<int64_t> ((int64_t) want.size() - 1, std::max<int64_t> (0, nB) / kConvertBlock);
                for (int64_t j = jA; j <= jB; ++j)
                    want[(size_t) j] = 1;
            }
        }
        std::vector<float> tmp;
        std::vector<float*> dst (numCh);
        constexpr int64_t perChunk = ChunkedAudio::kChunkSamples / kConvertBlock;
        for (int64_t k = 0; k < numChunks; ++k)
        {
            const int64_t c0 = k * ChunkedAudio::kChunkSamples;
            const int64_t cLen = std::min (ChunkedAudio::kChunkSamples, g.outLen - c0);
            bool any = false;
            for (int64_t j = k * perChunk; j < (k + 1) * perChunk && j < (int64_t) want.size(); ++j)
                any = any || want[(size_t) j] != 0;
            const bool share = old != nullptr && ! any && old->audio.numChannels() == (int) numCh;
            for (size_t c = 0; c < numCh; ++c)
            {
                if (share)
                {
                    a.chunks[c].push_back (old->audio.chunks[c][(size_t) k]);
                    continue;
                }
                auto chunk = old != nullptr && old->audio.numChannels() == (int) numCh
                                 ? std::make_shared<ChunkedAudio::Chunk> (*old->audio.chunks[c][(size_t) k])
                                 : std::make_shared<ChunkedAudio::Chunk> ((size_t) cLen, 0.0f);
                dst[c] = chunk->data();
                a.chunks[c].push_back (std::move (chunk));
            }
            if (share)
                continue;
            for (int64_t j = k * perChunk; j < (k + 1) * perChunk && j * kConvertBlock < g.outLen; ++j)
            {
                if (old != nullptr && want[(size_t) j] == 0)
                    continue;               // this block of the old chunk is still right
                if (t.isCancelled())
                    return nullptr;
                std::vector<float*> at (numCh);
                for (size_t c = 0; c < numCh; ++c)
                    at[c] = dst[c] + (j * kConvertBlock - c0);
                convertBlock (r, g, j, tmp, at);
            }
        }
        return out;
    }
}

namespace
{
    /** CorrectedRender::edgePre / edgePost of a render of plan 'pl': the source beyond the take read through the
        plan's displacement and gain at that edge (output sample o just outside plays input o - d), inside what the job read
        for the context ([ctxA, ctxB), within the source: the result does not depend on how much else of the source
        happens to be cached); zeros elsewhere. */
    void makeEdges (const SourceCache& tc, int64_t a, int64_t b, int64_t ctxA, int64_t ctxB, double F, int numCh,
                    const Plan& pl, std::vector<std::vector<float>>& pre, std::vector<std::vector<float>>& post)
    {
        const double dHead = pl.outTime.empty() ? 0.0 : pl.outTime.front();
        const double dTail = pl.outTime.empty() ? 0.0 : pl.outTime.back() - (double) (pl.outTime.size() - 1) * pl.step;
        const int64_t dH = std::isfinite (dHead) ? (int64_t) std::llround (dHead * F) : 0;
        const int64_t dT = std::isfinite (dTail) ? (int64_t) std::llround (dTail * F) : 0;
        const float gH = pl.gainLin.empty() ? 1.0f : (float) pl.gainLin.front(), gT = pl.gainLin.empty() ? 1.0f : (float) pl.gainLin.back();
        constexpr int64_t E = CorrectedRender::kEdgeSamples;
        auto sourceAt = [&] (int c, int64_t k) -> float
        {
            return (k >= ctxA && k < ctxB && k >= tc.start && k < tc.end()) ? tc.channels[(size_t) c][(size_t) (k - tc.start)]
                                                                            : 0.0f;
        };
        pre.assign ((size_t) numCh, std::vector<float> ((size_t) E));
        post.assign ((size_t) numCh, std::vector<float> ((size_t) E));
        for (int c = 0; c < numCh; ++c)
            for (int64_t k = 0; k < E; ++k)
            {
                pre[(size_t) c][(size_t) k] = gH * sourceAt (c, a + (k - E) - dH);
                post[(size_t) c][(size_t) k] = gT * sourceAt (c, b + k - dT);
            }
    }
}

std::shared_ptr<JobTicket> NazoriDocumentController::makeReadTicket (std::shared_ptr<ReadSpec> sp)
{
    Hash64 k;
    k.add (std::string ("read")).add (sp->source->generation.load());
    for (const auto& r : sp->ranges)
        k.add (r.first).add (r.second);
    return std::make_shared<JobTicket> (k.get(), [sp] (JobTicket& t)
    {
        auto& src = *sp->source;
        src.activeJobs.fetch_add (1);
        src.jobsStarted.fetch_add (1);
        const juce::ScopeGuard done { [&src, &sp] { src.activeJobs.fetch_sub (1); sp->doc->rebuildRequested.store (true); } };
        src.progress.store (0.0f);
        const auto count = (double) std::max<size_t> (1, sp->ranges.size());
        bool any = false;
        for (size_t i = 0; i < sp->ranges.size(); ++i)
        {
            const auto [a, b] = sp->ranges[i];
            SourceShared::ReadResult why = SourceShared::ReadResult::ok;
            auto c = src.readRange (a, b, [&t] { return t.isCancelled(); }, why, (double) i / count, (double) (i + 1) / count);
            const std::lock_guard<std::mutex> l (src.jobMutex);
            if (t.isCancelled() && src.wants.empty())
                break;                  // the source was released meanwhile (undo history, removed): it keeps nothing
            const bool read = c != nullptr;
            if (read)
            {
                // (also when a newer job replaced this one meanwhile: a block that is still of use stays)
                any = src.publishRead (std::move (c), sp->doc->rcu) || any;
                sp->doc->rebuildRequested.store (true);     // this event sounds and is corrected while the rest is read
            }
            else if (! t.isCancelled() && (why == SourceShared::ReadResult::failed || why == SourceShared::ReadResult::outOfMemory))
            {
                src.noteReadFailure();  // counted: after a few the source is given up on (no endless retries)
                t.setOutcome (JobTicket::failed);
                return;
            }
            if (! read || t.isCancelled())
                break;
        }
        t.setOutcome (any ? JobTicket::published : t.isCancelled() ? JobTicket::cancelled : JobTicket::superseded);
    });
}

void NazoriDocumentController::runBounceRead (ReadSpec& spec)
{
    auto& src = *spec.source;
    auto held = [&src] (const SampleRange& r)
    {
        const auto cur = src.cache.get();
        return cur != nullptr && cur->generation == src.generation.load() && cur->covers (r.first, r.second);
    };
    std::shared_ptr<JobTicket> queued;
    {
        const std::lock_guard<std::mutex> l (src.jobMutex);
        if (src.readStatus.load() != (int) SourceShared::ReadStatus::ok)
            return;                     // given up on (failed several times / too long): no new attempt per block
        if (std::all_of (spec.ranges.begin(), spec.ranges.end(), held))
            return;
        if (src.readTicket != nullptr && src.readTicket->tryClaim())
            queued = src.readTicket;
    }
    if (queued != nullptr)
        queued->run();                  // the queued read, done here instead of waiting for a worker
    for (auto r : spec.ranges)
    {
        {
            const std::lock_guard<std::mutex> l (src.jobMutex);
            if (held (r))
                continue;
            for (const auto& w : src.wants)
                if (w.first <= r.first && w.second >= r.second)
                {
                    r = w;              // with its margin: the block then also serves the correction
                    break;
                }
        }
        SourceShared::ReadResult why = SourceShared::ReadResult::ok;
        auto c = src.readRange (r.first, r.second, {}, why);
        const std::lock_guard<std::mutex> l (src.jobMutex);
        if (c != nullptr)
            src.publishRead (std::move (c), spec.doc->rcu);
        else if (why == SourceShared::ReadResult::failed || why == SourceShared::ReadResult::outOfMemory)
        {
            src.noteReadFailure();
            return;
        }
    }
}

std::shared_ptr<JobTicket> NazoriDocumentController::makeCorrectTicket (std::shared_ptr<CorrectSpec> sp)
{
    return std::make_shared<JobTicket> (sp->hash, [sp] (JobTicket& t)
    {
        const CorrectSpec& s = *sp;
        auto& region = *s.region;
        auto& source = *s.source;
        source.activeJobs.fetch_add (1);
        source.jobsStarted.fetch_add (1);
        const juce::ScopeGuard done { [&source, &s] { source.activeJobs.fetch_sub (1); s.doc->rebuildRequested.store (true); } };

        // no correction for these inputs, whatever is tried (so not run again per block): the original plays, and the
        // editor says why ('how', with what 'details' stores for its message)
        auto giveUp = [&] (JobState how, auto&& details)
        {
            const std::lock_guard<std::mutex> l (region.jobMutex);
            if (region.wantedCorrected.load() == s.hash)
            {
                details();
                region.failedState.store ((int) how);
                region.failedCorrected.store (s.hash);
                region.state.store ((int) how);
            }
            t.setOutcome (JobTicket::failed);
        };
        auto fail = [&] { giveUp (JobState::error, [] {}); };
        // out of memory depends on what else runs, not on the inputs: tried again later (1, 2, 4, 8 s), given up on
        // like any other failure only after RegionShared::kMaxOutOfMemory attempts
        auto outOfMemory = [&]
        {
            const std::lock_guard<std::mutex> l (region.jobMutex);
            if (region.wantedCorrected.load() == s.hash)
            {
                if (region.retryHash.load() != s.hash)
                {
                    region.retryHash.store (s.hash);
                    region.outOfMemoryCount = 0;
                }
                if (++region.outOfMemoryCount >= RegionShared::kMaxOutOfMemory)
                {
                    region.failedState.store ((int) JobState::error);
                    region.failedCorrected.store (s.hash);
                }
                else
                {
                    const double at = juce::Time::getMillisecondCounterHiRes()
                                      + 1000.0 * std::pow (2.0, (double) (region.outOfMemoryCount - 1));
                    region.retryAtMs.store (at);
                    armRetry (*s.doc, at);
                }
                region.state.store ((int) JobState::error);
            }
            t.setOutcome (JobTicket::failed);
        };
        auto failWith = [&] (Status st)
        {
            if (st == Status::outOfMemory)
                outOfMemory();
            else
                fail();
        };
        // the engine refused a step as larger than one job may take (Status::memoryLimit): a property of the event's
        // size; the editor says how much it needs and why
        auto memoryLimit = [&] (int64_t needed)
        {
            giveUp (JobState::memoryLimit, [&]
            {
                region.memoryNeeded.store (needed);
                region.memoryAllowed.store ((int64_t) MemoryGate::instance().callLimit());
            });
        };
        // the engine does not take this audio (checkTake: channel count, sample rate, length)
        auto refused = [&] (RefusedReason why)
        {
            giveUp (JobState::refused, [&] { region.refusedReason.store ((int) why); });
        };
        const double jobStartMs = juce::Time::getMillisecondCounterHiRes();
        // the sources the two takes are made from (the analyses are dropped with them)
        std::vector<uint64_t> refSources, tgtSources { s.source->uid };
        for (const auto& ref : s.refs)
            if (std::find (refSources.begin(), refSources.end(), ref.source->uid) == refSources.end())
                refSources.push_back (ref.source->uid);

        if (region.wantedCorrected.load() == s.hash && ! s.quiet())
        {
            region.state.store ((int) JobState::analysing);
            region.progress.store (0.0f);
        }
        try
        {
            const auto noAudio = [] (const auto& x) { return x.cache == nullptr; };
            if (s.target == nullptr || std::any_of (s.refs.begin(), s.refs.end(), noAudio)
                || std::any_of (s.editedRefs.begin(), s.editedRefs.end(), noAudio))
            {
                t.setOutcome (JobTicket::superseded);   // built without its audio (cannot happen): not an engine error
                return;
            }
           #if NAZORI_TEST_HOOKS
            {
                // NAZORI_TEST_CORRECT_BADALLOC=N: the first N corrections of the process run out of memory (tests of
                // the retry, tools/parity/check_engine.py)
                static const int injected = juce::SystemStats::getEnvironmentVariable ("NAZORI_TEST_HOOKS", {}).isNotEmpty()
                    ? juce::SystemStats::getEnvironmentVariable ("NAZORI_TEST_CORRECT_BADALLOC", "0").getIntValue() : 0;
                static std::atomic<int> thrown { 0 };
                if (thrown.load() < injected && thrown.fetch_add (1) < injected)
                    throw std::bad_alloc();
            }
           #endif
            const double F = s.F;
            const int64_t len = s.b - s.a;                 // the target take: the event
            const int64_t refLen = s.refLen;               // the reference window: the event +- the window margin
            const int numCh = s.target->numChannels();
            std::vector<const float*> tgtPtrs, prePtrs, postPtrs;
            for (const auto& ch : s.target->channels)
            {
                tgtPtrs.push_back (ch.data() + (s.a - s.target->start));
                prePtrs.push_back (ch.data() + (s.ctxA - s.target->start));
                postPtrs.push_back (ch.data() + (s.b - s.target->start));
            }

            // the reference, rendered onto the reference window (song time) at the target's rate
            int refCh = 1;
            for (const auto& ref : s.refs)
                if (ref.cache != nullptr)
                    refCh = std::max (refCh, ref.cache->numChannels());

            // the real engine's limits (checkTake) for both takes, before anything is read or analysed: the event
            // (numCh channels) and the reference window (refCh channels), both at the source's rate F
            if (! activeEngine().isStub)
            {
                auto reasonOf = [F] (int channels, int64_t n) -> int
                {
                    if (channels < 1 || channels > kMaxEngineChannels)
                        return (int) RefusedReason::channels;
                    if (! std::isfinite (F) || F < kMinEngineSampleRate || F > kMaxEngineSampleRate)
                        return (int) RefusedReason::sampleRate;
                    if ((double) n / F > kMaxEngineTakeSeconds)
                        return (int) RefusedReason::length;
                    return -1;
                };
                int why = reasonOf (numCh, len);
                if (why < 0)
                    why = reasonOf (refCh, refLen);
                if (why >= 0)
                {
                    refused ((RefusedReason) why);
                    return;
                }
            }
            // one very long event: its whole correction would take several GB at once (31 minutes of mono take 4.5 GB)
            const double longest = (double) MemoryGate::instance().eventLimit()
                                   / (correctionBytesPerSample (numCh, s.noReference ? 0 : refCh) * F);     // seconds
            if ((double) len / F > longest)
            {
                giveUp (JobState::longEvent, [&] { region.maxEventMinutes.store (std::max (1, (int) (longest / 60.0))); });
                return;
            }

            // memory: a job that analyses waits for its share of the process-wide budget (MemoryGate), so the 2-4
            // pool workers do not all hold an analysis of a long window at once (~48 bytes per sample at the peak, the
            // take with its context as long as the reference window, plus the reference rendered below); a bounce
            // thread counts but does not wait
            MemoryGate::Hold memory;
            // the edited events of the reference this job has to analyse itself (one that is too long to be corrected plays its
            // recording: the target follows that)
            std::vector<const CorrectSpec::EditedRef*> editedRefs;
            int64_t longestRef = 0;
            for (const auto& er : s.editedRefs)
                if (er.cache != nullptr && (double) (er.b - er.a) <= (double) MemoryGate::instance().eventLimit()
                                                                      / correctionBytesPerSample (er.cache->numChannels(), 0))
                {
                    editedRefs.push_back (&er);
                    if (! s.doc->analyses.contains (er.targetKey))
                        longestRef = std::max (longestRef, er.ctxB - er.ctxA);
                }
            if ((! s.noReference && ! s.doc->analyses.contains (s.referenceKey)) || ! s.doc->analyses.contains (s.targetKey)
                || longestRef > 0)
            {
                // an analysis larger than one job may take is refused like the engine's own steps (memoryLimit): the
                // event is too long for this machine, its render would not fit either
                const size_t estimate = (size_t) std::max (s.ctxB - s.ctxA, longestRef) * (48 + 4 * (size_t) refCh);
                if (! MemoryGate::instance().acquireWithinLimit (estimate, ! onBounceThread, [&t] { return t.isCancelled(); },
                                                                 memory))
                {
                    if (t.isCancelled())
                        t.setOutcome (JobTicket::cancelled);
                    else
                        memoryLimit ((int64_t) estimate);
                    return;
                }
                if (t.isCancelled())
                {
                    t.setOutcome (JobTicket::cancelled);
                    return;
                }
            }
            std::vector<std::vector<float>> refAudio ((size_t) refCh, std::vector<float> ((size_t) refLen, 0.0f));
            std::vector<float> tmp;
            for (const auto& ref : s.refs)
            {
                if (t.isCancelled())
                {
                    t.setOutcome (JobTicket::cancelled);
                    return;
                }
                if (ref.cache == nullptr)
                    continue;
                const auto& rc = *ref.cache;
                const double Fr = rc.sampleRate;
                if (Fr == F)
                {
                    // whole samples, as the region itself is played at this rate: an exact copy
                    const int64_t rsR = samplePos (ref.startPB, F), reR = samplePos (ref.startPB + ref.durPB, F);
                    const int64_t msR = samplePos (ref.startMod, F), meR = samplePos (ref.startMod + ref.durPB, F);
                    const int64_t songEnd = std::min (reR, rsR + (meR - msR));
                    const int64_t n0 = std::max<int64_t> (0, rsR - s.refSongA), n1 = std::min (refLen, songEnd - s.refSongA);
                    for (int c = 0; c < refCh; ++c)
                    {
                        const auto& in = rc.channels[(size_t) std::min (c, rc.numChannels() - 1)];
                        auto& out = refAudio[(size_t) c];
                        for (int64_t n = n0; n < n1; ++n)
                        {
                            const int64_t k = s.refSongA + n - rsR + msR;
                            if (k >= rc.start && k < rc.end() && k < rc.numSamples)
                                out[(size_t) n] += in[(size_t) (k - rc.start)];
                        }
                    }
                }
                else
                {
                    int64_t n0 = 0, n1 = 0;
                    convertedPiece (ref.startPB, ref.durPB, s.refWindowSongStart, F, refLen, n0, n1);
                    if (n1 <= n0)
                        continue;
                    tmp.resize ((size_t) (n1 - n0));
                    const int64_t from = conversionOrigin (rc, ref.startMod, Fr, F);
                    const double firstPos = (s.refWindowSongStart + (double) n0 / F - ref.startPB + ref.startMod) * Fr
                                            - (double) from;
                    for (int c = 0; c < refCh; ++c)
                    {
                        const auto& in = rc.channels[(size_t) std::min (c, rc.numChannels() - 1)];
                        Resampler::process (in.data() + (from - rc.start), rc.end() - from, Fr, tmp.data(), n1 - n0, F, firstPos);
                        auto& out = refAudio[(size_t) c];
                        for (int64_t n = n0; n < n1; ++n)
                            out[(size_t) n] += tmp[(size_t) (n - n0)];
                    }
                }
            }
            std::vector<const float*> refPtrs;
            for (const auto& ch : refAudio)
                refPtrs.push_back (ch.data());

            Job job;
            job.reference = { refPtrs.data(), refCh, refLen, F };
            job.target = { tgtPtrs.data(), numCh, len, F };
            job.offsetSeconds = s.offsetSeconds;    // target time 0 lies this far into the reference window
            // pipeline.correct's tgt_context_pre / post: the source beyond the event (as far as the source goes), analysed
            // with it
            job.context.pre = { prePtrs.data(), numCh, s.a - s.ctxA, F };
            job.context.post = { postPtrs.data(), numCh, s.ctxB - s.b, F };
            job.analyseContext = true;
            // where reference events play (the window is silent elsewhere): sound is compared and counted only there
            job.referenceExtent = s.referenceExtent;
            job.holdHead = s.holdHead;
            job.holdTail = s.holdTail;
            job.params = s.params;
            job.curveStep = 0.01;
            JobProgress progress (t, region, source, s.hash, s.quiet());

            // Analyses of these exact takes made before are reused (DESIGN.md 2: per take, cached by content hash):
            // the reference window is shared by every target placed like this one, and a change of the parameters
            // re-runs only plan + render. Each take is analysed by one job at a time: a worker that finds another
            // job making it waits for that; a bounce thread makes its own instead of waiting. An analysis restored
            // from the song's archive for exactly this audio (its content hash) is completed instead of analysing
            // again (DESIGN.md 8; RestoredAnalyses).
            Analysis refAnalysis, tgtAnalysis;
            auto& cache = s.doc->analyses;
            auto obtain = [&] (uint64_t key, const Take& take, const RenderContext* context, const std::vector<uint64_t>& sources,
                               double from, double to, Analysis& out) -> Status
            {
                for (int attempt = 0; attempt < 4; ++attempt)
                {
                    const auto claim = cache.claim (key, out);
                    if (claim == AnalysisCache::Claim::found)
                        return Status::ok;
                    if (claim == AnalysisCache::Claim::busy && ! onBounceThread && attempt < 3)
                    {
                        if (cache.wait (key, out, [&t] { return t.isCancelled(); }))
                            return Status::ok;
                        if (t.isCancelled())
                            return Status::cancelled;
                        continue;               // the other job did not finish it: claim it again
                    }
                    const bool claimed = claim == AnalysisCache::Claim::compute;
                    bool finished = false;
                    const juce::ScopeGuard release { [&] { if (claimed && ! finished) cache.finish (key, nullptr, {}); } };
                    Analysis restored;
                    AnalyseOptions options;
                    options.context = context;
                    if (s.doc->restored.find (take, context, restored))
                        options.reuse = &restored;
                    const double split = from + 0.95 * (to - from);
                    StageSplit part (progress, from, options.reuse != nullptr ? to : split);
                    Status rs = activeEngine().analyse (take, out, &part, options);
                    if (rs == Status::ok && ! out.isFromArchive() && out.contentHash() != 0)
                    {
                        // a new analysis is used in its archived form from the start (the F0 track to 0.1 cent, the
                        // features computed from that, docs/engine.md 6), so the alignment after the song is reopened
                        // is the one made now, bit for bit (re-aligning a fresh and a restored analysis can differ by
                        // ms at some points: docs/engine.md "TODO"); ~3 % of the analysis time
                        s.doc->analysesFull.fetch_add (1);
                        const auto blob = out.serialise();
                        Analysis archived, canonical;
                        AnalyseOptions co;
                        co.context = context;
                        co.reuse = &archived;
                        StageSplit rest (progress, split, to);
                        if (Analysis::deserialise (blob.data(), blob.size(), archived) == Status::ok)
                        {
                            rs = activeEngine().analyse (take, canonical, &rest, co);
                            if (rs == Status::ok && canonical.isFromArchive())
                                out = std::move (canonical);
                        }
                        if (rs == Status::ok && ! out.isFromArchive())
                            rs = Status::internalError;     // the archive form could not be made (cannot happen)
                    }
                    else if (rs == Status::ok)
                        (out.isFromArchive() ? s.doc->analysesFromArchive : s.doc->analysesFull).fetch_add (1);
                    if (claimed)
                        cache.finish (key, rs == Status::ok ? &out : nullptr, sources);
                    else if (rs == Status::ok)
                        cache.put (key, out, sources);
                    finished = true;
                    return t.isCancelled() ? Status::cancelled : rs;
                }
                return t.isCancelled() ? Status::cancelled : Status::internalError;
            };
            for (int which = s.noReference ? 1 : 0; which < 2; ++which)    // a manual-only job analyses the take alone
            {
                const Status as = which == 0 ? obtain (s.referenceKey, job.reference, nullptr, refSources, 0.0, 0.4, refAnalysis)
                                             : obtain (s.targetKey, job.target, &job.context, tgtSources, 0.4, 0.8, tgtAnalysis);
                if (as == Status::cancelled || t.isCancelled())
                {
                    t.setOutcome (JobTicket::cancelled);
                    return;
                }
                if (as != Status::ok)
                {
                    failWith (as);
                    return;
                }
            }
            // the edited events of the reference: their plans, each made once for every target under it (editedPlans); here the
            // analyses for those that are still to be made
            std::vector<std::shared_ptr<const Plan>> refPlans (editedRefs.size());
            std::vector<Analysis> refOwn (editedRefs.size());
            auto takeOf = [] (const CorrectSpec::EditedRef& er, std::vector<const float*>& tk, std::vector<const float*>& pre,
                              std::vector<const float*>& post, Job& j)
            {
                const auto& held = *er.cache;
                for (const auto& ch : held.channels)
                {
                    tk.push_back (ch.data() + (er.a - held.start));
                    pre.push_back (ch.data() + (er.ctxA - held.start));
                    post.push_back (ch.data() + (er.b - held.start));
                }
                j.target = { tk.data(), held.numChannels(), er.b - er.a, er.F };
                j.context.pre = { pre.data(), held.numChannels(), er.a - er.ctxA, er.F };
                j.context.post = { post.data(), held.numChannels(), er.ctxB - er.b, er.F };
                j.analyseContext = true;
            };
            for (size_t i = 0; i < editedRefs.size(); ++i)
            {
                const auto& er = *editedRefs[i];
                if ((refPlans[i] = s.doc->editedPlans.find (er.key)) != nullptr)
                    continue;
                std::vector<const float*> tk, pre, post;
                Job own;
                takeOf (er, tk, pre, post, own);
                const Status as = obtain (er.targetKey, own.target, &own.context, { er.source->uid }, 0.8, 0.8, refOwn[i]);
                if (as == Status::cancelled || t.isCancelled())
                {
                    t.setOutcome (JobTicket::cancelled);
                    return;
                }
                if (as != Status::ok)
                {
                    failWith (as);
                    return;
                }
            }
            job.referenceAnalysis = s.noReference ? nullptr : &refAnalysis;
            job.targetAnalysis = &tgtAnalysis;
            // the analyses are done (what is kept is small): their hold goes back before the engine asks the gate
            // again for its octave checks and the render (a job never holds two requests: no two jobs can wait for
            // each other)
            memory.release();

            job.cache = &s.doc->engineCache;       // alignments, octave spans: a parameter change re-runs plan + render
            job.renderIdentity = false;            // an identity plan plays the original: no copy of the target
            EngineBudget budget (! onBounceThread, [&t] { return t.isCancelled(); });
            job.memory = &budget;                  // the render's memory through the process-wide gate
            std::vector<EditedReference> refEvents;
            for (size_t i = 0; i < editedRefs.size(); ++i)
            {
                const auto& er = *editedRefs[i];
                if (refPlans[i] == nullptr)
                {
                    std::vector<const float*> tk, pre, post;
                    Job own;
                    takeOf (er, tk, pre, post, own);
                    own.params = manualParams (s.params);
                    own.edits = er.edits;
                    own.noReference = own.planOnly = true;
                    own.targetAnalysis = &refOwn[i];
                    own.cache = &s.doc->engineCache;
                    own.memory = &budget;
                    LaneProgress quiet (t);
                    JobResult made;
                    const Status ps = activeEngine().correct (own, made, &quiet);
                    if (ps == Status::cancelled || t.isCancelled())
                    {
                        t.setOutcome (JobTicket::cancelled);
                        return;
                    }
                    if (ps == Status::memoryLimit)
                    {
                        memoryLimit (made.memoryNeededBytes);
                        return;
                    }
                    if (ps != Status::ok)
                    {
                        failWith (ps);
                        return;
                    }
                    made.plan.layers.reset();
                    refPlans[i] = std::make_shared<const Plan> (std::move (made.plan));
                    s.doc->editedPlans.put (er.key, refPlans[i]);
                }
                refEvents.push_back ({ refPlans[i].get(), er.windowStart, er.gain });
            }
            job.referenceMoves = makeReferenceMoves (refEvents, (double) refLen / F);
            // the note editor (DESIGN_edit.md 7.8, 9.1): the take's edits, its layers kept while the editor shows it
            // (the region jobs of later edits compose from them), a target without a reference analysed alone
            job.edits = s.edits;
            job.keepLayers = s.keepLayers;
            job.noReference = s.noReference;
            job.harmony = s.harmony;
            // the take's frozen references: those of its last full render for these non-edit inputs (DESIGN_edit
            // 9.1 step 7); none yet: this render makes them (stored below)
            const uint64_t refsKey = takeRefsKey (job, tgtAnalysis, refAnalysis);
            if (s.modification != nullptr)
                job.refs = s.modification->findRefs (refsKey, tgtAnalysis.contentHash());
            // it follows an edit of the reference: only what differs from the render that plays is made
            if (s.from != nullptr && job.refs.fits (tgtAnalysis.contentHash()) && job.refs == s.from->refs)
                job.published = s.from->plan.get();
            // the composition's scratch memory of the event the editor shows (prepared here, so its region jobs
            // compose warm); never held while publishing (jobMutex): see RegionShared::workspace
            std::unique_lock<std::mutex> wsLock (region.workspaceMutex, std::defer_lock);
            if ((s.keepLayers || ! s.edits.empty()) && ! s.automaticOnly && wsLock.try_lock())
            {
                if (region.workspace == nullptr)
                    region.workspace = std::make_unique<EditWorkspace>();
                job.workspace = region.workspace.get();
            }
            StageSplit rest (progress, 0.8, 1.0);
            JobResult result;
            const Status st = activeEngine().correct (job, result, &rest);
            if (wsLock.owns_lock())
                wsLock.unlock();
            if (st == Status::cancelled || t.isCancelled())
            {
                t.setOutcome (JobTicket::cancelled);      // the job that replaced this one reports its own state
                return;
            }
            if (st == Status::memoryLimit)
            {
                memoryLimit (result.memoryNeededBytes);
                return;
            }
            if (st != Status::ok)
            {
                failWith (st);
                return;
            }
            s.doc->analyses.put (s.referenceKey, result.referenceAnalysis, refSources);
            s.doc->analyses.put (s.targetKey, result.targetAnalysis, tgtSources);

            // a harmony was made with the song's keys: it is what is wanted as long as they stay (a double always is)
            CorrectSpec::Hashes made { s.hash, s.baseHash, s.followKey };
            if (result.plan.harmony != nullptr && result.plan.harmony->dependsOnKeys && ! s.automaticOnly)
            {
                s.doc->keyed.add (s.keyedId);
                made = s.withKeys;
            }
            auto out = std::make_shared<CorrectedRender>();
            out->hash = made.hash;
            out->harmony = result.plan.harmony;
            out->pitchOnly = result.plan.pitchOnly;
            out->alone = s.alone;
            out->referenceSongStart = s.refWindowSongStart;
            out->placementKey = s.placementKey;
            out->numChannels = numCh;
            out->sourceRate = F;
            out->srcStart = s.a;
            out->songStart = s.windowSongStart;
            out->eventSongStart = s.eventSongStart;
            out->curves = std::move (result.curves);
            out->curvesSongStart = s.windowSongStart;
            // the take-level result (a gated take has an identity plan: the original plays)
            out->state = result.state;
            out->matchedShare = result.plan.matchedShare;
            out->coveredShare = result.plan.coveredShare;
            out->soundSeconds = result.plan.soundSeconds;
            out->octaveBelowShare = result.plan.octaveBelowShare;
            out->octaveAboveShare = result.plan.octaveAboveShare;
            out->levelDb = result.plan.levelDb;
            out->headLostSeconds = std::isfinite (result.plan.headLostSeconds) ? std::max (0.0, result.plan.headLostSeconds) : 0.0;
            out->tailLostSeconds = std::isfinite (result.plan.tailLostSeconds) ? std::max (0.0, result.plan.tailLostSeconds) : 0.0;
            out->offBySeconds = result.state == TakeState::ok && ! result.plan.pitchOnly ? beyondReach (out->curves, s.params) : 0.0;
            out->referenceKey = s.referenceKey;
            out->targetKey = s.targetKey;
            // the analyses the archive stores for this event (DESIGN.md 8): the previous render's when it was made
            // from the same takes (a parameter change), else serialised here (a few ms per 5 minutes)
            if (auto prev = region.corrected.get(); prev != nullptr && prev->referenceKey == s.referenceKey
                                                    && prev->targetKey == s.targetKey && prev->archiveItems != nullptr)
                out->archiveItems = prev->archiveItems;
            else
            {
                auto items = std::make_shared<std::vector<AnalysisItem>>();
                if (const uint64_t h = result.targetAnalysis.contentHash(); h != 0)
                    items->push_back ({ AnalysisItem::targetTake, h, result.targetAnalysis.serialise() });
                if (const uint64_t h = result.referenceAnalysis.contentHash(); h != 0)
                    items->push_back ({ AnalysisItem::referenceWindow, h, result.referenceAnalysis.serialise() });
                if (! items->empty())
                    out->archiveItems = std::move (items);
            }
            // the notes of both takes, from which the song's keys are found (settleKeys)
            if (! s.ofReference)
            {
                const auto prev = region.corrected.get();
                auto notesOf = [&] (bool same, const std::shared_ptr<const std::vector<harmony::KeyNote>>& had, const Analysis& a,
                                    const std::vector<OctaveSpan>& spans) -> std::shared_ptr<const std::vector<harmony::KeyNote>>
                {
                    if (same && had != nullptr)
                        return had;
                    auto v = std::make_shared<std::vector<harmony::KeyNote>>();
                    if (activeEngine().keyNotes (a, spans, *v) != Status::ok)
                        return nullptr;
                    return v;
                };
                out->targetNotes = notesOf (prev != nullptr && prev->targetKey == s.targetKey,
                                            prev != nullptr ? prev->targetNotes : nullptr, result.targetAnalysis, result.targetOctaveSpans);
                if (! s.noReference)
                    out->referenceNotes = notesOf (prev != nullptr && prev->referenceKey == s.referenceKey,
                                                   prev != nullptr ? prev->referenceNotes : nullptr, result.referenceAnalysis,
                                                   result.referenceOctaveSpans);
            }
            // an identity plan renders the input unchanged inside the event: play the original (exact at any rate)
            out->identity = result.plan.isIdentity();
            std::vector<std::pair<int64_t, int64_t>> changed;       // (samples of the patches of a follower)
            uint64_t patchSamples = 0;
            if (! out->identity)
            {
                if (result.patched)
                {
                    out->audio = s.from->audio;
                    if (! spliceInto (out->audio, result.patches, t, changed, patchSamples))
                    {
                        t.setOutcome (JobTicket::cancelled);
                        return;
                    }
                }
                else
                    out->audio = ChunkedAudio::fromChannels (result.audio);
                result.audio = {};                  // (the chunks hold it now)
                // the audio the correction would continue with beyond the take's edges, for the rate conversion
                makeEdges (*s.target, s.a, s.b, s.ctxA, s.ctxB, F, numCh, result.plan, out->edgePre, out->edgePost);
            }

            // the note editor (DESIGN_edit.md 9): what this render was made from, what region jobs need of it
            out->consolidated = ! result.patched;
            out->baseHash = made.baseHash;
            out->editsHash = s.editsHash;
            out->revision = s.revision;
            out->previewSerial = s.previewSerial;
            out->automaticOnly = s.automaticOnly;
            out->manualOnly = s.noReference && ! s.alone;
            out->refsKey = refsKey;
            out->refs = result.refs;
            out->followKey = made.followKey;
            if (result.patched)
            {
                if (out->edgePre != s.from->edgePre)
                    changed.push_back ({ -CorrectedRender::kEdgeSamples, 0 });
                if (out->edgePost != s.from->edgePost)
                    changed.push_back ({ out->audio.length, out->audio.length + CorrectedRender::kEdgeSamples });
            }
            if (result.plan.layers != nullptr)
            {
                auto base = std::make_shared<EditBase>();
                base->baseHash = made.baseHash;
                base->refsKey = refsKey;
                base->source = s.target;
                base->sampleRate = F;
                base->numChannels = numCh;
                base->a = s.a;
                base->start = s.start;
                base->b = s.b;
                base->ctxA = s.ctxA;
                base->ctxB = s.ctxB;
                base->takePtrs = tgtPtrs;
                base->prePtrs = prePtrs;
                base->postPtrs = postPtrs;
                base->targetAnalysis = result.targetAnalysis;
                base->referenceAnalysis = result.referenceAnalysis;
                base->alignment = std::move (result.alignment);
                base->targetOctaveSpans = result.targetOctaveSpans;
                base->referenceOctaveSpans = result.referenceOctaveSpans;
                base->refs = result.refs;
                base->noReference = s.noReference;
                base->offsetSeconds = s.offsetSeconds;
                out->base = std::move (base);
                auto es = std::make_shared<RenderEditState>();
                es->notes = std::move (result.notes);
                es->ghosts = std::move (result.referenceNotes);
                es->report = std::move (result.editReport);
                es->edits = s.edits;
                es->plan = std::move (result.plan);
                out->plan = std::shared_ptr<const Plan> (es, &es->plan);
                out->edit = std::move (es);
            }
            else if (! out->identity)
            {
                result.plan.referenceMoves.reset();
                out->plan = std::make_shared<const Plan> (std::move (result.plan));
            }

            std::vector<std::shared_ptr<RateCopy>> copies;
            if (! out->identity)
                for (const auto& cp : s.copies)
                {
                    if (! (cp.rate > 0.0) || cp.rate == F || cp.len <= 0)
                        continue;
                    const RateCopy* old = nullptr;
                    if (result.patched)
                        for (const auto& oc : s.fromCopies)
                            if (oc->rate == cp.rate && oc->start == cp.start && oc->audio.length == cp.len)
                                old = oc.get();
                    auto c = convert (*out, cp.rate, cp.start, cp.len, t, old, old != nullptr ? &changed : nullptr);
                    if (c == nullptr)
                    {
                        t.setOutcome (JobTicket::cancelled);
                        return;
                    }
                    c->key = correctedCopyKey (made.hash, cp.rate);
                    c->placementKey = s.placementKey;
                    copies.push_back (std::move (c));
                }

            // publish only what is wanted now, atomically with that check (a late job never replaces a newer render)
            const std::lock_guard<std::mutex> l (region.jobMutex);
            if (t.isCancelled())
            {
                t.setOutcome (JobTicket::cancelled);
                return;
            }
            if (s.automaticOnly)
            {
                // the 자동 compare render (DESIGN_edit.md 8.6): real time plays it in compare mode 1
                if (region.wantedAutomatic.load() != s.hash)
                {
                    t.setOutcome (JobTicket::superseded);
                    return;
                }
               #if NAZORI_TEST_HOOKS
                dumpJob (job, s.hash, s.a, s.windowSongStart);
               #endif
                region.automatic.publish (std::move (out), s.doc->rcu);
                for (auto& c : copies)
                    region.publishAutomaticCopy (std::move (c), s.doc->rcu);
                t.setOutcome (JobTicket::published);
                return;
            }
            if (region.wantedCorrected.load() != s.hash)
            {
                t.setOutcome (JobTicket::superseded);
                return;
            }
           #if NAZORI_TEST_HOOKS
            // NAZORI_TEST_DUMP_JOBS=DIR: the exact inputs of every published correction (the takes, the context, the
            // offset, the reference extent, the parameters, the edits and the frozen references), so a test can run
            // NazoriCli on them and compare (tools/parity/check_engine.py part plugin, tests/check_shell.py)
            if (! result.patched && (! s.ofReference || s.editsHash != 0))
                dumpJob (job, made.hash, s.a, s.windowSongStart);
           #endif
            region.wantedCorrected.store (made.hash);   // (these takes depend on the keys: that is their hash from now on)
            // the take's references (DESIGN_edit 9.1 step 7): this render's own when none were stored for these
            // non-edit inputs (a non-edit input changed, or the take's first render); only a published render sets them
            if (s.modification != nullptr && ! result.refsFrozen && result.refs.valid)
                s.modification->putRefs (refsKey, result.refs);
            const bool identity = out->identity;
            const auto before = region.corrected.get();
            // (an event of the reference that is only looked at plays its recording before and after)
            const bool sounds = ! s.ofReference || ! identity || (before != nullptr && ! before->identity);
            region.publishCorrected (std::move (out), s.doc->rcu);
            for (auto& c : copies)
                region.publishCopy (true, std::move (c), s.doc->rcu);
            region.progress.store (1.0f);
            region.state.store ((int) s.doneState());
            // the host re-reads a region whose audio changed: not for a render made again only to keep its layers or
            // for the reference's notes, nor for a drag's preview (DESIGN_edit 5.4: never during a drag)
            // (nor for a follower's patches: the full correction that comes after them tells it, as with any edit)
            if (! s.enrich && sounds && s.previewSerial == 0 && ! result.patched)
                region.notifyHost.store (true);
            if (result.patched)
            {
                region.followPatches.fetch_add (1);
                region.lastRegionPatchSamples.store (patchSamples);
                region.lastPatchSpans.clear();
                for (const auto& p : result.patches)
                    region.lastPatchSpans.push_back ({ p.outStart, p.outStart + p.length() });
            }
            else if (s.editsHash != 0)
                region.regionFullRenders.fetch_add (1);
            if (const double at = region.editAtMs.load(); at > 0.0)
            {
                region.editToPatchMs.store (juce::Time::getMillisecondCounterHiRes() - at);
                region.editAtMs.store (0.0);
            }
            t.setOutcome (JobTicket::published);
            {
                const std::lock_guard<std::mutex> lj (s.doc->lastJobMutex);
                auto& lj2 = s.doc->lastJob;
                lj2.ms = result.ms;
                lj2.reused = result.reused;
                lj2.jobMs = juce::Time::getMillisecondCounterHiRes() - jobStartMs;
                lj2.identity = identity;
                ++lj2.count;
            }
        }
        catch (const std::bad_alloc&)
        {
            outOfMemory();  // visible, never thrown, tried again later (see outOfMemory)
        }
        catch (...)
        {
            fail();         // anything else: visible, never thrown, not retried for these inputs
        }
    });
}

std::shared_ptr<JobTicket> NazoriDocumentController::makeRegionTicket (std::shared_ptr<CorrectSpec> sp,
                                                                       std::shared_ptr<const CorrectedRender> from,
                                                                       std::vector<std::shared_ptr<const RateCopy>> fromCopies)
{
    return std::make_shared<JobTicket> (sp->hash, [sp, from, fromCopies] (JobTicket& t)
    {
        const CorrectSpec& s = *sp;
        auto& region = *s.region;
        const juce::ScopeGuard done { [&s] { s.doc->rebuildRequested.store (true); } };
        // the full correction takes over (renderRegion said fullRenderNeeded, or the region render failed: the
        // previous audio keeps playing, DESIGN_edit.md 10.1)
        auto fallBack = [&] (bool failed)
        {
            const std::lock_guard<std::mutex> l (region.jobMutex);
            if (region.wantedCorrected.load() == s.hash)
            {
                region.fullNeededHash.store (s.hash);
                if (failed)
                    region.applyFailedHash.store (s.hash);
            }
            t.setOutcome (failed ? JobTicket::failed : JobTicket::superseded);
        };
        try
        {
            if (from == nullptr || from->base == nullptr || from->edit == nullptr || from->identity)
            {
                fallBack (false);
                return;
            }
            const EditBase& eb = *from->base;
            const RenderEditState& es = *from->edit;
            RegionJob job;
            job.target = eb.take();
            job.context = eb.context();
            job.targetAnalysis = &eb.targetAnalysis;
            job.referenceAnalysis = eb.noReference ? nullptr : &eb.referenceAnalysis;
            job.alignment = &eb.alignment;
            job.previous = &es.plan;
            job.targetOctaveSpans = eb.targetOctaveSpans;
            // the published render's notes serve while the edits give the same ones (else segmented again)
            job.notes = sameNotes (es.edits, s.edits) ? &es.notes : nullptr;
            job.edits = s.edits;
            job.refs = eb.refs;
            job.curveStep = 0.01;
            job.maxRegionSeconds = 10.0;
            job.numThreads = 1;
            // counted in the memory gate, never waiting (DESIGN_edit 9.3: as bounce threads)
            EngineBudget budget (false, [&t] { return t.isCancelled(); });
            job.memory = &budget;
            // the event's composition scratch (one call at a time; released before publishing under jobMutex)
            std::unique_lock<std::mutex> wsLock (region.workspaceMutex, std::try_to_lock);
            if (wsLock.owns_lock())
            {
                if (region.workspace == nullptr)
                    region.workspace = std::make_unique<EditWorkspace>();
                job.workspace = region.workspace.get();
            }
            RegionResult res;
            LaneProgress progress (t);
            const Status st = activeEngine().renderRegion (job, res, &progress);
            if (wsLock.owns_lock())
                wsLock.unlock();
            if (st == Status::cancelled || t.isCancelled())
            {
                t.setOutcome (JobTicket::cancelled);
                return;
            }
            if (st != Status::ok || res.fullRenderNeeded)
            {
                // out of memory / over the gate's limit is not the edit's fault: the full correction decides
                fallBack (st != Status::ok && st != Status::outOfMemory && st != Status::memoryLimit);
                return;
            }

            // the new render: the published one with the patches spliced into copies of the chunks they touch
            auto out = std::make_shared<CorrectedRender> (*from);
            out->hash = s.hash;
            out->editsHash = s.editsHash;
            out->revision = s.revision;
            out->previewSerial = s.previewSerial;
            out->consolidated = false;
            out->curves = std::move (res.curves);
            out->headLostSeconds = std::isfinite (res.plan.headLostSeconds) ? std::max (0.0, res.plan.headLostSeconds) : 0.0;
            out->tailLostSeconds = std::isfinite (res.plan.tailLostSeconds) ? std::max (0.0, res.plan.tailLostSeconds) : 0.0;
            auto& audio = out->audio;
            std::vector<std::pair<int64_t, int64_t>> changed;
            uint64_t patchSamples = 0;
            if (! spliceInto (audio, res.patches, t, changed, patchSamples))
            {
                t.setOutcome (JobTicket::cancelled);
                return;
            }
            // the continuation beyond the edges follows the new plan's edge displacement (as a full render makes it);
            // where it changed, the rate copies' edge blocks are converted again too
            if (eb.source != nullptr)
            {
                std::vector<std::vector<float>> pre, post;
                makeEdges (*eb.source, eb.a, eb.b, eb.ctxA, eb.ctxB, eb.sampleRate, eb.numChannels, res.plan, pre, post);
                if (pre != out->edgePre)
                    changed.push_back ({ -CorrectedRender::kEdgeSamples, 0 });
                if (post != out->edgePost)
                    changed.push_back ({ audio.length, audio.length + CorrectedRender::kEdgeSamples });
                out->edgePre = std::move (pre);
                out->edgePost = std::move (post);
            }
            auto es2 = std::make_shared<RenderEditState>();
            es2->notes = std::move (res.notes);
            es2->ghosts = es.ghosts;
            es2->report = std::move (res.report);
            es2->edits = s.edits;
            es2->plan = std::move (res.plan);
            out->plan = std::shared_ptr<const Plan> (es2, &es2->plan);
            out->edit = std::move (es2);
            // the rate copies: only the blocks the patches reach, converted again; the other chunks shared
            std::vector<std::shared_ptr<RateCopy>> copies;
            for (const auto& oc : fromCopies)
            {
                if (oc == nullptr)
                    continue;
                auto c = convert (*out, oc->rate, oc->start, oc->audio.length, t, oc.get(), &changed);
                if (c == nullptr)
                {
                    t.setOutcome (JobTicket::cancelled);
                    return;
                }
                c->key = correctedCopyKey (s.hash, oc->rate);
                c->placementKey = out->placementKey;
                copies.push_back (std::move (c));
            }

            const std::lock_guard<std::mutex> l (region.jobMutex);
            if (t.isCancelled())
            {
                t.setOutcome (JobTicket::cancelled);
                return;
            }
            // still wanted, and still on top of the render it was patched from (a full correction of these edits that
            // came first is never replaced by patches)
            if (region.wantedCorrected.load() != s.hash || region.corrected.get() != from)
            {
                t.setOutcome (JobTicket::superseded);
                return;
            }
            region.publishCorrected (std::move (out), s.doc->rcu);
            for (auto& c : copies)
                region.publishCopy (true, std::move (c), s.doc->rcu);
            region.state.store ((int) s.doneState());
            region.progress.store (1.0f);
            region.regionPatches.fetch_add (1);
            region.lastRegionPatchSamples.store (patchSamples);
            region.lastPatchSpans.clear();
            for (const auto& p : res.patches)
                region.lastPatchSpans.push_back ({ p.outStart, p.outStart + p.length() });
            if (const double at = region.editAtMs.load(); at > 0.0)
            {
                region.editToPatchMs.store (juce::Time::getMillisecondCounterHiRes() - at);
                region.editAtMs.store (0.0);
            }
            t.setOutcome (JobTicket::published);
        }
        catch (const std::bad_alloc&)
        {
            fallBack (false);
        }
        catch (...)
        {
            fallBack (true);
        }
    });
}

std::shared_ptr<JobTicket> NazoriDocumentController::makeCopyTicket (std::shared_ptr<CopySpec> sp)
{
    return std::make_shared<JobTicket> (sp->key, [sp] (JobTicket& t)
    {
        const CopySpec& s = *sp;
        try
        {
            auto c = convert (*s.base, s.rate, s.start, s.len, t);
            if (c == nullptr)
            {
                t.setOutcome (JobTicket::cancelled);
                return;
            }
            c->key = s.key;
            c->placementKey = s.base->placementKey;
            const std::lock_guard<std::mutex> l (s.region->jobMutex);
            if (t.isCancelled())
                t.setOutcome (JobTicket::cancelled);
            else if (s.automatic)
            {
                if (s.region->wantedAutomatic.load() != s.base->hash)
                    t.setOutcome (JobTicket::superseded);
                else
                {
                    s.region->publishAutomaticCopy (std::move (c), s.doc->rcu);
                    t.setOutcome (JobTicket::published);
                }
            }
            else if (s.region->wantedCorrected.load() != s.base->hash)
                t.setOutcome (JobTicket::superseded);
            else
            {
                s.region->publishCopy (true, std::move (c), s.doc->rcu);
                s.region->notifyHost.store (true);
                t.setOutcome (JobTicket::published);
            }
        }
        catch (...)
        {
            t.setOutcome (JobTicket::failed);
        }
    });
}

std::shared_ptr<JobTicket> NazoriDocumentController::makePassTicket (std::shared_ptr<PassSpec> sp)
{
    return std::make_shared<JobTicket> (sp->key, [sp] (JobTicket& t)
    {
        const PassSpec& s = *sp;
        try
        {
            const double F = s.cache->sampleRate, R = s.playbackRate;
            const int64_t rs = samplePos (s.startPB, R), re = samplePos (s.startPB + s.durPB, R);
            if (re <= rs)
            {
                t.setOutcome (JobTicket::superseded);
                return;
            }
            const int64_t from = conversionOrigin (*s.cache, s.startMod, F, R);
            auto out = std::make_shared<RateCopy>();
            out->key = s.key;
            out->rate = R;
            out->start = rs;
            // straight into chunks; each chunk's first position is computed from its own first output (whole samples)
            const int64_t len = re - rs;
            auto& a = out->audio;
            a.length = len;
            a.chunks.assign ((size_t) s.cache->numChannels(), {});
            for (int64_t k = 0; k < ChunkedAudio::numChunksFor (len); ++k)
            {
                const int64_t c0 = k * ChunkedAudio::kChunkSamples, cLen = std::min (ChunkedAudio::kChunkSamples, len - c0);
                const double firstPos = ((double) (rs + c0) / R - s.startPB + s.startMod) * F - (double) from;
                for (int c = 0; c < s.cache->numChannels(); ++c)
                {
                    if (t.isCancelled())
                    {
                        t.setOutcome (JobTicket::cancelled);
                        return;
                    }
                    auto chunk = std::make_shared<ChunkedAudio::Chunk> ((size_t) cLen);
                    Resampler::process (s.cache->channels[(size_t) c].data() + (from - s.cache->start), s.cache->end() - from,
                                        F, chunk->data(), cLen, R, firstPos);
                    a.chunks[(size_t) c].push_back (std::move (chunk));
                }
            }
            const std::lock_guard<std::mutex> l (s.region->jobMutex);
            if (t.isCancelled())
            {
                t.setOutcome (JobTicket::cancelled);
                return;
            }
            s.region->publishCopy (false, std::move (out), s.doc->rcu);
            s.region->notifyHost.store (true);
            t.setOutcome (JobTicket::published);
        }
        catch (...)
        {
            t.setOutcome (JobTicket::failed);
        }
    });
}

//==============================================================================
// scheduling (message thread)

void NazoriDocumentController::ensureReadJob (NazoriAudioSource& s)
{
    auto sh = s.shared;
    const std::lock_guard<std::mutex> l (sh->jobMutex);
    if (sh->wants.empty() || sh->readStatus.load() != (int) SourceShared::ReadStatus::ok)
        return;
    auto missing = sh->missingWants();
    if (missing.empty())
        return;
    if (! sh->hasReader.load())
        return;         // no sample access: nothing can be read until the host enables it
    auto spec = std::make_shared<ReadSpec>();
    spec->doc = doc;
    spec->source = sh;
    spec->ranges = std::move (missing);
    auto ticket = makeReadTicket (spec);
    if (sh->readTicket != nullptr && sh->readTicket->isPending())
    {
        // a running read publishes its ranges one by one: what is missing now may be the rest of it
        if (sh->readTicket->key == ticket->key || sh->readWantKey == sh->wantKey())
            return;                     // already on its way
        sh->readTicket->cancel();       // older ranges
    }
    sh->readTicket = std::move (ticket);
    sh->readWantKey = sh->wantKey();
    runner.submit (sh->readTicket, true);
}

void NazoriDocumentController::updateSourceWants (std::vector<double>& rates)
{
    {
        const std::lock_guard<std::mutex> l (ratesMutex);
        rates.clear();
        for (const auto& [r, n] : ratesInUse)
            rates.push_back (r);
    }
    auto* d = getDocument();
    if (d == nullptr)
        return;
    for (auto* s : d->getAudioSources<NazoriAudioSource>())
    {
        if (s->isDeactivatedForUndoHistory())
            continue;
        auto& sh = *s->shared;
        const double F = s->getSampleRate();
        const int64_t total = s->getSampleCount();
        // (a take starts up to one raster step before its event: 10 ms at the usual rates, 250 ms at 48048 Hz)
        const auto margin = (int64_t) std::ceil (kCacheMarginSeconds * F) + analysisRaster (F);
        std::vector<SampleRange> wants;
        for (auto* m : s->getAudioModifications<NazoriAudioModification>())
            for (auto* r : m->getPlaybackRegions<NazoriPlaybackRegion>())
            {
                if (! isActive (*r))
                    continue;
                int64_t ms = 0, me = 0;
                regionSamples (*r, ms, me);
                const int64_t ra = std::max<int64_t> (0, ms - margin), rb = std::min<int64_t> (total, me + margin);
                if (rb > ra)
                    wants.push_back ({ ra, rb });
            }
        SourceShared::normalise (wants);
        {
            const std::lock_guard<std::mutex> l (sh.jobMutex);
            if (wants.empty())
            {
                // no event uses this source any more: free its audio
                sh.wants.clear();
                if (sh.readTicket != nullptr)
                    sh.readTicket->cancel();
                if (sh.cache.get() != nullptr)
                    sh.cache.publish (nullptr, doc->rcu);
                continue;
            }
            int64_t sum = 0;
            for (const auto& w : wants)
                sum += w.second - w.first;
            if (wants != sh.wants)
            {
                sh.wants = std::move (wants);
                sh.dropUnused (doc->rcu);
                if (sh.readStatus.load() == (int) SourceShared::ReadStatus::failed && sh.failureKey != sh.wantKey())
                    sh.resetReadFailures();     // another range: worth another try
            }
            const bool tooLong = F > 0.0 && sum > maxCacheSamples (F, s->getChannelCount());
            if (tooLong)
            {
                sh.readStatus.store ((int) SourceShared::ReadStatus::tooLong);
                if (sh.readTicket != nullptr)
                    sh.readTicket->cancel();
            }
            else if (sh.readStatus.load() == (int) SourceShared::ReadStatus::tooLong)
                sh.readStatus.store ((int) SourceShared::ReadStatus::ok);
        }
        ensureReadJob (*s);
    }
}

void NazoriDocumentController::scheduleWorkImpl()
{
    // not while the host edits the graph or restores (didEndEditing runs this after the host's editing flag is
    // cleared, but before the gate for the renderers opens)
    if (getDocumentController()->isHostEditingDocument() || restoring)
    {
        requestRebuild();       // done in didEndEditing / after the restore
        return;
    }
    doc->rebuildRequested.store (false);
    takeKeysOfBounce();

    // the note editor: the track of the event it shows (its events get the 자동 compare render in compare mode 1; in
    // the track view (F8) they all keep their layers, and its targets without a reference are analysed)
    const auto regions = allRegions();
    const juce::ARARegionSequence* editorTrack = nullptr;
    for (auto* r : regions)
        if (r == editorEvent.load() && isActive (*r))
            editorTrack = r->getRegionSequence();
    editorTrackSeq.store (trackViewOn.load() ? editorTrack : nullptr);

    const auto decided = resolveRoles();
    propagateMixes (*decided);          // a track's mix reaches its new events; the table then knows it
    decided->setKeys (songKeys, keysFrom, harmonyTracks);
    applyRoleTable (*decided);
    propagateScales (*decided);         // (P2 F5) ... and so does its key / scale
    rememberTracks (*decided);
    std::shared_ptr<const RoleTable> table = decided;
    for (;;)
    {
        {
            const std::lock_guard<std::mutex> l (rolesMutex);
            if (! keysOfBounce.has_value())
            {
                roles = table;
                break;
            }
        }
        takeKeysOfBounce();             // (a bounce has found the song's keys in this moment)
        decided->setKeys (songKeys, keysFrom, harmonyTracks);
        applyRoleTable (*decided);
    }
    lastReference = table->reference;

    std::vector<double> rates;
    updateSourceWants (rates);
    const double nowMs = juce::Time::getMillisecondCounterHiRes();

    for (auto* r : regions)
        noteOutcome (*r->shared);       // before any inputs are decided: they depend on it (goesOnBeyond)

    // per modification: the keys of the take references its events' corrections were made with, as long as every one of
    // them has the correction it keeps (else none: ModificationShared::keepRefs waits)
    std::map<ModificationShared*, std::optional<std::vector<uint64_t>>> refsInUse;
    std::set<ModificationShared*> following;                    // those with an event under an edited reference
    bool busy = false;                                          // a correction is being made, or waits for its audio

    for (auto* r : regions)
    {
        auto& inUse = refsInUse.try_emplace (r->getAudioModification<NazoriAudioModification>()->shared.get(),
                                             std::vector<uint64_t>()).first->second;
        const auto kept = std::exchange (inUse, std::nullopt);      // (put back below, with this event's)
        if (! isActive (*r))
            continue;
        auto& sh = *r->shared;
        auto* src = r->getAudioModification()->getAudioSource<NazoriAudioSource>();
        auto& ss = *src->shared;
        const double F = src->getSampleRate();
        const auto sourceStatus = (SourceShared::ReadStatus) ss.readStatus.load();

        const std::lock_guard<std::mutex> l (sh.jobMutex);
        table = currentRoles();          // (as decided above, with the song's keys a bounce may have found since)
        std::vector<uint64_t> keep;      // copy tickets still wanted
        auto pendingCopy = [&sh] (uint64_t key)
        {
            for (auto& t : sh.copyTickets)
                if (t->key == key && t->isPending())
                    return true;
            return false;
        };
        auto submitCopy = [this, &sh] (std::shared_ptr<JobTicket> t)
        {
            sh.copyTickets.push_back (t);
            runner.submit (std::move (t), true);
        };

        // the original converted to every other playback rate in use (references, and targets while their
        // correction is being made or when A/B plays the original)
        for (double R : rates)
        {
            if (R == F)
                continue;
            auto ps = std::make_shared<PassSpec>();
            const bool ready = buildPassSpec (*r, R, *ps);
            keep.push_back (ps->key);
            if (RegionShared::find (sh.passCopies, ps->key) != nullptr || pendingCopy (ps->key) || ! ready)
                continue;
            submitCopy (makePassTicket (ps));   // (real time converts on the fly until it is there: PlaybackRenderer)
        }

        // the correction
        uint64_t wanted = 0, placement = 0;
        bool pending = false;
        bool automaticWanted = false;
        JobState state = JobState::idle;
        // the 자동 compare render (DESIGN_edit.md 8.6) is dropped when the note editor closes or shows another track
        auto dropAutomatic = [this, &sh]
        {
            sh.wantedAutomatic.store (0);
            if (sh.automaticTicket != nullptr)
            {
                sh.automaticTicket->cancel();
                sh.automaticTicket.reset();
            }
            if (sh.automatic.get() != nullptr)
                sh.automatic.publish (nullptr, doc->rcu);
            for (auto& slot : sh.automaticCopies)
                if (slot.get() != nullptr)
                    slot.publish (nullptr, doc->rcu);
        };
        const bool isTarget = table->roleOf (r->getRegionSequence()) == Role::target;     // (else: the reference)
        // an event of the reference track the note editor shows is analysed too, for its notes; correctionWanted stays off
        // until one of them is edited: it plays its recording
        if (sh.correctionWanted.load() || (! isTarget && shownInEditor (*r) && ! activeEngine().isStub))
        {
            auto cs = std::make_shared<CorrectSpec>();
            const auto built = buildCorrectSpec (*r, *table, *cs, true);
            if (built == Built::noReference)
                state = isTarget ? JobState::noReference : JobState::idle;
            else
            {
                wanted = cs->hash;
                placement = cs->placementKey;
                if (! cs->editedRefs.empty())
                    following.insert (cs->modification.get());
                const JobState doneState = cs->doneState();
                // an edit changed this region's correction: the time from the edit to its audio is measured (the
                // test command edit-state; DESIGN_edit 10.2)
                if (editChangeMs > 0.0 && sh.wantedCorrected.load() != wanted)
                    sh.editAtMs.store (editChangeMs);
                if (sh.wantedCorrected.load() != wanted)
                    sh.enrichedHash.store (0);      // other inputs: if these come back, their render may be made without
                                                    // layers again, and the note editor has to ask once more
                sh.wantedCorrected.store (wanted);
                sh.wantedHold.store ((cs->holdHead ? 1 : 0) + (cs->holdTail ? 2 : 0));
                sh.wantedPlacement.store (placement);
                sh.wantedTargetKey.store (cs->targetKey);
                sh.wantedReferenceKey.store (cs->referenceKey);
                const Params prm = getParams();
                auto addCopies = [&] (CorrectSpec& spec)
                {
                    spec.copies.clear();
                    for (double R : rates)
                        if (R != F)
                            spec.copies.push_back ({ R, samplePos (r->getStartInPlaybackTime() - prm.maxShiftSeconds(), R),
                                                     samplePos (r->getEndInPlaybackTime() + prm.maxShiftSeconds(), R)
                                                         - samplePos (r->getStartInPlaybackTime() - prm.maxShiftSeconds(), R) });
                };
                const bool correctPending = sh.correctTicket != nullptr && sh.correctTicket->key == wanted
                                            && sh.correctTicket->isPending();
                auto cur = sh.corrected.get();
                if (cur != nullptr && cur->hash == wanted)
                {
                    state = doneState;
                    if (kept.has_value() && (isTarget || cs->editsHash != 0) && ! cs->edgesOpen)
                    {
                        inUse = kept;
                        inUse->push_back (cur->refsKey);
                    }
                    if (! cur->identity)
                        for (double R : rates)
                        {
                            if (R == F)
                                continue;
                            const uint64_t key = correctedCopyKey (wanted, R);
                            keep.push_back (key);
                            if (RegionShared::find (sh.correctedCopies, key) != nullptr || pendingCopy (key))
                                continue;
                            auto cp = std::make_shared<CopySpec>();
                            if (buildCopySpec (*r, cur, R, *cp))
                                submitCopy (makeCopyTicket (cp));
                        }
                    if (built != Built::ok)
                    {
                        // what plays is right, but some of the audio is being read again (a source that was in the host's undo
                        // history): what is still to be made from it waits for that, which runs this again
                    }
                    else if (! cur->consolidated)
                    {
                        // region patches play: the full correction of the same edits follows kConsolidateMs after the
                        // event's last edit (DESIGN_edit 9.1 step 7; not while a drag runs)
                        const double due = sh.lastEditMs.load() + kConsolidateMs;
                        if (cs->previewSerial == 0 && ! correctPending)
                        {
                            if (nowMs >= due)
                            {
                                cs->consolidate = true;
                                addCopies (*cs);
                                if (sh.correctTicket != nullptr)
                                    sh.correctTicket->cancel();
                                sh.correctTicket = makeCorrectTicket (cs);
                                runner.submit (sh.correctTicket);
                                sh.consolidations.fetch_add (1);
                            }
                            else
                                armRetry (*doc, due);
                        }
                    }
                    else if (cs->keepLayers && cur->edit == nullptr && sh.enrichedHash.load() != wanted
                             && ! activeEngine().isStub && ! correctPending)
                    {
                        // the note editor shows an event whose render kept no layers (made before it was selected):
                        // made once more with them, so its edits compose and render as regions
                        sh.enrichedHash.store (wanted);
                        auto en = std::make_shared<CorrectSpec> (*cs);
                        en->enrich = true;
                        addCopies (*en);
                        if (sh.correctTicket != nullptr)
                            sh.correctTicket->cancel();
                        sh.correctTicket = makeCorrectTicket (en);
                        runner.submit (sh.correctTicket);
                    }
                }
                else if (sh.failedCorrected.load() == wanted)
                    state = (JobState) sh.failedState.load();
                else if (built == Built::waitingAudio)
                {
                    bool reading = false;
                    for (const auto& m : cs->missing)
                        reading = reading || m.source->hasReader.load();
                    state = cs->givenUp ? (cs->tooLong ? JobState::tooLong : JobState::readError)
                                        : reading ? JobState::reading : JobState::waiting;
                }
                else if (correctPending)
                    pending = true;             // queued or running: its progress is shown
                else if (sh.regionTicket != nullptr && sh.regionTicket->key == wanted && sh.regionTicket->isPending())
                    pending = true;             // a region job: the previous render plays meanwhile
                else if (sh.retryHash.load() == wanted && juce::Time::getMillisecondCounterHiRes() < sh.retryAtMs.load())
                {
                    // ran out of memory last time: tried again at retryAtMs (the timer runs scheduleWork then)
                    state = JobState::error;
                    armRetry (*doc, sh.retryAtMs.load());
                }
                else if (cur != nullptr && cur->base != nullptr && cur->edit != nullptr && ! cur->identity
                         && ! cur->automaticOnly && cur->baseHash == cs->baseHash && cur->placementKey == cs->placementKey
                         && cur->base->refs.valid && sh.fullNeededHash.load() != wanted)
                {
                    // an edit of an event whose render (with its layers) is published for the same non-edit inputs:
                    // only the regions the edit changes are rendered again, on the interactive lane (DESIGN_edit 9.1
                    // step 2); the rate copies of that render are patched with it
                    std::vector<std::shared_ptr<const RateCopy>> fromCopies;
                    for (const auto& slot : sh.correctedCopies)
                        if (auto c = slot.get(); c != nullptr && c->key == correctedCopyKey (cur->hash, c->rate))
                            fromCopies.push_back (std::move (c));
                    if (sh.regionTicket != nullptr)
                        sh.regionTicket->cancel();
                    sh.regionTicket = makeRegionTicket (cs, cur, std::move (fromCopies));
                    lane.submit (sh.regionTicket, &sh, doc.get());
                    pending = true;
                }
                else
                {
                    // nothing for these inputs yet, or the last result for them was replaced (another playback
                    // rate, a late job), or a region render is not possible: make it in full
                    if (sh.correctTicket != nullptr)
                        sh.correctTicket->cancel();
                    addCopies (*cs);
                    // only the edits differ from what plays (the reference was edited): what they do not reach stays, and the
                    // full correction follows as after an edit of its own
                    if (cur != nullptr && cur->plan != nullptr && cs->followKey != 0 && cur->followKey == cs->followKey
                        && cur->placementKey == cs->placementKey && ! cur->automaticOnly)
                    {
                        cs->from = cur;
                        for (const auto& slot : sh.correctedCopies)
                            if (auto c = slot.get(); c != nullptr && c->key == correctedCopyKey (cur->hash, c->rate))
                                cs->fromCopies.push_back (std::move (c));
                        sh.lastEditMs.store (nowMs);
                    }
                    sh.correctTicket = makeCorrectTicket (cs);
                    runner.submit (sh.correctTicket);
                    state = JobState::analysing;
                    sh.progress.store (0.0f);
                    pending = true;
                }

                // the 자동 compare render (DESIGN_edit 8.6): made while compare mode 1 is on, for the events of the
                // note editor's track whose edits pin something (else the final render is the automatic one)
                // Not for the reference: what was changed there is what the automatic correction follows, so 자동 has it too
                if (getCompareMode() == 1 && isTarget && editorTrack != nullptr && r->getRegionSequence() == editorTrack
                    && built == Built::ok)
                {
                    auto autoEdits = cs->edits.automaticPart();
                    if (! (autoEdits == cs->edits))
                    {
                        automaticWanted = true;
                        auto as = std::make_shared<CorrectSpec> (*cs);
                        as->edits = std::move (autoEdits);
                        as->editsHash = as->edits.hash();
                        as->hash = editedHash (as->baseHash, as->editsHash);
                        as->automaticOnly = true;
                        as->keepLayers = as->enrich = as->consolidate = false;
                        as->previewSerial = 0;
                        as->from.reset();
                        as->fromCopies.clear();
                        addCopies (*as);
                        sh.wantedAutomatic.store (as->hash);
                        auto ac = sh.automatic.get();
                        if (ac != nullptr && ac->hash == as->hash)
                        {
                            if (! ac->identity)
                                for (double R : rates)
                                {
                                    if (R == F)
                                        continue;
                                    const uint64_t key = correctedCopyKey (as->hash, R);
                                    keep.push_back (key);
                                    if (RegionShared::find (sh.automaticCopies, key) != nullptr || pendingCopy (key))
                                        continue;
                                    auto cp = std::make_shared<CopySpec>();
                                    if (buildCopySpec (*r, ac, R, *cp))
                                    {
                                        cp->automatic = true;
                                        submitCopy (makeCopyTicket (cp));
                                    }
                                }
                        }
                        else if (! (sh.automaticTicket != nullptr && sh.automaticTicket->key == as->hash
                                    && sh.automaticTicket->isPending()))
                        {
                            if (sh.automaticTicket != nullptr)
                                sh.automaticTicket->cancel();
                            sh.automaticTicket = makeCorrectTicket (as);
                            runner.submit (sh.automaticTicket);
                        }
                    }
                    else
                        sh.wantedAutomatic.store (0);   // nothing pinned: 자동 = the final render
                }
            }
        }
        else if (isTarget)
            state = JobState::noReference;
        if (! isTarget && wanted == 0 && ! r->getAudioModification<NazoriAudioModification>()->edits->empty())
            inUse = kept;               // (an unedited event of the reference beside an edited one of the same recording needs none)

        // the automatic render: kept (cached) while the editor shows this track, dropped otherwise
        if (! automaticWanted && (editorTrack == nullptr || r->getRegionSequence() != editorTrack || wanted == 0))
            dropAutomatic();

        if (wanted == 0)
        {
            sh.wantedCorrected.store (0);
            sh.wantedPlacement.store (0);
            sh.wantedTargetKey.store (0);
            sh.wantedReferenceKey.store (0);
            for (auto* tk : { &sh.correctTicket, &sh.regionTicket })
                if (*tk != nullptr)
                {
                    (*tk)->cancel();
                    tk->reset();
                }
        }
        else
        {
            // older work nobody wants any more
            for (auto* tk : { &sh.correctTicket, &sh.regionTicket })
                if (*tk != nullptr && (*tk)->key != wanted)
                {
                    (*tk)->cancel();
                    tk->reset();
                }
        }
        // (with keys a bounce found since the roles were applied, whether it is corrected at all is still to be decided: followKeys)
        sh.wantedKeys.store (table->keysId == decided->keysId ? table->keysId : 0);
        // copy jobs for keys nobody wants any more stop; finished ones are forgotten
        for (auto& t : sh.copyTickets)
            if (std::find (keep.begin(), keep.end(), t->key) == keep.end())
                t->cancel();
        sh.copyTickets.erase (std::remove_if (sh.copyTickets.begin(), sh.copyTickets.end(),
                                              [] (const std::shared_ptr<JobTicket>& t) { return ! t->isPending() || t->isCancelled(); }),
                              sh.copyTickets.end());

        // the region's own audio cannot be read: whatever its role, it cannot play
        if (state == JobState::idle || state == JobState::noReference || state == JobState::done)
            if (sourceStatus != SourceShared::ReadStatus::ok)
                state = sourceStatus == SourceShared::ReadStatus::tooLong ? JobState::tooLong : JobState::readError;
        busy = busy || pending || state == JobState::waiting || state == JobState::reading || state == JobState::analysing;
        if (! pending)
        {
            sh.state.store ((int) state);
            if (state != JobState::done)
                sh.progress.store (0.0f);
        }
    }
    editChangeMs = 0.0;         // every region an edit changed is stamped now
    for (const auto& [modification, keys] : refsInUse)
    {
        if (keys.has_value())
            modification->keepRefs (*keys);
        const bool follows = following.count (modification) != 0;
        if (modification->followsEdits.exchange (follows) != follows)
            modification->archiveChanged.store (true);
    }
    settleKeys (table, busy);
}

//==============================================================================
// bounce (Realtime::no)

bool NazoriDocumentController::collectBounceWork (NazoriPlaybackRegion& r, double R, std::vector<std::shared_ptr<BounceWork>>& out)
{
    try { return collectBounceWorkImpl (r, R, out); }
    catch (...) { return true; }
}

/** The part [a, b) of a source a bounce has to read first. */
void NazoriDocumentController::addBounceRead (const std::shared_ptr<SourceShared>& s, int64_t a, int64_t b,
                                              std::vector<std::shared_ptr<BounceWork>>& out)
{
    if (s->readStatus.load() != (int) SourceShared::ReadStatus::ok)
        return;                     // cannot be read: the renderer flags the bounce as incomplete
    for (auto& w : out)
        if (w->kind == BounceWork::Kind::read && w->read->source == s)
        {
            w->read->ranges.push_back ({ a, b });
            return;
        }
    auto w = std::make_shared<BounceWork>();
    w->kind = BounceWork::Kind::read;
    w->read = std::make_shared<ReadSpec>();
    w->read->doc = doc;
    w->read->source = s;
    w->read->ranges.push_back ({ a, b });
    out.push_back (std::move (w));
}

/** A bounce: an event's inputs are wanted anew when its edges are treated in another way than they were decided for, or when
    another event with the same takes (a copied chorus) has shown meanwhile that their correction counts the song's keys. As
    scheduleWork would do, which the message thread may not get to during a bounce; nothing where it has just decided
    ('was': the hash wanted before the spec was built). */
void NazoriDocumentController::adoptHold (const CorrectSpec& cs, RegionShared& sh, uint64_t was)
{
    const int hold = (cs.holdHead ? 1 : 0) + (cs.holdTail ? 2 : 0);
    if (hold == sh.wantedHold.load() && ! (was == cs.plainHash && was != cs.hash))
        return;
    const std::lock_guard<std::mutex> l (sh.jobMutex);
    if (sh.wantedCorrected.load() != was)
        return;
    sh.enrichedHash.store (0);
    sh.wantedCorrected.store (cs.hash);
    sh.wantedHold.store (hold);
}

/** Lists the correction an event has none of yet for the inputs wanted now, or the audio to be read for it first. False:
    none can be made (no reference under it, audio that cannot be read, tried too often): the original plays. */
bool NazoriDocumentController::listCorrection (NazoriPlaybackRegion& r, const RoleTable& table, double R,
                                               std::vector<std::shared_ptr<BounceWork>>& out, bool ofAnother)
{
    for (const auto& w : out)
        if (w->kind == BounceWork::Kind::correct && w->correct->region == r.shared)
            return true;                // (listed for the event beside it)
    const auto cur = r.shared->corrected.get();
    const uint64_t was = r.shared->wantedCorrected.load();
    auto cs = std::make_shared<CorrectSpec>();
    const auto built = buildCorrectSpec (r, table, *cs, true);
    if (built != Built::noReference)
        adoptHold (*cs, *r.shared, was);
    if (r.shared->bounceHash.load() == cs->hash && r.shared->bounceTries.load() >= RegionShared::kMaxBounceTries)
        return false;
    if (built == Built::ok)
    {
        // the consolidation of patches that play already: not shown as work in progress
        cs->consolidate = cur != nullptr && cur->hash == cs->hash;
        if (R != cs->F)
        {
            const Params p = getParams();
            const int64_t s0 = samplePos (r.getStartInPlaybackTime() - p.maxShiftSeconds(), R);
            cs->copies.push_back ({ R, s0, samplePos (r.getEndInPlaybackTime() + p.maxShiftSeconds(), R) - s0 });
        }
        auto w = std::make_shared<BounceWork>();
        w->kind = BounceWork::Kind::correct;
        w->correct = std::move (cs);
        out.push_back (std::move (w));
        return true;
    }
    if (built != Built::waitingAudio || cs->givenUp)
        return false;
    if (ofAnother)                      // (a track the host gives no access to is not waited for by the others)
        for (const auto& m : cs->missing)
            if (! m.source->hasReader.load())
                return false;
    for (const auto& m : cs->missing)
        addBounceRead (m.source, m.a, m.b, out);
    return true;                        // the correction follows once the audio is read
}

/** The song's keys may be found by a bounce (settleSong) while the message thread does not get to scheduleWork: what an event
    wants is decided here again by them, as it does. False: it is being decided elsewhere just now, the next round looks again. */
bool NazoriDocumentController::followKeys (NazoriPlaybackRegion& r, const RoleTable& table)
{
    auto& sh = *r.shared;
    if (sh.wantedKeys.load() == table.keysId)
        return true;
    const auto* track = table.find (r.getRegionSequence());
    if (track == nullptr || track->resolved != Role::target || track->mix.harmony == harmony::Mode::off)
        return true;                    // (nothing of it depends on them)
    bool covered = false;
    if (table.reference != nullptr)
        for (auto* x : table.reference->getPlaybackRegions<NazoriPlaybackRegion>())
            covered = covered || (isActive (*x) && x->getTimeRange().intersects (r.getTimeRange()));
    const uint64_t was = sh.wantedCorrected.load();
    CorrectSpec cs;
    const auto built = buildCorrectSpec (r, table, cs, false);
    // (as applyRoleTable decides it)
    const bool wants = covered || cs.keepLayers || ! cs.edits.empty() || track->correctedAlone();
    const bool some = wants && built != Built::noReference;
    const std::lock_guard<std::mutex> l (sh.jobMutex);
    if (sh.wantedCorrected.load() != was || currentRoles().get() != &table)
        return false;
    sh.correctionWanted.store (wants);
    if ((some ? cs.hash : 0) != was)
        sh.enrichedHash.store (0);
    sh.wantedCorrected.store (some ? cs.hash : 0);
    sh.wantedHold.store (some ? (cs.holdHead ? 1 : 0) + (cs.holdTail ? 2 : 0) : 0);
    sh.wantedPlacement.store (some ? cs.placementKey : 0);
    sh.wantedTargetKey.store (some ? cs.targetKey : 0);
    sh.wantedReferenceKey.store (some ? cs.referenceKey : 0);
    sh.wantedKeys.store (table.keysId);
    return true;
}

/** The correction of a harmony voice goes by the song's keys, and these by the notes of every take of the song. A bounce may start
    before they are known, right after a song was opened: it then has every event's first correction made, finds the keys as the
    message thread does (settleKeys) and goes on by them, so it gives what a later one gives. False: the work for that is listed,
    or the keys are others from here on; this event's turn comes in the next round. */
bool NazoriDocumentController::settleSong (NazoriPlaybackRegion& r, const std::shared_ptr<const RoleTable>& table, double R,
                                           std::vector<std::shared_ptr<BounceWork>>& out)
{
    auto& sh = *r.shared;
    const auto* track = table->find (r.getRegionSequence());
    if (track == nullptr || track->resolved != Role::target || track->mix.harmony == harmony::Mode::off || activeEngine().isStub)
        return true;
    auto mark = [&]
    {
        return Hash64().add (sh.wantedCorrected.load()).add (table->serial).get();
    };
    if (sh.songSettled.load() == mark())
        return true;
    bool missing = false;
    auto known = [&] (NazoriPlaybackRegion& x)          // it has the correction it wants, or can have none
    {
        if (! followKeys (x, *table) || ! settleEdges (x, *table, R, out)
            || (! noteOutcome (*x.shared) && listCorrection (x, *table, R, out, &x != &r)))
            missing = true;
        else
            return true;
        return false;
    };
    // may its track sing a harmony? The first corrections of its events tell it: what is found on one of them decides how the
    // others are taken, down to a single note or a line without a reference under it
    bool harmony = track->correctedAlone();
    if (! harmony)
        for (auto* x : track->seq->getPlaybackRegions<NazoriPlaybackRegion>())
            if (isActive (*x) && known (*x))
                if (const auto c = x->shared->corrected.get(); c != nullptr && c->hash == x->shared->wantedCorrected.load())
                    harmony = harmony || (c->harmony != nullptr && c->harmony->dependsOnKeys);
    if (missing)
        return false;
    if (harmony)
    {
        // (its own track first: several bounce threads then do not all begin with the same one)
        const size_t own = (size_t) (track - table->seqs.data()), n = table->seqs.size();
        for (size_t i = 0; i < n; ++i)
            if (const auto& s = table->seqs[(own + i) % n]; s.resolved == Role::target)
                for (auto* x : s.seq->getPlaybackRegions<NazoriPlaybackRegion>())
                    if (isActive (*x))
                        known (*x);
        if (missing)
            return false;
        if (const auto found = lookForKeys (*table))
        {
            if (replaceKeys (table, *found, true))
                requestRebuild();
            return false;
        }
    }
    sh.songSettled.store (mark());
    return true;
}

bool NazoriDocumentController::beingMade (const BounceWork& w)
{
    if (w.kind != BounceWork::Kind::correct)
        return false;
    auto& sh = *w.correct->region;
    const std::lock_guard<std::mutex> l (sh.jobMutex);
    return sh.correctTicket != nullptr && sh.correctTicket->key == w.correct->hash && sh.correctTicket->getState() == JobTicket::running;
}

/** Whether an event beside this one on the same recording is corrected decides how this one's edge is treated
    (goesOnBeyond), so a bounce makes that event's correction first: it may start right after a song was opened, and gives
    then what a later one gives. False: this event's turn comes in the next round. The inputs wanted are decided here again
    if the edges are treated in another way now (the message thread may not get to scheduleWork during a bounce). */
bool NazoriDocumentController::settleEdges (NazoriPlaybackRegion& r, const RoleTable& table, double R,
                                            std::vector<std::shared_ptr<BounceWork>>& out)
{
    auto& sh = *r.shared;
    const uint64_t wanted = sh.wantedCorrected.load();
    if (wanted == 0 || sh.edgesSettled.load() == wanted || table.reference == nullptr
        || table.roleOf (r.getRegionSequence()) != Role::target)
        return true;
    bool settled = true;
    for (const bool head : { true, false })
        anyBeyond (r, head, table.reference, [&] (NazoriPlaybackRegion& x)
        {
            if (! noteOutcome (*x.shared) && listCorrection (x, table, R, out))
                settled = false;
            return false;               // (every one of them)
        });
    if (! settled)
        return false;
    const int hold = (goesOnBeyond (r, true, table.reference) ? 0 : 1) + (goesOnBeyond (r, false, table.reference) ? 0 : 2);
    if (hold != sh.wantedHold.load())
    {
        CorrectSpec cs;
        if (buildCorrectSpec (r, table, cs, false) != Built::noReference)
            adoptHold (cs, sh, wanted);
    }
    sh.edgesSettled.store (sh.wantedCorrected.load());
    return true;
}

bool NazoriDocumentController::collectBounceWorkImpl (NazoriPlaybackRegion& r, double R,
                                                      std::vector<std::shared_ptr<BounceWork>>& out)
{
    if (! isActive (r) || ! (R > 0.0))
        return true;
    auto* src = r.getAudioModification()->getAudioSource<NazoriAudioSource>();
    auto ss = src->shared;
    auto& sh = *r.shared;
    const double F = src->getSampleRate();

    bool needOriginal = true;
    const auto table = currentRoles();
    if (table != nullptr && ! (followKeys (r, *table) && settleEdges (r, *table, R, out) && settleSong (r, table, R, out)))
        return false;
    if (sh.correctionWanted.load())
    {
        const uint64_t wanted = sh.wantedCorrected.load();
        if (wanted != 0 && sh.failedCorrected.load() != wanted)
        {
            auto cur = sh.corrected.get();
            // a bounce takes only a CONSOLIDATED render of the wanted inputs (DESIGN_edit.md 9.1 step 8): region
            // patches of the note editor play in real time; the bounce makes the full correction itself, which is
            // what a reload of the song plays
            if (cur != nullptr && cur->hash == wanted && cur->consolidated)
            {
                if (! cur->identity)
                {
                    needOriginal = false;
                    if (R != F && RegionShared::find (sh.correctedCopies, correctedCopyKey (wanted, R)) == nullptr)
                    {
                        auto w = std::make_shared<BounceWork>();
                        w->kind = BounceWork::Kind::copy;
                        w->copy = std::make_shared<CopySpec>();
                        if (buildCopySpec (r, cur, R, *w->copy))
                            out.push_back (std::move (w));
                    }
                }
            }
            else if (table != nullptr)
                needOriginal = ! listCorrection (r, *table, R, out);
        }
    }
    if (! needOriginal)
        return true;

    int64_t ms = 0, me = 0;
    regionSamples (r, ms, me);
    const int64_t pad = R == F ? 0 : Resampler::support (F, R) + 4;
    auto cache = ss->cache.get();
    const bool covered = cache != nullptr && cache->generation == ss->generation.load() && cache->covers (ms - pad, me + pad);
    if (R == F)
    {
        if (! covered)
            addBounceRead (ss, ms - pad, me + pad, out);
        return true;
    }
    auto ps = std::make_shared<PassSpec>();
    const bool ready = buildPassSpec (r, R, *ps);
    if (RegionShared::find (sh.passCopies, ps->key) != nullptr)
        return true;
    if (! ready)
    {
        addBounceRead (ss, ms - pad, me + pad, out);
        return true;
    }
    auto w = std::make_shared<BounceWork>();
    w->kind = BounceWork::Kind::pass;
    w->pass = std::move (ps);
    out.push_back (std::move (w));
    return true;
}

void NazoriDocumentController::runBounceWork (BounceWork& w) noexcept
{
    onBounceThread = true;
    const juce::ScopeGuard notAnyMore { [] { onBounceThread = false; } };
    try
    {
        switch (w.kind)
        {
            case BounceWork::Kind::read:
                runBounceRead (*w.read);
                break;
            case BounceWork::Kind::correct:
            {
                auto& sh = *w.correct->region;
                // (a worker, or a bounce of another track, may have made it since it was listed)
                if (const auto cur = sh.corrected.get(); cur != nullptr && cur->consolidated && cur->hash == sh.wantedCorrected.load()
                                                         && (cur->hash == w.correct->hash || cur->hash == w.correct->withKeys.hash))
                {
                    sh.bounceTries.store (0);
                    break;
                }
                std::shared_ptr<JobTicket> t;
                {
                    // the job a worker has not started yet runs here instead (no waiting for a worker)
                    const std::lock_guard<std::mutex> l (sh.jobMutex);
                    if (sh.correctTicket != nullptr && sh.correctTicket->key == w.correct->hash && sh.correctTicket->tryClaim())
                        t = sh.correctTicket;
                }
                if (t == nullptr)
                {
                    t = makeCorrectTicket (w.correct);
                    t->tryClaim();
                }
                const uint64_t hash = w.correct->hash;
                t->run();
                const auto cur = sh.corrected.get();
                if (cur != nullptr && (cur->hash == hash || cur->hash == w.correct->withKeys.hash) && cur->consolidated)
                    sh.bounceTries.store (0);
                else
                    sh.bounceTries.store (sh.bounceHash.exchange (hash) == hash ? sh.bounceTries.load() + 1 : 1);
                break;
            }
            case BounceWork::Kind::copy:
            {
                auto t = makeCopyTicket (w.copy);
                t->tryClaim();
                t->run();
                break;
            }
            case BounceWork::Kind::pass:
            {
                auto t = makePassTicket (w.pass);
                t->tryClaim();
                t->run();
                break;
            }
        }
    }
    catch (...) {}
}

//==============================================================================
// talking to the host and the editor (message thread)

void NazoriDocumentController::timerCallbackImpl()
{
    if (getDocumentController()->isHostEditingDocument() || editGate.isEditing() || restoring)
        return;
    const double nowMs = juce::Time::getMillisecondCounterHiRes();
    if (const double retry = doc->nextRetryMs.load(); retry != 0.0 && nowMs >= retry)
    {
        doc->nextRetryMs.store (0.0);           // scheduleWork re-arms it for corrections that still wait
        requestRebuild();
    }
    // the note editor: a drag's preview that waited for its turn (one re-render per kPreviewIntervalMs, the newest)
    if (hasPendingPreview && nowMs - lastPreviewMs >= kPreviewIntervalMs)
    {
        hasPendingPreview = false;
        try { applyEditImpl (pendingPreviewRegion, pendingPreview, true); }
        catch (...) {}
    }
    // the note editor's window was closed and no other one took over
    if (editorLeftMs != 0.0 && nowMs - editorLeftMs >= kEditorLingerMs)
    {
        setEditorEvent (nullptr);
        if (isTrackViewOn())
            setTrackView (false);
    }
    if (doc->rebuildRequested.load())
        scheduleWork();
    // the swap crossfade's replaced snapshots are kept RegionShared::kFadeKeepMs
    for (auto* r : allRegions())
        r->shared->expireFade (doc->rcu, nowMs);

    std::set<NazoriAudioModification*> rendered;
    for (auto* r : allRegions())
    {
        auto* m = r->getAudioModification<NazoriAudioModification>();
        if (r->shared->notifyHost.exchange (false))
        {
            r->notifyContentChanged (juce::ARAContentUpdateScopes::samplesAreAffected(), true);
            rendered.insert (m);
        }
        if (m->shared->archiveChanged.exchange (false))
            rendered.insert (m);
    }

    if (! modsToNotify.empty())
    {
        auto mods = std::move (modsToNotify);
        modsToNotify.clear();
        for (auto* m : mods)
            m->notifyContentChanged (juce::ARAContentUpdateScopes::samplesAreAffected(), true);
    }
    // (P2 F5) stored state that changes nothing that plays (a track's key / scale): the host is told so it saves it
    if (! modsToNotifyData.empty())
    {
        auto mods = std::move (modsToNotifyData);
        modsToNotifyData.clear();
        for (auto* m : mods)
            m->notifyContentChanged (juce::ARAContentUpdateScopes::nothingIsAffected(), true);
    }

    // a finished job changed the analyses a modification stores (DESIGN.md 8): the host is told (nothing it plays
    // changed), so a host that saves only what changed keeps them; once per new set of analyses, never for the
    // analyses it restored itself
    for (auto* m : rendered)
    {
        const uint64_t h = withRefs (bundleHash (archiveItemsFor (*m)), *m);
        if (h != m->storedBundleHash && h != m->notifiedBundleHash)
        {
            m->notifiedBundleHash = h;
            m->notifyContentChanged (juce::ARAContentUpdateScopes::nothingIsAffected(), true);
        }
    }

    sendHostProgress();

    if (doc->rcu.hasRetired() && ! doc->reclaimPending.exchange (true))
    {
        auto d = doc;
        runner.submit (std::make_shared<JobTicket> (0, [d] (JobTicket& t)
        {
            d->rcu.reclaim();
            d->reclaimPending.store (false);
            t.setOutcome (JobTicket::published);
        }));
    }
}

void NazoriDocumentController::sendHostProgress()
{
    auto* d = getDocument();
    if (d == nullptr)
        return;
    for (auto* s : d->getAudioSources<NazoriAudioSource>())
    {
        auto& sh = *s->shared;
        const int active = sh.activeJobs.load();
        const uint32_t started = sh.jobsStarted.load();
        if (! s->progressReported && (active > 0 || started != s->progressJobsSeen))
        {
            s->notifyAnalysisProgressStarted();
            s->progressReported = true;
            s->progressLast = 0.0f;
        }
        if (s->progressReported)
        {
            const float p = juce::jlimit (s->progressLast, 1.0f, sh.progress.load());
            if (p > s->progressLast + 0.001f)
            {
                s->notifyAnalysisProgressUpdated (p);      // ascending, as ARA requires
                s->progressLast = p;
            }
            if (active == 0)
            {
                s->notifyAnalysisProgressCompleted();
                s->progressReported = false;
                s->progressJobsSeen = started;
            }
        }
    }
}

void NazoriDocumentController::addClient (DocumentClient* c)
{
    if (std::find (clients.begin(), clients.end(), c) == clients.end())
        clients.push_back (c);
}

void NazoriDocumentController::removeClient (DocumentClient* c)
{
    dropPreviews();                 // the window is gone: nobody ends its drag any more
    clients.erase (std::remove (clients.begin(), clients.end(), c), clients.end());
}

std::vector<TrackInfo> NazoriDocumentController::getTracks()
{
    std::vector<TrackInfo> out;
    auto table = currentRoles();
    if (table == nullptr)
        return out;
    // display order of "how far": waiting < reading < analysing < aligning < rendering < errors < noReference < done
    auto rank = [] (JobState st)
    {
        switch (st)
        {
            case JobState::waiting:     return 0;
            case JobState::reading:     return 1;
            case JobState::analysing:   return 2;
            case JobState::aligning:    return 3;
            case JobState::rendering:   return 4;
            case JobState::readError:   return 5;
            case JobState::tooLong:     return 6;
            case JobState::refused:     return 7;
            case JobState::longEvent:   return 8;
            case JobState::memoryLimit: return 9;
            case JobState::error:       return 10;
            case JobState::noReference: return 11;
            case JobState::done:        return 12;
            case JobState::idle:        return 13;
        }
        return 13;
    };
    for (const auto& s : table->seqs)
    {
        TrackInfo ti;
        auto* seq = const_cast<juce::ARARegionSequence*> (s.seq);
        ti.sequence = seq;
        ti.name = utf8 (seq->getName());
        if (const ARA::ARAColor* c = seq->getColor())
        {
            ti.colour = juce::Colour::fromFloatRGBA (c->r, c->g, c->b, 1.0f);
            ti.hasColour = true;
        }
        ti.orderIndex = s.order;
        ti.resolved = s.resolved;
        ti.explicitRole = s.explicitRole != Role::automatic;
        ti.sharedEvents = s.sharedEvents;
        int targets = 0;
        float progressSum = 0.0f;
        int worst = -1;
        double shareSum = 0.0, shareWeight = 0.0, coveredSum = 0.0, coveredWeight = 0.0;
        double levelSum = 0.0, belowSum = 0.0, aboveSum = 0.0, levelWeight = 0.0, octaveWeight = 0.0;
        double harmonySum = 0.0, doubleSum = 0.0;
        std::map<int, double> steps;                // the seconds sung in each interval
        ti.mix = getTrackMix (s.seq);
        for (auto* r : seq->getPlaybackRegions<NazoriPlaybackRegion>())
        {
            if (! isActive (*r))
                continue;
            ++ti.numRegions;
            const auto st = (JobState) r->shared->state.load();
            const bool corrected = r->shared->correctionWanted.load();
            // the note editor: notes of this event with manual edits (bound edits of its current render)
            if (const auto c = corrected ? r->shared->corrected.get() : nullptr; c != nullptr && c->edit != nullptr && c->editsHash != 0)
                ti.editedNotes += c->edit->report.bound;
            if (s.resolved != Role::target)
            {
                // a reference shows the problems of reading its audio, and why an event of it plays without its edits
                if (st != JobState::readError && st != JobState::tooLong
                    && ! (corrected && (st == JobState::longEvent || st == JobState::memoryLimit || st == JobState::refused || st == JobState::error)))
                    continue;
            }
            else
            {
                if (st == JobState::noReference)
                    ++ti.uncoveredRegions;          // (shown beside the state of the others)
                ++targets;
                progressSum += st == JobState::done || st == JobState::noReference ? 1.0f : r->shared->progress.load();
            }
            if (st != JobState::noReference && (worst < 0 || rank (st) < rank ((JobState) worst)))
                worst = (int) st;
            if (st == JobState::memoryLimit)
            {
                // the largest need of the track's refused events, and the limit it did not fit into
                ti.memoryNeededBytes = std::max (ti.memoryNeededBytes, r->shared->memoryNeeded.load());
                ti.memoryLimitBytes = r->shared->memoryAllowed.load();
            }
            if (st == JobState::refused)
                ti.refusedReason = r->shared->refusedReason.load();
            if (st == JobState::longEvent)
            {
                const int minutes = r->shared->maxEventMinutes.load();     // (the events' formats can differ)
                ti.maxEventMinutes = ti.longRegions == 0 ? minutes : std::min (ti.maxEventMinutes, minutes);
                ++ti.longRegions;
            }
            // the engine's take-level result of a finished event (a gated one plays its original)
            if (st == JobState::done)
                if (const auto c = r->shared->corrected.get(); c != nullptr && c->hash == r->shared->wantedCorrected.load())
                {
                    ++ti.doneRegions;
                    if (c->state != TakeState::ok)
                    {
                        ++ti.gatedRegions;
                        if (takeStatePriority (c->state) < takeStatePriority (ti.takeState))
                            ti.takeState = c->state;
                    }
                    const double w = c->soundSeconds > 0.0 ? c->soundSeconds : 1.0;
                    if (std::isfinite (c->matchedShare))
                    {
                        shareSum += w * c->matchedShare;
                        shareWeight += w;
                    }
                    if (std::isfinite (c->coveredShare))
                    {
                        coveredSum += w * c->coveredShare;
                        coveredWeight += w;
                    }
                    if (const auto* h = c->harmony.get(); h != nullptr && c->state == TakeState::ok)
                    {
                        harmonySum += h->harmonySeconds;
                        doubleSum += h->doubleSeconds;
                        if (h->mainSteps != 0)
                            steps[h->mainSteps] += h->mainShare * h->harmonySeconds;
                        if (c->pitchOnly)
                            ++ti.pitchOnlyRegions;
                    }
                    // content moved past an edge of a corrected event (a gated one plays its original: nothing lost)
                    if (c->state == TakeState::ok)
                    {
                        levelSum += w * c->levelDb;
                        levelWeight += w;
                        if (std::isfinite (c->octaveBelowShare) && std::isfinite (c->octaveAboveShare))
                        {
                            belowSum += w * c->octaveBelowShare;
                            aboveSum += w * c->octaveAboveShare;
                            octaveWeight += w;
                        }
                        ti.headLostSeconds = std::max (ti.headLostSeconds, (float) c->headLostSeconds);
                        ti.tailLostSeconds = std::max (ti.tailLostSeconds, (float) c->tailLostSeconds);
                        if (c->offBySeconds != 0.0)
                            ++ti.offRegions;
                        if (std::abs (c->offBySeconds) > std::abs ((double) ti.offBySeconds))
                            ti.offBySeconds = (float) c->offBySeconds;
                    }
                }
        }
        ti.state = worst >= 0 ? (JobState) worst : ti.uncoveredRegions > 0 ? JobState::noReference : JobState::idle;
        // a target without a reference under it: corrected by hand only (DESIGN_edit.md 3.5)
        ti.manualOnly = s.resolved == Role::target && ti.state == JobState::noReference;
        ti.progress = targets > 0 ? progressSum / (float) targets : 0.0f;
        if (shareWeight > 0.0)
            ti.matchedShare = (float) (shareSum / shareWeight);
        if (coveredWeight > 0.0)
            ti.coveredShare = (float) (coveredSum / coveredWeight);
        if (levelWeight > 0.0)
            ti.levelDb = (float) (levelSum / levelWeight);
        ti.harmonySeconds = (float) harmonySum;
        ti.doubleSeconds = (float) doubleSum;
        if (const auto most = std::max_element (steps.begin(), steps.end(), [] (const auto& a, const auto& b) { return a.second < b.second; });
            most != steps.end() && harmonySum > 0.0)
        {
            ti.harmonySteps = most->first;
            ti.harmonyShare = (float) (most->second / harmonySum);
        }
        if (octaveWeight > 0.0)
        {
            ti.octaveBelowShare = (float) (belowSum / octaveWeight);
            ti.octaveAboveShare = (float) (aboveSum / octaveWeight);
        }
        out.push_back (ti);
    }
    return out;
}

std::shared_ptr<const CorrectedRender> NazoriDocumentController::getDisplayRender (juce::ARARegionSequence* seq,
                                                                                   const juce::ARAPlaybackRegion* preferred)
{
    if (seq == nullptr)
        return nullptr;
    auto table = currentRoles();
    if (table == nullptr || table->find (seq) == nullptr)
        return nullptr;
    // an event that is not corrected any more (no reference under it) plays its recording: nothing of its last correction
    const auto renderOf = [] (const NazoriPlaybackRegion& r)
    {
        return r.shared->wantedCorrected.load() != 0 ? r.shared->corrected.get() : nullptr;
    };
    // the event selected in the host, if it is on this track (pointers compared only)
    if (preferred != nullptr)
        for (auto* r : seq->getPlaybackRegions<NazoriPlaybackRegion>())
            if (r == preferred && isActive (*r))
                if (auto c = renderOf (*r))
                    return c;
    std::shared_ptr<const CorrectedRender> best;
    for (auto* r : seq->getPlaybackRegions<NazoriPlaybackRegion>())
    {
        if (! isActive (*r))
            continue;
        auto c = renderOf (*r);
        if (c != nullptr && c->hash == r->shared->wantedCorrected.load())
            return c;
        if (best == nullptr)
            best = c;
    }
    return best;
}

juce::String NazoriDocumentController::testCommand (const juce::String& command)
{
    juce::StringArray t;
    t.addTokens (command, " ", "\"");
    t.removeEmptyStrings();
    for (auto& s : t)
        s = s.unquoted();
    if (t.isEmpty())
        return "error: empty";
    auto* d = getDocument();
    if (d == nullptr)
        return "error: no document";

    if (t[0] == "role" && t.size() >= 3)
    {
        const Role r = t[2] == "reference" ? Role::reference : t[2] == "target" ? Role::target : Role::automatic;
        for (auto* seq : d->getRegionSequences())
            if (utf8 (seq->getName()) == t[1])
            {
                setTrackRole (seq, r);
                return "ok";
            }
        return "error: no track " + t[1];
    }
    if (t[0] == "mix" && t.size() >= 2)              // mix TRACK [PITCH TIMING LEVEL]
    {
        for (auto* seq : d->getRegionSequences())
            if (utf8 (seq->getName()) == t[1])
            {
                if (t.size() >= 5)
                {
                    TrackMix wanted = getTrackMix (seq);
                    wanted.pitch = t[2].getDoubleValue();
                    wanted.timing = t[3].getDoubleValue();
                    wanted.level = t[4].getDoubleValue();
                    setTrackMix (seq, wanted);
                }
                const auto m = getTrackMix (seq);
                return "ok " + juce::String (m.pitch, 3) + " " + juce::String (m.timing, 3) + " " + juce::String (m.level, 3)
                       + " epoch=" + juce::String ((juce::int64) m.epoch);
            }
        return "error: no track " + t[1];
    }
    if (t[0] == "harmony" && t.size() >= 2)          // harmony TRACK [off|auto|on]
    {
        auto name = [] (harmony::Mode m) { return m == harmony::Mode::on ? "on" : m == harmony::Mode::off ? "off" : "auto"; };
        for (const auto& ti : getTracks())
            if (ti.name == t[1])
            {
                if (t.size() >= 3)
                {
                    TrackMix wanted = getTrackMix (ti.sequence);
                    wanted.harmony = t[2] == "on" ? harmony::Mode::on : t[2] == "off" ? harmony::Mode::off : harmony::Mode::automatic;
                    setTrackMix (ti.sequence, wanted, juce::String::fromUTF8 ("화음"));
                }
                return "ok mode=" + juce::String (name (getTrackMix (ti.sequence).harmony)) + " harmony_s=" + juce::String (ti.harmonySeconds, 3)
                       + " double_s=" + juce::String (ti.doubleSeconds, 3) + " steps=" + juce::String (ti.harmonySteps)
                       + " share=" + juce::String (ti.harmonyShare, 3) + " pitch_only=" + juce::String (ti.pitchOnlyRegions)
                       + " done=" + juce::String (ti.doneRegions) + " uncovered=" + juce::String (ti.uncoveredRegions)
                       + " harmony_track=" + juce::String (harmonyTracks.count (ti.sequence) != 0 ? 1 : 0);
            }
        return "error: no track " + t[1];
    }
    if (t[0] == "keys-set" && t.size() >= 2)        // keys-set T:SCALE[m],...
    {
        std::vector<harmony::KeySpan> spans;
        for (const auto& one : juce::StringArray::fromTokens (t[1], ",", {}))
        {
            harmony::KeySpan k;
            k.t0 = one.upToFirstOccurrenceOf (":", false, false).getDoubleValue();
            k.scale = one.fromFirstOccurrenceOf (":", false, false).getIntValue();
            k.minor = one.endsWithChar ('m');
            spans.push_back (k);
        }
        setSongKeys (spans);
    }
    if (t[0] == "keys-find")
        findSongKeys();
    if (t[0] == "keys" || t[0] == "keys-set" || t[0] == "keys-find")
    {
        if (songKeys == nullptr)
            return "ok none";
        juce::String s ("ok by_hand=");
        s << (songKeys->byHand ? 1 : 0) << " epoch=" << juce::String ((juce::int64) songKeys->epoch)
          << " tuning=" << songKeys->map.tuningCents << " evidence=" << songKeys->map.evidence << " spans=";
        for (const auto& k : songKeys->map.spans)
            s << (std::isfinite (k.t0) ? juce::String (k.t0, 3) : juce::String ("start")) << ":" << k.scale << (k.minor ? "m" : "")
              << ":" << k.other << ":" << (std::isfinite (k.margin) ? juce::String (k.margin, 1) : juce::String ("inf")) << ",";
        return s.trimCharactersAtEnd (",");
    }
    if (t[0] == "param" && t.size() >= 3)
    {
        Params p = getParams();
        for (auto id : kAllParamIds)
            if (t[1] == paramName (id))
            {
                setParam (p, id, t[2].getDoubleValue());
                setParams (p);
                return "ok";
            }
        return "error: no parameter " + t[1];
    }
    if (t[0] == "param" && t.size() == 2)
    {
        for (auto id : kAllParamIds)
            if (t[1] == paramName (id))
                return "ok " + juce::String (getParam (getParams(), id), 4);
        return "error: no parameter " + t[1];
    }
    if (t[0] == "compare" && t.size() >= 2)
    {
        setComparing (t[1].getIntValue() != 0);
        return "ok";
    }
    if (t[0] == "curves" && t.size() >= 2)
    {
        // what the editor would draw for this track (PluginEditor: getDisplayRender's curves); "curves TRACK N": with
        // the track's N-th event selected in the host
        for (auto* seq : d->getRegionSequences())
            if (utf8 (seq->getName()) == t[1])
            {
                const juce::ARAPlaybackRegion* preferred = nullptr;
                if (t.size() >= 3)
                {
                    const auto regions = seq->getPlaybackRegions();
                    const int i = t[2].getIntValue();
                    if (i >= 0 && i < (int) regions.size())
                        preferred = regions[(size_t) i];
                }
                auto r = getDisplayRender (seq, preferred);
                if (r == nullptr)
                    return "none";
                const Curves& c = r->curves;
                size_t refV = 0, tgtV = 0, corV = 0, conf = 0;
                double confSum = 0.0, dMin = 0.0, dMax = 0.0, aMax = 0.0;
                for (size_t k = 0; k < c.size(); ++k)
                {
                    refV += std::isfinite (c.reference[k]) ? 1 : 0;
                    tgtV += std::isfinite (c.target[k]) ? 1 : 0;
                    corV += std::isfinite (c.corrected[k]) ? 1 : 0;
                    confSum += c.confidence[k];
                    conf += c.confidence[k] > 0.0f ? 1 : 0;
                    dMin = std::min (dMin, (double) c.displacement[k]);
                    dMax = std::max (dMax, (double) c.displacement[k]);
                    if (k < c.applied.size())
                        aMax = std::max (aMax, std::abs ((double) c.applied[k]));
                }
                juce::String s;
                s << "points=" << (int) c.size() << " step=" << c.step << " song_start=" << r->curvesSongStart
                  << " ref_voiced=" << (int) refV << " tgt_voiced=" << (int) tgtV << " corrected_voiced=" << (int) corV
                  << " conf_points=" << (int) conf << " conf_mean=" << (c.size() ? confSum / (double) c.size() : 0.0)
                  << " disp_min_ms=" << dMin * 1000.0 << " disp_max_ms=" << dMax * 1000.0
                  << " applied_max_ms=" << aMax * 1000.0 << " identity=" << (r->identity ? 1 : 0)
                  << " current=" << (int) (r->hash != 0)
                  << " job=" << juce::String::toHexString ((juce::int64) r->hash).paddedLeft ('0', 16)
                  << " src_start=" << (juce::int64) r->srcStart << " state=" << takeStateKey (r->state)
                  << " pitch_only=" << (r->pitchOnly ? 1 : 0) << " alone=" << (r->alone ? 1 : 0)
                  << " harmony_s=" << (r->harmony != nullptr ? r->harmony->harmonySeconds : 0.0)
                  << " by_keys=" << (r->harmony != nullptr && r->harmony->dependsOnKeys ? 1 : 0);
                // every curve's bits: equal hashes = the same alignment and pitch tracks (e.g. before and after a reload)
                Hash64 ch;
                for (const auto* v : { &c.reference, &c.target, &c.corrected, &c.displacement, &c.confidence, &c.applied })
                    ch.add (v->data(), v->size() * sizeof (float));
                s << " hash=" << juce::String::toHexString ((juce::int64) ch.get());
                return s;
            }
        return "error: no track " + t[1];
    }
    if (t[0] == "state")
    {
        // tracks=name:role:explicit:state:shared,...  then document-wide figures
        auto stateName = [] (JobState s)
        {
            switch (s)
            {
                case JobState::idle:        return "idle";
                case JobState::reading:     return "reading";
                case JobState::analysing:   return "analysing";
                case JobState::aligning:    return "aligning";
                case JobState::rendering:   return "rendering";
                case JobState::done:        return "done";
                case JobState::error:       return "error";
                case JobState::noReference: return "noReference";
                case JobState::waiting:     return "waiting";
                case JobState::readError:   return "readError";
                case JobState::tooLong:     return "tooLong";
                case JobState::longEvent:   return "longEvent";
                case JobState::memoryLimit: return "memoryLimit";
                case JobState::refused:     return "refused";
            }
            return "?";
        };
        juce::String s ("tracks=");
        const auto tracks = getTracks();
        for (const auto& ti : tracks)
            s << ti.name << ":" << toString (ti.resolved) << ":" << (ti.explicitRole ? 1 : 0) << ":" << stateName (ti.state)
              << ":" << (ti.sharedEvents ? 1 : 0) << ",";
        s = s.trimCharactersAtEnd (",");
        // takes=name:state:share:gated/done:covered:headLost:tailLost,... (the engine's take-level results of the
        // finished target events; lost in seconds)
        s << " takes=";
        auto num = [] (float v) { return std::isfinite (v) ? juce::String (v, 3) : juce::String ("nan"); };
        for (const auto& ti : tracks)
            if (ti.resolved == Role::target)
                s << ti.name << ":" << takeStateKey (ti.takeState) << ":" << num (ti.matchedShare) << ":"
                  << ti.gatedRegions << "/" << ti.doneRegions << ":" << num (ti.coveredShare) << ":"
                  << num (ti.headLostSeconds) << ":" << num (ti.tailLostSeconds) << ",";
        s = s.trimCharactersAtEnd (",");
        s << " off=";                               // name:seconds:events (further from the reference than 최대 이동)
        for (const auto& ti : tracks)
            if (ti.resolved == Role::target)
                s << ti.name << ":" << num (ti.offBySeconds) << ":" << ti.offRegions << ",";
        s = s.trimCharactersAtEnd (",");
        s << " uncovered=";
        for (const auto& ti : tracks)
            if (ti.resolved == Role::target)
                s << ti.name << ":" << ti.uncoveredRegions << ",";
        s = s.trimCharactersAtEnd (",");
        s << " octaves=";                           // name:below:above:level (the shares sung an octave away; the level match's mean, dB)
        for (const auto& ti : tracks)
            if (ti.resolved == Role::target)
                s << ti.name << ":" << num (ti.octaveBelowShare) << ":" << num (ti.octaveAboveShare) << ":" << num (ti.levelDb) << ",";
        s = s.trimCharactersAtEnd (",");
        s << " edited=";                            // name:notes with manual edits
        for (const auto& ti : tracks)
            s << ti.name << ":" << ti.editedNotes << ",";
        s = s.trimCharactersAtEnd (",");
        size_t bytes = 0;
        int jobs = 0;                               // jobs begun since the song was opened (tests: they come to an end)
        for (auto* src : d->getAudioSources<NazoriAudioSource>())
        {
            jobs += (int) src->shared->jobsStarted.load();
            if (auto c = src->shared->cache.get())
                bytes += c->bytes();
        }
        for (auto* r : allRegions())
            bytes += r->shared->bytes();
        const auto es = doc->engineCache.stats();
        const size_t analysisBytes = doc->analyses.bytes();
        bytes += analysisBytes + es.bytes;          // audio, renders, analyses and alignments
        s << " bounce_incomplete=" << (bounceIncomplete.load() ? 1 : 0) << " outstanding=" << getOutstandingJobs() << " jobs=" << jobs
          << " held_bytes=" << juce::String ((juce::int64) bytes) << " analyses=" << (int) doc->analyses.size()
          << " analysis_bytes=" << juce::String ((juce::int64) analysisBytes)
          << " compare=" << (isComparing() ? 1 : 0) << " out_of_memory_reads=" << SourceShared::outOfMemoryReads.load();
        s << " engine=" << activeEngine().name << " alignments_cached=" << (int) es.alignments
          << " alignment_bytes=" << juce::String ((juce::int64) es.bytes)
          << " alignment_hits=" << (juce::int64) es.alignmentHits << " alignment_misses=" << (juce::int64) es.alignmentMisses
          << " oom_retries_pending=" << (doc->nextRetryMs.load() != 0.0 ? 1 : 0)
          << " analyses_full=" << (juce::int64) doc->analysesFull.load()
          << " analyses_from_archive=" << (juce::int64) doc->analysesFromArchive.load()
          << " restored_analyses=" << (int) doc->restored.size()
          << " restored_bytes=" << juce::String ((juce::int64) doc->restored.bytes());
        const auto gs = MemoryGate::instance().stats();
        s << " memory_gate_budget=" << juce::String ((juce::int64) gs.budget) << " memory_gate_used="
          << juce::String ((juce::int64) gs.used) << " memory_gate_peak=" << juce::String ((juce::int64) gs.peak)
          << " memory_gate_acquired=" << juce::String ((juce::int64) gs.acquired) << " memory_gate_waited="
          << juce::String ((juce::int64) gs.waited) << " memory_gate_limit=" << juce::String ((juce::int64) gs.limit)
          << " memory_gate_refused=" << juce::String ((juce::int64) gs.refused);
        // memory=name:needed/limit (bytes) of the target tracks refused as too large
        s << " memory=";
        for (const auto& ti : tracks)
            if (ti.state == JobState::memoryLimit)
                s << ti.name << ":" << juce::String ((juce::int64) ti.memoryNeededBytes) << "/"
                  << juce::String ((juce::int64) ti.memoryLimitBytes) << ",";
        s = s.trimCharactersAtEnd (",");
        // long=name:events:minutes of the target tracks with events too long to be corrected, and the longest that is
        s << " long=";
        for (const auto& ti : tracks)
            if (ti.longRegions > 0)
                s << ti.name << ":" << ti.longRegions << ":" << ti.maxEventMinutes << ",";
        s = s.trimCharactersAtEnd (",");
        s << " octave_span_hits=" << (juce::int64) es.octaveSpanHits << " octave_span_misses=" << (juce::int64) es.octaveSpanMisses;
        // the last published correction: its parts in ms (JobResult::ms) and the job's wall time
        {
            const std::lock_guard<std::mutex> l (doc->lastJobMutex);
            const auto& lj = doc->lastJob;
            auto f1 = [] (double v) { return juce::String (v, 1); };
            s << " jobs_published=" << (juce::int64) lj.count << " last_job_ms=" << f1 (lj.jobMs)
              << " last_ms=analyse:" << f1 (lj.ms.analyse) << ",align:" << f1 (lj.ms.align) << ",octave:"
              << f1 (lj.ms.octaveSpans) << ",plan:" << f1 (lj.ms.plan) << ",edits:" << f1 (lj.ms.edits) << ",render:"
              << f1 (lj.ms.render) << ",curves:" << f1 (lj.ms.curves) << ",total:" << f1 (lj.ms.total)
              << " last_reused=alignment:" << (lj.reused.alignment ? 1 : 0) << ",octave_ref:"
              << (lj.reused.referenceOctaveSpans ? 1 : 0) << ",octave_tgt:" << (lj.reused.targetOctaveSpans ? 1 : 0)
              << " last_identity=" << (lj.identity ? 1 : 0);
        }
        return s;
    }
    if (auto r = testEditCommand (t, command); r.isNotEmpty())
        return r;
    if (t[0] == "ui" || t[0] == "ui1")
    {
        // the first / the second open window's own controls (NazoriAudioProcessorEditor::uiTest)
        const size_t window = t[0] == "ui" ? 0 : 1;
        return window < clients.size() && t.size() >= 2 ? clients[window]->uiTest (t) : juce::String ("error: no window");
    }
    return "error: unknown command";
}

juce::String NazoriDocumentController::testEditCommand (const juce::StringArray& t, const juce::String& command)
{
    // the note editor's calls (DESIGN_edit.md 11.4), for tools/NazoriAraHost through 'do command':
    //   select TRACK N | select none            setEditorEvent (the track's N-th event)
    //   edit TRACK N <what> ...                 applyEdit:  pitch NOTE CENTS | pitchrel NOTE DCENTS (from the centre
    //                                           shown) | pitchorig NOTE DCENTS (from the recording's) | time NOTE DSEC |
    //                                           drift NOTE PCT | vibrato NOTE PCT | strength NOTE TIMING PITCH |
    //                                           reset NOTE | split NOTE | merge NOTE | protect U0 U1 | unprotect AREA |
    //                                           reset-event | reset-track | clear-orphans | json {EditCommand}
    //   edit-preview TRACK N SERIAL <what> ...  previewEdit with that serial (<what> 'none' drops the preview)
    //   undo | redo | history | compare-mode 0|1|2 | step TRACK N DELTA
    //   edit-state TRACK N | notes TRACK N | editview TRACK N
    // P2 (DESIGN_edit.md 2.3; docs/shell_edits.md 9.7):
    //   edit TRACK N [@M] <what> ...            @M: for the track's event M through the shown event N (eventId);
    //                                           gain NOTE DB | mute NOTE 0|1 | formant NOTE CENTS | transition NOTE|-1
    //                                           KAPPA | attack NOTE ALPHA | detail NOTE D | resetbits NOTE BITS |
    //                                           timehandle NOTE [FRAC DSEC]... | macro semitone|scale|ghost CENTRE%
    //                                           DRIFT% [include] [all | NOTE...] | scale TYPE KEY [TUNING]
    //   notes-p2 TRACK N | attack-range TRACK N NOTE | suggest-scale TRACK N | scale TRACK N |
    //   scale-set TRACK N TYPE KEY [TUNING] [CUSTOM] | trackview on|off | trackview-data TRACK N
    auto* d = getDocument();
    auto regionOf = [d] (const juce::String& track, int i) -> juce::ARAPlaybackRegion*
    {
        for (auto* seq : d->getRegionSequences())
            if (utf8 (seq->getName()) == track)
            {
                const auto regions = seq->getPlaybackRegions();
                return i >= 0 && i < (int) regions.size() ? regions[(size_t) i] : nullptr;
            }
        return nullptr;
    };
    auto hex = [] (uint64_t v) { return juce::String::toHexString ((juce::int64) v).paddedLeft ('0', 16); };
    const auto& k = t[0];
    if (k == "undo" || k == "redo")
    {
        const bool ok = k == "undo" ? undo() : redo();
        return juce::String (ok ? "ok" : "none") + " can_undo=" + juce::String (canUndo() ? 1 : 0) + " can_redo="
               + juce::String (canRedo() ? 1 : 0) + " undo_label=" + getUndoLabel().replaceCharacter (' ', '_')
               + " redo_label=" + getRedoLabel().replaceCharacter (' ', '_');
    }
    if (k == "history")
        return "undo=" + juce::String ((int) undoSteps.size()) + " redo=" + juce::String ((int) redoSteps.size())
               + " bytes=" + juce::String ((juce::int64) historyBytes) + " skipped=" + juce::String (skippedUndoChanges)
               + " undo_label=" + getUndoLabel().replaceCharacter (' ', '_') + " redo_label=" + getRedoLabel().replaceCharacter (' ', '_');
    if (k == "compare-mode" && t.size() >= 2)
    {
        setCompareMode (t[1].getIntValue());        // (it schedules what the mode needs itself, as the editor's buttons rely on)
        return "ok mode=" + juce::String (getCompareMode());
    }
    if (k == "select" && t.size() >= 2)
    {
        if (t[1] == "none")
        {
            setEditorEvent (nullptr);
            return "ok";
        }
        auto* r = regionOf (t[1], t.size() >= 3 ? t[2].getIntValue() : 0);
        if (r == nullptr)
            return "error: no event";
        setEditorEvent (r);
        return "ok";
    }
    if (k == "step" && t.size() >= 4)
    {
        auto* r = regionOf (t[1], t[2].getIntValue());
        auto* to = stepEvent (r, t[3].getIntValue());
        if (to == nullptr)
            return "none";
        const auto regions = to->getRegionSequence()->getPlaybackRegions();
        return "ok index=" + juce::String ((int) (std::find (regions.begin(), regions.end(), to) - regions.begin()));
    }
    if ((k == "edit" && t.size() >= 4) || (k == "edit-preview" && t.size() >= 5))
    {
        const bool preview = k == "edit-preview";
        auto* region = regionOf (t[1], t[2].getIntValue());
        auto* shown = findRegion (region);
        if (shown == nullptr)
            return "error: no event";
        int w = preview ? 4 : 3;            // the token that names what to do
        // the track view (F8): '@M' = the command is for the track's event M, sent through the shown event N with
        // that event's id (EditCommand::eventId, NoteChange::eventId)
        auto* r = shown;
        uint64_t viaId = 0;
        if (t[w].startsWith ("@"))
        {
            r = findRegion (regionOf (t[1], t[w].substring (1).getIntValue()));
            if (r == nullptr)
                return "error: no event";
            viaId = eventIdOf (r);
            ++w;
        }
        ui::EditCommand cmd;
        cmd.serial = preview ? (uint32_t) t[3].getLargeIntValue() : 0;
        const auto& what = t[w];
        cmd.label = what;
        const auto c = r->shared->corrected.get();
        const auto* es = c != nullptr ? c->edit.get() : nullptr;
        std::vector<NoteState> states;
        if (es != nullptr)
            activeEngine().describeNotes (es->plan, es->notes, es->edits, states);
        auto noteChange = [&] (int i, ui::NoteChange& ch) -> bool
        {
            if (es == nullptr || i < 0 || i >= (int) es->notes.notes.size())
                return false;
            ch.index = i;
            ch.t0 = es->notes.notes[(size_t) i].t0;
            ch.t1 = es->notes.notes[(size_t) i].t1;
            return true;
        };
        using K = ui::EditCommand::Kind;
        const int note = t[w + 1].getIntValue();
        if (what == "none" && preview)
            cmd.kind = K::none;
        else if (what == "pitch" || what == "pitchrel" || what == "pitchorig" || what == "time" || what == "drift"
                 || what == "vibrato" || what == "strength" || what == "match" || what == "reset")
        {
            ui::NoteChange ch;
            if (! noteChange (note, ch))
                return "error: no note " + t[w + 1];
            const auto* st = (size_t) note < states.size() ? &states[(size_t) note] : nullptr;
            if (what == "pitch")
            {
                ch.set = ui::prop::centre;
                ch.centre = t[w + 2].getDoubleValue();
            }
            else if (what == "pitchorig")
            {
                // the recording's own centre + DCENTS (the same value whatever the note shows now)
                const double c0 = es->notes.notes[(size_t) note].centre;
                if (! std::isfinite (c0))
                    return "error: no centre";
                ch.set = ui::prop::centre;
                ch.centre = c0 + t[w + 2].getDoubleValue();
            }
            else if (what == "pitchrel")
            {
                if (st == nullptr || ! std::isfinite (st->centre))
                    return "error: no centre";
                ch.set = ui::prop::centre;
                ch.centre = st->centre + t[w + 2].getDoubleValue();
            }
            else if (what == "time")
            {
                if (st == nullptr)
                    return "error: no note state";
                ch.set = ui::prop::onsetOut | ui::prop::endOut;
                ch.onsetOut = st->u0 + t[w + 2].getDoubleValue();
                ch.endOut = st->u1 + t[w + 2].getDoubleValue();
            }
            else if (what == "drift" || what == "vibrato")
            {
                ch.set = what == "drift" ? ui::prop::drift : ui::prop::vibrato;
                ch.driftPct = ch.vibratoPct = t[w + 2].getDoubleValue();
            }
            else if (what == "strength")
            {
                ch.set = ui::prop::timingStrength | ui::prop::pitchStrength;
                ch.timingStrength = t[w + 2].getDoubleValue();
                ch.pitchStrength = t[w + 3].getDoubleValue();
            }
            else if (what == "match")
            {
                const auto v = getEditView (r);
                if (v == nullptr || note >= (int) v->notes.size())
                    return "error: no note shown";
                ui::matchReference (ch, v->notes[(size_t) note]);
            }
            else
                ch.reset = NoteProp::kAll;
            cmd.kind = K::notes;
            cmd.changes.push_back (ch);
        }
        else if (what == "gain" || what == "mute" || what == "formant" || what == "transition" || what == "attack"
                 || what == "detail" || what == "resetbits")
        {
            // (P2) gain NOTE DB | mute NOTE 0|1 | formant NOTE CENTS | transition NOTE KAPPA (into NOTE from its legato
            // predecessor) | attack NOTE ALPHA | detail NOTE D | resetbits NOTE BITS
            ui::NoteChange ch;
            int which = note;
            if (what == "transition" && which < 0 && es != nullptr)
            {
                // -1: the first note with a soft separation before it (a transition applies there)
                for (int i = 1; i < (int) es->notes.notes.size() && which < 0; ++i)
                    if (es->notes.notes[(size_t) i].softBefore && es->notes.notes[(size_t) i - 1].softAfter)
                        which = i;
            }
            if (! noteChange (which, ch))
                return "error: no note " + t[w + 1];
            const double x = t[w + 2].getDoubleValue();
            if (what == "gain")             { ch.set = NoteProp::gain;         ch.gainDb = x; }
            else if (what == "formant")     { ch.set = NoteProp::formant;      ch.formantCents = x; }
            else if (what == "transition")  { ch.set = NoteProp::transitionIn; ch.transitionIn = x; }
            else if (what == "attack")      { ch.set = NoteProp::attack;       ch.attack = x; }
            else if (what == "detail")      { ch.set = NoteProp::detail;       ch.detail = x; }
            else if (what == "mute")
            {
                if (t[w + 2].getIntValue() != 0)
                    ch.set = NoteProp::mute;
                else
                    ch.reset = NoteProp::mute;
            }
            else
                ch.reset = (uint32_t) t[w + 2].getLargeIntValue();
            cmd.kind = K::notes;
            cmd.changes.push_back (ch);
        }
        else if (what == "timehandle")
        {
            // (F6) timehandle NOTE [FRAC DSEC]... : handles at take time t0 + FRAC (t1 - t0), each placed DSEC after
            // where it plays now ('none' or nothing: the note's handles removed)
            ui::NoteChange ch;
            if (! noteChange (note, ch))
                return "error: no note " + t[w + 1];
            for (int j = w + 2; j + 1 < t.size(); j += 2)
            {
                const double tIn = ch.t0 + t[j].getDoubleValue() * (ch.t1 - ch.t0);
                ch.timeHandles.push_back ({ tIn, outputTimeAt (es->plan, tIn) + t[j + 1].getDoubleValue() });
            }
            cmd.kind = K::timeHandle;
            cmd.changes.push_back (ch);
        }
        else if (what == "macro")
        {
            // (F4) macro semitone|scale|ghost CENTRE_PCT DRIFT_PCT [include] [all | NOTE...]: 음정 맞춤 on the notes
            // given (the pins an editor would send: the nearest semitone of what the note plays) or on every note
            cmd.kind = K::correctPitch;
            cmd.macro.target = t[w + 1] == "scale" ? ui::PitchMacro::Target::scale
                               : t[w + 1] == "ghost" ? ui::PitchMacro::Target::ghost : ui::PitchMacro::Target::semitone;
            cmd.macro.centrePct = t[w + 2].getDoubleValue();
            cmd.macro.driftReductionPct = t[w + 3].getDoubleValue();
            cmd.macro.selectionOnly = true;
            std::vector<int> chosen;
            for (int j = w + 4; j < t.size(); ++j)
            {
                if (t[j] == "include")
                    cmd.macro.includeEdited = true;
                else if (t[j] == "all")
                {
                    cmd.macro.selectionOnly = false;
                    for (int i = 0; es != nullptr && i < (int) es->notes.notes.size(); ++i)
                        chosen.push_back (i);
                }
                else
                    chosen.push_back (t[j].getIntValue());
            }
            for (int i : chosen)
            {
                ui::NoteChange ch;
                const auto* st = (size_t) i < states.size() ? &states[(size_t) i] : nullptr;
                if (! noteChange (i, ch) || st == nullptr || ! std::isfinite (st->centre))
                    continue;
                const double target = 100.0 * std::round (st->centre / 100.0);
                ch.set = NoteProp::centre;
                ch.centre = st->centre + (target - st->centre) * cmd.macro.centrePct / 100.0;
                cmd.changes.push_back (ch);
            }
        }
        else if (what == "scale")
        {
            // (F5) scale TYPE KEY [TUNING]: the key / scale of the event's track (an EditCommand, as the editor sends it)
            cmd.kind = K::setScale;
            cmd.scale.type = (ui::EditScale::Type) juce::jlimit (0, ui::EditScale::kNumTypes - 1, t[w + 1].getIntValue());
            cmd.scale.key = t[w + 2].getIntValue();
            cmd.scale.tuningCents = t.size() > w + 3 ? t[w + 3].getDoubleValue() : 0.0;
        }
        else if (what == "split" || what == "merge")
        {
            ui::NoteChange ch;
            if (! noteChange (note, ch))
                return "error: no note " + t[w + 1];
            cmd.kind = what == "split" ? K::split : K::merge;
            cmd.changes.push_back (ch);
            if (what == "split")
            {
                cmd.time = 0.5 * (ch.t0 + ch.t1);
                cmd.outTime = es != nullptr ? outputTimeAt (es->plan, cmd.time) : cmd.time;
            }
        }
        else if (what == "protect")
        {
            cmd.kind = K::protect;
            cmd.u0 = t[w + 1].getDoubleValue();
            cmd.u1 = t[w + 2].getDoubleValue();
            cmd.t0 = cmd.u0;
            cmd.t1 = cmd.u1;
        }
        else if (what == "unprotect")
        {
            cmd.kind = K::unprotect;
            cmd.area = t[w + 1].getIntValue();
        }
        else if (what == "reset-event")
            cmd.kind = K::resetEvent;
        else if (what == "reset-track")
            cmd.kind = K::resetTrack;
        else if (what == "clear-orphans")
            cmd.kind = K::clearOrphans;
        else if (what == "json")
        {
            // the rest of the line is an EditCommand as JSON (ViewState.h field names; kind as its name)
            const auto json = juce::JSON::parse (command.fromFirstOccurrenceOf ("json", false, false));
            static const char* kinds[] = { "none", "notes", "split", "merge", "separation", "protect", "resizeArea",
                                           "unprotect", "resetBoundaries", "resetEvent", "resetTrack", "clearOrphans",
                                           "correctPitch", "setScale", "timeHandle" };
            for (int i = 0; i < (int) (sizeof (kinds) / sizeof (kinds[0])); ++i)
                if (json["kind"].toString() == kinds[i])
                    cmd.kind = (K) i;
            for (const char* f : { "time", "outTime", "t0", "t1", "u0", "u1" })
                if (json.hasProperty (f))
                {
                    const double v = json[f];
                    juce::String n (f);
                    (n == "time" ? cmd.time : n == "outTime" ? cmd.outTime : n == "t0" ? cmd.t0 : n == "t1" ? cmd.t1
                     : n == "u0" ? cmd.u0 : cmd.u1) = v;
                }
            cmd.soft = (bool) json["soft"];
            if (json.hasProperty ("area"))
                cmd.area = (int) json["area"];
            if (json.hasProperty ("label"))
                cmd.label = json["label"].toString();
            if (const auto* arr = json["changes"].getArray())
                for (const auto& x : *arr)
                {
                    ui::NoteChange ch;
                    if (x.hasProperty ("note") && ! noteChange ((int) x["note"], ch))
                        return "error: no note";
                    if (x.hasProperty ("t0"))
                        ch.t0 = x["t0"];
                    if (x.hasProperty ("t1"))
                        ch.t1 = x["t1"];
                    ch.set = (uint32_t) (juce::int64) x["set"];
                    ch.reset = (uint32_t) (juce::int64) x["reset"];
                    for (const char* f : { "centre", "driftPct", "vibratoPct", "onsetOut", "endOut", "pitchStrength", "timingStrength" })
                        if (x.hasProperty (f))
                        {
                            const double v = x[f];
                            const juce::String n (f);
                            (n == "centre" ? ch.centre : n == "driftPct" ? ch.driftPct : n == "vibratoPct" ? ch.vibratoPct
                             : n == "onsetOut" ? ch.onsetOut : n == "endOut" ? ch.endOut : n == "pitchStrength"
                             ? ch.pitchStrength : ch.timingStrength) = v;
                        }
                    // (P2)
                    for (const char* f : { "gainDb", "formantCents", "transitionIn", "attack", "detail" })
                        if (x.hasProperty (f))
                        {
                            const double v = x[f];
                            const juce::String n (f);
                            (n == "gainDb" ? ch.gainDb : n == "formantCents" ? ch.formantCents
                             : n == "transitionIn" ? ch.transitionIn : n == "attack" ? ch.attack : ch.detail) = v;
                        }
                    if (const auto* hs = x["timeHandles"].getArray())
                        for (const auto& h : *hs)
                            ch.timeHandles.push_back ({ (double) h[0], (double) h[1] });
                    cmd.changes.push_back (ch);
                }
            if (const auto& m = json["macro"]; m.isObject())
            {
                cmd.macro.centrePct = m.hasProperty ("centrePct") ? (double) m["centrePct"] : 100.0;
                cmd.macro.driftReductionPct = (double) m["driftReductionPct"];
                cmd.macro.target = (ui::PitchMacro::Target) juce::jlimit (0, 2, (int) m["target"]);
                cmd.macro.includeEdited = (bool) m["includeEdited"];
                cmd.macro.selectionOnly = m.hasProperty ("selectionOnly") ? (bool) m["selectionOnly"] : true;
                if (m.hasProperty ("transition"))
                    cmd.macro.transition = (double) m["transition"];
            }
            if (const auto& s = json["scale"]; s.isObject())
            {
                cmd.scale.type = (ui::EditScale::Type) juce::jlimit (0, ui::EditScale::kNumTypes - 1, (int) s["type"]);
                cmd.scale.key = (int) s["key"];
                if (s.hasProperty ("customDegrees"))
                    cmd.scale.customDegrees = (uint16_t) (int) s["customDegrees"];
                cmd.scale.tuningCents = (double) s["tuningCents"];
            }
        }
        else
            return "error: unknown edit " + what;
        if (viaId != 0)
        {
            cmd.eventId = viaId;
            for (auto& ch : cmd.changes)
                ch.eventId = viaId;
        }
        if (preview)
        {
            lastPreviewMs = 0.0;        // (a test drives previews directly: no deferral)
            previewEdit (region, cmd);
            return "ok preview=" + juce::String ((juce::int64) cmd.serial);
        }
        const auto answer = applyEdit (region, cmd);
        auto* mod = r->getAudioModification<NazoriAudioModification>();
        return juce::String (answer == ui::EditAnswer::applied ? "ok" : answer == ui::EditAnswer::unchanged ? "unchanged"
                             : answer == ui::EditAnswer::notStorable ? "not-storable" : answer == ui::EditAnswer::tooNear ? "too-near" : "refused")
               + " revision=" + juce::String ((juce::int64) mod->edits->stored.revision)
               + " can_undo=" + juce::String (canUndo() ? 1 : 0);
    }
    // ---- P2 (DESIGN_edit.md 2.3)
    if (k == "trackview" && t.size() >= 2)
    {
        setTrackView (t[1] == "on" || t[1] == "1");
        return "ok trackview=" + juce::String (isTrackViewOn() ? 1 : 0);
    }
    if ((k == "notes-p2" || k == "attack-range" || k == "suggest-scale" || k == "scale" || k == "scale-set"
         || k == "trackview-data") && t.size() >= 3)
    {
        auto* region = regionOf (t[1], t[2].getIntValue());
        auto* r = findRegion (region);
        if (r == nullptr)
            return "error: no event";
        auto* mod = r->getAudioModification<NazoriAudioModification>();
        auto scaleText = [&mod] (const NoteGridScale& s)
        {
            return "type=" + juce::String ((int) s.type) + " key=" + juce::String ((int) s.key) + " custom="
                   + juce::String ((int) s.customDegrees) + " tuning=" + juce::String (s.tuningCents, 3) + " epoch="
                   + juce::String ((juce::int64) s.epoch) + " revision=" + juce::String ((juce::int64) mod->edits->stored.revision);
        };
        if (k == "scale")
            return scaleText (mod->edits->scale);
        if (k == "scale-set")
        {
            // scale-set TRACK N TYPE KEY [TUNING] [CUSTOM]
            ui::EditScale s;
            s.type = (ui::EditScale::Type) juce::jlimit (0, ui::EditScale::kNumTypes - 1, t[3].getIntValue());
            s.key = t[4].getIntValue();
            s.tuningCents = t.size() > 5 ? t[5].getDoubleValue() : 0.0;
            if (t.size() > 6)
                s.customDegrees = (uint16_t) t[6].getIntValue();
            const bool ok = setTrackScale (region, s, juce::String::fromUTF8 ("스케일"));
            return juce::String (ok ? "ok " : "unchanged ") + scaleText (mod->edits->scale);
        }
        if (k == "suggest-scale")
        {
            const bool ok = suggestScale (region);
            const auto v = getEditView (region);
            juce::String s (ok ? "ok" : "none");
            s << " n=" << (v != nullptr ? (int) v->suggestions.size() : -1) << " top=";
            for (size_t i = 0; v != nullptr && i < v->suggestions.size(); ++i)
            {
                const auto& x = v->suggestions[i];
                s << (int) x.scale.type << ":" << x.scale.key << ":" << juce::String (x.scale.tuningCents, 3) << ":"
                  << juce::String (x.score, 6) << (i + 1 < v->suggestions.size() ? "," : "");
            }
            return s;
        }
        const auto c = r->shared->corrected.get();
        const auto* es = c != nullptr ? c->edit.get() : nullptr;
        if (k == "attack-range")
        {
            ui::EditNote n;
            const bool ok = getAttackRange (region, t[3].getIntValue(), n);
            return juce::String (ok ? "ok" : "none") + " min=" + juce::String (n.attackMin, 6) + " max=" + juce::String (n.attackMax, 6);
        }
        if (k == "notes-p2")
        {
            // per note: gain:formant:transitionIn:attack:muted:macro:transitionAvailable:pinned:handles:levelDb:detail
            if (es == nullptr)
                return "none";
            std::vector<NoteState> states;
            if (activeEngine().describeNotes (es->plan, es->notes, es->edits, states) != Status::ok)
                return "error: describeNotes";
            const auto v = getEditView (region);
            juce::String s ("n=" + juce::String ((int) states.size()) + " notes=");
            for (size_t i = 0; i < states.size() && s.length() < 60000; ++i)
            {
                const auto& st = states[i];
                const auto* n = v != nullptr && i < v->notes.size() ? &v->notes[i] : nullptr;
                s << juce::String (st.gainDb, 3) << ":" << juce::String (st.formantCents, 3) << ":"
                  << juce::String (st.transitionIn, 4) << ":" << juce::String (st.attackSpeed, 4) << ":" << (st.muted ? 1 : 0)
                  << ":" << (st.macroPitch ? 1 : 0) << ":" << (st.transitionAvailable ? 1 : 0) << ":" << (int) st.pinned
                  << ":" << (n != nullptr ? (int) n->timeHandles.size() : -1) << ":" << juce::String (n != nullptr ? n->levelDb : 0.0, 2)
                  << ":" << juce::String (n != nullptr ? n->detail : 0.0, 3) << ",";
            }
            return s.trimCharactersAtEnd (",");
        }
        // trackview-data TRACK N: the track view's events (getTrackEditViews of event N) in song order, as
        // built=how many of them were made for this call list=index|id|songStart|length|mode|noReference|notes|pinned|gainSum|
        // revision|scaleType|scaleKey;...
        const auto before = viewsBuilt;
        const auto views = getTrackEditViews (region);
        juce::String s ("events=" + juce::String ((int) views.size()) + " trackview=" + juce::String (isTrackViewOn() ? 1 : 0)
                        + " built=" + juce::String (viewsBuilt - before) + " list=");
        for (size_t j = 0; j < views.size(); ++j)
        {
            const auto& v = views[j];
            int pinned = 0;
            double gainSum = 0.0;
            for (const auto& n : v->notes)
            {
                pinned += n.pinned != 0 ? 1 : 0;
                gainSum += n.gainDb;
            }
            s << v->eventIndex << "|" << hex (v->eventId) << "|" << juce::String (v->songStart, 6) << "|"
              << juce::String (v->length, 6) << "|" << (int) v->mode << "|" << (v->noReference ? 1 : 0) << "|"
              << (int) v->notes.size() << "|" << pinned << "|" << juce::String (gainSum, 3) << "|" << (juce::int64) v->revision
              << "|" << (int) v->scale.type << "|" << v->scale.key << (j + 1 < views.size() ? ";" : "");
        }
        return s;
    }
    if ((k == "edit-state" || k == "notes" || k == "editview") && t.size() >= 3)
    {
        auto* region = regionOf (t[1], t[2].getIntValue());
        auto* r = findRegion (region);
        if (r == nullptr)
            return "error: no event";
        auto& sh = *r->shared;
        auto* mod = r->getAudioModification<NazoriAudioModification>();
        const auto c = sh.corrected.get();
        const auto* es = c != nullptr ? c->edit.get() : nullptr;
        if (k == "notes")
        {
            if (es == nullptr)
                return "none";
            std::vector<NoteState> states;
            activeEngine().describeNotes (es->plan, es->notes, es->edits, states);
            juce::String s ("n=" + juce::String ((int) es->notes.notes.size()) + " notes=");
            for (size_t i = 0; i < es->notes.notes.size() && s.length() < 60000; ++i)
            {
                const auto& n = es->notes.notes[i];
                const auto* st = i < states.size() ? &states[i] : nullptr;
                s << juce::String (n.t0, 4) << ":" << juce::String (n.t1, 4) << ":"
                  << juce::String (st != nullptr ? st->u0 : 0.0, 4) << ":" << juce::String (st != nullptr ? st->u1 : 0.0, 4) << ":"
                  << juce::String (st != nullptr ? st->centre : n.centre, 2) << ":" << juce::String ((int) (st != nullptr ? st->pinned : 0))
                  << ",";
            }
            return s.trimCharactersAtEnd (",");
        }
        if (k == "editview")
        {
            const auto v = getEditView (region);
            if (v == nullptr)
                return "none";
            int room = 0;
            for (const auto& n : v->notes)
                room += ui::hasNoteRoom (n) ? 1 : 0;
            juce::String s;
            s << "mode=" << (int) v->mode << " no_reference=" << (v->noReference ? 1 : 0) << " shared=" << (v->shared ? 1 : 0)
              << " unreadable=" << (v->editsUnreadable ? 1 : 0) << " apply_failed=" << (v->applyFailed ? 1 : 0)
              << " automatic_pending=" << (v->automaticPending ? 1 : 0) << " notes=" << (int) v->notes.size()
              << " ghosts=" << (int) v->ghosts.size() << " areas=" << (int) v->protectedAreas.size()
              << " orphans=" << (int) v->orphans.size() << " room=" << room << " curves=" << (int) v->curves.size()
              << " revision=" << (juce::int64) v->revision << " preview_serial=" << (juce::int64) v->previewSerial
              << " event=" << v->eventIndex << "/" << v->eventCount << " take_state=" << takeStateKey (v->takeState)
              << " same=" << (getEditView (region) == v ? 1 : 0) << " lead=" << juce::String (v->lead, 9)
              << " song_start=" << juce::String (v->songStart, 9) << " length=" << juce::String (v->length, 9)
              << " off_by=" << juce::String (v->offBySeconds, 3);
            for (const auto* line : { &v->curves.original, &v->curves.corrected, &v->curves.reference })     // the lowest and highest
            {
                float lo = std::numeric_limits<float>::infinity(), hi = -lo;
                for (float x : *line)
                    if (std::isfinite (x))
                    {
                        lo = std::min (lo, x);
                        hi = std::max (hi, x);
                    }
                s << (line == &v->curves.original ? " drawn=" : ",") << (lo <= hi ? juce::String (lo, 0) + ":" + juce::String (hi, 0) : juce::String ("none"));
            }
            s << " weights=";                       // per note: how much of the pitch correction, cents left
            for (const auto& n : v->notes)
                if (s.length() < 60000)
                    s << juce::String (n.autoWeight, 3) << ":" << juce::String (n.autoLeftCents, 1) << ",";
            s = s.trimCharactersAtEnd (",");
            int pinned = 0, muted = 0, handles = 0, attackKnown = 0, missed[4] = {};
            double lowestLevel = 0.0;
            for (const auto& n : v->notes)
            {
                missed[0] += n.placeMissed ? 1 : 0;
                missed[1] += n.lengthMissed ? 1 : 0;
                missed[2] += n.centreMissed > 0.0 ? 1 : 0;
                missed[3] += n.strengthMissed ? 1 : 0;
                pinned += n.pinned != 0 ? 1 : 0;
                muted += n.muted ? 1 : 0;
                handles += (int) n.timeHandles.size();
                attackKnown += ! std::isnan (n.attackMin) && ! std::isnan (n.attackMax) ? 1 : 0;
                lowestLevel = std::min (lowestLevel, n.levelDb);
            }
            s << " pinned=" << pinned << " missed=" << missed[0] << ":" << missed[1] << ":" << missed[2] << ":" << missed[3]
              << ":" << (v->areaMissed ? 1 : 0);
            // (P2)
            s << " features=" << (juce::int64) getEditFeatures() << " scale=" << (int) v->scale.type << ":" << v->scale.key
              << ":" << juce::String (v->scale.tuningCents, 3) << " suggestions=" << (int) v->suggestions.size()
              << " muted=" << muted << " handles=" << handles << " attack_known=" << attackKnown
              << " lowest_level=" << juce::String (lowestLevel, 2) << " event_id=" << hex (v->eventId);
            if (! v->notes.empty())
            {
                const auto& n = v->notes.front();
                s << " first=" << juce::String (n.u0, 4) << ":" << juce::String (n.u1, 4) << ":" << juce::String (n.centre, 2)
                  << ":" << juce::String (n.originalCentre, 2) << ":" << juce::String (n.driftStartPct, 2) << ":"
                  << juce::String (n.vibratoStartPct, 2);
            }
            return s;
        }
        const auto eff = mod->shared->effective();
        const auto base = c != nullptr ? c->base : nullptr;
        juce::String s;
        s << "revision=" << (juce::int64) mod->edits->stored.revision << " preview=" << (mod->preview != nullptr ? 1 : 0)
          << " preview_serial=" << (juce::int64) mod->previewSerial
          << " wanted=" << hex (sh.wantedCorrected.load()) << " published=" << hex (c != nullptr ? c->hash : 0)
          << " current=" << (c != nullptr && c->hash == sh.wantedCorrected.load() ? 1 : 0)
          << " consolidated=" << (c != nullptr && c->consolidated ? 1 : 0) << " identity=" << (c != nullptr && c->identity ? 1 : 0)
          << " edits_hash=" << hex (c != nullptr ? c->editsHash : 0) << " base_hash=" << hex (c != nullptr ? c->baseHash : 0)
          << " layers=" << (es != nullptr ? 1 : 0) << " manual_only=" << (c != nullptr && c->manualOnly ? 1 : 0)
          << " refs=" << (base != nullptr && base->refs.valid ? 1 : 0) << " refs_hash=" << hex (base != nullptr ? base->refs.hash() : 0)
          << " refs_key=" << hex (base != nullptr ? base->refsKey : 0) << " stored_refs=" << (int) mod->shared->allRefs().size()
          << " source_notes=" << (int) eff.edits->stored.edits.notes.size()
          << " source_areas=" << (int) eff.edits->stored.edits.protectedAreas.size()
          << " source_boundaries=" << (int) eff.edits->stored.edits.boundaries.size()
          << " read_only=" << (mod->edits->readOnly ? 1 : 0) << " unreadable=" << (mod->edits->unreadable ? 1 : 0)
          << " notes=" << (es != nullptr ? (int) es->notes.notes.size() : -1)
          << " bound=" << (es != nullptr ? es->report.bound : -1)
          << " orphans=" << (es != nullptr ? (int) es->report.orphans.size() : -1)
          << " clamped=" << (es != nullptr ? (int) es->report.clampedAnchors.size() : -1)
          << " limits=" << (es != nullptr ? (int) es->report.limits.size() : -1)
          << " ghosts=" << (es != nullptr ? (int) es->ghosts.size() : -1)
          << " region_patches=" << (juce::int64) sh.regionPatches.load()
          << " full_renders=" << (juce::int64) sh.regionFullRenders.load()
          << " follow_patches=" << (juce::int64) sh.followPatches.load() << " render_refs=" << hex (c != nullptr ? c->refs.hash() : 0)
          << " consolidations=" << (juce::int64) sh.consolidations.load()
          << " last_patch_samples=" << (juce::int64) sh.lastRegionPatchSamples.load()
          << " edit_to_patch_ms=" << juce::String (sh.editToPatchMs.load(), 2)
          << " edit_waiting=" << (sh.editAtMs.load() > 0.0 ? 1 : 0)
          << " full_needed=" << (sh.fullNeededHash.load() == sh.wantedCorrected.load() && sh.fullNeededHash.load() != 0 ? 1 : 0)
          << " apply_failed=" << (sh.applyFailedHash.load() == sh.wantedCorrected.load() && sh.applyFailedHash.load() != 0 ? 1 : 0)
          << " wanted_automatic=" << hex (sh.wantedAutomatic.load())
          << " automatic=" << hex (sh.automatic.get() != nullptr ? sh.automatic.get()->hash : 0)
          << " compare_mode=" << getCompareMode() << " state=" << (int) sh.state.load()
          << " edits_blob_bytes=" << (int) editsBlobFor (*mod).size() << " refs_blob_bytes=" << (int) refsBlobFor (*mod).size()
          << " fade=" << (sh.fadeFrom.get() != nullptr ? 1 : 0)
          << " edits_format=" << (int) edit::blobFormat (eff.edits->stored.edits)
          << " macro_engine=" << macroByEngine.load() << " macro_editor=" << macroByEditor.load()
          << " scale=" << (int) mod->edits->scale.type << ":" << (int) mod->edits->scale.key;
        {
            const std::lock_guard<std::mutex> l (sh.jobMutex);
            s << " patch_spans=";
            for (const auto& [a, b] : sh.lastPatchSpans)
                s << (juce::int64) a << "-" << (juce::int64) b << ";";
            s = s.trimCharactersAtEnd (";");
        }
        return s;
    }
    return {};
}

//==============================================================================
// persistence

bool NazoriDocumentController::storeImpl (juce::ARAOutputStream& output, const juce::ARAStoreObjectsFilter* filter)
{
    auto* archiving = getDocumentController()->getHostArchivingController();
    takeKeysOfBounce();
    const auto& mods = filter->getAudioModificationsToStore<NazoriAudioModification>();
    auto table = currentRoles();
    std::string referenceSourceId;
    if (table != nullptr && table->reference != nullptr)
        for (auto* r : table->reference->getPlaybackRegions<NazoriPlaybackRegion>())
        {
            referenceSourceId = r->getAudioModification()->getAudioSource()->getPersistentID();
            break;
        }

    std::vector<ArchiveEntry> entries;
    entries.reserve (mods.size());
    const Params p = getParams();
    for (size_t i = 0; i < mods.size(); ++i)
    {
        auto* m = mods[i];
        ArchiveEntry e;
        e.modificationId = m->getPersistentID();
        e.state.role = m->getRole();
        e.state.roleEpoch = m->roleEpoch.load();
        e.state.documentId = documentId;
        e.state.params = p;
        m->storedParamsHash = paramsHash (p);
        // the reference this target followed (informational: roles decide, the ID is not needed to restore)
        bool isTarget = false;
        if (table != nullptr)
            for (auto* r : m->getPlaybackRegions<NazoriPlaybackRegion>())
                isTarget = isTarget || table->roleOf (r->getRegionSequence()) == Role::target;
        if (isTarget)
            e.state.referenceSourceId = referenceSourceId;
        // the analyses of its events (DESIGN.md 8): reopening the song analyses nothing again (validated against the
        // audio by content hash when the jobs run)
        const auto items = archiveItemsFor (*m);
        e.state.analysisBlob = writeAnalysisBundle (items);
        // the note editor: the committed edits (source time) and the frozen references of its takes (DESIGN_edit.md
        // 5.4, 9.1 step 7): a reloaded song renders exactly what was heard before saving
        e.state.editsBlob = editsBlobFor (*m);
        e.state.refsBlob = refsBlobFor (*m);
        e.state.scaleBlob = writeNoteGridScale (m->edits->scale);     // (P2 F5) the track's key / scale
        std::vector<NamedTrackMix> tracks;                            // (a shared copy: of each track it is on)
        if (table != nullptr && table->isShared (m))
            for (const auto& s : table->seqs)
                for (auto* r : s.seq->getPlaybackRegions<NazoriPlaybackRegion>())
                    if (isActive (*r) && r->getAudioModification() == m)
                    {
                        tracks.push_back ({ trackName (*s.seq), (uint32_t) s.order, getTrackMix (s.seq), harmonyTracks.count (s.seq) != 0 });
                        break;
                    }
        e.state.mixBlob = writeTrackMix (m->mix, tracks);
        bool sings = false;
        for (auto* r : m->getPlaybackRegions<NazoriPlaybackRegion>())
            sings = sings || (isActive (*r) && harmonyTracks.count (r->getRegionSequence()) != 0);
        e.state.harmonyBlob = writeTrackHarmony (m->mix, sings, tracks, songKeys != nullptr ? *songKeys : SongKeys());
        m->storedBundleHash = withRefs (bundleHash (items), *m);
        m->notifiedBundleHash = m->storedBundleHash;
        entries.push_back (std::move (e));
        if (archiving != nullptr)
            archiving->notifyDocumentArchivingProgress ((float) (i + 1) / (float) mods.size());
    }
    const auto bytes = writeArchive (entries);
    return output.write (bytes.data(), bytes.size());
}

bool NazoriDocumentController::restoreImpl (juce::ARAInputStream& input, const juce::ARARestoreObjectsFilter* filter)
{
    restoring = true;
    const juce::ScopeGuard done { [this] { restoring = false; requestRebuild(); } };
    auto* archiving = getDocumentController()->getHostArchivingController();

    const auto size = input.getTotalLength();
    if (size <= 0 || size > (int64_t) 512 * 1024 * 1024)
        return false;
    std::vector<uint8_t> bytes ((size_t) size);
    if (input.read (bytes.data(), (int) size) != (int) size || input.failed())
        return false;

    const auto res = readArchive (bytes.data(), bytes.size());
    if (! res.ok)
        return false;          // corrupt or from a newer version: everything keeps its defaults

    // A document that existed before this edit cycle receives a partial restore (paste, import): its own settings
    // stay, and roles from another document do not bring their age along. A document whose modifications were all
    // created in this edit cycle is being loaded: it takes the archive's settings and identity.
    // (a host may also create the objects in one edit cycle and restore them in a later one: a document that nobody
    // chose anything in and that was never stored has nothing of its own to keep, so it is being loaded too)
    const bool established = isEstablished() && (paramsChosen || storedOnce || maxRoleEpoch() > 0 || maxMixEpoch() > 0);
    if (! established && ! documentIdAdopted)
        for (const auto& e : res.entries)
            if (e.state.documentId != 0)
            {
                documentId = e.state.documentId;
                documentIdAdopted = true;
                break;
            }
    const bool mayAdopt = ! established && ! paramsChosen && ! paramsAdoptedThisCycle;
    bool adoptedNow = false, itsRoles = false;

    for (size_t i = 0; i < res.entries.size(); ++i)
    {
        const auto& e = res.entries[i];
        auto* m = filter->getAudioModificationToRestoreStateWithID<NazoriAudioModification> (e.modificationId.c_str());
        if (m == nullptr)
            continue;
        const bool fromHere = e.state.documentId == 0 || e.state.documentId == documentId;
        const bool guest = established && ! fromHere;      // pasted from another song: it takes the role and the key of its track
        m->role.store ((int) (guest ? Role::automatic : e.state.role));     // restored state: no host notification ...
        m->roleEpoch.store (guest ? 0 : e.state.roleEpoch);
        itsRoles = itsRoles || ! established || (fromHere && m->createdInCycle < editCycle);    // (as mixRestored below)
        if (guest)
            for (auto* r : m->getPlaybackRegions<NazoriPlaybackRegion>())
                r->lastTrack = 0;
        if (m->roleEpoch.load() != e.state.roleEpoch || ! fromHere)
            queueModificationNotify (m);           // ... unless what is kept now differs from what the host has
        const Params ep = e.state.params.clamped();
        if (mayAdopt && ! adoptedNow)
        {
            const std::lock_guard<std::mutex> l (paramsMutex);
            params = ep;
            adoptedNow = true;
        }
        m->storedParamsHash = paramsHash (ep);
        if (ep != getParams())
            queueModificationNotify (m);           // pasted into a document with other settings: now differs
        // the mix of the track it was on (archives without the field: all of the correction)
        std::vector<NamedTrackMix> named;
        if (TrackMix mix; readTrackMix (e.state.mixBlob.data(), e.state.mixBlob.size(), mix, &named))
        {
            // what it is taken for (a record of a build before 1.3: a double, as it was then), and the song's keys
            SongKeys keys;
            const bool read = readTrackHarmony (e.state.harmonyBlob.data(), e.state.harmonyBlob.size(), mix, m->singsHarmony, named, keys);
            if (read && ! established && (keys.epoch > 0 || ! keys.map.empty())
                && (songKeys == nullptr || keys.epoch >= songKeys->epoch))     // (its own rather than ones found meanwhile)
            {
                songKeys = std::make_shared<const SongKeys> (std::move (keys));
                keysFrom = 0;
            }
            m->mix = mix;
            // (a song may come in several archives, one after the other; what was made just now in a song that has its own is
            // pasted: the mix of the track it is on stays)
            m->mixRestored = ! established || (fromHere && m->createdInCycle < editCycle);
            m->restoredMixes = std::move (named);
        }
        // the analyses stored with it: made available to the jobs by the content hash of their takes (validated
        // against the audio then: a take whose audio changed is analysed again); no host notification
        {
            std::vector<AnalysisItem> items;
            const auto& blob = e.state.analysisBlob;
            if (! blob.empty() && readAnalysisBundle (blob.data(), blob.size(), items) && ! items.empty())
            {
                auto shared = std::make_shared<const std::vector<AnalysisItem>> (std::move (items));
                doc->restored.add (shared);
                m->storedBundleHash = bundleHash (*shared);
                m->restoredItems = std::move (shared);
            }
            else
            {
                // none, or a bundle that does not parse (then the host's copy differs from anything made here)
                m->restoredItems.reset();
                m->storedBundleHash = blob.empty() ? 0 : Hash64().add (blob.data(), blob.size()).get();
            }
        }
        // the note editor (DESIGN_edit.md 5.4): the edits as stored, or the blob kept verbatim (a newer format: read
        // only; corrupt: ignored, the editor says so); the takes' frozen references (9.1 step 7). Archives of builds
        // before the editor have neither: no edits
        {
            auto me = std::make_shared<ModificationEdits>();
            if (const auto& eb = e.state.editsBlob; ! eb.empty())
            {
                edit::StoredEdits st;
                const auto status = edit::decodeBlob (eb.data(), eb.size(), st);
                if (status == edit::BlobStatus::ok)
                    me->stored = std::move (st);
                else
                {
                    me->verbatim = eb;
                    me->readOnly = status == edit::BlobStatus::newerFormat;
                    me->unreadable = ! me->readOnly;
                }
            }
            // (P2 F5) the track's key / scale (archives without the field: none)
            if (NoteGridScale sc; readNoteGridScale (e.state.scaleBlob.data(), e.state.scaleBlob.size(), sc))
                me->scale = sc;
            std::vector<TakeRefsItem> refItems;
            std::vector<std::pair<uint64_t, RenderRefs>> refs;
            if (readTakeRefsBundle (e.state.refsBlob.data(), e.state.refsBlob.size(), refItems))
                for (const auto& it : refItems)
                    if (RenderRefs rr; RenderRefs::deserialise (it.blob.data(), it.blob.size(), rr) == Status::ok && rr.valid)
                        refs.push_back ({ it.key, std::move (rr) });
            m->shared->setAllRefs (refs);
            m->shared->followsEdits.store (! refs.empty());     // (scheduleWork finds out; until then nothing has changed)
            m->revisionCounter = std::max (m->revisionCounter, me->stored.revision);
            m->edits = me;
            m->preview = nullptr;
            m->previewSerial = 0;
            m->editsNotified = false;
            m->shared->setEffective (std::move (me), 0);
            m->storedBundleHash = withRefs (m->storedBundleHash, *m);
            m->notifiedBundleHash = m->storedBundleHash;
            viewCaches.clear();
        }
        if (archiving != nullptr)
            archiving->notifyDocumentUnarchivingProgress ((float) (i + 1) / (float) res.entries.size());
    }
    if (itsRoles)
        forgetTrackRoles();
    if (! established)
        lastReference = nullptr;        // (which track was the top-most one before the song came says nothing)
    if (adoptedNow)
    {
        paramsChosen = true;
        paramsAdoptedThisCycle = true;
        // modifications restored earlier in this cycle with other settings now store these
        const uint64_t h = paramsHash (getParams());
        if (auto* d = getDocument())
            for (auto* s : d->getAudioSources())
                for (auto* m : s->getAudioModifications<NazoriAudioModification>())
                    if (m->storedParamsHash != 0 && m->storedParamsHash != h)
                        queueModificationNotify (m);
    }
    return true;
}

//==============================================================================
// Nothing may throw into the host: every entry point that does real work catches everything (an allocation that
// fails while building jobs, reading or archiving). The work is then simply not done; the state stays consistent.

void NazoriDocumentController::scheduleWork()
{
    try { scheduleWorkImpl(); }
    catch (...) {}
}

void NazoriDocumentController::timerCallback()
{
    try { timerCallbackImpl(); }
    catch (...) {}
}

bool NazoriDocumentController::doStoreObjectsToStream (juce::ARAOutputStream& output, const juce::ARAStoreObjectsFilter* filter)
{
    storedOnce = true;
    try { return storeImpl (output, filter); }
    catch (...) { return false; }
}

bool NazoriDocumentController::doRestoreObjectsFromStream (juce::ARAInputStream& input, const juce::ARARestoreObjectsFilter* filter)
{
    try { return restoreImpl (input, filter); }
    catch (...) { restoring = false; return false; }
}

} // namespace nazori

//==============================================================================
const ARA::ARAFactory* JUCE_CALLTYPE createARAFactory()
{
    return juce::ARADocumentControllerSpecialisation::createARAFactory<nazori::NazoriDocumentController>();
}

#if NAZORI_TEST_HOOKS
//==============================================================================
// Test entry point for tools/NazoriAraHost: runs NazoriDocumentController::testCommand() on the document controller
// behind an ARA document controller ref (the same calls the editor's buttons make), so automated tests can reach the
// editor's paths without a mouse. Does nothing unless the environment variable NAZORI_TEST_HOOKS is set. Call it on
// the thread that drives the document (the message thread), as the host does for every ARA call.
extern "C"
#if JUCE_WINDOWS
__declspec (dllexport)
#else
__attribute__ ((visibility ("default")))
#endif
int NazoriTest_Command (const void* documentControllerRef, const char* command, char* reply, int replySize)
{
    if (juce::SystemStats::getEnvironmentVariable ("NAZORI_TEST_HOOKS", {}).isEmpty() || documentControllerRef == nullptr
        || command == nullptr)
        return -1;
    try
    {
        auto* dci = ARA::PlugIn::fromRef (reinterpret_cast<ARA::ARADocumentControllerRef> (const_cast<void*> (documentControllerRef)));
        auto* dc = dynamic_cast<ARA::PlugIn::DocumentController*> (dci);
        auto* ndc = nazori::NazoriDocumentController::from (dc);
        if (ndc == nullptr)
            return -2;
        const auto r = ndc->testCommand (juce::String::fromUTF8 (command)).toStdString();
        if (reply != nullptr && replySize > 0)
        {
            const size_t n = std::min ((size_t) replySize - 1, r.size());
            std::memcpy (reply, r.data(), n);
            reply[n] = 0;
        }
        return 0;
    }
    catch (...)
    {
        return -3;
    }
}
#endif // NAZORI_TEST_HOOKS
