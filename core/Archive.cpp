#include "Archive.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>

namespace nazori
{

const char* toString (Role r) noexcept
{
    switch (r)
    {
        case Role::automatic: return "automatic";
        case Role::reference: return "reference";
        case Role::target:    return "target";
    }
    return "unknown";
}

uint32_t fnv1a32 (const void* data, size_t size, uint32_t h) noexcept
{
    const auto* p = static_cast<const uint8_t*> (data);
    for (size_t i = 0; i < size; ++i)
    {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

Hash64& Hash64::add (const void* data, size_t size) noexcept
{
    const auto* p = static_cast<const uint8_t*> (data);
    for (size_t i = 0; i < size; ++i)
    {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return *this;
}

Hash64& Hash64::add (double v) noexcept
{
    if (v == 0.0)
        v = 0.0;    // -0 and +0 hash alike
    uint64_t bits = 0;
    std::memcpy (&bits, &v, sizeof bits);
    return add (bits);
}

Hash64& Hash64::add (int64_t v) noexcept { return add ((uint64_t) v); }

Hash64& Hash64::add (uint64_t v) noexcept
{
    uint8_t b[8];
    for (int i = 0; i < 8; ++i)
        b[i] = (uint8_t) (v >> (8 * i));
    return add (b, sizeof b);
}

Hash64& Hash64::add (const std::string& s) noexcept
{
    add ((uint64_t) s.size());
    return add (s.data(), s.size());
}

Hash64& Hash64::add (const Params& p) noexcept
{
    const Params c = p.clamped();
    for (auto id : kAllParamIds)
        // (the link switch is UI behaviour, it changes no audio; the fine tuning and the level match, added later, count
        // only when they are not at their defaults)
        if (id != ParamId::link && ! (id == ParamId::fineTune && c.fineCents == 0.0)
            && ! (id == ParamId::levelAmount && c.levelAmount == 1.0))
            add (getParam (c, id));
    return *this;
}

//==============================================================================
namespace
{
    class Writer
    {
    public:
        void u8 (uint8_t v) { bytes.push_back (v); }
        void u16 (uint16_t v) { for (int i = 0; i < 2; ++i) bytes.push_back ((uint8_t) (v >> (8 * i))); }
        void u32 (uint32_t v) { for (int i = 0; i < 4; ++i) bytes.push_back ((uint8_t) (v >> (8 * i))); }
        void u64 (uint64_t v) { for (int i = 0; i < 8; ++i) bytes.push_back ((uint8_t) (v >> (8 * i))); }
        void f64 (double v)
        {
            uint64_t bits = 0;
            std::memcpy (&bits, &v, sizeof bits);
            u64 (bits);
        }
        void raw (const void* p, size_t n)
        {
            const auto* b = static_cast<const uint8_t*> (p);
            bytes.insert (bytes.end(), b, b + n);
        }
        void str (const std::string& s)
        {
            const size_t n = s.size() > kMaxIdBytes ? kMaxIdBytes : s.size();
            u32 ((uint32_t) n);
            raw (s.data(), n);
        }
        std::vector<uint8_t> bytes;
    };

    class Reader
    {
    public:
        Reader (const uint8_t* d, size_t n) : data (d), size (n) {}

        bool u8 (uint8_t& v) noexcept { if (! need (1)) return false; v = data[pos++]; return true; }
        bool u16 (uint16_t& v) noexcept
        {
            if (! need (2)) return false;
            v = (uint16_t) (data[pos] | (data[pos + 1] << 8));
            pos += 2;
            return true;
        }
        bool u32 (uint32_t& v) noexcept
        {
            if (! need (4)) return false;
            v = 0;
            for (int i = 0; i < 4; ++i) v |= (uint32_t) data[pos + (size_t) i] << (8 * i);
            pos += 4;
            return true;
        }
        bool u64 (uint64_t& v) noexcept
        {
            if (! need (8)) return false;
            v = 0;
            for (int i = 0; i < 8; ++i) v |= (uint64_t) data[pos + (size_t) i] << (8 * i);
            pos += 8;
            return true;
        }
        bool f64 (double& v) noexcept
        {
            uint64_t bits = 0;
            if (! u64 (bits)) return false;
            std::memcpy (&v, &bits, sizeof v);
            return true;
        }
        bool str (std::string& s, size_t maxBytes)
        {
            uint32_t n = 0;
            if (! u32 (n) || n > maxBytes || ! need (n)) return false;
            s.assign (reinterpret_cast<const char*> (data + pos), n);
            pos += n;
            return true;
        }
        bool blob (std::vector<uint8_t>& b, size_t maxBytes)
        {
            uint32_t n = 0;
            if (! u32 (n) || n > maxBytes || ! need (n)) return false;
            b.assign (data + pos, data + pos + n);
            pos += n;
            return true;
        }
        bool skip (size_t n) noexcept { if (! need (n)) return false; pos += n; return true; }
        size_t remaining() const noexcept { return size - pos; }
        size_t position() const noexcept { return pos; }
        const uint8_t* here() const noexcept { return data + pos; }

    private:
        bool need (size_t n) const noexcept { return n <= size - pos; }
        const uint8_t* data;
        size_t size;
        size_t pos = 0;
    };

    std::vector<uint8_t> writeRecord (const ArchiveEntry& e)
    {
        Writer w;
        w.str (e.modificationId);
        w.u8 ((uint8_t) e.state.role);
        const Params p = e.state.params.clamped();
        w.u16 ((uint16_t) (sizeof (kAllParamIds) / sizeof (kAllParamIds[0])));
        for (auto id : kAllParamIds)
        {
            w.u16 ((uint16_t) id);
            w.f64 (getParam (p, id));
        }
        w.str (e.state.referenceSourceId);
        const size_t blobSize = e.state.analysisBlob.size() > kMaxBlobBytes ? 0 : e.state.analysisBlob.size();
        w.u32 ((uint32_t) blobSize);
        if (blobSize > 0)
            w.raw (e.state.analysisBlob.data(), blobSize);
        w.u64 (e.state.roleEpoch);
        w.u64 (e.state.documentId);
        // the note editor's fields (optional for readers): edits and take references, empty when none
        const size_t editsSize = e.state.editsBlob.size() > kMaxEditsBlobBytes ? 0 : e.state.editsBlob.size();
        w.u32 ((uint32_t) editsSize);
        if (editsSize > 0)
            w.raw (e.state.editsBlob.data(), editsSize);
        const size_t refsSize = e.state.refsBlob.size() > kMaxBlobBytes ? 0 : e.state.refsBlob.size();
        w.u32 ((uint32_t) refsSize);
        if (refsSize > 0)
            w.raw (e.state.refsBlob.data(), refsSize);
        // (P2) the track's key / scale
        const size_t scaleSize = e.state.scaleBlob.size() > kMaxIdBytes ? 0 : e.state.scaleBlob.size();
        w.u32 ((uint32_t) scaleSize);
        if (scaleSize > 0)
            w.raw (e.state.scaleBlob.data(), scaleSize);
        // the track's own share of the correction
        const size_t mixSize = e.state.mixBlob.size() > kMaxIdBytes ? 0 : e.state.mixBlob.size();
        w.u32 ((uint32_t) mixSize);
        if (mixSize > 0)
            w.raw (e.state.mixBlob.data(), mixSize);
        // what the track is taken for (a double, a harmony), and the song's keys
        const size_t harmonySize = e.state.harmonyBlob.size() > kMaxHarmonyBytes ? 0 : e.state.harmonyBlob.size();
        w.u32 ((uint32_t) harmonySize);
        if (harmonySize > 0)
            w.raw (e.state.harmonyBlob.data(), harmonySize);
        return std::move (w.bytes);
    }

    bool readRecord (const uint8_t* data, size_t size, ArchiveEntry& e, std::string& error)
    {
        Reader r (data, size);
        if (! r.str (e.modificationId, kMaxIdBytes)) { error = "record: modification id"; return false; }
        uint8_t role = 0;
        if (! r.u8 (role)) { error = "record: role"; return false; }
        e.state.role = role <= 2 ? (Role) role : Role::automatic;
        uint16_t count = 0;
        if (! r.u16 (count)) { error = "record: parameter count"; return false; }
        Params p;
        for (uint16_t i = 0; i < count; ++i)
        {
            uint16_t id = 0;
            double v = 0.0;
            if (! r.u16 (id) || ! r.f64 (v)) { error = "record: parameter"; return false; }
            for (auto known : kAllParamIds)
                if ((uint16_t) known == id)
                    setParam (p, known, v);       // non-finite values are ignored (default stays)
        }
        e.state.params = p.clamped();
        if (! r.str (e.state.referenceSourceId, kMaxIdBytes)) { error = "record: reference source id"; return false; }
        if (! r.blob (e.state.analysisBlob, kMaxBlobBytes)) { error = "record: analysis blob"; return false; }
        // optional fields (records written without them keep 0 / empty)
        if (r.remaining() >= 16)
        {
            r.u64 (e.state.roleEpoch);
            r.u64 (e.state.documentId);
            // the note editor's edits and take references (records of builds before it end here)
            if (r.remaining() >= 4 && ! r.blob (e.state.editsBlob, kMaxEditsBlobBytes))
            {
                error = "record: edits blob";
                return false;
            }
            if (r.remaining() >= 4 && ! r.blob (e.state.refsBlob, kMaxBlobBytes))
            {
                error = "record: take references";
                return false;
            }
            if (r.remaining() >= 4 && ! r.blob (e.state.scaleBlob, kMaxIdBytes))
            {
                error = "record: scale";
                return false;
            }
            if (r.remaining() >= 4 && ! r.blob (e.state.mixBlob, kMaxIdBytes))
            {
                error = "record: track mix";
                return false;
            }
            if (r.remaining() >= 4 && ! r.blob (e.state.harmonyBlob, kMaxHarmonyBytes))
            {
                error = "record: harmony";
                return false;
            }
        }
        // anything after this is from a later minor revision of version 1: ignored
        return true;
    }
}

std::vector<uint8_t> writeArchive (const std::vector<ArchiveEntry>& entries)
{
    Writer body;
    body.u32 ((uint32_t) entries.size());
    for (const auto& e : entries)
    {
        const auto rec = writeRecord (e);
        body.u32 ((uint32_t) rec.size());
        body.raw (rec.data(), rec.size());
    }
    Writer w;
    w.raw ("NZRA", 4);
    w.u32 (kArchiveVersion);
    w.u32 ((uint32_t) body.bytes.size());
    w.u32 (fnv1a32 (body.bytes.data(), body.bytes.size()));
    w.raw (body.bytes.data(), body.bytes.size());
    return std::move (w.bytes);
}

ArchiveReadResult readArchive (const uint8_t* data, size_t size) noexcept
{
    ArchiveReadResult res;
    try
    {
        if (data == nullptr || size < 16)
        {
            res.error = "too short";
            return res;
        }
        if (std::memcmp (data, "NZRA", 4) != 0)
        {
            res.error = "not a Nazori archive";
            return res;
        }
        Reader h (data + 4, size - 4);
        uint32_t version = 0, bodySize = 0, checksum = 0;
        h.u32 (version);
        h.u32 (bodySize);
        h.u32 (checksum);
        res.version = version;
        if (version == 0 || version > kArchiveVersion)
        {
            res.futureVersion = version > kArchiveVersion;
            res.error = res.futureVersion ? "archive from a newer version" : "bad version";
            return res;
        }
        if (bodySize > h.remaining())
        {
            res.error = "truncated";
            return res;
        }
        const uint8_t* body = h.here();
        if (fnv1a32 (body, bodySize) != checksum)
        {
            res.error = "checksum mismatch";
            return res;
        }
        Reader r (body, bodySize);
        uint32_t count = 0;
        if (! r.u32 (count) || count > kMaxEntries || (size_t) count * 4 > r.remaining())
        {
            res.error = "bad entry count";
            return res;
        }
        std::vector<ArchiveEntry> entries;
        entries.reserve (count);
        for (uint32_t i = 0; i < count; ++i)
        {
            uint32_t recSize = 0;
            if (! r.u32 (recSize) || recSize > r.remaining())
            {
                res.error = "truncated record";
                return res;
            }
            ArchiveEntry e;
            if (! readRecord (r.here(), recSize, e, res.error))
                return res;
            r.skip (recSize);
            entries.push_back (std::move (e));
        }
        res.entries = std::move (entries);
        res.ok = true;
        res.error.clear();
    }
    catch (const std::bad_alloc&)
    {
        res = ArchiveReadResult();
        res.error = "out of memory";
    }
    catch (...)
    {
        res = ArchiveReadResult();
        res.error = "unexpected error";
    }
    return res;
}

//==============================================================================
std::vector<uint8_t> writeAnalysisBundle (const std::vector<AnalysisItem>& items)
{
    if (items.empty())
        return {};
    Writer w;
    w.raw ("NZAB", 4);
    w.u32 (kAnalysisBundleVersion);
    uint32_t count = 0;
    for (const auto& it : items)
        if (! it.blob.empty() && it.blob.size() <= kMaxBlobBytes)
            ++count;
    w.u32 (count);
    for (const auto& it : items)
    {
        if (it.blob.empty() || it.blob.size() > kMaxBlobBytes)
            continue;
        w.u8 (it.kind);
        w.u64 (it.takeHash);
        w.u32 ((uint32_t) it.blob.size());
        w.raw (it.blob.data(), it.blob.size());
    }
    return std::move (w.bytes);
}

std::vector<uint8_t> writeNoteGridScale (const NoteGridScale& s)
{
    if (s.type == 0 && s.epoch == 0)
        return {};
    Writer w;
    w.raw ("NZSC", 4);
    w.u32 (1);
    w.u8 (s.type);
    w.u8 (s.key);
    w.u16 (s.customDegrees);
    w.f64 (s.tuningCents);
    w.u64 (s.epoch);
    return std::move (w.bytes);
}

bool readNoteGridScale (const uint8_t* data, size_t size, NoteGridScale& out) noexcept
{
    out = NoteGridScale();
    if (size == 0)
        return true;
    if (data == nullptr || size != 28 || std::memcmp (data, "NZSC", 4) != 0)
        return false;
    Reader r (data + 4, size - 4);
    uint32_t version = 0;
    NoteGridScale s;
    r.u32 (version);
    r.u8 (s.type);
    r.u8 (s.key);
    r.u16 (s.customDegrees);
    r.f64 (s.tuningCents);
    r.u64 (s.epoch);
    if (version != 1 || s.type > 11 || s.key > 11 || ! std::isfinite (s.tuningCents) || std::abs (s.tuningCents) > 50.0)
        return false;
    out = s;
    return true;
}

TrackMix TrackMix::clamped() const noexcept
{
    auto share = [] (double x) { return std::isfinite (x) ? std::min (1.0, std::max (0.0, x)) : 1.0; };
    return { share (pitch), share (timing), share (level), epoch,
             harmony == harmony::Mode::off || harmony == harmony::Mode::on ? harmony : harmony::Mode::automatic };
}

Params TrackMix::applyTo (Params p) const noexcept
{
    const TrackMix m = clamped();
    p.pitchAmount *= m.pitch;
    p.timingAmount *= m.timing;
    p.levelAmount *= m.level;
    return p;
}

std::vector<uint8_t> writeTrackMix (const TrackMix& m, const std::vector<NamedTrackMix>& tracks)
{
    auto never = [] (const TrackMix& x) { return x.epoch == 0 && x.isFull(); };
    const bool named = std::any_of (tracks.begin(), tracks.end(), [&] (const NamedTrackMix& t) { return ! never (t.mix); });
    if (never (m) && ! named)
        return {};
    Writer w;
    auto mix = [&w] (const TrackMix& x)
    {
        w.f64 (x.pitch);
        w.f64 (x.timing);
        w.f64 (x.level);
        w.u64 (x.epoch);
    };
    w.raw ("NZMX", 4);
    w.u32 (named ? 2 : 1);
    mix (m);
    if (named)
    {
        const size_t n = std::min<size_t> (tracks.size(), 200);         // (with their names below kMaxIdBytes)
        w.u32 ((uint32_t) n);
        for (size_t i = 0; i < n; ++i)
        {
            w.u32 (tracks[i].order);
            w.str (tracks[i].track.substr (0, kMaxTrackName));
            mix (tracks[i].mix);
        }
    }
    return std::move (w.bytes);
}

bool readTrackMix (const uint8_t* data, size_t size, TrackMix& out, std::vector<NamedTrackMix>* tracks)
{
    out = TrackMix();
    if (tracks != nullptr)
        tracks->clear();
    if (size == 0)
        return true;
    if (data == nullptr || size < 40 || std::memcmp (data, "NZMX", 4) != 0)
        return false;
    Reader r (data + 4, size - 4);
    auto mix = [&r] (TrackMix& m)                   // (a share that is not a number differs from itself)
    {
        return r.f64 (m.pitch) && r.f64 (m.timing) && r.f64 (m.level) && r.u64 (m.epoch) && m == m.clamped();
    };
    uint32_t version = 0, count = 0;
    TrackMix m;
    if (! r.u32 (version) || version < 1 || version > 2 || ! mix (m) || (version == 2 && ! r.u32 (count)))
        return false;
    std::vector<NamedTrackMix> named;
    for (uint32_t i = 0; i < count; ++i)
    {
        NamedTrackMix t;
        if (! r.u32 (t.order) || ! r.str (t.track, kMaxTrackName) || ! mix (t.mix))
            return false;
        named.push_back (std::move (t));
    }
    if (r.remaining() != 0)
        return false;
    out = m;
    if (tracks != nullptr)
        *tracks = std::move (named);
    return true;
}

std::vector<uint8_t> writeTrackHarmony (const TrackMix& m, bool singsHarmony, const std::vector<NamedTrackMix>& tracks, const SongKeys& keys)
{
    Writer w;
    w.raw ("NZHM", 4);
    w.u32 (1);
    w.u8 ((uint8_t) m.clamped().harmony);
    w.u8 (singsHarmony ? 1 : 0);
    const size_t n = std::min<size_t> (tracks.size(), 200);
    w.u32 ((uint32_t) n);
    for (size_t i = 0; i < n; ++i)
    {
        w.u32 (tracks[i].order);
        w.str (tracks[i].track.substr (0, kMaxTrackName));
        w.u8 ((uint8_t) tracks[i].mix.clamped().harmony);
        w.u8 (tracks[i].singsHarmony ? 1 : 0);
    }
    w.u8 (keys.byHand ? 1 : 0);
    w.u64 (keys.epoch);
    w.f64 (keys.map.tuningCents);
    w.f64 (keys.map.evidence);
    const size_t spans = std::min<size_t> (keys.map.spans.size(), kMaxKeySpans);
    w.u32 ((uint32_t) spans);
    for (size_t i = 0; i < spans; ++i)
    {
        const auto& s = keys.map.spans[i];
        w.f64 (s.t0);
        w.u8 ((uint8_t) s.scale);
        w.u8 (s.minor ? 1 : 0);
        w.u8 (s.other < 0 ? 255 : (uint8_t) s.other);
        w.f64 (s.margin);
    }
    return std::move (w.bytes);
}

bool readTrackHarmony (const uint8_t* data, size_t size, TrackMix& mix, bool& singsHarmony, std::vector<NamedTrackMix>& tracks,
                       SongKeys& keys)
{
    singsHarmony = false;
    keys = SongKeys();
    if (size == 0)
    {
        mix.harmony = harmony::Mode::off;
        for (auto& t : tracks)
            t.mix.harmony = harmony::Mode::off;
        return true;
    }
    if (data == nullptr || size < 8 || std::memcmp (data, "NZHM", 4) != 0)
        return false;
    Reader r (data + 4, size - 4);
    auto mode = [&r] (harmony::Mode& m)
    {
        uint8_t v = 0;
        if (! r.u8 (v) || v > (uint8_t) harmony::Mode::on)
            return false;
        m = (harmony::Mode) v;
        return true;
    };
    uint32_t version = 0, count = 0, spans = 0;
    uint8_t sings = 0;
    harmony::Mode own = harmony::Mode::automatic;
    if (! r.u32 (version) || version != 1 || ! mode (own) || ! r.u8 (sings) || ! r.u32 (count))
        return false;
    std::vector<NamedTrackMix> named = tracks;
    for (uint32_t i = 0; i < count; ++i)
    {
        NamedTrackMix t;
        uint8_t found = 0;
        if (! r.u32 (t.order) || ! r.str (t.track, kMaxTrackName) || ! mode (t.mix.harmony) || ! r.u8 (found))
            return false;
        t.singsHarmony = found != 0;
        const auto it = std::find_if (named.begin(), named.end(), [&] (const auto& x) { return x.order == t.order && x.track == t.track; });
        if (it != named.end())
        {
            it->mix.harmony = t.mix.harmony;
            it->singsHarmony = t.singsHarmony;
        }
        else
            named.push_back (std::move (t));
    }
    singsHarmony = sings != 0;
    mix.harmony = own;
    tracks = std::move (named);

    SongKeys k;
    uint8_t byHand = 0;
    if (! r.u8 (byHand) || ! r.u64 (k.epoch) || ! r.f64 (k.map.tuningCents) || ! r.f64 (k.map.evidence) || ! r.u32 (spans)
        || spans > kMaxKeySpans || ! std::isfinite (k.map.tuningCents) || std::fabs (k.map.tuningCents) > 100.0
        || ! std::isfinite (k.map.evidence))
        return true;
    k.byHand = byHand != 0;
    constexpr double kInf = std::numeric_limits<double>::infinity();
    for (uint32_t i = 0; i < spans; ++i)
    {
        harmony::KeySpan s;
        uint8_t scale = 0, minor = 0, other = 0;
        if (! r.f64 (s.t0) || ! r.u8 (scale) || ! r.u8 (minor) || ! r.u8 (other) || ! r.f64 (s.margin) || scale > 11
            || (other > 11 && other != 255) || ! (s.margin >= 0.0) || (i > 0 && ! (std::isfinite (s.t0) && s.t0 > k.map.spans.back().t0)))
            return true;
        if (i == 0)
            s.t0 = -kInf;
        else
            k.map.spans.back().t1 = s.t0;
        s.t1 = kInf;
        s.scale = scale;
        s.minor = minor != 0;
        s.other = other == 255 ? -1 : (int) other;
        k.map.spans.push_back (s);
    }
    keys = std::move (k);
    return true;
}

std::vector<uint8_t> writeTakeRefsBundle (const std::vector<TakeRefsItem>& items)
{
    uint32_t count = 0;
    for (const auto& it : items)
        if (! it.blob.empty() && it.blob.size() <= kMaxBlobBytes)
            ++count;
    if (count == 0)
        return {};
    Writer w;
    w.raw ("NZTR", 4);
    w.u32 (kTakeRefsBundleVersion);
    w.u32 (count);
    for (const auto& it : items)
    {
        if (it.blob.empty() || it.blob.size() > kMaxBlobBytes)
            continue;
        w.u64 (it.key);
        w.u32 ((uint32_t) it.blob.size());
        w.raw (it.blob.data(), it.blob.size());
    }
    return std::move (w.bytes);
}

bool readTakeRefsBundle (const uint8_t* data, size_t size, std::vector<TakeRefsItem>& items) noexcept
{
    items.clear();
    if (size == 0)
        return true;
    try
    {
        if (data == nullptr || size < 12 || std::memcmp (data, "NZTR", 4) != 0)
            return false;
        Reader r (data + 4, size - 4);
        uint32_t version = 0, count = 0;
        r.u32 (version);
        r.u32 (count);
        // every item takes at least 12 bytes plus one blob byte: a count the data cannot hold is refused at once
        if (version != kTakeRefsBundleVersion || count > kMaxTakeRefsItems || (size_t) count * 13 > r.remaining())
            return false;
        std::vector<TakeRefsItem> out;
        out.reserve (count);
        for (uint32_t i = 0; i < count; ++i)
        {
            TakeRefsItem it;
            if (! r.u64 (it.key) || ! r.blob (it.blob, kMaxBlobBytes) || it.blob.empty())
                return false;
            out.push_back (std::move (it));
        }
        if (r.remaining() != 0)
            return false;
        items = std::move (out);
        return true;
    }
    catch (...)
    {
        items.clear();
        return false;
    }
}

bool readAnalysisBundle (const uint8_t* data, size_t size, std::vector<AnalysisItem>& items) noexcept
{
    items.clear();
    if (size == 0)
        return true;
    try
    {
        if (data == nullptr || size < 12 || std::memcmp (data, "NZAB", 4) != 0)
            return false;
        Reader r (data + 4, size - 4);
        uint32_t version = 0, count = 0;
        r.u32 (version);
        r.u32 (count);
        // another version (analyses of an older engine) is refused as a whole: the takes are analysed again.
        // Every item takes at least 13 bytes plus one blob byte: a count the data cannot hold is refused at once
        if (version != kAnalysisBundleVersion || count > kMaxBundleItems || (size_t) count * 14 > r.remaining())
            return false;
        std::vector<AnalysisItem> out;
        out.reserve (count);
        for (uint32_t i = 0; i < count; ++i)
        {
            AnalysisItem it;
            if (! r.u8 (it.kind) || (it.kind != AnalysisItem::targetTake && it.kind != AnalysisItem::referenceWindow)
                || ! r.u64 (it.takeHash) || ! r.blob (it.blob, kMaxBlobBytes) || it.blob.empty())
                return false;
            out.push_back (std::move (it));
        }
        if (r.remaining() != 0)
            return false;
        items = std::move (out);
        return true;
    }
    catch (...)
    {
        items.clear();
        return false;
    }
}

} // namespace nazori
