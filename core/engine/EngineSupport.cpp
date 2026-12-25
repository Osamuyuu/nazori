// Helpers of the real engine (see EngineSupport.h).
#include "EngineSupport.h"
#include "AnalysisData.h"

#include "../dsp/Common.h"
#include "../dsp/Numeric.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <numeric>
#include <thread>

#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
 #include <xmmintrin.h>
 #define NAZORI_ENGINE_X86 1
#else
 #define NAZORI_ENGINE_X86 0
#endif

namespace nazori
{

//==============================================================================
const char* checkTake (const Take& take, bool checkSamples) noexcept
{
    if (take.channels == nullptr)
        return "no channel pointers";
    if (take.numChannels < 1 || take.numChannels > kMaxEngineChannels)
        return "channel count outside [1, 64]";
    if (take.numSamples < 0)
        return "negative length";
    if (! std::isfinite (take.sampleRate))
        return "sample rate not finite";
    if (take.sampleRate < kMinEngineSampleRate || take.sampleRate > kMaxEngineSampleRate)
        return "sample rate outside [1000, 1536000] Hz";
    if ((double) take.numSamples / take.sampleRate > kMaxEngineTakeSeconds)
        return "take longer than 3 hours";
    for (int c = 0; c < take.numChannels; ++c)
        if (take.channels[c] == nullptr && take.numSamples > 0)
            return "null channel pointer";
    if (checkSamples)
        for (int c = 0; c < take.numChannels; ++c)
        {
            const float* x = take.channels[c];
            for (int64_t i = 0; i < take.numSamples; ++i)
                if (! std::isfinite (x[i]))
                    return "NaN or infinite sample";
        }
    return nullptr;
}

int64_t analysisRaster (double sampleRate) noexcept
{
    // analysis.raster: sr // gcd (sr, the feature frames per second)
    if (! (sampleRate > 0.0) || ! (sampleRate <= kMaxEngineSampleRate))
        return 1;
    const int64_t sr = dsp::iroundHalfEven (sampleRate);
    const int64_t perSecond = dsp::iroundHalfEven (1.0 / dsp::kFeatHopS);
    return sr > 0 ? sr / std::gcd (sr, perSecond) : 1;
}

namespace engine
{

int64_t f0FrameCount (int64_t numSamples, int64_t sr) noexcept
{
    // f0._n_frames: dur = n / float (sr); int (np.floor (dur / F0_HOP_S + 1e-9)) + 1
    if (sr <= 0 || numSamples < 0)
        return 0;
    const double dur = (double) numSamples / (double) sr;
    return (int64_t) std::floor (dur / dsp::kF0HopS + 1e-9) + 1;
}

//==============================================================================
// a take with the recording beside it (analysis.event_stretch, analysis._analyse_part)

std::array<Stretch::Piece, 3> Stretch::pieces() const noexcept
{
    return { { { pre, pre != nullptr ? pre->numSamples - numPre : 0, numPre },
               { take, 0, take->numSamples },
               { post, 0, numPost } } };
}

Stretch stretchOf (const Take& take, const RenderContext* context) noexcept
{
    Stretch s;
    s.take = &take;
    if (context == nullptr)
        return s;
    const int64_t sr = dsp::iroundHalfEven (take.sampleRate), raster = analysisRaster (take.sampleRate);
    const auto lim = (int64_t) std::floor (kAnalysisContextSeconds * (double) sr + 0.5);
    if (context->hasPre())
        s.numPre = std::min (context->pre.numSamples, lim) / raster * raster;
    if (context->hasPost())
        s.numPost = std::min (context->post.numSamples, lim);
    s.pre = s.numPre > 0 ? &context->pre : nullptr;
    s.post = s.numPost > 0 ? &context->post : nullptr;
    return s;
}

int64_t framesBefore (int64_t numPre, int64_t sr) noexcept
{
    // first = n_pre // step * int (round (step / sr / FEAT_HOP_S))
    const int64_t raster = analysisRaster ((double) sr);
    return numPre / raster * dsp::iroundHalfEven ((double) raster / (double) sr / dsp::kFeatHopS);
}

void cutFromWide (AnalysisData& d)
{
    const AnalysisData& w = *d.wide;
    const auto size = (int64_t) w.f0.f0Cents.size();
    // k0 = int (round (first * FEAT_HOP_S / f0t.hop_s)), k1 = k0 + n_frames_for (n, sr, f0t.hop_s), as slices
    const int64_t k0 = std::min (size, dsp::iroundHalfEven ((double) d.wideFirst * dsp::kFeatHopS / w.f0.hopS));
    const int64_t k1 = std::min (size, k0 + f0FrameCount (d.numSamples, d.sr));
    auto cut = [&] (const std::vector<double>& v) { return std::vector<double> (v.begin() + k0, v.begin() + k1); };
    d.f0.hopS = w.f0.hopS;
    d.f0.f0Cents = cut (w.f0.f0Cents);
    d.f0.voicingProb = cut (w.f0.voicingProb);
    d.f0.periodicity = cut (w.f0.periodicity);
    // mk[(mk >= n_pre) & (mk < n_pre + n)] - n_pre, and the fractional marks that round to those (both sorted)
    const int64_t end = d.wideStart + d.numSamples;
    d.marks.assign (std::lower_bound (w.marks.begin(), w.marks.end(), d.wideStart),
                    std::lower_bound (w.marks.begin(), w.marks.end(), end));
    auto rounded = [] (double m, int64_t s) { return std::floor (m + 0.5) < (double) s; };
    d.marksFrac.assign (std::lower_bound (w.marksFrac.begin(), w.marksFrac.end(), d.wideStart, rounded),
                        std::lower_bound (w.marksFrac.begin(), w.marksFrac.end(), end, rounded));
    for (int64_t& m : d.marks)
        m -= d.wideStart;
    for (double& m : d.marksFrac)
        m -= (double) d.wideStart;              // exact: a multiple of m's last place, and smaller
}

//==============================================================================
ScopedFlushDenormals::ScopedFlushDenormals() noexcept
{
#if NAZORI_ENGINE_X86
    const unsigned int csr = _mm_getcsr();
    saved = csr;
    valid = true;
    _mm_setcsr (csr | 0x8040u);                 // FTZ (bit 15) | DAZ (bit 6), as juce::ScopedNoDenormals
#elif defined(__aarch64__)
    uint64_t fpcr = 0;
    asm volatile ("mrs %0, fpcr" : "=r" (fpcr));
    saved = fpcr;
    valid = true;
    asm volatile ("msr fpcr, %0" : : "r" (fpcr | (uint64_t (1) << 24)));    // FZ
#endif
}

ScopedFlushDenormals::~ScopedFlushDenormals() noexcept
{
    if (! valid)
        return;
#if NAZORI_ENGINE_X86
    _mm_setcsr ((unsigned int) (saved & 0xFFC0u) | (_mm_getcsr() & 0x3Fu));    // control bits back, sticky flags kept
#elif defined(__aarch64__)
    asm volatile ("msr fpcr, %0" : : "r" (saved));
#endif
}

//==============================================================================
namespace
{
    constexpr uint64_t P1 = 0x9E3779B185EBCA87ull, P2 = 0xC2B2AE3D27D4EB4Full, P3 = 0x165667B19E3779F9ull,
                       P4 = 0x85EBCA77C2B2AE63ull, P5 = 0x27D4EB2F165667C5ull;

