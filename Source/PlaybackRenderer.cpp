#include "PlaybackRenderer.h"

#include "DocumentController.h"

#include "../core/Resampler.h"

#include <cmath>
#include <thread>

namespace nazori
{

namespace
{
    int64_t samplePos (double seconds, double rate) noexcept { return ARA::samplePositionAtTime (seconds, rate); }

    constexpr int kMaxPutChannels = 256;        // input channels mapped by put (more are ignored)

    /** Copies (or adds) 'count' samples of the contiguous input runs in[0 .. numIn) into buf at bufOffset, mapping
        channels: equal counts 1:1 (bit-exact), mono to every output channel (bit-exact), several to mono as their
        mean. Output channels without an input stay as they are. */
    template <typename Sample>
    void putRun (juce::AudioBuffer<Sample>& buf, int bufOffset, int64_t count, const float* const* in, int numIn,
                 bool add) noexcept
    {
        const int numOut = buf.getNumChannels();
        for (int c = 0; c < numOut; ++c)
        {
            Sample* out = buf.getWritePointer (c, bufOffset);
            if (numOut == 1 && numIn > 1)
            {
                const float scale = 1.0f / (float) numIn;
                for (int64_t i = 0; i < count; ++i)
                {
                    float m = 0.0f;
                    for (int k = 0; k < numIn; ++k)
                        m += in[k][i];
                    out[i] = add ? out[i] + (Sample) (m * scale) : (Sample) (m * scale);
                }
                continue;
            }
            const int inCh = numIn == 1 ? 0 : c;
            if (inCh >= numIn)
                continue;                   // more outputs than inputs: the extra outputs stay silent
            const float* p = in[inCh];
            if (add)
                for (int64_t i = 0; i < count; ++i)
                    out[i] += (Sample) p[i];
            else
                for (int64_t i = 0; i < count; ++i)
                    out[i] = (Sample) p[i];
        }
    }

    /** Copies (or adds) count samples of 'src' starting at srcIndex into buf at bufOffset (putRun's channel mapping).
        Indices of 'src' outside its length give silence. */
    template <typename Sample>
    void put (juce::AudioBuffer<Sample>& buf, int bufOffset, int count, const std::vector<std::vector<float>>& src,
              int64_t srcIndex, bool add) noexcept
    {
        const int numIn = std::min ((int) src.size(), kMaxPutChannels);
        if (numIn == 0 || count <= 0)
            return;
        const auto len = (int64_t) src[0].size();
        // the part of [srcIndex, srcIndex + count) that exists
        const int64_t i0 = std::max<int64_t> (0, -srcIndex), i1 = std::min<int64_t> (count, len - srcIndex);
        if (i1 <= i0)
            return;
        const float* in[kMaxPutChannels];
        for (int k = 0; k < numIn; ++k)
            in[k] = src[(size_t) k].data() + srcIndex + i0;
        putRun (buf, bufOffset + (int) i0, i1 - i0, in, numIn, add);
    }

