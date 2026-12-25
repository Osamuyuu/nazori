// common.py helpers (see Common.h).
#include "Common.h"

#include <cmath>
#include <limits>

namespace nazori::dsp
{

double hzToCents (double f) noexcept
{
    if (! (f > 0.0))
        return std::numeric_limits<double>::quiet_NaN();
    return 6900.0 + 1200.0 * std::log2 (f / 440.0);
}

double centsToHz (double c) noexcept
{
    return 440.0 * std::pow (2.0, (c - 6900.0) / 1200.0);
}

namespace
{
    template <typename T>
    void monoInto (const T* const* ch, int numChannels, int64_t first, int64_t count, double* out) noexcept
    {
        if (numChannels <= 0 || count <= 0)
            return;
        if (numChannels == 1)
        {
            for (int64_t i = 0; i < count; ++i)
                out[i] = (double) ch[0][first + i];
            return;
        }
        // np.add.reduce over axis 0 starts from the identity 0.0 and adds the rows in order, then divides
        for (int64_t i = 0; i < count; ++i)
        {
            double acc = 0.0;
            for (int c = 0; c < numChannels; ++c)
                acc += (double) ch[c][first + i];
            out[i] = acc / (double) numChannels;
        }
    }

    template <typename T>
    std::vector<double> mono (const T* const* ch, int numChannels, int64_t n)
    {
        std::vector<double> out (n > 0 ? (size_t) n : 0, 0.0);
        if (numChannels <= 0 || n <= 0)
            return out;
        monoInto (ch, numChannels, 0, n, out.data());
        return out;
    }
}

void monoMixRange (const float* const* channels, int numChannels, int64_t first, int64_t count, double* out) noexcept
{
    monoInto (channels, numChannels, first, count, out);
}

std::vector<double> monoMix (const float* const* channels, int numChannels, int64_t numSamples)
{
    return mono (channels, numChannels, numSamples);
}

std::vector<double> monoMix (const double* const* channels, int numChannels, int64_t numSamples)
{
    return mono (channels, numChannels, numSamples);
}

} // namespace nazori::dsp