    inline uint64_t rotl (uint64_t x, int r) noexcept { return (x << r) | (x >> (64 - r)); }
    inline uint64_t read64 (const uint8_t* p) noexcept
    {
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i)
            v |= (uint64_t) p[i] << (8 * i);
        return v;
    }
    inline uint64_t read32 (const uint8_t* p) noexcept
    {
        return (uint64_t) p[0] | ((uint64_t) p[1] << 8) | ((uint64_t) p[2] << 16) | ((uint64_t) p[3] << 24);
    }
    inline uint64_t round1 (uint64_t acc, uint64_t in) noexcept
    {
        acc += in * P2;
        acc = rotl (acc, 31);
        return acc * P1;
    }
    inline uint64_t merge (uint64_t acc, uint64_t v) noexcept
    {
        acc ^= round1 (0, v);
        return acc * P1 + P4;
    }
    void put64 (uint8_t* p, uint64_t v) noexcept
    {
        for (int i = 0; i < 8; ++i)
            p[i] = (uint8_t) (v >> (8 * i));
    }
}

uint64_t hashBytes (const void* data, size_t size, uint64_t seed) noexcept
{
    const auto* p = static_cast<const uint8_t*> (data);
    const uint8_t* const end = p + size;
    uint64_t h;
    if (size >= 32)
    {
        uint64_t v1 = seed + P1 + P2, v2 = seed + P2, v3 = seed, v4 = seed - P1;
        const uint8_t* const limit = end - 32;
        do
        {
            v1 = round1 (v1, read64 (p));
            v2 = round1 (v2, read64 (p + 8));
            v3 = round1 (v3, read64 (p + 16));
            v4 = round1 (v4, read64 (p + 24));
            p += 32;
        } while (p <= limit);
        h = rotl (v1, 1) + rotl (v2, 7) + rotl (v3, 12) + rotl (v4, 18);
        h = merge (h, v1);
        h = merge (h, v2);
        h = merge (h, v3);
        h = merge (h, v4);
    }
    else
    {
        h = seed + P5;
    }
    h += (uint64_t) size;
    while (p + 8 <= end)
    {
        h ^= round1 (0, read64 (p));
        h = rotl (h, 27) * P1 + P4;
        p += 8;
    }
    if (p + 4 <= end)
    {
        h ^= read32 (p) * P1;
        h = rotl (h, 23) * P2 + P3;
        p += 4;
    }
    while (p < end)
    {
        h ^= (uint64_t) (*p) * P5;
        h = rotl (h, 11) * P1;
        ++p;
    }
    h ^= h >> 33;
    h *= P2;
    h ^= h >> 29;
    h *= P3;
    h ^= h >> 32;
    return h;
}

//==============================================================================
// hashBytes fed in pieces: the same 32-byte stripes and the same tail, so the result equals hashBytes over the
// concatenation (checked by NazoriCli invalid: contentHash (take) == the hash analyse () stores)
namespace
{
class HashStream
{
public:
    explicit HashStream (uint64_t seedIn) noexcept
        : seed (seedIn), v1 (seedIn + P1 + P2), v2 (seedIn + P2), v3 (seedIn), v4 (seedIn - P1) {}

