// Mixed-radix / Bluestein FFT with numpy.fft conventions (see Fft.h).
#include "Fft.h"

#include <algorithm>
#include <cmath>

namespace nazori::dsp
{

namespace
{
    constexpr size_t kMaxDirectRadix = 64;      // larger prime factors -> Bluestein
    constexpr double kQuarterPi = 0.78539816339744830962;

    std::vector<size_t> factorise (size_t n)
    {
        std::vector<size_t> f;
        while (n % 4 == 0) { f.push_back (4); n /= 4; }
        while (n % 2 == 0) { f.push_back (2); n /= 2; }
        for (size_t p = 3; p * p <= n; p += 2)
            while (n % p == 0) { f.push_back (p); n /= p; }
        if (n > 1)
            f.push_back (n);
        return f;
    }

    size_t nextPowerOfTwo (size_t n)
    {
        size_t m = 1;
        while (m < n)
            m <<= 1;
        return m;
    }
}

void unitRoot (uint64_t e, uint64_t n, double& c, double& s) noexcept
{
    // angle = 2 pi e / n = (8e / n) * pi / 4: octant o and the remainder in units of pi / (4n)
    e %= n;
    const uint64_t a = 8 * e;
    const uint64_t o = a / n, rem = a % n;
    const double phi = (double) ((o & 1) ? n - rem : rem) * kQuarterPi / (double) n;    // in [0, pi/4]
    const double cp = std::cos (phi), sp = std::sin (phi);
    switch (o)
    {
        case 0:  c = cp;  s = sp;  break;
        case 1:  c = sp;  s = cp;  break;
        case 2:  c = -sp; s = cp;  break;
        case 3:  c = -cp; s = sp;  break;
        case 4:  c = -cp; s = -sp; break;
        case 5:  c = -sp; s = -cp; break;
        case 6:  c = sp;  s = -cp; break;
        default: c = cp;  s = -sp; break;
    }
}

//==============================================================================
// Complex passes in FFTPACK / pocketfft layout (Stockham autosort, decimation in frequency): pass (ip, l1, ido)
// reads CC(i, j, k) = cc[i + ido (j + ip k)] and writes CH(i, k, j) = ch[i + ido (k + l1 j)], i < ido, j < ip,
// k < l1: a radix-ip DFT over j, then output j >= 1 multiplied by the twiddle exp (-+ 2 pi i j l1 i / n) for i >= 1.
// l1 = product of the radices before this pass, ido = n / (l1 ip). Arithmetic is spelled out on doubles.
namespace
{
    struct Cx { double r, i; };

    inline Cx add (Cx a, Cx b) noexcept { return { a.r + b.r, a.i + b.i }; }
    inline Cx sub (Cx a, Cx b) noexcept { return { a.r - b.r, a.i - b.i }; }
    /** w t (inverse) or conj (w) t (forward). */
    template <bool Inv>
    inline Cx twiddle (Cx w, Cx t) noexcept
    {
        return Inv ? Cx { w.r * t.r - w.i * t.i, w.r * t.i + w.i * t.r }
                   : Cx { w.r * t.r + w.i * t.i, w.r * t.i - w.i * t.r };
    }
    /** +i t (inverse) or -i t (forward). */
    template <bool Inv>
    inline Cx rot90 (Cx t) noexcept { return Inv ? Cx { -t.i, t.r } : Cx { t.i, -t.r }; }

    template <bool Inv>
    void pass2 (size_t ido, size_t l1, const Cx* cc, Cx* ch, const Cx* wa) noexcept
    {
        for (size_t k = 0; k < l1; ++k)
            for (size_t i = 0; i < ido; ++i)
            {
                const Cx a = cc[i + ido * (2 * k)], b = cc[i + ido * (1 + 2 * k)];
                ch[i + ido * k] = add (a, b);
                const Cx t = sub (a, b);
                ch[i + ido * (k + l1)] = i == 0 ? t : twiddle<Inv> (wa[i - 1], t);
            }
    }

    template <bool Inv>
    void pass3 (size_t ido, size_t l1, const Cx* cc, Cx* ch, const Cx* wa) noexcept
    {
        constexpr double s3 = 0.86602540378443864676;     // sin (2 pi / 3)
        for (size_t k = 0; k < l1; ++k)
            for (size_t i = 0; i < ido; ++i)
            {
                const Cx a0 = cc[i + ido * (3 * k)], a1 = cc[i + ido * (1 + 3 * k)], a2 = cc[i + ido * (2 + 3 * k)];
                const Cx t1 = add (a1, a2);
                const Cx ca { a0.r - 0.5 * t1.r, a0.i - 0.5 * t1.i };
                const Cx d = rot90<Inv> (sub (a1, a2));
                const Cx cb { s3 * d.r, s3 * d.i };
                ch[i + ido * k] = add (a0, t1);
                const Cx y1 = add (ca, cb), y2 = sub (ca, cb);
                ch[i + ido * (k + l1)] = i == 0 ? y1 : twiddle<Inv> (wa[i - 1], y1);
                ch[i + ido * (k + 2 * l1)] = i == 0 ? y2 : twiddle<Inv> (wa[(ido - 1) + i - 1], y2);
            }
    }

