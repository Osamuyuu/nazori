// Polyphase resampling, an exact port of scipy.signal.resample_poly as the Python reference uses it
// (common.resample: resample_poly (x, sr_out // g, sr_in // g) with the default window ('kaiser', 5.0) and
// padtype 'constant', cval 0).
//
// Same filter design (firwin (2 * half_len + 1, 1 / max (up, down), window=('kaiser', 5.0)) scaled by up,
// half_len = 10 * max (up, down)), same zero padding of the filter (n_pre_pad, n_post_pad), same output length
// (ceil (n_in * up / down)) and delay removal (n_pre_remove), and the same multiply-add order as scipy's upfirdn
// (_upfirdn_apply.pyx _apply_impl). scipy 1.17.1 / numpy 1.26.4.
//
// Measured (tools/parity/check_infra.py, every rate pair of the parity set, both directions, short inputs): the
// output is bit-identical to resample_poly evaluated with the runtime's exp; against the real scipy it differs by at
// most 9e-16 x max |x|, because scipy.special.i0 (the Kaiser window) multiplies the same Cephes series by an exp
// that is not the MSVC runtime's (the scipy wheel is built with MinGW-w64): its window taps differ by <= 3 ulp.
//
// This is the analysis resampler of the port. The shell's core/Resampler (playback-rate conversion) is a different
// filter and stays as it is.
#pragma once

#include "FloatingPoint.h"   // first: the port's floating-point model (no contraction) for the whole translation unit

#include <cstdint>
#include <vector>

namespace nazori::dsp
{

/** scipy.signal.windows.kaiser (M, beta, sym=True): I0 (beta sqrt (1 - ((n - alpha) / alpha)^2)) / I0 (beta),
    alpha = (M - 1) / 2. M <= 1: ones (M). Bit for bit. Allocates. */
std::vector<double> kaiserWindow (int64_t M, double beta);

/** scipy.signal.firwin (numtaps, cutoff, window=('kaiser', beta)) for a low-pass (pass_zero=True, scale=True,
    fs=2: cutoff relative to Nyquist, 0 < cutoff < 1; numtaps odd): h[m] = cutoff * sinc (cutoff * (m - alpha))
    times the window, divided by np.sum (h) (unit DC gain). Bit for bit. Allocates. */
std::vector<double> firwinKaiserLowpass (int64_t numtaps, double cutoff, double beta);

/** scipy.signal.resample_poly (x, up, down) on a 1-D float64 signal, default window, zero padding.
    The filter is designed once in the constructor; process() is const and thread-safe (no shared scratch). */
class PolyphaseResampler
{
public:
    /** up, down >= 1 (reduced by their gcd as scipy does). beta: Kaiser window parameter (scipy default 5.0). */
    PolyphaseResampler (int64_t up, int64_t down, double kaiserBeta = 5.0);

    int64_t up() const noexcept { return up_; }
    int64_t down() const noexcept { return down_; }
    /** True when up == down == 1 after reduction (scipy returns a copy). */
    bool isIdentity() const noexcept { return up_ == 1 && down_ == 1; }

    /** ceil (nIn * up / down): scipy's n_out. */
    int64_t outputLength (int64_t nIn) const noexcept;

    /** y[0 .. outputLength (nIn)) = resample_poly (x[0 .. nIn), up, down). Allocates a filter table of about
        len (h) + up doubles per call (scipy's layout depends on the input length through n_post_pad). */
    void process (const double* x, int64_t nIn, double* y) const;
    std::vector<double> process (const double* x, int64_t nIn) const;

    /** The designed filter h = firwin (...) * up (before scipy's zero padding), and half_len. */
    const std::vector<double>& filter() const noexcept { return h_; }
    int64_t halfLength() const noexcept { return halfLen_; }

private:
    int64_t up_ = 1, down_ = 1, halfLen_ = 0, nPrePad_ = 0, nPreRemove_ = 0;
    std::vector<double> h_;
};

/** common.resample (x, sr_in, sr_out): a copy when the rates are equal, else
    resample_poly (x, sr_out / g, sr_in / g), g = gcd. Rates are whole numbers of Hz (Python rounds them with
    round(); pass them rounded). Allocates. */
std::vector<double> resample (const double* x, int64_t n, int64_t srIn, int64_t srOut);

} // namespace nazori::dsp