    void update (const uint8_t* p, size_t n) noexcept
    {
        total += n;
        if (bufLen > 0)
        {
            const size_t k = std::min (n, (size_t) 32 - bufLen);
            std::memcpy (buf + bufLen, p, k);
            bufLen += k;
            p += k;
            n -= k;
            if (bufLen < 32)
                return;
            stripe (buf);
            bufLen = 0;
        }
        while (n >= 32)
        {
            stripe (p);
            p += 32;
            n -= 32;
        }
        if (n > 0)
        {
            std::memcpy (buf, p, n);
            bufLen = n;
        }
    }

    uint64_t digest() const noexcept
    {
        uint64_t h;
        if (total >= 32)
        {
            h = rotl (v1, 1) + rotl (v2, 7) + rotl (v3, 12) + rotl (v4, 18);
            h = merge (h, v1);
            h = merge (h, v2);
            h = merge (h, v3);
            h = merge (h, v4);
        }
        else
        {
            h = seed + P5;
        }
        h += (uint64_t) total;
        const uint8_t* p = buf;
        const uint8_t* const end = buf + bufLen;
        while (p + 8 <= end)
        {
            h ^= round1 (0, read64 (p));
            h = rotl (h, 27) * P1 + P4;
            p += 8;
        }
        if (p + 4 <= end)
        {
            h ^= read32 (p) * P1;
            h = rotl (h, 23) * P2 + P3;
            p += 4;
        }
        while (p < end)
        {
            h ^= (uint64_t) (*p) * P5;
            h = rotl (h, 11) * P1;
            ++p;
        }
        h ^= h >> 33;
        h *= P2;
        h ^= h >> 29;
        h *= P3;
        h ^= h >> 32;
        return h;
    }

private:
    void stripe (const uint8_t* p) noexcept
    {
        v1 = round1 (v1, read64 (p));
        v2 = round1 (v2, read64 (p + 8));
        v3 = round1 (v3, read64 (p + 16));
        v4 = round1 (v4, read64 (p + 24));
    }

    uint64_t seed, v1, v2, v3, v4;
    uint64_t total = 0;
    uint8_t buf[32] {};
    size_t bufLen = 0;
};

