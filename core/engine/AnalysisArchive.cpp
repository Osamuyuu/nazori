// nazori::Analysis: accessors and the compact archive form (DESIGN.md section 8; format in docs/engine.md).
//
// What is stored (and why): the F0 track and the pitch marks, i.e. the expensive part of the analysis (with one thread
// about 95 % of its time: F0 ~ 26 ms and marks ~ 6 ms per second of 48 kHz audio against ~ 0.7 ms for the features).
// The features are not stored: analyse () recomputes them from the audio and the stored track
// (AnalyseOptions::reuse), so an archived analysis is only ever used together with the audio it was made from
// (content hash). Quantisation and coding:
//   f0_cents      0.1 cent (int, delta-coded over the frames where it is finite; the finite pattern exact, as runs)
//   voicing_prob  8 bits, q / 255, with the decision voicing_prob >= 0.5 kept exact (the only way it is used
//                 downstream: features, align, render all threshold it at 0.5); runs of equal bytes (most frames are
//                 0 or 255)
//   periodicity   8 bits, q / 255, > 0 kept > 0 (stored on the finite-F0 frames only when it is 0 everywhere else,
//                 as f0.track makes it); runs of equal bytes
//   marks         every fractional mark as its integer mark floor (m + 0.5) (exact; coded as the change of the
//                 distance to the previous mark, mostly one byte) plus the remainder in 1/256 sample, so the integer
//                 marks (marks.pitch_marks) restore bit for bit and the fractional ones within 1/256 sample
// An analysis made with the recording beside the take (AnalysisData::wide) stores the track and the marks of the whole
// stretch and the take's place in it; the take's own part is cut out of them again (engine::cutFromWide).
// Re-serialising a restored analysis gives the same bytes (the quantisation is idempotent). Parsing is strictly
// bounds-checked, in two passes (the whole payload is validated before anything per frame is allocated): any problem
// -> invalidArgument (the caller analyses again).
#include "AnalysisData.h"
#include "EngineSupport.h"

