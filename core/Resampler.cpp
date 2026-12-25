#include "Resampler.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace nazori
{

namespace
{
    double besselI0 (double x) noexcept
    {
        double sum = 1.0, term = 1.0;
        const double q = x * x * 0.25;
        for (int k = 1; k < 200; ++k)
        {
            term *= q / ((double) k * (double) k);
            sum += term;
            if (term < sum * 1.0e-17)
                break;
        }
        return sum;
    }

    /** k(u) for u in [-W, W] (u in zero crossings of the lower rate), tabulated. Built once, thread-safe. */
    const std::vector<float>& kernelTable()
    {
        static const std::vector<float> table = []
        {
            constexpr int W = Resampler::kHalfWidth, R = Resampler::kTableResolution;
            const double pi = 3.14159265358979323846;
            const double i0b = besselI0 (Resampler::kBeta);
            std::vector<float> t ((size_t) (2 * W * R + 2), 0.0f);
            for (int i = 0; i <= 2 * W * R; ++i)
            {
                const double u = (double) i / R - W;
                const double x = Resampler::kCutoff * u;
                const double sinc = std::abs (x) < 1.0e-12 ? 1.0 : std::sin (pi * x) / (pi * x);
                const double r = u / W;
                const double win = std::abs (r) >= 1.0 ? 0.0 : besselI0 (Resampler::kBeta * std::sqrt (1.0 - r * r)) / i0b;
                t[(size_t) i] = (float) (Resampler::kCutoff * sinc * win);
            }
            return t;
        }();
        return table;
    }
}

namespace
{
    constexpr int kLightResolution = 512;
    const std::vector<float>& lightTable()
    {
        static const std::vector<float> table = []
        {
            constexpr int W = Resampler::kLightHalfWidth, R = kLightResolution;
            const double pi = 3.14159265358979323846, beta = 7.5, cutoff = 0.88, i0b = besselI0 (beta);
            std::vector<float> t ((size_t) (2 * W * R + 2), 0.0f);
            for (int i = 0; i <= 2 * W * R; ++i)
            {
                const double u = (double) i / R - W, x = cutoff * u, r = u / W;
                const double sinc = std::abs (x) < 1.0e-12 ? 1.0 : std::sin (pi * x) / (pi * x);
                const double win = std::abs (r) >= 1.0 ? 0.0 : besselI0 (beta * std::sqrt (1.0 - r * r)) / i0b;
                t[(size_t) i] = (float) (cutoff * sinc * win);
            }
            return t;
        }();
        return table;
    }
}

void Resampler::prepareLight() { lightTable(); }

int64_t Resampler::lightSupport (double inRate, double outRate) noexcept
{
    return (int64_t) std::ceil ((double) kLightHalfWidth / std::min (1.0, outRate / inRate)) + 1;
}

void Resampler::processLight (const float* in, int64_t inLen, double inRate,
                              float* out, int64_t outLen, double outRate, double firstPos) noexcept
{
    const auto& table = lightTable();
    constexpr int W = kLightHalfWidth, R = kLightResolution;
    const double step = inRate / outRate, scale = std::min (1.0, outRate / inRate), reach = (double) W / scale;
    const auto perSample = (float) (scale * R);
    for (int64_t n = 0; n < outLen; ++n)
    {
        const double p = firstPos + (double) n * step;
        const int64_t k0 = std::max<int64_t> (0, (int64_t) std::floor (p - reach) + 1);
        const int64_t k1 = std::min<int64_t> (inLen - 1, (int64_t) std::floor (p + reach));
        auto idx = (float) (((p - (double) k0) * scale + W) * R);
        float acc = 0.0f;
        for (int64_t k = k0; k <= k1; ++k, idx -= perSample)
        {
            if (idx < 0.0f || idx >= (float) (2 * W * R))
                continue;
            const auto i = (int) idx;
            const float f = idx - (float) i;
            acc += (table[(size_t) i] + f * (table[(size_t) i + 1] - table[(size_t) i])) * in[k];
        }
        out[n] = acc * (float) scale;
    }
}

bool Resampler::isExactCopy (double inRate, double outRate, double firstPos, int64_t& offset) noexcept
{
    if (inRate != outRate)
        return false;
    const double r = std::round (firstPos);
    if (std::abs (firstPos - r) > 1.0e-9)
        return false;
    offset = (int64_t) r;
    return true;
}

int64_t Resampler::support (double inRate, double outRate) noexcept
{
    const double scale = std::min (1.0, outRate / inRate);
    return (int64_t) std::ceil ((double) kHalfWidth / scale) + 1;
}

void Resampler::process (const float* in, int64_t inLen, double inRate,
                         float* out, int64_t outLen, double outRate, double firstPos) noexcept
{
    if (out == nullptr || outLen <= 0)
        return;
    if (in == nullptr || inLen <= 0 || ! (inRate > 0.0) || ! (outRate > 0.0) || ! std::isfinite (firstPos))
    {
        std::memset (out, 0, sizeof (float) * (size_t) outLen);
        return;
    }

    int64_t offset = 0;
    if (isExactCopy (inRate, outRate, firstPos, offset))
    {
        // same rate, whole-sample offset: copy (bit-identical), zero outside the input
        for (int64_t n = 0; n < outLen;)
        {
            const int64_t k = n + offset;
            if (k < 0 || k >= inLen)
            {
                const int64_t until = k < 0 ? std::min (outLen, n - k) : outLen;
                std::memset (out + n, 0, sizeof (float) * (size_t) (until - n));
                n = until;
                continue;
            }
            const int64_t m = std::min (outLen - n, inLen - k);
            std::memcpy (out + n, in + k, sizeof (float) * (size_t) m);
            n += m;
        }
        return;
    }

    const auto& table = kernelTable();
    constexpr int W = kHalfWidth, R = kTableResolution;
    const double step = inRate / outRate;
    const double scale = std::min (1.0, outRate / inRate);   // < 1 when going down: the kernel widens
    const double reach = (double) W / scale;                  // input samples on each side
    const double tablePerSample = scale * R;                  // table index advance per input sample

    for (int64_t n = 0; n < outLen; ++n)
    {
        const double p = firstPos + (double) n * step;
        int64_t k0 = (int64_t) std::floor (p - reach) + 1;
        int64_t k1 = (int64_t) std::floor (p + reach);
        if (k1 < 0 || k0 >= inLen)
        {
            out[n] = 0.0f;
            continue;
        }
        k0 = std::max<int64_t> (0, k0);
        k1 = std::min<int64_t> (inLen - 1, k1);

        // tap k sits at u = (p - k) * scale zero crossings; table index = (u + W) * R, decreasing with k
        double idx = ((p - (double) k0) * scale + W) * R;
        double acc = 0.0;
        for (int64_t k = k0; k <= k1; ++k, idx -= tablePerSample)
        {
            if (idx < 0.0 || idx >= (double) (2 * W * R))
                continue;
            const auto i = (int64_t) idx;
            const double f = idx - (double) i;
            const double h = (double) table[(size_t) i] + f * ((double) table[(size_t) i + 1] - (double) table[(size_t) i]);
            acc += h * (double) in[k];
        }
        out[n] = (float) (acc * scale);
    }
}

} // namespace nazori
