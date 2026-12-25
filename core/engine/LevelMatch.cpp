#include "LevelMatch.h"

#include "../dsp/Common.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>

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

namespace
{
    /** Frame k holds the samples [edge (k), edge (k + 1)) of the take, those before edge (0) only settle the filters. */
    template <typename Edge>
    bool measure (const Take& take, size_t frames, Edge edge, LevelTrack& out, const std::atomic<bool>* cancel)
    {
        out.power.assign (frames, 0.0);
        out.peak.assign (frames, 0.0f);
        if (frames == 0 || ! take.isValid())
            return true;
        const double sr = take.sampleRate;
        for (int c = 0; c < take.numChannels; ++c)
        {
            const float* x = take.channels[c];
            Biquad f1 = shelf (sr), f2 = highpass (sr);
            for (int64_t i = 0, e = edge (0); i < e; ++i)
                f2 (f1 (std::isfinite (x[i]) ? (double) x[i] : 0.0));
            for (size_t k = 0; k < frames; ++k)
            {
                if (cancel != nullptr && (k & 1023) == 0 && cancel->load (std::memory_order_relaxed))
                    return false;
                const int64_t a = edge (k), b = edge (k + 1);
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

    /** The first sample of the frame centred at frame 'k' of hopS, 'origin' samples after the start of what is read. */
    int64_t firstSample (double k, double hopS, double sr, int64_t origin, int64_t samples) noexcept
    {
        const double e = std::floor ((k - 0.5) * hopS * sr + 0.5) + (double) origin;
        return (int64_t) std::min ((double) samples, std::max (0.0, e));
    }

    double decibels (double power) noexcept { return 10.0 * std::log10 (std::max (power, 1e-14)); }
}

bool levelTrack (const Take& take, double hopS, size_t frames, LevelTrack& out, const std::atomic<bool>* cancel)
{
    return measure (take, frames, [&] (size_t k)
    {
        return k >= frames ? take.numSamples : firstSample ((double) k, hopS, take.sampleRate, 0, take.numSamples);
    }, out, cancel);
}

LevelTrack levelBefore (const Take& pre, double hopS, size_t most)
{
    LevelTrack t;
    if (! pre.isValid() || pre.numSamples <= 0 || ! (hopS > 0.0))
        return t;
    const auto count = (size_t) std::min ((double) most, std::max (0.0, std::floor (pre.duration() / hopS - 0.5)));
    measure (pre, count, [&] (size_t k)
    {
        return firstSample ((double) k - (double) count, hopS, pre.sampleRate, pre.numSamples, pre.numSamples);
    }, t, nullptr);
    return t;
}

LevelTrack levelAfter (const Take& take, const Take& post, double hopS, size_t frames, size_t most)
{
    LevelTrack t;
    if (! take.isValid() || ! post.isValid() || post.numSamples <= 0 || ! (hopS > 0.0))
        return t;
    const double end = post.duration() + take.duration() - ((double) frames - 0.5) * hopS;
    const auto count = (size_t) std::min ((double) most, std::max (0.0, std::floor (end / hopS)));
    measure (post, count, [&] (size_t k)
    {
        return firstSample ((double) (frames + k), hopS, post.sampleRate, -take.numSamples, post.numSamples);
    }, t, nullptr);
    return t;
}

double soundLevel (const LevelTrack& track, const std::vector<int8_t>& classes)
{
    constexpr double kShare = 0.7, kPower = 0.75;
    std::vector<double> p;
    double all = 0.0;
    for (size_t i = 0; i < std::min (track.power.size(), classes.size()); ++i)
        if (classes[i] != dsp::kClsSilence && track.power[i] > 1e-14)
        {
            p.push_back (track.power[i]);
            all += std::pow (track.power[i], kPower);
        }
    if (p.empty())
        return -std::numeric_limits<double>::infinity();
    std::sort (p.begin(), p.end(), [] (double a, double b) { return a > b; });
    double sum = 0.0;
    for (const double v : p)
        if ((sum += std::pow (v, kPower)) >= kShare * all)
            return decibels (v);
    return decibels (p.back());
}

std::vector<double> levelMatch (const LevelMatchInput& in, double* medianDb)
{
    constexpr int kHalf = 40, kSmooth = 15, kGuard = 5;             // frames of 10 ms
    constexpr double kPriorFrames = 6.0, kMinWeight = 2.0, kLocalDb = 12.0, kTotalDb = 24.0, kFloor = 1e-14;
    constexpr double kStrangeDb = 20.0, kStrangeFadeDb = 6.0;       // a passage that needs this much more than the take
    constexpr double kNoMatchDb = 33.0, kNoMatchFadeDb = 6.0;       // a take that needs this much
    constexpr double kCeiling = 0.891250938;                        // -1 dBFS
    constexpr double kMinFrames = 10.0;
    constexpr double kSameBothWays = 18.0, kOwnAgain = 60.0, kEnough = 12.0;    // at a cut (frames)
    constexpr double kAlone = 80.0;                                 // so far from what is measured the median holds again (frames)
    if (medianDb != nullptr)
        *medianDb = 0.0;
    std::vector<double> none;
    if (in.reference == nullptr || in.target == nullptr || in.referenceClasses == nullptr || in.targetClasses == nullptr
        || in.tau == nullptr || in.tau->empty() || ! (in.amount > 0.0) || ! (in.hopS > 0.0) || ! (in.step > 0.0))
        return none;
    const auto& tau = *in.tau;
    const auto& ct = *in.targetClasses;
    const auto& cr = *in.referenceClasses;
    const auto& pr = in.reference->power;
    const auto own = (int64_t) std::min (ct.size(), in.target->power.size());
    const auto nr = (int64_t) std::min (cr.size(), pr.size());
    if (own == 0 || nr == 0)
        return none;

    // the frames: 'head' of the recording before the event, its own, 'tail' after it
    const int64_t head = in.before != nullptr ? (int64_t) in.before->power.size() : 0;
    const int64_t tail = in.after != nullptr ? (int64_t) in.after->power.size() : 0;
    const int64_t n = head + own + tail;
    auto of = [&] (int64_t i) -> std::pair<const LevelTrack*, size_t>
    {
        return i < head ? std::make_pair (in.before, (size_t) i) : i < head + own ? std::make_pair (in.target, (size_t) (i - head))
                                                                                  : std::make_pair (in.after, (size_t) (i - head - own));
    };
    std::vector<double> pt ((size_t) n);
    for (int64_t i = 0; i < n; ++i)
        pt[(size_t) i] = of (i).first->power[of (i).second];

    // how much each frame says about the level: where both takes sound, neither far below its own singing, and the target follows
    const double perFrame = in.hopS / in.step;
    const double levelT = soundLevel (*in.target, ct), levelR = soundLevel (*in.reference, cr);
    std::vector<double> q ((size_t) n, 0.0), ownDb;                 // the reference's power there (and what its own correction did
    const bool edited = in.moves != nullptr && ! in.moves->gain.empty();                                // to the level there, dB)
    if (edited)
        ownDb.assign ((size_t) n, 0.0);
    std::vector<double> strong ((size_t) n, 0.0), any ((size_t) n, 0.0);
    double nStrong = 0.0, nAny = 0.0;
    for (int64_t i = 0; i < n; ++i)
    {
        const double g = (double) (i - head) * perFrame;            // (beyond the event its ends' map goes on at the same speed)
        const auto k = (size_t) std::min ((double) tau.size() - 1.0, std::max (0.0, std::floor (g + 0.5)));
        const double beyond = i < head || i >= head + own ? ((double) (i - head) * in.hopS - (double) k * in.step) : 0.0;
        const double at = tau[k] + beyond;
        if (edited)
            ownDb[(size_t) i] = 20.0 * std::log10 (std::max (1e-6, in.moves->gainAt (at)));
        const double jf = std::floor (at / in.hopS + 0.5);
        if (! (jf >= 0.0 && jf < (double) nr))
            continue;
        const auto j = (int64_t) jf;
        if (in.extent != nullptr && ! in.extent->empty() && ! in.extent->contains ((double) (i - head) * in.hopS))
            continue;
        q[(size_t) i] = pr[(size_t) j];
        const bool inside = i >= head && i < head + own;            // (beyond the event the level alone tells)
        const int8_t a = inside ? ct[(size_t) (i - head)] : (int8_t) dsp::kClsVoiced, b = cr[(size_t) j];
        if (a == dsp::kClsSilence || b == dsp::kClsSilence)
            continue;
        const double w = heardWeight (decibels (pt[(size_t) i]) - levelT) * heardWeight (decibels (q[(size_t) i]) - levelR)
                         * (in.follow != nullptr && k < in.follow->size() ? (*in.follow)[k] : 1.0);
        any[(size_t) i] = w;
        strong[(size_t) i] = a != dsp::kClsBreath && b != dsp::kClsBreath ? w : 0.0;
        nAny += any[(size_t) i];
        nStrong += strong[(size_t) i];
    }
    // whispered takes have hardly a frame that is not breath: then every sound counts
    const std::vector<double>& m = nStrong >= 5.0 * kMinFrames || nStrong * 5.0 >= nAny ? strong : any;
    if ((&m == &strong ? nStrong : nAny) < kMinFrames)
        return none;

    // the gain in dB over the window, where it holds enough matched sound
    const std::vector<double> w = hann (kHalf);
    std::vector<double> gain ((size_t) n), weight ((size_t) n, 0.0), sounding;
    for (int64_t i = 0; i < n; ++i)
    {
        double a = 0.0, b = 0.0, s = 0.0;
        for (int64_t j = std::max<int64_t> (0, i - kHalf), e = std::min (n - 1, i + kHalf); j <= e; ++j)
            if (m[(size_t) j] > 0.0)
            {
                const double x = w[(size_t) std::llabs (j - i)] * m[(size_t) j];
                a += x * pt[(size_t) j];
                b += x * q[(size_t) j];
                s += x;
            }
        weight[(size_t) i] = s;
        gain[(size_t) i] = 10.0 * std::log10 (std::max (b, kFloor) / std::max (a, kFloor));
        if (s > kMinWeight && m[(size_t) i] >= 0.5)
            sounding.push_back (gain[(size_t) i]);
    }
    if (sounding.empty())
        return none;
    const auto mid = sounding.begin() + (std::ptrdiff_t) (sounding.size() / 2);
    std::nth_element (sounding.begin(), mid, sounding.end());
    const double needed = *mid, some = std::min (1.0, (kNoMatchDb - std::fabs (needed)) / kNoMatchFadeDb);
    if (! (some > 0.0))
        return none;
    const double centre = std::min (kTotalDb, std::max (-kTotalDb, needed));

    // at a cut the event beside this one measures the same frames: there the gain is the measured one, whatever each event's median
    auto shared = [&] (int64_t i)
    {
        double d = 1e9;
        if (head > 0)
            d = std::min (d, std::fabs ((double) (i - head)));
        if (tail > 0)
            d = std::min (d, std::fabs ((double) (i - head) - (double) tau.size() / perFrame));
        return d <= kSameBothWays ? 1.0 : d >= kOwnAgain ? 0.0 : 0.5 + 0.5 * std::cos (kPi * (d - kSameBothWays) / (kOwnAgain - kSameBothWays));
    };
    std::vector<double> x ((size_t) n);
    // straight on across a pause between two values; in a longer one both go back to the median within kAlone frames
    auto between = [&] (int64_t a, int64_t b)
    {
        const double reach = a < 0 || b >= n ? kAlone : std::min (kAlone, (double) (b - a));
        for (int64_t j = a + 1; j < b; ++j)
        {
            const double l = a < 0 ? 0.0 : std::max (0.0, 1.0 - (double) (j - a) / reach), r = b >= n ? 0.0 : std::max (0.0, 1.0 - (double) (b - j) / reach);
            x[(size_t) j] = centre + (l > 0.0 ? l * (x[(size_t) a] - centre) : 0.0) + (r > 0.0 ? r * (x[(size_t) b] - centre) : 0.0);
        }
    };
    int64_t last = -1;
    for (int64_t i = 0; i < n; ++i)
    {
        const double off = gain[(size_t) i] - centre;
        const double s = weight[(size_t) i] * std::min (1.0, std::max (0.0, (kStrangeDb - std::fabs (off)) / kStrangeFadeDb));
        if (! (s > kMinWeight))
            continue;
        const double level = centre + kLocalDb * std::tanh (off * (s / (s + kPriorFrames)) / kLocalDb);
        const double h = shared (i) * std::min (1.0, s / kEnough);
        x[(size_t) i] = level + h * (gain[(size_t) i] - level);
        between (last, i);
        last = i;
    }
    if (last < 0)
        return none;
    between (last, n);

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
        x[i] = in.amount * (some * std::min (kTotalDb, std::max (-kTotalDb, x[i])) + (edited ? ownDb[i] : 0.0));
        most = std::max (most, std::fabs (x[i]));
    }
    if (! (most >= 0.05))
        return none;

    // no peak of the recording is lifted above the ceiling: a gain above 1 stays under the room there is, smoothed
    std::vector<double> room ((size_t) n);
    bool guard = false;
    for (int64_t i = 0; i < n; ++i)
    {
        const double p = (double) of (i).first->peak[of (i).second];
        room[(size_t) i] = p > 0.0 ? std::min (2.0 * kTotalDb, std::max (0.0, 20.0 * std::log10 (kCeiling / p))) : 2.0 * kTotalDb;
        guard = guard || x[(size_t) i] > room[(size_t) i];
    }
    if (guard)
    {
        std::vector<double> low ((size_t) n);
        for (int64_t i = 0; i < n; ++i)
        {
            double v = 2.0 * kTotalDb;
            for (int64_t j = std::max<int64_t> (0, i - kGuard - 1), e = std::min (n - 1, i + kGuard + 1); j <= e; ++j)
                v = std::min (v, room[(size_t) j]);
            low[(size_t) i] = v;
        }
        low = averaged (low, kGuard);
        for (int64_t i = 0; i < n; ++i)
            x[(size_t) i] = std::min (x[(size_t) i], low[(size_t) i]);
    }

    std::vector<double> out (tau.size());
    for (size_t k = 0; k < out.size(); ++k)
    {
        const double at = std::min ((double) (n - 1), (double) head + (double) k / perFrame);
        const auto i = (size_t) at;
        const size_t j = std::min ((size_t) n - 1, i + 1);
        out[k] = std::pow (10.0, (x[i] + (x[j] - x[i]) * (at - (double) i)) / 20.0);
    }
    if (medianDb != nullptr)
        *medianDb = in.amount * some * centre;
    return out;
}

} // namespace nazori::engine
