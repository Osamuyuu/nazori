// nazori::EngineCache (core/Engine.h): analyses by content hash, alignments by (reference hash, target hash, offset,
// AlignOptions, reference events: pipeline._alignment_key), octave spans by a key correct () makes (the take's analysis
// and its context), levels per frame by content hash. Small LRU lists under one mutex, bounded by count and by bytes; values are
// shared (an Analysis shares its data, an alignment is held as shared_ptr and copied out). Analyses restored from an archive are
// not cached.
#include "AnalysisData.h"
#include "LevelMatch.h"

#include <algorithm>
#include <cstring>
#include <list>
#include <mutex>

namespace nazori
{

struct EngineCache::Impl
{
    static uint64_t bitsOf (double d) noexcept
    {
        if (d == 0.0)
            d = 0.0;                        // -0.0 and 0.0 are the same offset
        uint64_t v = 0;
        std::memcpy (&v, &d, sizeof (v));
        return v;
    }

    struct AlignKey
    {
        uint64_t ref = 0, tgt = 0, offsetBits = 0;
        AlignOptions options;
        std::vector<TimeSpan> extent;

        bool matches (uint64_t refHash, uint64_t tgtHash, double offsetSeconds, const AlignOptions& o,
                      const ReferenceExtent& e) const noexcept
        {
            return ref == refHash && tgt == tgtHash && offsetBits == bitsOf (offsetSeconds) && options == o
                   && std::equal (extent.begin(), extent.end(), e.spans.begin(), e.spans.end(),
                                  [] (const TimeSpan& a, const TimeSpan& b) { return a.t0 == b.t0 && a.t1 == b.t1; });
        }
    };

    struct AnalysisEntry
    {
        uint64_t hash = 0;
        Analysis analysis;
        size_t bytes = 0;
    };
    struct AlignEntry
    {
        AlignKey key;
        std::shared_ptr<const Alignment> alignment;
        size_t bytes = 0;
    };
    struct OctaveEntry
    {
        uint64_t key = 0;
        std::vector<OctaveSpan> spans;
        size_t bytes = 0;
    };

    struct LevelEntry
    {
        uint64_t hash = 0;
        std::shared_ptr<const engine::LevelTrack> level;
        size_t bytes = 0;
    };

    mutable std::mutex m;
    size_t maxAnalyses = 16, maxAlignments = 32, maxBytes = 0;
    mutable std::list<AnalysisEntry> analyses;                  // front = newest
    mutable std::list<AlignEntry> alignments;
    mutable std::list<OctaveEntry> octaves;
    mutable std::list<LevelEntry> levels;
    size_t bytes = 0;
    mutable Stats stats;

    static size_t bytesOf (const Alignment& a) noexcept
    {
        size_t n = sizeof (Alignment) + (a.tau.capacity() + a.confidence.capacity()) * sizeof (double)
                   + a.rigidCells.capacity() + a.phrases.capacity() * sizeof (AlignPhrase) + a.reason.capacity();
        for (const auto& w : a.warnings)
            n += sizeof (std::string) + w.capacity();
        return n;
    }

