// FFTs with numpy.fft's conventions (numpy 1.26, pocketfft): forward unscaled, X[k] = sum_j x[j] exp(-2 pi i j k / n);
// inverse scaled by 1 / n ("backward" normalisation); rfft returns the n / 2 + 1 non-negative frequencies.
//
// Not the same summation order as pocketfft, so not bit for bit: agreement with numpy.fft is at the level of the
// floating-point error of either (max |difference| / max |X| about 1e-15 on random input; tools/parity/
// check_infra.py measures it for every size it tests).
//
// Sizes: any n >= 1. Mixed radix (4, 2, 3, then any prime factor up to 64 as a direct DFT) in iterative Stockham
// passes with pocketfft's data layout; a prime factor above 64 switches the whole transform to Bluestein's chirp-z
// algorithm on a power-of-two size. Real transforms of even n run as a complex transform of n / 2 plus a split. The Python modules use
// np.fft.rfft (frames, n=512) in features.py; nothing else in f0 / marks / features / align uses an FFT.
//
// Plans are built once (constructor: factors and twiddles, angles folded into the first octant before sin / cos)
// and are immutable: every transform is a const call that touches only the caller's buffers and the caller's scratch,
// so one plan can be used from several threads at once, each with its own scratch (a Workspace, or scratchSize()
// values). Constructors and the convenience overloads allocate (std::bad_alloc); the scratch-taking calls do not.
#pragma once

#include "FloatingPoint.h"   // first: the port's floating-point model (no contraction) for the whole translation unit

#include <complex>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

namespace nazori::dsp
{

using Complex = std::complex<double>;

/** Complex DFT of size n >= 1 (unscaled in both directions). */
class ComplexFft
{
public:
    explicit ComplexFft (size_t n);

    size_t size() const noexcept { return n_; }
    /** Complex values transform() needs as scratch (n for more than one pass; more with Bluestein). */
    size_t scratchSize() const noexcept { return scratch_; }

    /** out = DFT (in) (forward: exp (-2 pi i jk / n); inverse: exp (+2 pi i jk / n), unscaled).
        in and out must not overlap; scratch must hold scratchSize() values (may be null when that is 0). */
    void transform (const Complex* in, Complex* out, bool inverse, Complex* scratch) const noexcept;

private:
    void bluestein (const Complex* in, Complex* out, bool inverse, Complex* scratch) const noexcept;

    /** One Stockham pass (FFTPACK / pocketfft layout): radix ip, l1 = product of the earlier radices,
        ido = n / (l1 ip); its twiddles and (radix > 4) roots of unity are at these offsets in twiddle_. */
    struct Pass
    {
        size_t ip, l1, ido, twiddles, roots;
    };

    size_t n_ = 0, scratch_ = 0;
    std::vector<size_t> factors_;          // radices in pass order (product = n)
    std::vector<Pass> passes_;
    std::vector<Complex> twiddle_;         // every pass's twiddles exp (+2 pi i j l1 i / n) and roots
    // Bluestein (only when a prime factor exceeds kMaxDirectRadix)
    size_t m_ = 0;                         // power-of-two convolution size >= 2n - 1
    std::shared_ptr<const ComplexFft> sub_;
    std::vector<Complex> chirp_;           // exp (-pi i k^2 / n), k in [0, n)
    std::vector<Complex> chirpSpectrum_;   // DFT_m of the conjugate chirp, wrapped
};

/** Real FFT of size n >= 1 with numpy's layout: rfft -> n / 2 + 1 complex values, irfft <- the same. */
class RealFft
{
public:
    explicit RealFft (size_t n);

    size_t size() const noexcept { return n_; }
    size_t spectrumSize() const noexcept { return n_ / 2 + 1; }
    /** Complex values forward() / inverse() need as scratch. */
    size_t scratchSize() const noexcept;

    /** Scratch for one thread. */
    struct Workspace
    {
        std::vector<Complex> scratch;
    };
    Workspace makeWorkspace() const { return Workspace { std::vector<Complex> (scratchSize()) }; }

    /** np.fft.rfft (x) for exactly n real values x[0..n) -> out[0 .. n/2] (unscaled). */
    void forward (const double* x, Complex* out, Complex* scratch) const noexcept;
    void forward (const double* x, Complex* out, Workspace& ws) const noexcept { forward (x, out, ws.scratch.data()); }

    /** np.fft.irfft (X, n): X[0 .. n/2] -> x[0..n), scaled by 1 / n. The imaginary parts of X[0] and (n even)
        X[n/2] are ignored, as numpy does. */
    void inverse (const Complex* X, double* x, Complex* scratch) const noexcept;
    void inverse (const Complex* X, double* x, Workspace& ws) const noexcept { inverse (X, x, ws.scratch.data()); }

    /** np.fft.rfft (x, n) with numpy's handling of the length: the first min (len, n) values, zero-padded to n. */
    std::vector<Complex> rfft (const double* x, size_t len) const;
    /** np.fft.irfft (X, n): the first min (len, n/2 + 1) values, zero-padded. */
    std::vector<double> irfft (const Complex* X, size_t len) const;

private:
    size_t n_ = 0;
    std::shared_ptr<const ComplexFft> half_;   // n even: size n / 2
    std::shared_ptr<const ComplexFft> full_;   // n odd: size n
    std::vector<Complex> post_;                // n even: exp (-2 pi i k / n), k in [0, n/2]
};

/** cos (2 pi e / n) and sin (2 pi e / n) with the angle folded into [0, pi/4] first (accurate unit roots). */
void unitRoot (uint64_t e, uint64_t n, double& cosine, double& sine) noexcept;

} // namespace nazori::dsp