    /** The same for chunked audio (every channel has the same chunk layout: one run per chunk). */
    template <typename Sample>
    void put (juce::AudioBuffer<Sample>& buf, int bufOffset, int count, const ChunkedAudio& src, int64_t srcIndex,
              bool add) noexcept
    {
        const int numIn = std::min (src.numChannels(), kMaxPutChannels);
        if (numIn == 0 || count <= 0)
            return;
        const int64_t i0 = std::max<int64_t> (0, -srcIndex), i1 = std::min<int64_t> (count, src.length - srcIndex);
        const float* in[kMaxPutChannels];
        for (int64_t i = i0; i < i1;)
        {
            int64_t m = 0;
            for (int k = 0; k < numIn; ++k)
            {
                int64_t mk = 0;
                in[k] = src.run (k, srcIndex + i, i1 - i, mk);
                if (in[k] == nullptr)
                    return;
                m = k == 0 ? mk : std::min (m, mk);
            }
            putRun (buf, bufOffset + (int) i, m, in, numIn, add);
            i += m;
        }
    }
}

NazoriPlaybackRenderer::NazoriPlaybackRenderer (ARA::PlugIn::DocumentController* dc)
    : juce::ARAPlaybackRenderer (dc), doc (*NazoriDocumentController::from (dc))
{
}

NazoriPlaybackRenderer::~NazoriPlaybackRenderer()
{
    if (registeredRate > 0.0)
        doc.removePlaybackRate (registeredRate);
}

void NazoriPlaybackRenderer::prepareToPlay (double sr, int maximumSamplesPerBlock, int channels,
                                            juce::AudioProcessor::ProcessingPrecision, AlwaysNonRealtime)
{
    sampleRate = sr;
    maxBlock = maximumSamplesPerBlock;
    numChannels = channels;
    // no allocation on the audio thread: the short converter's table and the swap crossfade's two sources
    Resampler::prepareLight();
    scratchOld.setSize (juce::jmax (1, channels), juce::jmax (1, maximumSamplesPerBlock));
    scratchNew.setSize (juce::jmax (1, channels), juce::jmax (1, maximumSamplesPerBlock));
    played = {};
    // rate-converted copies are made ahead of time for every playback rate a renderer is prepared at
    if (registeredRate != sr)
    {
        if (registeredRate > 0.0)
            doc.removePlaybackRate (registeredRate);
        doc.addPlaybackRate (sr);
        registeredRate = sr;
    }
}

void NazoriPlaybackRenderer::releaseResources()
{
    if (registeredRate > 0.0)
        doc.removePlaybackRate (registeredRate);
    registeredRate = 0.0;
}

bool NazoriPlaybackRenderer::processBlock (juce::AudioBuffer<float>& b, juce::AudioProcessor::Realtime rt,
                                           const juce::AudioPlayHead::PositionInfo& pos) noexcept
{
    return render (b, rt, pos);
}

bool NazoriPlaybackRenderer::processBlock (juce::AudioBuffer<double>& b, juce::AudioProcessor::Realtime rt,
                                           const juce::AudioPlayHead::PositionInfo& pos) noexcept
{
    return render (b, rt, pos);
}

bool NazoriPlaybackRenderer::enterGateForBounce() noexcept
{
    auto& gate = doc.getEditGate();
    // the host edits on another thread: let it finish (bounded)
    for (int i = 0; i < 10000; ++i)
    {
        if (gate.tryEnterRender())
            return true;
        std::this_thread::sleep_for (std::chrono::milliseconds (1));
    }
    return false;
}

void NazoriPlaybackRenderer::prepareBounce (int64_t blockStart, int numSamples) noexcept
{
    try
    {
        const double R = sampleRate;
        const int64_t blockEnd = blockStart + numSamples;
        // read -> correct -> convert, before that the same for the events beside it and, for a harmony voice, for every event of
        // the song, until its keys are known (settleSong): each round lists what is still missing. A round may also end with an
        // event undecided and nothing listed (its keys were found just now): the next one knows more, at once or in a moment
        for (int round = 0, waits = 0; round < 40; ++round)
        {
            std::vector<std::shared_ptr<NazoriDocumentController::BounceWork>> work;
            bool decided = true;
            if (! enterGateForBounce())
                return;
            {
                auto& gate = doc.getEditGate();
                const juce::ScopeGuard leave { [&gate] { gate.exitRender(); } };
                for (auto* region : getPlaybackRegions<NazoriPlaybackRegion>())
                {
                    if (! NazoriDocumentController::isActive (*region))
                        continue;
                    // only the regions this block reaches (with their head and tail)
                    const double ht = region->shared->headTail.load();
                    if (blockEnd <= samplePos (region->getStartInPlaybackTime() - ht, R)
                        || blockStart >= samplePos (region->getEndInPlaybackTime() + ht, R))
                        continue;
                    decided = doc.collectBounceWork (*region, R, work) && decided;
                }
            }
            if (work.empty())
            {
                if (decided || ++waits > 2000)
                    return;
                --round;
                if (waits > 1)
                    std::this_thread::sleep_for (std::chrono::milliseconds (1));
                continue;
            }
            for (const bool last : { false, true })
                for (auto& w : work)
                    if (w != nullptr && (last || ! NazoriDocumentController::beingMade (*w)))
                    {
                        doc.runBounceWork (*w); // outside the gate: an edit can begin meanwhile
                        w.reset();
                    }
        }
    }
    catch (...) {}
}

template <typename Sample>
bool NazoriPlaybackRenderer::render (juce::AudioBuffer<Sample>& buffer, juce::AudioProcessor::Realtime realtime,
                                     const juce::AudioPlayHead::PositionInfo& pos) noexcept
{
    // a playback renderer replaces its input
    buffer.clear();
    const bool rt = realtime == juce::AudioProcessor::Realtime::yes;
    // the windows' line: where the host plays, or where it is stopped (a bounce runs beside it and tells nothing)
    if (const auto at = pos.getTimeInSamples(); rt && at.hasValue() && sampleRate > 0.0)
        doc.getPlayClock().tell ((double) *at / sampleRate, pos.getIsPlaying());
    if (! pos.getIsPlaying())
        return true;
    const int64_t blockStart = pos.getTimeInSamples().orFallback (0);
    doc.noteRenderBlockStart (rt);
    if (! rt)
        prepareBounce (blockStart, buffer.getNumSamples());

    auto& gate = doc.getEditGate();
    // real time: a short edit cycle is waited for (at most 0.5 ms and a quarter of the block)
    if (! (rt ? gate.enterRenderSoon (std::min (500.0, 0.25e6 * (double) buffer.getNumSamples() / sampleRate)) : gate.tryEnterRender()))
    {
        if (rt || ! enterGateForBounce())
        {
            // real time while the host edits the graph for longer: silence
            doc.noteRenderBlockEnd (rt, ! rt);
            return true;
        }
    }
    bool incomplete = false;
    {
        const juce::ScopeGuard leave { [&gate] { gate.exitRender(); } };
        const Rcu::ReadScope readScope (doc.getRcu());
        // the compare mode plays in real time only; a bounce always contains the correction (최종)
        const int mode = rt ? doc.getCompareMode() : 2;
        bool wroteAny = false;
        for (auto* region : getPlaybackRegions<NazoriPlaybackRegion>())
            if (renderRegion (*region, buffer, blockStart, rt, mode, wroteAny, incomplete))
                wroteAny = true;
    }
    doc.noteRenderBlockEnd (rt, incomplete);
    return true;
}

NazoriPlaybackRenderer::Played& NazoriPlaybackRenderer::playedFor (const void* region) noexcept
{
    ++playedClock;
    Played* pick = &played[0];
    for (auto& p : played)
    {
        if (p.region == region)
        {
            p.used = playedClock;
            return p;
        }
        if (p.used < pick->used)
            pick = &p;                  // the least recently used (or a free) slot
    }
    *pick = Played();
    pick->region = region;
    pick->used = playedClock;
    return *pick;
}

template <typename Sample>
void NazoriPlaybackRenderer::putVoice (juce::AudioBuffer<Sample>& buf, int off, int count, int64_t from, const Voice& v,
                                       bool add) noexcept
{
    const int64_t x = std::max (from, v.lo), y = std::min (from + count, v.hi);
    if (y <= x)
        return;
    if (v.chunks != nullptr)
        put (buf, off + (int) (x - from), (int) (y - x), *v.chunks, x + v.shift, add);
    else if (v.flat != nullptr)
        put (buf, off + (int) (x - from), (int) (y - x), *v.flat, x + v.shift, add);
    else if (v.live != nullptr)
    {
        constexpr int kSlice = 128, kMaxLive = 8;
        float slice[kMaxLive][kSlice];
        const float* in[kMaxLive];
        const int numIn = std::min (v.live->numChannels(), kMaxLive);
        for (int64_t s = x; s < y; s += kSlice)
        {
            const auto m = std::min<int64_t> (kSlice, y - s);
            for (int c = 0; c < numIn; ++c)
            {
                Resampler::processLight (v.live->channels[(size_t) c].data(), v.live->length(), v.live->sampleRate, slice[c],
                                         m, v.playRate, v.livePos + (double) s * v.liveStep);
                in[c] = slice[c];
            }
            putRun (buf, off + (int) (s - from), m, in, numIn, add);
        }
    }
}

template <typename Sample>
void NazoriPlaybackRenderer::putWithFade (juce::AudioBuffer<Sample>& buf, int off, int count, int64_t from,
                                          const Voice& now, const Voice* old, int64_t fadeStart, bool add) noexcept
{
    const auto fadeLen = (int64_t) juce::jmax (1.0, std::round (0.005 * sampleRate));
    const int64_t inFade = old == nullptr ? 0 : juce::jlimit<int64_t> (0, count, fadeStart + fadeLen - from);
    if (inFade <= 0 || buf.getNumChannels() > scratchNew.getNumChannels() || inFade > scratchNew.getNumSamples())
    {
        putVoice (buf, off, count, from, now, add);
        return;
    }
    // the first inFade samples: (1 - w) old + w new, w a raised cosine over the 5 ms from fadeStart
    const int nc = buf.getNumChannels();
    for (auto* s : { &scratchOld, &scratchNew })
        for (int c = 0; c < nc; ++c)
            juce::FloatVectorOperations::clear (s->getWritePointer (c), (int) inFade);
    // (scratch has the output's channel count at most: map the sources through it the same way)
    juce::AudioBuffer<float> o (scratchOld.getArrayOfWritePointers(), nc, (int) inFade);
    juce::AudioBuffer<float> n (scratchNew.getArrayOfWritePointers(), nc, (int) inFade);
    putVoice (o, 0, (int) inFade, from, *old, false);
    putVoice (n, 0, (int) inFade, from, now, false);
    constexpr double kPi = 3.141592653589793;
    for (int c = 0; c < nc; ++c)
    {
        Sample* out = buf.getWritePointer (c, off);
        const float* a = scratchOld.getReadPointer (c);
        const float* b = scratchNew.getReadPointer (c);
        for (int64_t i = 0; i < inFade; ++i)
        {
            const double x = (double) (from + i - fadeStart) + 0.5;
            const double w = x <= 0.0 ? 0.0 : x >= (double) fadeLen ? 1.0 : 0.5 - 0.5 * std::cos (kPi * x / (double) fadeLen);
            const auto v = (Sample) ((1.0 - w) * (double) a[i] + w * (double) b[i]);
            out[i] = add ? out[i] + v : v;
        }
    }
    if (count > inFade)
        putVoice (buf, off + (int) inFade, count - (int) inFade, from + inFade, now, add);
}

template <typename Sample>
bool NazoriPlaybackRenderer::renderRegion (NazoriPlaybackRegion& region, juce::AudioBuffer<Sample>& buffer,
                                           int64_t blockStart, bool rt, int mode, bool add, bool& incomplete) noexcept
{
    if (! NazoriDocumentController::isActive (region))
        return false;
    auto* src = region.getAudioModification()->getAudioSource<NazoriAudioSource>();
    auto& sh = *region.shared;
    auto& ss = *src->shared;
    const double F = src->getSampleRate(), R = sampleRate;
    const int n = buffer.getNumSamples();
    const int64_t blockEnd = blockStart + n;
    const double startPB = region.getStartInPlaybackTime(), endPB = region.getEndInPlaybackTime();
    const int64_t rs = samplePos (startPB, R), re = samplePos (endPB, R);
    const int64_t ms = region.getStartInAudioModificationSamples(), me = region.getEndInAudioModificationSamples();
    const int64_t origEnd = R == F ? std::min (re, rs + (me - ms)) : re;     // (at the source rate: also inside the modification)
    // the corrected audio may reach into the head and tail (moved syllables)
    const bool corrects = sh.correctionWanted.load (std::memory_order_relaxed);
    const double ht = corrects ? (double) sh.headTail.load (std::memory_order_relaxed) : 0.0;
    const int64_t reachStart = samplePos (startPB - ht, R), reachEnd = samplePos (endPB + ht, R);
    if (blockEnd <= reachStart || blockStart >= reachEnd)
        return false;

    // real time: what this region played in the last block (the switch crossfade); a bounce keeps no such state. Only
    // for a region the block reaches: a track can have more events than there are slots
    Played* pl = rt ? &playedFor (&region) : nullptr;
    if (pl != nullptr)
    {
        if (pl->next != blockStart)
            pl->last = pl->fadeOld = nullptr;   // playback started or jumped
        pl->next = blockEnd;
    }
    const auto fadeLen = (int64_t) juce::jmax (1.0, std::round (0.005 * R));

    auto ofRender = [&] (const CorrectedRender& c)
    {
        Voice v;
        v.id = &c;
        v.chunks = &c.audio;
        v.shift = ms - rs - c.srcStart;
        v.lo = rs;                          // (the render starts on the analysis raster, before the event does)
        return v;
    };
    auto ofCopy = [] (const RateCopy& c)
    {
        Voice v;
        v.id = &c;
        v.chunks = &c.audio;
        v.shift = -c.start;
        return v;
    };
    // the original of song samples [from, to), inside the event; no id: it is not there (yet)
    auto original = [&] (int64_t from, int64_t to)
    {
        Voice v;
        v.lo = rs;
        v.hi = origEnd;
        if (R == F)
        {
            const SourceAudio* held = ss.cache.load();
            if (const auto* p = held != nullptr ? held->partFor (std::max (from, rs) - rs + ms, std::min (to, origEnd) - rs + ms) : nullptr)
            {
                v.flat = &(*p)->channels;
                v.shift = ms - rs - (*p)->start;
                v.id = &sh;
            }
        }
        else if (const RateCopy* copy = RegionShared::find (sh.passCopies, passCopyKey (ss.contentId(), R, startPB,
                                                                                        region.getDurationInPlaybackTime(),
                                                                                        region.getStartInAudioModificationTime())))
        {
            v.chunks = &copy->audio;
            v.shift = -copy->start;
            v.id = &sh;
        }
        else if (rt && ! ss.isStale (ss.cache.load()))
        {
            // its copy at this rate is still being made: converted here, with a short kernel, until it is there
            const double pos0 = (region.getStartInAudioModificationTime() - startPB) * F;    // of song sample 0
            const auto pad = Resampler::lightSupport (F, R) + 1;
            const auto a = (int64_t) std::floor (pos0 + (double) std::max (from, rs) * F / R) - pad;
            const auto b = (int64_t) std::ceil (pos0 + (double) std::min (to, origEnd) * F / R) + pad;
            const SourceAudio* held = ss.cache.load();
            if (const auto* p = held != nullptr ? held->partFor (a, b) : nullptr)
            {
                v.live = p->get();
                v.livePos = pos0 - (double) (*p)->start;
                v.liveStep = F / R;
                v.playRate = R;
                v.id = &ss;
            }
        }
        return v;
    };
    // a voice played before, if the region still holds it (the ids are compared only until then)
    auto held = [&] (const void* id, int64_t from, int64_t to)
    {
        if (id == &sh || id == &ss)
            return original (from, to);
        if (R == F)
        {
            for (const auto* s : { &sh.corrected, &sh.automatic, &sh.fadeFrom })
                if (const CorrectedRender* c = s->load(); c != nullptr && c == id && ! c->identity)
                    return ofRender (*c);
        }
        else
            for (const auto* slots : { &sh.correctedCopies, &sh.automaticCopies, &sh.fadeFromCopies })
                for (const auto& s : *slots)
                    if (const RateCopy* c = s.load(); c != nullptr && c == id && c->rate == R)
                        return ofCopy (*c);
        return Voice();
    };
    // plays v in [from, to): when the region played something else in the last block, 5 ms of crossfade from that
    auto play = [&] (const Voice& v, int64_t from, int64_t to)
    {
        Voice old;
        if (pl != nullptr)
        {
            if (pl->last != nullptr && pl->last != v.id)
            {
                pl->fadeOld = pl->last;
                pl->fadeStart = from;
            }
            if (pl->fadeOld != nullptr && from < pl->fadeStart + fadeLen)
                old = held (pl->fadeOld, from, to);
            if (old.id == nullptr)
                pl->fadeOld = nullptr;          // over, or gone
            pl->last = v.id;
        }
        putWithFade (buffer, (int) (from - blockStart), (int) (to - from), from, v, old.id != nullptr ? &old : nullptr,
                     pl != nullptr ? pl->fadeStart : 0, add);
        return true;
    };

    if (corrects && mode != 0)
    {
        const int64_t from = std::max (blockStart, reachStart), to = std::min (blockEnd, reachEnd);
        bool playOriginal = false;

        // 자동 (real time): the automatic-only render once it is ready (until then: the final render below)
        if (mode == 1)
        {
            const uint64_t wa = sh.wantedAutomatic.load();
            const CorrectedRender* a = sh.automatic.load();
            if (wa != 0 && a != nullptr && a->hash == wa)
            {
                if (a->identity)
                    playOriginal = true;
                else if (R == F)
                    return play (ofRender (*a), from, to);
                else if (const RateCopy* copy = RegionShared::find (sh.automaticCopies, correctedCopyKey (wa, R)))
                    return play (ofCopy (*copy), from, to);
            }
        }

        const uint64_t wanted = sh.wantedCorrected.load(), placement = sh.wantedPlacement.load();
        const bool failed = wanted != 0 && sh.failedCorrected.load() == wanted;
        const CorrectedRender* c = sh.corrected.load();
        // a bounce takes only a CONSOLIDATED render of the wanted inputs (a full correction, DESIGN_edit 9.1 step 8)
        const bool exact = c != nullptr && wanted != 0 && c->hash == wanted && (rt || c->consolidated);
        // real time while a new correction is made: the previous one, if made for this placement of the region
        const bool previous = ! exact && rt && ! failed && c != nullptr && placement != 0 && c->placementKey == placement;
        if (! playOriginal && (exact || previous) && ! c->identity)
        {
            if (R == F)
                return play (ofRender (*c), from, to);
            const RateCopy* copy = exact ? RegionShared::find (sh.correctedCopies, correctedCopyKey (wanted, R)) : nullptr;
            if (copy == nullptr && rt)
                copy = sh.findStale (R, placement);
            if (copy != nullptr)
                return play (ofCopy (*copy), from, to);
            if (! rt)
                incomplete = true;          // (the bounce preparation makes it; only an edit in between gets here)
        }
        else if (! rt && wanted != 0 && ! (exact && c->identity))
            incomplete = true;              // a bounce without the correction (engine error, audio unreadable)
        // identity (nothing to change), not ready yet in real time, or failed: the original below
    }

    // the original audio, inside the event only
    const int64_t from = std::max (blockStart, rs), to = std::min (blockEnd, origEnd);
    if (to <= from)
    {
        if (pl != nullptr)
            pl->last = nullptr;
        return false;
    }
    if (const auto v = original (from, to); v.id != nullptr)
        return play (v, from, to);
    if (pl != nullptr)
        pl->last = nullptr;
    incomplete = incomplete || ! rt;            // real time: audio not read (or converted) yet -> silence where it is missing
    if (R != F)
        return false;
    const SourceAudio* some = ss.cache.load();
    if (some == nullptr)
        return false;
    bool any = false;
    const int64_t a = from - rs + ms, b = to - rs + ms;
    int64_t next = a;
    for (const auto& p : some->parts)           // the blocks that hold a part of it (sorted by start)
    {
        const int64_t x = std::max (next, p->start), y = std::min (b, p->end());
        if (y <= x)
            continue;
        put (buffer, (int) (from - blockStart) + (int) (x - a), (int) (y - x), p->channels, x - p->start, add);
        any = true;
        next = y;
    }
    return any;
}

} // namespace nazori