    /** Drops least recently used entries (alignments first, they are the cheaper to remake) until the limits hold;
        the newest entry of each kind is kept. Under m. */
    void trim() noexcept
    {
        while (analyses.size() > maxAnalyses)
            popAnalysis();
        while (alignments.size() > maxAlignments)
            popAlignment();
        while (octaves.size() > kMaxOctaveSpanEntries)
            popOctave();
        while (levels.size() > kMaxLevelEntries)
            popLevel();
        if (maxBytes == 0)
            return;
        while (bytes > maxBytes && levels.size() > 2)           // (one of the reference, one of the target)
            popLevel();
        while (bytes > maxBytes && octaves.size() > 1)
            popOctave();
        while (bytes > maxBytes && alignments.size() > 1)
            popAlignment();
        while (bytes > maxBytes && analyses.size() > 1)
            popAnalysis();
    }
    void popOctave() noexcept
    {
        bytes -= octaves.back().bytes;
        octaves.pop_back();
    }
    void popLevel() noexcept
    {
        bytes -= levels.back().bytes;
        levels.pop_back();
    }
    void popAnalysis() noexcept
    {
        bytes -= analyses.back().bytes;
        analyses.pop_back();
    }
    void popAlignment() noexcept
    {
        bytes -= alignments.back().bytes;
        alignments.pop_back();
    }
};

EngineCache::EngineCache (size_t maxAnalyses, size_t maxAlignments, size_t maxBytes) : impl (std::make_unique<Impl>())
{
    impl->maxAnalyses = maxAnalyses;            // 0: no analyses kept (the caller caches them itself)
    impl->maxAlignments = maxAlignments;
    impl->maxBytes = maxBytes;                  // 0: no byte limit
}

EngineCache::~EngineCache() = default;

bool EngineCache::findAnalysis (uint64_t contentHash, Analysis& out) const noexcept
{
    if (contentHash == 0)
        return false;
    const std::lock_guard<std::mutex> l (impl->m);
    for (auto it = impl->analyses.begin(); it != impl->analyses.end(); ++it)
        if (it->hash == contentHash)
        {
            impl->analyses.splice (impl->analyses.begin(), impl->analyses, it);
            out = impl->analyses.front().analysis;
            ++impl->stats.analysisHits;
            return true;
        }
    ++impl->stats.analysisMisses;
    return false;
}

void EngineCache::putAnalysis (const Analysis& a) noexcept
{
    // an analysis completed from an archive has quantised F0 / marks: cached under the same content hash it would
    // make later results depend on whether it passed through here (docs/engine.md 5)
    if (! a.isComplete() || a.isFromArchive() || a.contentHash() == 0 || impl->maxAnalyses == 0)
        return;
    try
    {
        const size_t b = a.memoryBytes();
        const std::lock_guard<std::mutex> l (impl->m);
        for (auto it = impl->analyses.begin(); it != impl->analyses.end(); ++it)
            if (it->hash == a.contentHash())
            {
                impl->bytes -= it->bytes;
                impl->analyses.erase (it);
                break;
            }
        impl->analyses.push_front ({ a.contentHash(), a, b });
        impl->bytes += b;
        impl->trim();
    }
    catch (...)
    {
        // out of memory: not cached
    }
}

bool EngineCache::findAlignment (uint64_t referenceHash, uint64_t targetHash, double offsetSeconds,
                                 const AlignOptions& o, const ReferenceExtent& extent, Alignment& out) const noexcept
{
    if (referenceHash == 0 || targetHash == 0)
        return false;
    std::shared_ptr<const Alignment> found;
    {
        const std::lock_guard<std::mutex> l (impl->m);
        for (auto it = impl->alignments.begin(); it != impl->alignments.end(); ++it)
            if (it->key.matches (referenceHash, targetHash, offsetSeconds, o, extent))
            {
                impl->alignments.splice (impl->alignments.begin(), impl->alignments, it);
                found = impl->alignments.front().alignment;
                break;
            }
        if (found == nullptr)
        {
            ++impl->stats.alignmentMisses;
            return false;
        }
        ++impl->stats.alignmentHits;
    }
    try
    {
        out = *found;
        return true;
    }
    catch (...)
    {
        return false;
    }
}

void EngineCache::putAlignment (uint64_t referenceHash, uint64_t targetHash, double offsetSeconds,
                                const ReferenceExtent& extent, const Alignment& a) noexcept
{
    if (referenceHash == 0 || targetHash == 0 || impl->maxAlignments == 0)
        return;
    try
    {
        Impl::AlignEntry e { { referenceHash, targetHash, Impl::bitsOf (offsetSeconds), a.options, extent.spans },
                             std::make_shared<const Alignment> (a), 0 };
        const size_t b = e.bytes = Impl::bytesOf (*e.alignment) + e.key.extent.capacity() * sizeof (TimeSpan);
        const std::lock_guard<std::mutex> l (impl->m);
        for (auto it = impl->alignments.begin(); it != impl->alignments.end(); ++it)
            if (it->key.matches (referenceHash, targetHash, offsetSeconds, a.options, extent))
            {
                impl->bytes -= it->bytes;
                impl->alignments.erase (it);
                break;
            }
        impl->alignments.push_front (std::move (e));
        impl->bytes += b;
        impl->trim();
    }
    catch (...)
    {
    }
}

bool EngineCache::findOctaveSpans (uint64_t key, std::vector<OctaveSpan>& out) const noexcept
{
    if (key == 0)
        return false;
    try
    {
        const std::lock_guard<std::mutex> l (impl->m);
        for (auto it = impl->octaves.begin(); it != impl->octaves.end(); ++it)
            if (it->key == key)
            {
                impl->octaves.splice (impl->octaves.begin(), impl->octaves, it);
                out = impl->octaves.front().spans;
                ++impl->stats.octaveSpanHits;
                return true;
            }
        ++impl->stats.octaveSpanMisses;
    }
    catch (...)
    {
    }
    return false;
}

void EngineCache::putOctaveSpans (uint64_t key, const std::vector<OctaveSpan>& spans) noexcept
{
    if (key == 0)
        return;
    try
    {
        Impl::OctaveEntry e { key, spans, sizeof (Impl::OctaveEntry) + spans.capacity() * sizeof (OctaveSpan) };
        const std::lock_guard<std::mutex> l (impl->m);
        for (auto it = impl->octaves.begin(); it != impl->octaves.end(); ++it)
            if (it->key == key)
            {
                impl->bytes -= it->bytes;
                impl->octaves.erase (it);
                break;
            }
        const size_t b = e.bytes;
        impl->octaves.push_front (std::move (e));
        impl->bytes += b;
        impl->trim();
    }
    catch (...)
    {
    }
}

std::shared_ptr<const engine::LevelTrack> EngineCache::findLevel (uint64_t contentHash) const noexcept
{
    if (contentHash == 0)
        return nullptr;
    const std::lock_guard<std::mutex> l (impl->m);
    for (auto it = impl->levels.begin(); it != impl->levels.end(); ++it)
        if (it->hash == contentHash)
        {
            impl->levels.splice (impl->levels.begin(), impl->levels, it);
            return impl->levels.front().level;
        }
    return nullptr;
}

void EngineCache::putLevel (uint64_t contentHash, std::shared_ptr<const engine::LevelTrack> level) noexcept
{
    if (contentHash == 0 || level == nullptr)
        return;
    try
    {
        const size_t b = sizeof (engine::LevelTrack) + level->power.capacity() * sizeof (double) + level->peak.capacity() * sizeof (float);
        const std::lock_guard<std::mutex> l (impl->m);
        for (const auto& e : impl->levels)
            if (e.hash == contentHash)
                return;
        impl->levels.push_front ({ contentHash, std::move (level), b });
        impl->bytes += b;
        impl->trim();
    }
    catch (...)
    {
    }
}

void EngineCache::clear() noexcept
{
    const std::lock_guard<std::mutex> l (impl->m);
    impl->analyses.clear();
    impl->alignments.clear();
    impl->octaves.clear();
    impl->levels.clear();
    impl->bytes = 0;
}

EngineCache::Stats EngineCache::stats() const noexcept
{
    const std::lock_guard<std::mutex> l (impl->m);
    Stats s = impl->stats;
    s.analyses = impl->analyses.size();
    s.alignments = impl->alignments.size();
    s.octaveSpanEntries = impl->octaves.size();
    s.bytes = impl->bytes;
    return s;
}

} // namespace nazori