#include "../analysis/Marks.h"
#include "../dsp/Numeric.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace nazori
{

namespace
{
    constexpr uint8_t kMagic[4] = { 'N', 'Z', 'A', 'N' };          // real analysis
    constexpr uint8_t kStubMagic[4] = { 'N', 'Z', 'A', 'S' };      // stub analysis (rate and length only)
    constexpr uint32_t kFormatVersion = 2;                         // 1: without the take's place in a stretch
    constexpr uint32_t kStubVersion = 1;
    constexpr size_t kHeaderBytes = 4 + 4 + 4 + 8 + 8;
    constexpr uint64_t kChecksumSeed = 0x4E5A414E414C5953ull;       // "NZANALYS"
    constexpr int64_t kMaxCentsQ = 10000000;                        // |cents| <= 1e6

    //==============================================================================
    class Writer
    {
    public:
        std::vector<uint8_t> bytes;
        void u8 (uint8_t v) { bytes.push_back (v); }
        void u32 (uint32_t v)
        {
            for (int i = 0; i < 4; ++i)
                bytes.push_back ((uint8_t) (v >> (8 * i)));
        }
        void u64 (uint64_t v)
        {
            for (int i = 0; i < 8; ++i)
                bytes.push_back ((uint8_t) (v >> (8 * i)));
        }
        void f64 (double d)
        {
            uint64_t v = 0;
            std::memcpy (&v, &d, 8);
            u64 (v);
        }
        void varint (uint64_t v)
        {
            while (v >= 0x80)
            {
                bytes.push_back ((uint8_t) (v | 0x80));
                v >>= 7;
            }
            bytes.push_back ((uint8_t) v);
        }
        void svarint (int64_t v) { varint (((uint64_t) v << 1) ^ (uint64_t) (v >> 63)); }
        /** Runs of equal bytes: varint run count, then (byte, varint length) per run. */
        void byteRuns (const std::vector<uint8_t>& b)
        {
            std::vector<std::pair<uint8_t, uint64_t>> runs;
            for (const uint8_t v : b)
                if (! runs.empty() && runs.back().first == v)
                    ++runs.back().second;
                else
                    runs.emplace_back (v, 1);
            varint (runs.size());
            for (const auto& r : runs)
            {
                u8 (r.first);
                varint (r.second);
            }
        }
    };

    class Reader
    {
    public:
        Reader (const uint8_t* d, size_t n) noexcept : p (d), end (d + n) {}
        bool ok = true;
        size_t left() const noexcept { return (size_t) (end - p); }
        bool atEnd() const noexcept { return p == end; }
        uint8_t u8() noexcept
        {
            if (! need (1))
                return 0;
            return *p++;
        }
        uint32_t u32() noexcept
        {
            if (! need (4))
                return 0;
            uint32_t v = 0;
            for (int i = 0; i < 4; ++i)
                v |= (uint32_t) p[i] << (8 * i);
            p += 4;
            return v;
        }
        uint64_t u64() noexcept
        {
            if (! need (8))
                return 0;
            uint64_t v = 0;
            for (int i = 0; i < 8; ++i)
                v |= (uint64_t) p[i] << (8 * i);
            p += 8;
            return v;
        }
        double f64() noexcept
        {
            const uint64_t v = u64();
            double d = 0.0;
            std::memcpy (&d, &v, 8);
            return d;
        }
        uint64_t varint() noexcept
        {
            uint64_t v = 0;
            for (int shift = 0; shift < 64; shift += 7)
            {
                if (! need (1))
                    return 0;
                const uint8_t b = *p++;
                if (shift == 63 && (b & 0x7E) != 0)       // more than 64 bits
                {
                    ok = false;
                    return 0;
                }
                v |= (uint64_t) (b & 0x7F) << shift;
                if ((b & 0x80) == 0)
                    return v;
            }
            ok = false;
            return 0;
        }
        int64_t svarint() noexcept
        {
            const uint64_t z = varint();
            return (int64_t) (z >> 1) ^ -(int64_t) (z & 1);
        }
        const uint8_t* take (size_t n) noexcept
        {
            if (! need (n))
                return nullptr;
            const uint8_t* q = p;
            p += n;
            return q;
        }

    private:
        bool need (size_t n) noexcept
        {
            if (! ok || (size_t) (end - p) < n)
            {
                ok = false;
                return false;
            }
            return true;
        }
        const uint8_t* p;
        const uint8_t* end;
    };

    //==============================================================================
    uint8_t quantVoicing (double p) noexcept
    {
        if (! (p >= 0.0))                       // NaN or negative
            return 0;
        int q = (int) std::min (255.0, std::floor (p * 255.0 + 0.5));
        if (p >= 0.5 && q < 128)                // keep the decision voicing_prob >= 0.5 exact
            q = 128;
        if (p < 0.5 && q >= 128)
            q = 127;
        return (uint8_t) q;
    }

    uint8_t quantPeriodicity (double p) noexcept
    {
        if (! (p > 0.0))
            return 0;
        const int q = (int) std::min (255.0, std::floor (p * 255.0 + 0.5));
        return (uint8_t) (q < 1 ? 1 : q);       // > 0 stays > 0
    }

    std::vector<uint8_t> serialiseStub (const AnalysisData& d)
    {
        Writer w;
        for (uint8_t b : kStubMagic)
            w.u8 (b);
        w.u32 (kStubVersion);
        w.f64 (d.sampleRate);
        w.u64 ((uint64_t) d.numSamples);
        return w.bytes;
    }

    std::vector<uint8_t> serialiseReal (const AnalysisData& take)
    {
        const AnalysisData& d = take.wide != nullptr ? *take.wide : take;       // what was analysed
        const auto& f = d.f0;
        const size_t nF = f.f0Cents.size();
        if (f.voicingProb.size() != nF || f.periodicity.size() != nF)
            return {};
        Writer pl;
        pl.f64 (d.sampleRate);
        pl.u64 ((uint64_t) d.numSamples);
        pl.u64 ((uint64_t) take.wideStart);
        pl.u64 ((uint64_t) take.numSamples);
        pl.u32 ((uint32_t) d.numChannels);
        pl.u64 (take.contentHash);
        pl.f64 (f.hopS);
        pl.u64 ((uint64_t) nF);
        bool perOnFinite = true;
        for (size_t k = 0; k < nF; ++k)
            if (! std::isfinite (f.f0Cents[k]) && f.periodicity[k] != 0.0)
                perOnFinite = false;
        pl.u8 (perOnFinite ? 1 : 0);
        {
            std::vector<uint8_t> vq (nF);
            for (size_t k = 0; k < nF; ++k)
                vq[k] = quantVoicing (f.voicingProb[k]);
            pl.byteRuns (vq);
        }
        // finite pattern: runs alternating non-finite / finite, starting with a non-finite run (may be 0)
        std::vector<uint64_t> runs;
        {
            bool cur = false;
            uint64_t len = 0;
            for (size_t k = 0; k < nF; ++k)
            {
                const bool fin = std::isfinite (f.f0Cents[k]);
                if (fin != cur)
                {
                    runs.push_back (len);
                    cur = fin;
                    len = 0;
                }
                ++len;
            }
            runs.push_back (len);
        }
        pl.varint (runs.size());
        for (uint64_t r : runs)
            pl.varint (r);
        int64_t prev = 0;
        for (size_t k = 0; k < nF; ++k)
            if (std::isfinite (f.f0Cents[k]))
            {
                double qd = std::floor (f.f0Cents[k] * 10.0 + 0.5);
                qd = std::min ((double) kMaxCentsQ, std::max (-(double) kMaxCentsQ, qd));
                const auto q = (int64_t) qd;
                pl.svarint (q - prev);
                prev = q;
            }
        {
            std::vector<uint8_t> pq;
            pq.reserve (nF);
            for (size_t k = 0; k < nF; ++k)
                if (! perOnFinite || std::isfinite (f.f0Cents[k]))
                    pq.push_back (quantPeriodicity (f.periodicity[k]));
            pl.byteRuns (pq);
        }
        pl.varint (d.marksFrac.size());
        int64_t prevI = 0, prevD = 0;
        for (const double m : d.marksFrac)
        {
            const double Id = std::floor (m + 0.5);
            const auto I = (int64_t) Id;
            const double r = m - Id;                                  // [-0.5, 0.5)
            double q = std::floor (r * 256.0 + 0.5);
            q = std::min (127.0, std::max (-128.0, q));
            const int64_t D = I - prevI;                              // the distance to the previous mark (a period)
            pl.svarint (D - prevD);                                   // its change: small within a voiced span
            prevI = I;
            prevD = D;
            pl.u8 ((uint8_t) (int8_t) q);
        }

        Writer w;
        for (uint8_t b : kMagic)
            w.u8 (b);
        w.u32 (kFormatVersion);
        w.u32 (engine::kAnalysisVersion);
        w.u64 ((uint64_t) pl.bytes.size());
        w.u64 (engine::hashBytes (pl.bytes.data(), pl.bytes.size(), kChecksumSeed));
        w.bytes.insert (w.bytes.end(), pl.bytes.begin(), pl.bytes.end());
        return w.bytes;
    }

    Status deserialiseStub (const uint8_t* bytes, size_t size, Analysis& out)
    {
        Reader r (bytes, size);
        r.take (4);
        if (r.u32() != kStubVersion)
            return Status::invalidArgument;
        auto d = std::make_shared<AnalysisData>();
        d->stub = true;
        d->sampleRate = r.f64();
        d->numSamples = (int64_t) r.u64();
        if (! r.ok || ! r.atEnd() || ! std::isfinite (d->sampleRate) || d->sampleRate <= 0.0 || d->numSamples < 0)
            return Status::invalidArgument;
        out.data = std::move (d);
        return Status::ok;
    }

    /** The payload's fixed fields. */
    struct Head
    {
        double sampleRate = 0.0;
        int64_t ns = 0, sr = 0;                     // samples of what was analysed: the take, or its stretch
        int64_t before = 0, take = 0;               // samples of it before the take, samples of the take
        uint32_t nch = 0;
        uint64_t hash = 0, nF = 0;
        double hop = 0.0;
        uint8_t perMode = 0;
    };

    bool readHead (Reader& r, Head& h) noexcept
    {
        h.sampleRate = r.f64();
        h.ns = (int64_t) r.u64();
        h.before = (int64_t) r.u64();
        h.take = (int64_t) r.u64();
        h.nch = r.u32();
        h.hash = r.u64();
        h.hop = r.f64();
        h.nF = r.u64();
        h.perMode = r.u8();
        if (! r.ok || ! std::isfinite (h.sampleRate) || h.sampleRate < kMinEngineSampleRate
            || h.sampleRate > kMaxEngineSampleRate || h.take < 0 || (double) h.take / h.sampleRate > kMaxEngineTakeSeconds
            || h.nch < 1 || h.nch > (uint32_t) kMaxEngineChannels || h.hash == 0 || ! (h.hop == dsp::kF0HopS)
            || h.perMode > 1)
            return false;
        // the stretch as engine::stretchOf makes it: whole raster steps before the take, at most
        // kAnalysisContextSeconds on either side
        h.sr = dsp::iroundHalfEven (h.sampleRate);
        const double side = kAnalysisContextSeconds * (double) h.sr + 1.0;
        if (h.before < 0 || (double) h.before > side || h.before % analysisRaster (h.sampleRate) != 0
            || h.ns < h.before + h.take || (double) (h.ns - h.before - h.take) > side)
            return false;
        return (int64_t) h.nF == engine::f0FrameCount (h.ns, h.sr);     // bounded: ns / sr by the two limits above
    }

    /** Writer::byteRuns of exactly n bytes, without a buffer: fn (value, first, length) per run; false if malformed
        (a run of 0, more or fewer than n, more runs than the bytes left could hold). */
    template <typename Fn>
    bool readRuns (Reader& r, uint64_t n, Fn&& fn)
    {
        const uint64_t count = r.varint();
        if (! r.ok || count > n || count > r.left() / 2)
            return false;
        uint64_t got = 0;
        for (uint64_t i = 0; i < count; ++i)
        {
            const uint8_t v = r.u8();
            const uint64_t len = r.varint();
            if (! r.ok || len == 0 || len > n - got)
                return false;
            fn (v, got, len);
            got += len;
        }
        return got == n;
    }

    /** The payload after the head. Run twice: first with decode = false, which walks every field and checks every
        count, run, value range and the order of the marks but allocates nothing per frame or mark (only the run
        lengths of the finite pattern, bounded by the bytes present), then with decode = true, which writes the arrays
        of d. A blob is therefore refused before any per-frame allocation if anything in it is wrong; what a valid
        blob allocates is what the take it describes needs (at most ~110 MB, for 3 hours at 1.536 MHz). */
    template <bool decode>
    bool readBody (Reader& r, const Head& h, AnalysisData* d)
    {
        const uint64_t nF = h.nF;
        analysis::F0Track* f = decode ? &d->f0 : nullptr;
        if (decode)
        {
            f->hopS = h.hop;
            f->voicingProb.assign ((size_t) nF, 0.0);
            f->f0Cents.assign ((size_t) nF, std::numeric_limits<double>::quiet_NaN());
            f->periodicity.assign ((size_t) nF, 0.0);
        }
        if (! readRuns (r, nF, [&] (uint8_t v, uint64_t at, uint64_t len)
            {
                if (decode)
                    std::fill_n (f->voicingProb.begin() + (ptrdiff_t) at, (size_t) len, (double) v / 255.0);
            }))
            return false;

        // finite pattern: runs alternating non-finite / finite, the first may be empty
        const uint64_t nRuns = r.varint();
        if (! r.ok || nRuns < 1 || nRuns > nF + 1 || nRuns > r.left())    // one byte per run at least
            return false;
        std::vector<uint64_t> runs ((size_t) nRuns);
        uint64_t pos = 0, nFinite = 0;
        for (uint64_t i = 0; i < nRuns; ++i)
        {
            const uint64_t len = r.varint();
            if (! r.ok || len > nF - pos || (i > 0 && len == 0))
                return false;
            runs[(size_t) i] = len;
            nFinite += (i & 1) ? len : 0;
            pos += len;
        }
        if (pos != nF || nFinite > r.left())                                // one byte per finite frame at least
            return false;

        // F0 (0.1 cent, delta-coded over the finite frames)
        int64_t q = 0;
        uint64_t k = 0;
        for (uint64_t i = 0; i < nRuns; ++i)
        {
            const uint64_t len = runs[(size_t) i];
            if (i & 1)
                for (uint64_t j = 0; j < len; ++j)
                {
                    const int64_t dq = r.svarint();
                    if (! r.ok || dq > 2 * kMaxCentsQ || dq < -2 * kMaxCentsQ)
                        return false;
                    q += dq;
                    if (q > kMaxCentsQ || q < -kMaxCentsQ)
                        return false;
                    if (decode)
                        f->f0Cents[(size_t) (k + j)] = (double) q / 10.0;
                }
            k += len;
        }

        // periodicity: on every frame (mode 0) or on the finite frames only (mode 1)
        const uint64_t nPer = h.perMode == 1 ? nFinite : nF;
        std::vector<uint8_t> per;
        if (decode)
            per.resize ((size_t) nPer);
        if (! readRuns (r, nPer, [&] (uint8_t v, uint64_t at, uint64_t len)
            {
                if (decode)
                    std::fill_n (per.begin() + (ptrdiff_t) at, (size_t) len, v);
            }))
            return false;
        if (decode)
        {
            if (h.perMode == 0)
                for (size_t m = 0; m < (size_t) nF; ++m)
                    f->periodicity[m] = (double) per[m] / 255.0;
            else
            {
                size_t j = 0;
                k = 0;
                for (uint64_t i = 0; i < nRuns; ++i)
                {
                    const uint64_t len = runs[(size_t) i];
                    if (i & 1)
                        for (uint64_t m = 0; m < len; ++m)
                            f->periodicity[(size_t) (k + m)] = (double) per[j++] / 255.0;
                    k += len;
                }
            }
        }

        // marks: strictly increasing, inside the take
        const uint64_t nMarks = r.varint();
        if (! r.ok || nMarks > r.left() / 2)
            return false;
        if (decode)
            d->marksFrac.resize ((size_t) nMarks);
        const int64_t ns = h.ns;
        int64_t I = 0, D = 0;
        double prev = -std::numeric_limits<double>::infinity();
        for (uint64_t i = 0; i < nMarks; ++i)
        {
            const int64_t dD = r.svarint();
            const auto rq = (int8_t) r.u8();
            if (! r.ok || dD > 2 * (ns + 2) || dD < -2 * (ns + 2))
                return false;
            D += dD;
            if ((i > 0 && D < 0) || D > ns + 2 || D < -(ns + 2))
                return false;
            I += D;
            if (I < -1 || I > ns + 1)
                return false;
            const double m = (double) I + (double) rq / 256.0;
            if (! (m > prev))                                           // strictly increasing, as the module makes them
                return false;
            prev = m;
            if (decode)
                d->marksFrac[(size_t) i] = m;
        }
        return r.ok && r.atEnd();
    }

    Status deserialiseReal (const uint8_t* bytes, size_t size, Analysis& out)
    {
        if (size < kHeaderBytes)
            return Status::invalidArgument;
        Reader h (bytes, kHeaderBytes);
        h.take (4);
        const uint32_t version = h.u32();
        const uint32_t analysisVersion = h.u32();
        const uint64_t payloadSize = h.u64();
        const uint64_t checksum = h.u64();
        // another analysis code version (engine::kAnalysisVersion: other F0 tracks, marks or features than this code
        // makes) is refused: the caller analyses the take again
        if (! h.ok || version != kFormatVersion || analysisVersion != engine::kAnalysisVersion
            || payloadSize != (uint64_t) (size - kHeaderBytes))
            return Status::invalidArgument;
        const uint8_t* payload = bytes + kHeaderBytes;
        if (engine::hashBytes (payload, (size_t) payloadSize, kChecksumSeed) != checksum)
            return Status::invalidArgument;

        Head head;
        {
            Reader r (payload, (size_t) payloadSize);
            if (! readHead (r, head) || ! readBody<false> (r, head, nullptr))
                return Status::invalidArgument;
        }
        auto d = std::make_shared<AnalysisData>();
        Reader r (payload, (size_t) payloadSize);
        if (! readHead (r, head) || ! readBody<true> (r, head, d.get()))
            return Status::invalidArgument;
        auto describe = [&head] (AnalysisData& a, int64_t numSamples)
        {
            a.sampleRate = head.sampleRate;
            a.numSamples = numSamples;
            a.numChannels = (int) head.nch;
            a.sr = head.sr;
            a.durationS = (double) numSamples / (double) head.sr;
            a.hasFeatures = false;
            a.fromArchive = true;
        };
        describe (*d, head.ns);
        d->marks = analysis::roundMarks (d->marksFrac);
        if (head.ns != head.take)                       // the take with the recording beside it
        {
            auto take = std::make_shared<AnalysisData>();
            describe (*take, head.take);
            take->wide = std::move (d);
            take->wideStart = head.before;
            take->wideFirst = engine::framesBefore (head.before, head.sr);
            engine::cutFromWide (*take);
            d = std::move (take);
        }
        d->contentHash = head.hash;
        out.data = std::move (d);
        return Status::ok;
    }
}

//==============================================================================
uint64_t engine::archiveChecksum (const uint8_t* payload, size_t size) noexcept
{
    return engine::hashBytes (payload, size, kChecksumSeed);
}

double Analysis::sampleRate() const noexcept { return data != nullptr ? data->sampleRate : 0.0; }
int64_t Analysis::numSamples() const noexcept { return data != nullptr ? data->numSamples : 0; }
bool Analysis::isEmpty() const noexcept { return data == nullptr; }
uint64_t Analysis::contentHash() const noexcept { return data != nullptr && ! data->stub ? data->contentHash : 0; }
bool Analysis::isComplete() const noexcept { return data != nullptr && data->complete(); }
bool Analysis::isFromArchive() const noexcept { return data != nullptr && data->fromArchive; }

namespace
{
size_t bytesOf (const AnalysisData& d) noexcept
{
    size_t n = sizeof (AnalysisData);
    n += (d.f0.f0Cents.capacity() + d.f0.voicingProb.capacity() + d.f0.periodicity.capacity()) * sizeof (double);
    n += d.marksFrac.capacity() * sizeof (double) + d.marks.capacity() * sizeof (int64_t);
    const auto& f = d.features;
    n += (f.envelope.capacity() + f.onset.capacity() + f.energy.capacity() + f.semitones.capacity() + f.slope.capacity())
         * sizeof (double);
    n += f.voiced.capacity() + f.classes.capacity();
    return d.wide != nullptr ? n + bytesOf (*d.wide) : n;
}
}

size_t Analysis::memoryBytes() const noexcept { return data != nullptr ? bytesOf (*data) : 0; }

std::vector<uint8_t> Analysis::serialise() const
{
    if (data == nullptr)
        return {};
    return data->stub ? serialiseStub (*data) : serialiseReal (*data);
}

Status Analysis::deserialise (const uint8_t* bytes, size_t size, Analysis& out) noexcept
{
    out = Analysis();
    if (bytes == nullptr || size < 4)
        return Status::invalidArgument;
    return engine::guarded ([&]
    {
        Status s = Status::invalidArgument;
        if (std::memcmp (bytes, kMagic, 4) == 0)
            s = deserialiseReal (bytes, size, out);
        else if (std::memcmp (bytes, kStubMagic, 4) == 0)
            s = deserialiseStub (bytes, size, out);
        if (s != Status::ok)
            out = Analysis();
        return s;
    });
}

} // namespace nazori