    template <bool Inv>
    void pass4 (size_t ido, size_t l1, const Cx* cc, Cx* ch, const Cx* wa) noexcept
    {
        for (size_t k = 0; k < l1; ++k)
            for (size_t i = 0; i < ido; ++i)
            {
                const Cx a0 = cc[i + ido * (4 * k)], a1 = cc[i + ido * (1 + 4 * k)];
                const Cx a2 = cc[i + ido * (2 + 4 * k)], a3 = cc[i + ido * (3 + 4 * k)];
                const Cx t2 = add (a0, a2), t1 = sub (a0, a2);
                const Cx t3 = add (a1, a3), t4 = rot90<Inv> (sub (a1, a3));
                ch[i + ido * k] = add (t2, t3);
                const Cx y1 = add (t1, t4), y2 = sub (t2, t3), y3 = sub (t1, t4);
                if (i == 0)
                {
                    ch[i + ido * (k + l1)] = y1;
                    ch[i + ido * (k + 2 * l1)] = y2;
                    ch[i + ido * (k + 3 * l1)] = y3;
                }
                else
                {
                    ch[i + ido * (k + l1)] = twiddle<Inv> (wa[i - 1], y1);
                    ch[i + ido * (k + 2 * l1)] = twiddle<Inv> (wa[(ido - 1) + i - 1], y2);
                    ch[i + ido * (k + 3 * l1)] = twiddle<Inv> (wa[2 * (ido - 1) + i - 1], y3);
                }
            }
    }