    /** The hash the samples are chained onto: rate, channels, length; with audio beside the take also its lengths. */
    uint64_t headHash (const Take& take, int64_t numPre, int64_t numPost) noexcept
    {
        const bool alone = numPre == 0 && numPost == 0;
        uint8_t head[4 + 6 * 8];
        std::memcpy (head, alone ? "NZTK" : "NZTS", 4);
        uint64_t srBits = 0;
        std::memcpy (&srBits, &take.sampleRate, sizeof (srBits));
        put64 (head + 4, (uint64_t) kAnalysisVersion);
        put64 (head + 12, srBits);
        put64 (head + 20, (uint64_t) (int64_t) take.numChannels);
        put64 (head + 28, (uint64_t) take.numSamples);
        put64 (head + 36, (uint64_t) numPre);
        put64 (head + 44, (uint64_t) numPost);
        return hashBytes (head, alone ? 36 : sizeof (head), 0);
    }
}

uint64_t hashTake (const Take& take) noexcept
{
    uint64_t h = headHash (take, 0, 0);
    // float bit patterns, little-endian (IEEE floats on every supported machine; the bytes are read as such)
    static_assert (sizeof (float) == 4, "32-bit floats");
    for (int c = 0; c < take.numChannels; ++c)
        if (take.numSamples > 0 && take.channels != nullptr && take.channels[c] != nullptr)
            h = hashBytes (take.channels[c], (size_t) take.numSamples * sizeof (float), h);
    return h == 0 ? 1 : h;
}

uint64_t hashStretch (const Stretch& stretch, const std::function<bool()>& cancelled) noexcept
{
    uint64_t h = headHash (*stretch.take, stretch.numPre, stretch.numPost);
    if (stretch.numSamples() > 0)
        for (int c = 0; c < stretch.take->numChannels; ++c)
        {
            HashStream s (h);
            for (const auto& part : stretch.pieces())
                for (int64_t i = 0; i < part.count; i += kPollSamples)
                {
                    if (cancelled && cancelled())
                        return 0;
                    const int64_t n = std::min (kPollSamples, part.count - i);
                    s.update (reinterpret_cast<const uint8_t*> (part.take->channels[c] + part.first + i),
                              (size_t) n * sizeof (float));
                }
            h = s.digest();
        }
    return h == 0 ? 1 : h;
}

bool midMix (const Stretch& stretch, std::unique_ptr<double[]>& out, const std::function<bool()>& cancelled)
{
    out.reset (new double[(size_t) std::max<int64_t> (1, stretch.numSamples())]);   // default-initialised: not zeroed
    double* o = out.get();
    for (const auto& part : stretch.pieces())
        for (int64_t i = 0; i < part.count; i += kPollSamples)
        {
            if (cancelled && cancelled())
                return false;
            const int64_t n = std::min (kPollSamples, part.count - i);
            dsp::monoMixRange (part.take->channels, part.take->numChannels, part.first + i, n, o);
            o += n;
        }
    return true;
}

//==============================================================================
bool step (Progress* progress, Stage stage, double fraction) noexcept
{
    if (progress == nullptr)
        return false;
    progress->report (stage, fraction);
    return progress->isCancelled();
}

Status runWatched (Progress* progress, Stage stage, double from, double to, double expectedSeconds,
                   const std::function<Status (const std::atomic<bool>& cancel)>& work) noexcept
{
    std::atomic<bool> cancel { false };
    if (progress == nullptr)
        return guarded ([&] { return work (cancel); });
    if (progress->isCancelled())
        return Status::cancelled;

    struct Shared
    {
        std::mutex m;
        std::condition_variable cv;
        bool done = false;
        Status result = Status::internalError;
    } sh;
    const auto fp = analysis::f0detail::captureFpControl();
    std::thread worker;
    try
    {
        worker = std::thread ([&]() noexcept
        {
            analysis::f0detail::applyFpControl (fp);
            const Status s = guarded ([&] { return work (cancel); });
            {
                const std::lock_guard<std::mutex> l (sh.m);
                sh.result = s;
                sh.done = true;
            }
            sh.cv.notify_all();
        });
    }
    catch (...)
    {
        // no thread: the work runs here (progress and cancellation only around it)
        const Status s = guarded ([&] { return work (cancel); });
        return progress->isCancelled() ? Status::cancelled : s;
    }

    const auto t0 = std::chrono::steady_clock::now();
    const double tau = expectedSeconds > 1e-3 ? expectedSeconds : 1e-3;
    bool cancelled = false;
    {
        std::unique_lock<std::mutex> l (sh.m);
        while (! sh.done)
        {
            sh.cv.wait_for (l, std::chrono::milliseconds (10));
            if (sh.done)
                break;
            l.unlock();
            if (! cancelled && progress->isCancelled())
            {
                cancelled = true;
                cancel.store (true);
            }
            const double el = std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count();
            const double est = 1.0 - std::exp (-el / tau);           // grows with the time spent, never reaches 1
            progress->report (stage, from + (to - from) * (est < 0.98 ? est : 0.98));
            l.lock();
        }
    }
    worker.join();
    if (cancelled)
        return Status::cancelled;
    return sh.result;
}

} // namespace engine
} // namespace nazori
