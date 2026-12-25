#include "LevelMatch.h"

#include "../dsp/Common.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace nazori::engine
{

namespace
{
    constexpr double kPi = 3.14159265358979323846;

    /** One biquad, transposed direct form II. */
    struct Biquad
    {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0, z1 = 0.0, z2 = 0.0;
        double operator() (double x) noexcept
        {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };

    // BS.1770's two filters (their analogue prototypes, bilinear at any rate)
    Biquad shelf (double sr) noexcept
    {
        const double f0 = 1681.974450955533, g = 3.999843853973347, q = 0.7071752369554196;
        const double k = std::tan (kPi * std::min (f0, 0.45 * sr) / sr), vh = std::pow (10.0, g / 20.0),
                     vb = std::pow (vh, 0.4996667741545416), a0 = 1.0 + k / q + k * k;
        Biquad f;
        f.b0 = (vh + vb * k / q + k * k) / a0;
        f.b1 = 2.0 * (k * k - vh) / a0;
        f.b2 = (vh - vb * k / q + k * k) / a0;
        f.a1 = 2.0 * (k * k - 1.0) / a0;
        f.a2 = (1.0 - k / q + k * k) / a0;
        return f;
    }
    Biquad highpass (double sr) noexcept
    {
        const double f0 = 38.13547087602444, q = 0.5003270373238773;
        const double k = std::tan (kPi * f0 / sr), a0 = 1.0 + k / q + k * k;
        Biquad f;
        f.b0 = 1.0;
        f.b1 = -2.0;
        f.b2 = 1.0;
        f.a1 = 2.0 * (k * k - 1.0) / a0;
        f.a2 = (1.0 - k / q + k * k) / a0;
        return f;
    }

    /** A note muted on the reference says nothing about how loud the target is to be: the level beside it goes on in a straight
        line (the fades at its ends belong to the mute). */
    void bridgeMuted (std::vector<double>& db)
    {
        constexpr double kMutedDb = -65.0, kFlatDb = 0.05;      // (a note's gain goes down to -60 dB, a mute reads as -120)
        const auto n = (int64_t) db.size();
        for (int64_t i = 0; i < n; ++i)
        {
            if (db[(size_t) i] >= kMutedDb)
                continue;
            int64_t a = i, b = i;                               // [a, b): muted, with the fades
            while (b < n && db[(size_t) b] < kMutedDb)
                ++b;
            while (a > 0 && a > i - 10 && std::fabs (db[(size_t) a - 1] - db[(size_t) std::max<int64_t> (0, a - 2)]) > kFlatDb)
                --a;
            const int64_t quiet = b;
            while (b < n && b < quiet + 10 && std::fabs (db[(size_t) b] - db[(size_t) std::min (n - 1, b + 1)]) > kFlatDb)
                ++b;
            const double l = a > 0 ? db[(size_t) a - 1] : b < n ? db[(size_t) b] : 0.0, r = b < n ? db[(size_t) b] : l;
            for (int64_t j = a; j < b; ++j)
                db[(size_t) j] = l + (r - l) * (double) (j - a + 1) / (double) (b - a + 1);
            i = b;
        }
    }

    std::vector<double> hann (int half)
    {
        std::vector<double> w ((size_t) half + 1);
        for (int j = 0; j <= half; ++j)
            w[(size_t) j] = 0.5 + 0.5 * std::cos (kPi * (double) j / ((double) half + 1.0));
        return w;
    }
}

bool levelTrack (const Take& take, double hopS, size_t frames, LevelTrack& out, const std::atomic<bool>* cancel)
{
    out.power.assign (frames, 0.0);
    out.peak.assign (frames, 0.0f);
    if (frames == 0 || ! take.isValid())
        return true;
    const double sr = take.sampleRate;
    auto edge = [&] (size_t k)                           // the first sample of frame k (centred at k * hop)
    {
        const double e = std::floor (((double) k - 0.5) * hopS * sr + 0.5);
        return (int64_t) std::min ((double) take.numSamples, std::max (0.0, e));
    };
    for (int c = 0; c < take.numChannels; ++c)
    {
        const float* x = take.channels[c];
        Biquad f1 = shelf (sr), f2 = highpass (sr);
        for (size_t k = 0; k < frames; ++k)
        {
            if (cancel != nullptr && (k & 1023) == 0 && cancel->load (std::memory_order_relaxed))
                return false;
            const int64_t a = edge (k), b = k + 1 == frames ? take.numSamples : edge (k + 1);
            double sum = 0.0;
            float peak = 0.0f;
            for (int64_t i = a; i < b; ++i)
            {
                const float v = std::isfinite (x[i]) ? x[i] : 0.0f;
                const double y = f2 (f1 ((double) v));
                sum += y * y;
                peak = std::max (peak, std::fabs (v));
            }
            if (b > a)
                out.power[k] += sum / (double) (b - a);
            out.peak[k] = std::max (out.peak[k], peak);
        }
    }
    return true;
}

std::vector<double> levelMatch (const LevelMatchInput& in, double* medianDb)
{
    constexpr int kHalf = 40, kSmooth = 15, kGuard = 5;             // frames of 10 ms
    constexpr double kPriorFrames = 6.0, kMinWeight = 2.0, kLocalDb = 12.0, kTotalDb = 24.0, kFloor = 1e-14;
    constexpr double kCeiling = 0.891250938;                        // -1 dBFS
    constexpr size_t kMinFrames = 10;
    if (medianDb != nullptr)
        *medianDb = 0.0;
    std::vector<double> none;
    if (in.reference == nullptr || in.target == nullptr || in.referenceClasses == nullptr || in.targetClasses == nullptr
        || in.tau == nullptr || in.tau->empty() || ! (in.amount > 0.0) || ! (in.hopS > 0.0) || ! (in.step > 0.0))
        return none;
    const auto& tau = *in.tau;
    const auto& ct = *in.targetClasses;
    const auto& cr = *in.referenceClasses;
    const auto& pt = in.target->power;
    const auto& pr = in.reference->power;
    const auto n = (int64_t) std::min (ct.size(), pt.size());
    const auto nr = (int64_t) std::min (cr.size(), pr.size());
    if (n == 0 || nr == 0)
        return none;

    // where both takes sound, and the reference's power there
    const double perFrame = in.hopS / in.step;
    std::vector<double> q ((size_t) n, 0.0), ownDb;                 // (and what its own correction did to the level there, dB)
    const bool edited = in.moves != nullptr && ! in.moves->gain.empty();
    if (edited)
        ownDb.assign ((size_t) n, 0.0);
    std::vector<uint8_t> strong ((size_t) n, 0), any ((size_t) n, 0);
    size_t nStrong = 0, nAny = 0;
    for (int64_t i = 0; i < n; ++i)
    {
        const auto k = (size_t) std::min<double> ((double) tau.size() - 1.0, std::floor ((double) i * perFrame + 0.5));
        const double at = tau[k];
        if (edited)
            ownDb[(size_t) i] = 20.0 * std::log10 (std::max (1e-6, in.moves->gainAt (at)));
        const auto j = (int64_t) std::floor (at / in.hopS + 0.5);
        if (j < 0 || j >= nr)
            continue;
        if (in.extent != nullptr && ! in.extent->empty() && ! in.extent->contains ((double) i * in.hopS))
            continue;
        q[(size_t) i] = pr[(size_t) j];
        const int8_t a = ct[(size_t) i], b = cr[(size_t) j];
        any[(size_t) i] = a != dsp::kClsSilence && b != dsp::kClsSilence;
        strong[(size_t) i] = any[(size_t) i] && a != dsp::kClsBreath && b != dsp::kClsBreath;
        nAny += any[(size_t) i];
        nStrong += strong[(size_t) i];
    }
    // whispered takes have hardly a frame that is not breath: then every sound counts
    const std::vector<uint8_t>& m = nStrong >= 5 * kMinFrames || nStrong * 5 >= nAny ? strong : any;
    if ((&m == &strong ? nStrong : nAny) < kMinFrames)
        return none;

    // the gain in dB over the window, where it holds enough matched sound
    const std::vector<double> w = hann (kHalf);
    std::vector<double> gain ((size_t) n), weight ((size_t) n, 0.0), sounding;
    std::vector<uint8_t> have ((size_t) n, 0);
    for (int64_t i = 0; i < n; ++i)
    {
        double a = 0.0, b = 0.0, s = 0.0;
        for (int64_t j = std::max<int64_t> (0, i - kHalf), e = std::min (n - 1, i + kHalf); j <= e; ++j)
            if (m[(size_t) j])
            {
                const double x = w[(size_t) std::llabs (j - i)];
                a += x * pt[(size_t) j];
                b += x * q[(size_t) j];
                s += x;
            }
        weight[(size_t) i] = s;
        have[(size_t) i] = s > kMinWeight;
        gain[(size_t) i] = 10.0 * std::log10 (std::max (b, kFloor) / std::max (a, kFloor));
        if (have[(size_t) i] && m[(size_t) i])
            sounding.push_back (gain[(size_t) i]);
    }
    if (sounding.empty())
        return none;
    const auto mid = sounding.begin() + (std::ptrdiff_t) (sounding.size() / 2);
    std::nth_element (sounding.begin(), mid, sounding.end());
    const double centre = std::min (kTotalDb, std::max (-kTotalDb, *mid));

    std::vector<double> x ((size_t) n);
    int64_t last = -1;
    for (int64_t i = 0; i < n; ++i)
    {
        if (! have[(size_t) i])
            continue;
        const double s = weight[(size_t) i];
        x[(size_t) i] = kLocalDb * std::tanh ((gain[(size_t) i] - centre) * (s / (s + kPriorFrames)) / kLocalDb);
        for (int64_t j = last + 1; j < i; ++j)           // straight on across what lies between two values
            x[(size_t) j] = last < 0 ? x[(size_t) i]
                                     : x[(size_t) last] + (x[(size_t) i] - x[(size_t) last]) * (double) (j - last) / (double) (i - last);
        last = i;
    }
    for (int64_t j = last + 1; j < n; ++j)
        x[(size_t) j] = x[(size_t) last];

    const auto averaged = [n] (const std::vector<double>& v, int half)
    {
        const std::vector<double> h = hann (half);
        std::vector<double> y ((size_t) n);
        for (int64_t i = 0; i < n; ++i)
        {
            double num = 0.0, den = 0.0;
            for (int64_t j = i - half; j <= i + half; ++j)
            {
                const double a = h[(size_t) std::llabs (j - i)];
                num += a * v[(size_t) std::min (n - 1, std::max<int64_t> (0, j))];
                den += a;
            }
            y[(size_t) i] = num / den;
        }
        return y;
    };
    x = averaged (x, kSmooth);
    if (edited)
        bridgeMuted (ownDb);
    double most = 0.0;
    for (size_t i = 0; i < x.size(); ++i)
    {
        x[i] = in.amount * (std::min (kTotalDb, std::max (-kTotalDb, centre + x[i])) + (edited ? ownDb[i] : 0.0));
        most = std::max (most, std::fabs (x[i]));
    }
    if (! (most >= 0.05))
        return none;

    // no peak of the recording is lifted above the ceiling
    std::vector<double> less ((size_t) n, 0.0);
    bool guard = false;
    for (int64_t i = 0; i < n && i < (int64_t) in.target->peak.size(); ++i)
    {
        const double p = (double) in.target->peak[(size_t) i];
        const double room = p > 0.0 ? std::max (0.0, 20.0 * std::log10 (kCeiling / p)) : kTotalDb;
        less[(size_t) i] = std::min (0.0, room - std::max (0.0, x[(size_t) i]));
        guard = guard || less[(size_t) i] < 0.0;
    }
    if (guard)
    {
        std::vector<double> low ((size_t) n);
        for (int64_t i = 0; i < n; ++i)
        {
            double v = 0.0;
            for (int64_t j = std::max<int64_t> (0, i - kGuard - 1), e = std::min (n - 1, i + kGuard + 1); j <= e; ++j)
                v = std::min (v, less[(size_t) j]);
            low[(size_t) i] = v;
        }
        low = averaged (low, kGuard);
        for (int64_t i = 0; i < n; ++i)
            x[(size_t) i] += low[(size_t) i];
    }

    std::vector<double> out (tau.size());
    for (size_t k = 0; k < out.size(); ++k)
    {
        const double at = std::min ((double) (n - 1), (double) k / perFrame);
        const auto i = (size_t) at;
        const size_t j = std::min ((size_t) n - 1, i + 1);
        out[k] = std::pow (10.0, (x[i] + (x[j] - x[i]) * (at - (double) i)) / 20.0);
    }
    if (medianDb != nullptr)
        *medianDb = in.amount * centre;
    return out;
}

} // namespace nazori::engine