    /** Any radix ip <= kMaxDirectRadix as a direct DFT; roots[m] = exp (-2 pi i m / ip). */
    template <bool Inv>
    void passGeneric (size_t ip, size_t ido, size_t l1, const Cx* cc, Cx* ch, const Cx* wa, const Cx* roots) noexcept
    {
        Cx a[kMaxDirectRadix];
        for (size_t k = 0; k < l1; ++k)
            for (size_t i = 0; i < ido; ++i)
            {
                for (size_t j = 0; j < ip; ++j)
                    a[j] = cc[i + ido * (j + ip * k)];
                for (size_t q = 0; q < ip; ++q)
                {
                    Cx acc = a[0];
                    for (size_t j = 1; j < ip; ++j)
                    {
                        const Cx w = roots[(j * q) % ip];
                        acc = add (acc, Inv ? twiddle<false> (w, a[j]) : twiddle<true> (w, a[j]));
                    }
                    ch[i + ido * (k + l1 * q)] = (q == 0 || i == 0) ? acc : twiddle<Inv> (wa[(q - 1) * (ido - 1) + i - 1], acc);
                }
            }
    }
}

ComplexFft::ComplexFft (size_t n) : n_ (std::max<size_t> (n, 1))
{
    factors_ = factorise (n_);
    const bool needsBluestein = std::any_of (factors_.begin(), factors_.end(),
                                             [] (size_t p) { return p > kMaxDirectRadix; });
    if (! needsBluestein)
    {
        // per pass: (ip - 1) x (ido - 1) twiddles exp (+2 pi i j l1 i / n), then (generic radix) ip roots
        size_t l1 = 1;
        for (size_t ip : factors_)
        {
            const size_t ido = n_ / (l1 * ip);
            Pass ps { ip, l1, ido, twiddle_.size(), 0 };
            for (size_t j = 1; j < ip; ++j)
                for (size_t i = 1; i < ido; ++i)
                {
                    double c, s;
                    unitRoot ((uint64_t) (j * l1 * i), n_, c, s);
                    twiddle_.emplace_back (c, s);
                }
            ps.roots = twiddle_.size();
            if (ip > 4)
                for (size_t m = 0; m < ip; ++m)
                {
                    double c, s;
                    unitRoot (m, ip, c, s);
                    twiddle_.emplace_back (c, -s);
                }
            passes_.push_back (ps);
            l1 *= ip;
        }
        scratch_ = passes_.size() > 1 ? n_ : 0;
        return;
    }
    // Bluestein: X[k] = w_k sum_j (x_j w_j) conj (w_(k-j)), w_k = exp (-pi i k^2 / n), as a circular convolution of
    // size m >= 2n - 1 done with a power-of-two FFT. k^2 is reduced mod 2n before the angle is formed.
    m_ = nextPowerOfTwo (2 * n_ - 1);
    sub_ = std::make_shared<const ComplexFft> (m_);
    chirp_.resize (n_);
    for (size_t k = 0; k < n_; ++k)
    {
        const uint64_t e = ((uint64_t) k * (uint64_t) k) % (2 * (uint64_t) n_);
        double c, s;
        unitRoot (e, 2 * (uint64_t) n_, c, s);
        chirp_[k] = Complex (c, -s);
    }
    std::vector<Complex> b (m_, Complex (0.0, 0.0));
    b[0] = std::conj (chirp_[0]);
    for (size_t k = 1; k < n_; ++k)
        b[k] = b[m_ - k] = std::conj (chirp_[k]);
    chirpSpectrum_.resize (m_);
    std::vector<Complex> subScratch (sub_->scratchSize());
    sub_->transform (b.data(), chirpSpectrum_.data(), false, subScratch.data());
    scratch_ = 2 * m_ + sub_->scratchSize();
}

void ComplexFft::transform (const Complex* in, Complex* out, bool inverse, Complex* scratch) const noexcept
{
    if (sub_ != nullptr)
    {
        bluestein (in, out, inverse, scratch);
        return;
    }
    if (passes_.empty())
    {
        out[0] = in[0];
        return;
    }
    // ping-pong between out and scratch so that the last pass writes into out
    static_assert (sizeof (Cx) == sizeof (Complex), "Cx must have the layout of std::complex<double>");
    const size_t np = passes_.size();
    const Cx* src = reinterpret_cast<const Cx*> (in);
    const Cx* tw = reinterpret_cast<const Cx*> (twiddle_.data());
    for (size_t p = 0; p < np; ++p)
    {
        Cx* dst = reinterpret_cast<Cx*> (((np - 1 - p) % 2 == 0) ? out : scratch);
        const Pass& ps = passes_[p];
        const Cx* wa = tw + ps.twiddles;
        switch (ps.ip)
        {
            case 2: inverse ? pass2<true> (ps.ido, ps.l1, src, dst, wa) : pass2<false> (ps.ido, ps.l1, src, dst, wa); break;
            case 3: inverse ? pass3<true> (ps.ido, ps.l1, src, dst, wa) : pass3<false> (ps.ido, ps.l1, src, dst, wa); break;
            case 4: inverse ? pass4<true> (ps.ido, ps.l1, src, dst, wa) : pass4<false> (ps.ido, ps.l1, src, dst, wa); break;
            default:
                if (inverse)
                    passGeneric<true> (ps.ip, ps.ido, ps.l1, src, dst, wa, tw + ps.roots);
                else
                    passGeneric<false> (ps.ip, ps.ido, ps.l1, src, dst, wa, tw + ps.roots);
                break;
        }
        src = dst;
    }
}

void ComplexFft::bluestein (const Complex* in, Complex* out, bool inverse, Complex* scratch) const noexcept
{
    // inverse DFT (x) = conj (forward DFT (conj (x)))
    Complex* a = scratch;
    Complex* A = scratch + m_;
    for (size_t j = 0; j < n_; ++j)
        a[j] = (inverse ? std::conj (in[j]) : in[j]) * chirp_[j];
    std::fill (a + n_, a + m_, Complex (0.0, 0.0));
    Complex* subScratch = scratch + 2 * m_;
    sub_->transform (a, A, false, subScratch);
    for (size_t j = 0; j < m_; ++j)
        A[j] *= chirpSpectrum_[j];
    sub_->transform (A, a, true, subScratch);
    const double scale = 1.0 / (double) m_;
    for (size_t k = 0; k < n_; ++k)
    {
        const Complex v = a[k] * chirp_[k] * scale;
        out[k] = inverse ? std::conj (v) : v;
    }
}

//==============================================================================
RealFft::RealFft (size_t n) : n_ (std::max<size_t> (n, 1))
{
    if (n_ % 2 == 0)
    {
        const size_t m = n_ / 2;
        half_ = std::make_shared<const ComplexFft> (m);
        post_.resize (m + 1);
        for (size_t k = 0; k <= m; ++k)
        {
            double c, s;
            unitRoot (k, n_, c, s);
            post_[k] = Complex (c, -s);
        }
    }
    else if (n_ > 1)
    {
        full_ = std::make_shared<const ComplexFft> (n_);
    }
}

size_t RealFft::scratchSize() const noexcept
{
    if (half_ != nullptr)
        return 2 * (n_ / 2) + half_->scratchSize();
    if (full_ != nullptr)
        return 2 * n_ + full_->scratchSize();
    return 0;
}

void RealFft::forward (const double* x, Complex* out, Complex* scratch) const noexcept
{
    if (n_ == 1)
    {
        out[0] = Complex (x[0], 0.0);
        return;
    }
    if (full_ != nullptr)
    {
        Complex* buf = scratch;
        Complex* spec = scratch + n_;
        for (size_t j = 0; j < n_; ++j)
            buf[j] = Complex (x[j], 0.0);
        full_->transform (buf, spec, false, scratch + 2 * n_);
        std::copy (spec, spec + n_ / 2 + 1, out);
        return;
    }
    // n = 2m: z[j] = x[2j] + i x[2j+1]; Z = DFT_m (z); E = DFT (even samples) = (Z[k] + conj Z[m-k]) / 2,
    // O = DFT (odd samples) = (Z[k] - conj Z[m-k]) / (2i); X[k] = E + W^k O, X[m-k] = conj (E - W^k O)
    const size_t m = n_ / 2;
    Complex* z = scratch;
    for (size_t j = 0; j < m; ++j)
        z[j] = Complex (x[2 * j], x[2 * j + 1]);
    half_->transform (z, out, false, scratch + 2 * m);
    const Complex z0 = out[0];
    out[0] = Complex (z0.real() + z0.imag(), 0.0);
    out[m] = Complex (z0.real() - z0.imag(), 0.0);
    for (size_t k = 1; k <= m / 2; ++k)
    {
        const Complex a = out[k], b = std::conj (out[m - k]);
        const Complex E = 0.5 * (a + b);
        const Complex d = a - b;
        const Complex O (0.5 * d.imag(), -0.5 * d.real());       // d / (2i)
        const Complex wO = post_[k] * O;
        out[k] = E + wO;
        out[m - k] = std::conj (E - wO);
    }
}

void RealFft::inverse (const Complex* X, double* x, Complex* scratch) const noexcept
{
    if (n_ == 1)
    {
        x[0] = X[0].real();
        return;
    }
    if (full_ != nullptr)
    {
        // Hermitian extension, inverse complex DFT, real part / n
        Complex* spec = scratch;
        Complex* buf = scratch + n_;
        spec[0] = Complex (X[0].real(), 0.0);
        for (size_t k = 1; k <= n_ / 2; ++k)
        {
            spec[k] = X[k];
            spec[n_ - k] = std::conj (X[k]);
        }
        full_->transform (spec, buf, true, scratch + 2 * n_);
        const double scale = 1.0 / (double) n_;
        for (size_t j = 0; j < n_; ++j)
            x[j] = buf[j].real() * scale;
        return;
    }
    // n = 2m: E = (X[k] + conj X[m-k]) / 2, O = (X[k] - conj X[m-k]) conj (W^k) / 2, Z = E + i O,
    // z = IDFT_m (Z) / m: x[2j] = Re z[j], x[2j+1] = Im z[j]
    const size_t m = n_ / 2;
    Complex* Z = scratch;
    Complex* z = scratch + m;
    const double x0 = X[0].real(), xm = X[m].real();
    Z[0] = Complex (0.5 * (x0 + xm), 0.5 * (x0 - xm));
    for (size_t k = 1; k < m; ++k)
    {
        const Complex a = X[k], b = std::conj (X[m - k]);
        const Complex E = 0.5 * (a + b);
        const Complex O = 0.5 * (a - b) * std::conj (post_[k]);
        Z[k] = E + Complex (-O.imag(), O.real());               // E + i O
    }
    half_->transform (Z, z, true, scratch + 2 * m);
    const double scale = 1.0 / (double) m;
    for (size_t j = 0; j < m; ++j)
    {
        x[2 * j] = z[j].real() * scale;
        x[2 * j + 1] = z[j].imag() * scale;
    }
}

std::vector<Complex> RealFft::rfft (const double* x, size_t len) const
{
    std::vector<double> buf (n_, 0.0);
    std::copy (x, x + std::min (len, n_), buf.begin());
    std::vector<Complex> out (spectrumSize());
    std::vector<Complex> scratch (scratchSize());
    forward (buf.data(), out.data(), scratch.data());
    return out;
}

std::vector<double> RealFft::irfft (const Complex* X, size_t len) const
{
    std::vector<Complex> spec (spectrumSize(), Complex (0.0, 0.0));
    std::copy (X, X + std::min (len, spectrumSize()), spec.begin());
    std::vector<double> out (n_);
    std::vector<Complex> scratch (scratchSize());
    inverse (spec.data(), out.data(), scratch.data());
    return out;
}

} // namespace nazori::dsp
