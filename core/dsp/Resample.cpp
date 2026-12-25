// Exact port of scipy.signal.resample_poly (see Resample.h).
#include "Resample.h"

#include "Numeric.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace nazori::dsp
{

std::vector<double> kaiserWindow (int64_t M, double beta)
{
    // scipy/signal/windows/_windows.py kaiser (sym=True)
    if (M <= 1)
        return std::vector<double> (M > 0 ? (size_t) M : 0, 1.0);
    std::vector<double> w ((size_t) M);
    const double alpha = (double) (M - 1) / 2.0;
    const double den = besselI0 (beta);
    for (int64_t i = 0; i < M; ++i)
    {
        const double t = ((double) i - alpha) / alpha;
        w[(size_t) i] = besselI0 (beta * std::sqrt (1.0 - t * t)) / den;    // numpy evaluates ** 2.0 as t * t
    }
    return w;
}

std::vector<double> firwinKaiserLowpass (int64_t numtaps, double cutoff, double beta)
{
    // scipy/signal/_fir_filter_design.py firwin: one pass band [0, cutoff]; the left edge's term is
    // 0 * sinc (0 * m) = 0 and the scaling frequency is 0 (cos (0) = 1), so s = np.sum (h)
    std::vector<double> h (numtaps > 0 ? (size_t) numtaps : 0);
    const double alpha = 0.5 * (double) (numtaps - 1);
    for (int64_t i = 0; i < numtaps; ++i)
    {
        const double m = (double) i - alpha;
        h[(size_t) i] = cutoff * npSinc (cutoff * m);
    }
    const auto win = kaiserWindow (numtaps, beta);
    for (size_t i = 0; i < h.size(); ++i)
        h[i] *= win[i];
    const double s = npSum (h.data(), h.size());
    for (auto& v : h)
        v /= s;
    return h;
}

//==============================================================================
namespace
{
    /** scipy _upfirdn_apply._output_len: ceil (((in_len - 1) * up + len_h) / down) in integer arithmetic. */
    int64_t upfirdnOutputLength (int64_t lenH, int64_t inLen, int64_t up, int64_t down) noexcept
    {
        return floorDiv (((inLen - 1) * up + lenH) - 1, down) + 1;
    }
}

PolyphaseResampler::PolyphaseResampler (int64_t up, int64_t down, double kaiserBeta)
{
    // scipy/signal/_signaltools.py resample_poly
    up = std::max<int64_t> (up, 1);
    down = std::max<int64_t> (down, 1);
    const int64_t g = std::gcd (up, down);
    up_ = up / g;
    down_ = down / g;
    if (isIdentity())
        return;
    const int64_t maxRate = std::max (up_, down_);
    const double fc = 1.0 / (double) maxRate;
    halfLen_ = 10 * maxRate;
    h_ = firwinKaiserLowpass (2 * halfLen_ + 1, fc, kaiserBeta);
    for (auto& v : h_)
        v *= (double) up_;
    nPrePad_ = down_ - halfLen_ % down_;
    nPreRemove_ = (halfLen_ + nPrePad_) / down_;
}

int64_t PolyphaseResampler::outputLength (int64_t nIn) const noexcept
{
    if (nIn <= 0)
        return 0;
    const int64_t n = nIn * up_;
    return n / down_ + (n % down_ != 0 ? 1 : 0);
}

std::vector<double> PolyphaseResampler::process (const double* x, int64_t nIn) const
{
    std::vector<double> y ((size_t) outputLength (nIn));
    process (x, nIn, y.data());
    return y;
}

void PolyphaseResampler::process (const double* x, int64_t nIn, double* y) const
{
    const int64_t nOut = outputLength (nIn);
    if (nOut <= 0)
        return;
    if (isIdentity())
    {
        std::copy (x, x + nIn, y);
        return;
    }
    // scipy pads the filter at the end until upfirdn's output covers the kept range (depends on nIn)
    const int64_t lenH = (int64_t) h_.size();
    int64_t nPostPad = 0;
    while (upfirdnOutputLength (lenH + nPrePad_ + nPostPad, nIn, up_, down_) < nOut + nPreRemove_)
        ++nPostPad;
    const int64_t lenPadded = lenH + nPrePad_ + nPostPad;

    // _upfirdn.py _pad_h: zero-pad to a multiple of up, reshape (-1, up), transpose, flip each phase:
    // flip[t * P + r] = hfull[(P - 1 - r) * up + t]
    const int64_t P = (lenPadded + floorMod (-lenPadded, up_)) / up_;     // h_per_phase
    std::vector<double> flip ((size_t) (P * up_), 0.0);
    for (int64_t t = 0; t < up_; ++t)
        for (int64_t r = 0; r < P; ++r)
        {
            const int64_t i = (P - 1 - r) * up_ + t - nPrePad_;          // index into h_ (pre-pad zeros first)
            if (i >= 0 && i < lenH)
                flip[(size_t) (t * P + r)] = h_[(size_t) i];
        }

    // _upfirdn_apply.pyx _apply_impl, mode constant / cval 0: output y_idx uses phase t = (y_idx * down) % up and
    // input x_idx = (y_idx * down) / up; out[y_idx] = sum over x_conv_idx = x_idx - P + 1 .. x_idx (ascending, terms
    // outside the input skipped: scipy adds 0 * h there, which changes at most the sign of an exact zero)
    // of x[x_conv_idx] * flip[t * P + (x_conv_idx - (x_idx - P + 1))]. Only the kept outputs are computed.
    // Speed: where four consecutive outputs have all their taps inside the input they run interleaved (independent
    // accumulators, each still summed in scipy's order, so the result is the same bit for bit); else one at a time.
    const double* hBase = flip.data();
    auto one = [&] (int64_t o) noexcept {
        const int64_t total = (o + nPreRemove_) * down_;
        const int64_t xIdx = total / up_;
        const int64_t t = total % up_;
        const int64_t c0 = xIdx - P + 1;
        const int64_t lo = std::max<int64_t> (c0, 0);
        const int64_t hi = std::min<int64_t> (xIdx, nIn - 1);
        const double* hp = hBase + t * P + (lo - c0);
        const double* xp = x + lo;
        double acc = 0.0;
        for (int64_t k = 0; k <= hi - lo; ++k)
            acc += xp[k] * hp[k];
        y[o] = acc;
    };
    int64_t o = 0;
    while (o < nOut)
    {
        const int64_t firstX = (o + nPreRemove_) * down_ / up_ - P + 1;          // c0 of output o (the smallest)
        const int64_t lastX = (o + 3 + nPreRemove_) * down_ / up_;              // x_idx of output o + 3 (the largest)
        if (o + 4 > nOut || firstX < 0 || lastX > nIn - 1)
        {
            one (o++);
            continue;
        }
        const double* xs[4];
        const double* hs[4];
        for (int j = 0; j < 4; ++j)
        {
            const int64_t total = (o + j + nPreRemove_) * down_;
            xs[j] = x + (total / up_ - P + 1);
            hs[j] = hBase + (total % up_) * P;
        }
        double a0 = 0.0, a1 = 0.0, a2 = 0.0, a3 = 0.0;
        for (int64_t k = 0; k < P; ++k)
        {
            a0 += xs[0][k] * hs[0][k];
            a1 += xs[1][k] * hs[1][k];
            a2 += xs[2][k] * hs[2][k];
            a3 += xs[3][k] * hs[3][k];
        }
        y[o] = a0;
        y[o + 1] = a1;
        y[o + 2] = a2;
        y[o + 3] = a3;
        o += 4;
    }
}

std::vector<double> resample (const double* x, int64_t n, int64_t srIn, int64_t srOut)
{
    if (srIn == srOut || n <= 0)
        return std::vector<double> (x, x + std::max<int64_t> (n, 0));
    const int64_t g = std::gcd (srIn, srOut);
    return PolyphaseResampler (srOut / g, srIn / g).process (x, n);
}

} // namespace nazori::dsp
