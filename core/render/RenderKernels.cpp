// The numba kernels of render.py (see RenderInternal.h). Every loop runs in the Python's order and evaluates every
// expression as the Python writes it (no contraction: FloatingPoint.h via Render.h). The SSE2 pairs (dsp/Simd2.h)
// compute two independent sums side by side, each lane in the scalar order, so they give the scalar result bit for
// bit.
#include "RenderInternal.h"
#include "../dsp/Simd2.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <new>

namespace nazori::render::detail
{

//==============================================================================
// mirrors render._bessel_i0
double besselI0Series (double x) noexcept
{
    const double y = 0.25 * x * x;
    double s = 1.0;
    double t = 1.0;
    double k = 1.0;
    for (;;)
    {
        t *= y / (k * k);
        s += t;
        k += 1.0;
        if (t < 1e-17 * s)
            break;
    }
    return s;
}

// mirrors render._fd_taps
void fdTaps (double mu, int half, double beta, double* taps) noexcept
{
    const double i0b = besselI0Series (beta);
    double s = 0.0;
    for (int j = 0; j < 2 * half; ++j)
    {
        const int k = j - half + 1;
        const double t = (double) k - mu;
        double sinc;
        if (t == 0.0)
            sinc = 1.0;
        else
            sinc = std::sin (kPi * t) / (kPi * t);
        const double r = t / (double) half;
        double w;
        if (r * r >= 1.0)
            w = 0.0;
        else
            w = besselI0Series (beta * std::sqrt (1.0 - r * r)) / i0b;
        taps[j] = sinc * w;
        s += taps[j];
    }
    for (int j = 0; j < 2 * half; ++j)
        taps[j] /= s;
}

// mirrors render.sinc_table
std::vector<double> sincTable (int half, double beta, int Q)
{
    const int64_t n = (int64_t) half * Q + 2;
    std::vector<double> out ((size_t) n, 0.0);
    const double i0b = besselI0Series (beta);
    for (int64_t k = 0; k < n - 1; ++k)
    {
        const double tk = (double) k / (double) Q;            // np.arange (n, dtype=float64) / Q
        const double r = tk / (double) half;
        if (r >= 1.0)
            continue;
        const double s = tk == 0.0 ? 1.0 : std::sin (kPi * tk) / (kPi * tk);
        out[(size_t) k] = s * besselI0Series (beta * std::sqrt (1.0 - r * r)) / i0b;
    }
    return out;
}

//==============================================================================
// OLA kernels (render._read_shifted, _ola, _ola_lin, _ola_rate, _ola_formant, _join_power)

// mirrors render._read_shifted. The Python adds tap by tap over the whole stretch, this one tap by tap for eight samples at
// a time: every sample gets the same additions in the same order
void readShifted (const double* xr, int64_t N, int64_t m0, int64_t n, bool exact, const double* taps, int half,
                  double* v) noexcept
{
    if (exact)
    {
        for (int64_t i = 0; i < n; ++i)
        {
            const int64_t m = m0 + i;
            v[i] = (m >= 0 && m < N) ? xr[m] : 0.0;
        }
        return;
    }
    const int T = 2 * half;
    const int64_t b0 = m0 - half + 1;                       // the index tap 0 reads for v[0]
    const int64_t i0 = std::min (n, std::max<int64_t> (0, -b0));
    const int64_t i1 = std::max (i0, std::min (n, N - b0 - T + 1));      // i0 .. i1 - 1: every tap inside x
    auto edge = [&] (int64_t a, int64_t b) noexcept
    {
        for (int64_t i = a; i < b; ++i)
        {
            double acc = 0.0;
            for (int64_t j = std::max<int64_t> (0, -(b0 + i)), j1 = std::min<int64_t> (T, N - b0 - i); j < j1; ++j)
                acc += taps[j] * xr[b0 + i + j];
            v[i] = acc;
        }
    };
    edge (0, i0);
    int64_t i = i0;
    for (; i + 8 <= i1; i += 8)
    {
        const double* p = xr + b0 + i;
        __m128d a0 = _mm_setzero_pd(), a1 = a0, a2 = a0, a3 = a0;
        for (int j = 0; j < T; ++j)
        {
            const __m128d t = _mm_set1_pd (taps[j]);
            a0 = _mm_add_pd (a0, _mm_mul_pd (t, _mm_loadu_pd (p + j)));
            a1 = _mm_add_pd (a1, _mm_mul_pd (t, _mm_loadu_pd (p + j + 2)));
            a2 = _mm_add_pd (a2, _mm_mul_pd (t, _mm_loadu_pd (p + j + 4)));
            a3 = _mm_add_pd (a3, _mm_mul_pd (t, _mm_loadu_pd (p + j + 6)));
        }
        _mm_storeu_pd (v + i, a0);
        _mm_storeu_pd (v + i + 2, a1);
        _mm_storeu_pd (v + i + 4, a2);
        _mm_storeu_pd (v + i + 6, a3);
    }
    edge (i, n);
}

namespace
{
    struct GrainSpan
    {
        int64_t q0 = 0, q1 = -1;    // clamped to the window
    };

    /** q0 = ceil (dst - L), q1 = floor (dst + R), clamped to [o0, o0 + M - 1] as the kernels do. */
    GrainSpan grainSpan (double dst, double L, double R, int64_t o0, int64_t M) noexcept
    {
        GrainSpan s;
        int64_t q0 = numbaInt (std::ceil (dst - L));
        int64_t q1 = numbaInt (std::floor (dst + R));
        if (q0 < o0)
            q0 = o0;
        if (q1 > o0 + M - 1)
            q1 = o0 + M - 1;
        s.q0 = q0;
        s.q1 = q1;
        return s;
    }

    // ---- one grain of _ola over output positions [qa, qb] (inside the grain's own range); w, v: qb - qa + 1 values
    void olaFdGrain (const Channels& x, double* const* y, int C, int64_t o0, double dst, double L, double R, double gg,
                     const double* taps, bool exact, int64_t oi, int half, int64_t qa, int64_t qb, double* w,
                     double* v) noexcept
    {
        const int64_t n = qb - qa + 1;
        for (int64_t i = 0; i < n; ++i)
            w[i] = hannHalf ((double) (qa + i) - dst, L, R) * gg;
        for (int c = 0; c < C; ++c)
        {
            readShifted (x.in[(size_t) c], x.N, qa + oi - x.x0, n, exact, taps, half, v);
            double* yc = y[c] + (qa - o0);
            for (int64_t i = 0; i < n; ++i)
                yc[i] += w[i] * v[i];
        }
    }

    /** int (floor (v)) as an offset between positions, saturated where no sample can be read any more. */
    inline int64_t sourceOffset (double v) noexcept
    {
        return v > -2.0e18 && v < 2.0e18 ? (int64_t) v : -(int64_t) 2000000000000000000;
    }

    // ---- one frame of _ola_lin over [qa, qb]
    void olaLinGrain (const Channels& x, double* const* y, int C, int64_t o0, double src, double dst, double L,
                      double R, int64_t qa, int64_t qb) noexcept
    {
        const int64_t N = x.N;
        const double off = src - dst;
        const double fo = std::floor (off);
        const int64_t oi = numbaInt (fo);
        const double mu = off - fo;
        for (int64_t q = qa; q <= qb; ++q)
        {
            const double d = (double) q - dst;
            const double w = hannHalf (d, L, R);
            if (w == 0.0)
                continue;
            const int64_t m0 = q + oi;
            const int64_t i = q - o0;
            for (int c = 0; c < C; ++c)
            {
                const double* xc = x.in[(size_t) c];
                const double v0 = (m0 >= 0 && m0 < N) ? xc[m0] : 0.0;
                double v;
                if (mu == 0.0)
                {
                    v = v0;
                }
                else
                {
                    const double v1 = (m0 + 1 >= 0 && m0 + 1 < N) ? xc[m0 + 1] : 0.0;
                    v = v0 + mu * (v1 - v0);
                }
                y[c][i] += w * v;
            }
        }
    }

    /** hw of _ola_rate for a read rate r: int (math.ceil (half / fc)), fc = 1 (r <= 1) or 1 / r. The caller has
        refused r = inf (fc 0: the Python's ZeroDivisionError). INT64_MIN where the quotient leaves int64 (numbaInt). */
    inline int64_t rateHalfWidth (double r, int half) noexcept
    {
        const double fc = r <= 1.0 ? 1.0 : 1.0 / r;
        return numbaInt (std::ceil ((double) half / fc));
    }

    // ---- one frame of _ola_rate (si = 0, sf = its source position, gg = 1) or one grain of _ola_formant (source position
    // si + sf, si whole samples as an index into x) over [qa, qb]
    void olaRateGrain (const Channels& x, double* const* y, int C, int64_t o0, int64_t si, double sf, double dst, double L,
                       double R, double r, double gg, const std::vector<double>& table, int Q, int half,
                       double* taps, int64_t qa, int64_t qb) noexcept
    {
        const int64_t N = x.N;
        const int64_t tmax = (int64_t) table.size() - 2;
        const double fc = r <= 1.0 ? 1.0 : 1.0 / r;
        const int64_t hw = rateHalfWidth (r, half);
        if (hw < 0)
            return;         // a width beyond int64: the kernel's tap loop range (m0 - hw + 1, m0 + hw + 1) is empty
        for (int64_t q = qa; q <= qb; ++q)
        {
            const double d = (double) q - dst;
            double w = hannHalf (d, L, R);
            if (w == 0.0)
                continue;
            if (gg != 1.0)
                w = w * gg;                         // _ola_formant: w = w * gg (a gain of 1 changes nothing)
            const double pos = sf + r * d;
            const int64_t m0 = numbaInt (std::floor (pos));
            if (m0 == std::numeric_limits<int64_t>::min())
                continue;   // a position beyond int64: the tap loop's range wraps to an empty one (no taps, ssum 0)
            double ssum = 0.0;
            int64_t nt = 0;
            for (int64_t m = m0 - hw + 1; m < m0 + hw + 1; ++m)
            {
                const double u = std::abs (pos - (double) m) * fc * (double) Q;
                const int64_t k = (int64_t) u;
                double h = 0.0;
                if (k < tmax)
                    h = table[(size_t) k] + (u - (double) k) * (table[(size_t) k + 1] - table[(size_t) k]);
                taps[nt] = h;
                ssum += h;
                ++nt;
            }
            if (ssum == 0.0)
                continue;
            const double wn = w / ssum;
            const int64_t i = q - o0;
            for (int c = 0; c < C; ++c)
            {
                const double* xc = x.in[(size_t) c];
                double acc = 0.0;
                for (int64_t t = 0; t < nt; ++t)
                {
                    const int64_t m = si + m0 - hw + 1 + t;
                    if (m >= 0 && m < N)
                        acc += taps[t] * xc[m];
                }
                y[c][i] += wn * acc;
            }
        }
    }

    // ---- mirrors render._join_power on one block (output positions lo .. hi, y[c][q - lo])
    void joinPower (double* const* y, int C, int64_t lo, int64_t hi, const std::vector<double>& qk,
                    const std::vector<double>& rho) noexcept
    {
        const size_t K = qk.size();
        for (size_t k = std::max<size_t> (1, dsp::searchSortedRight (qk.data(), K, (double) lo)); k < K; ++k)
        {
            const double a = qk[k - 1];
            const double b = qk[k];
            if (a >= (double) hi)
                break;
            if (rho[k] >= 0.999)
                continue;
            for (int64_t q = std::max ((int64_t) a + 1, lo), q1 = std::min ((int64_t) b, hi + 1); q < q1; ++q)
            {
                const double w = 0.5 * (1.0 - std::cos (kPi * ((double) q - a) / (b - a)));
                const double v = 1.0 - w;
                const double g = 1.0 / std::sqrt (v * v + w * w + 2.0 * rho[k] * v * w);
                for (int c = 0; c < C; ++c)
                    y[c][q - lo] *= g;
            }
        }
    }
} // namespace

void olaBlock (const Channels& x, double* const* y, int C, int64_t M, int64_t o0, const double* src, const double* dst,
               const double* lw, const double* rw, const double* gain, int64_t G, int half, double beta, GrainWork& work)
{
    work.taps.resize (std::max (work.taps.size(), (size_t) (2 * half)));
    for (int64_t g = 0; g < G; ++g)
    {
        const GrainSpan s = grainSpan (dst[g], lw[g], rw[g], o0, M);
        if (s.q0 > s.q1)
            continue;
        const double off = src[g] - dst[g];
        const double fo = std::floor (off);
        const double mu = off - fo;
        const bool exact = mu == 0.0;
        if (! exact)
            fdTaps (mu, half, beta, work.taps.data());
        const size_t n = (size_t) (s.q1 - s.q0 + 1);
        if (work.w.size() < n)
            work.w.resize (n);
        if (work.v.size() < n)
            work.v.resize (n);
        olaFdGrain (x, y, C, o0, dst[g], lw[g], rw[g], gain[g], work.taps.data(), exact, sourceOffset (fo), half, s.q0, s.q1,
                    work.w.data(), work.v.data());
    }
}

void olaFormantGrain (const Channels& x, double* const* y, int C, int64_t M, int64_t o0, double src, double dst, double lw,
                      double rw, double rate, double gain, const std::vector<double>& table, int Q, int half,
                      GrainWork& work)
{
    const GrainSpan s = grainSpan (dst, lw, rw, o0, M);
    if (s.q0 > s.q1)
        return;
    const int64_t hw = rateHalfWidth (rate, half);
    if (hw > ((int64_t) 1 << 40))
        throw std::bad_alloc();                 // the Python's MemoryError
    work.taps.resize (std::max (work.taps.size(), (size_t) (2 * std::max<int64_t> (hw, 0) + 2)));
    const double si = std::floor (src);
    olaRateGrain (x, y, C, o0, sourceOffset (si) - x.x0, src - si, dst, lw, rw, rate, gain, table, Q, half,
                  work.taps.data(), s.q0, s.q1);
}

bool olaRun (OlaKind kind, const Channels& x, double* const* y, int numChannels, int64_t M, int64_t o0,
             const Grains& g, int half, double beta, const std::vector<double>* table, int Q,
             const analysis::RunOptions& run, const OlaMix& mix)
{
    const size_t G = g.size();
    // _ola_rate's tap buffer np.zeros (2 * hmax + 2) is made before anything else, whatever the window
    int64_t hmax = 0;
    if (kind == OlaKind::rate)
    {
        for (size_t k = 0; k < G; ++k)
            hmax = std::max (hmax, rateHalfWidth (g.rate[k], half));
        if (hmax > ((int64_t) 1 << 40))
            throw std::bad_alloc();      // the Python's MemoryError
    }
    if (M <= 0 || (G == 0 && ! mix.on))     // a mixed layer without grains is still mixed in (0.0 everywhere)
        return ! run.isCancelled();
    std::vector<GrainSpan> spans (G);
    for (size_t k = 0; k < G; ++k)
        spans[k] = grainSpan (g.dst[k], g.lw[k], g.rw[k], o0, M);

    // fractional-delay taps per grain (_ola computes them once per grain; here once, before the output pass)
    std::vector<double> taps;
    std::vector<uint8_t> exact;
    std::vector<int64_t> oiv;
    if (kind == OlaKind::fd)
    {
        taps.assign (G * (size_t) (2 * half), 0.0);
        exact.assign (G, 0);
        oiv.assign (G, 0);
        const bool ok = analysis::f0detail::parallelFor ((int64_t) G, 256, run.numThreads, run.cancel,
            [&] (int64_t b, int64_t e)
            {
                for (int64_t k = b; k < e; ++k)
                {
                    const double off = g.src[(size_t) k] - g.dst[(size_t) k];
                    const double fo = std::floor (off);
                    oiv[(size_t) k] = sourceOffset (fo);
                    const double mu = off - fo;
                    exact[(size_t) k] = mu == 0.0 ? 1 : 0;
                    if (! exact[(size_t) k] && spans[(size_t) k].q0 <= spans[(size_t) k].q1)
                        fdTaps (mu, half, beta, taps.data() + (size_t) k * (size_t) (2 * half));
                }
            });
        if (! ok)
            return false;
    }

    // output chunks; each chunk lists the grains that reach it, in grain order
    const int64_t CS = 8192;
    const int64_t nChunks = (M + CS - 1) / CS;
    std::vector<std::vector<uint32_t>> lists ((size_t) nChunks);
    for (size_t k = 0; k < G; ++k)
    {
        const GrainSpan& s = spans[k];
        if (s.q0 > s.q1)
            continue;
        const int64_t c0 = (s.q0 - o0) / CS;
        const int64_t c1 = (s.q1 - o0) / CS;
        for (int64_t c = c0; c <= c1; ++c)
            lists[(size_t) c].push_back ((uint32_t) k);
    }
    return analysis::f0detail::parallelFor (nChunks, 1, run.numThreads, run.cancel, [&] (int64_t b, int64_t e)
    {
        std::vector<double> rtaps ((size_t) (2 * hmax + 2), 0.0);
        std::vector<double> gw (kind == OlaKind::fd ? (size_t) CS : 0), gv (gw.size());
        // mix: the chunk's layer in a scratch block (index 0 = output position lo), mixed into y when complete
        std::vector<double> scratch;
        std::vector<double*> sp;
        if (mix.on)
        {
            scratch.resize ((size_t) numChannels * (size_t) CS);
            sp.resize ((size_t) numChannels);
            for (int ch = 0; ch < numChannels; ++ch)
                sp[(size_t) ch] = scratch.data() + (size_t) ch * (size_t) CS;
        }
        for (int64_t c = b; c < e; ++c)
        {
            const int64_t lo = o0 + c * CS;
            const int64_t hi = std::min (o0 + M - 1, lo + CS - 1);
            double* const* out = y;
            int64_t base = o0;                      // the kernels write out[ch][q - base]
            if (mix.on)
            {
                std::fill (scratch.begin(), scratch.end(), 0.0);
                out = sp.data();
                base = lo;
            }
            for (uint32_t k : lists[(size_t) c])
            {
                const GrainSpan& s = spans[k];
                const int64_t qa = std::max (s.q0, lo);
                const int64_t qb = std::min (s.q1, hi);
                if (qa > qb)
                    continue;
                if (kind == OlaKind::fd)
                    olaFdGrain (x, out, numChannels, base, g.dst[k], g.lw[k], g.rw[k], g.gain[k],
                                taps.data() + (size_t) k * (size_t) (2 * half), exact[k] != 0, oiv[k], half, qa, qb,
                                gw.data(), gv.data());
                else if (kind == OlaKind::lin)
                    olaLinGrain (x, out, numChannels, base, g.src[k], g.dst[k], g.lw[k], g.rw[k], qa, qb);
                else
                    olaRateGrain (x, out, numChannels, base, 0, g.src[k], g.dst[k], g.lw[k], g.rw[k], g.rate[k], 1.0,
                                  *table, Q, half, rtaps.data(), qa, qb);
            }
            if (mix.on)
            {
                if (mix.joinRho != nullptr)
                    joinPower (out, numChannels, lo, hi, *mix.joinAt, *mix.joinRho);
                const int64_t len = hi - lo + 1;
                const int64_t i0 = lo - o0;
                for (int ch = 0; ch < numChannels; ++ch)
                {
                    double* yc = y[ch] + i0;
                    const double* lay = sp[(size_t) ch];
                    if (mix.weight != nullptr)
                    {
                        const double* w = mix.weight + i0;
                        for (int64_t i = 0; i < len; ++i)
                            yc[i] = yc[i] + w[i] * lay[i];          // y = V + w_N * N
                    }
                    else
                    {
                        for (int64_t i = 0; i < len; ++i)
                            yc[i] += lay[i];                        // y += LF
                    }
                }
            }
        }
    });
}

//==============================================================================
void lagSums (const double* ref, const double* y, int64_t n, int64_t L, double* num, double* en) noexcept
{
    int64_t l = 0;
    for (; l + 8 <= L; l += 8)
    {
        const double* p = y + l;
        __m128d n0 = _mm_setzero_pd(), n1 = n0, n2 = n0, n3 = n0, e0 = n0, e1 = n0, e2 = n0, e3 = n0;
        for (int64_t m = 0; m < n; ++m)
        {
            const __m128d r = _mm_set1_pd (ref[m]);
            const __m128d a = _mm_loadu_pd (p + m);
            const __m128d b = _mm_loadu_pd (p + m + 2);
            const __m128d c = _mm_loadu_pd (p + m + 4);
            const __m128d d = _mm_loadu_pd (p + m + 6);
            n0 = _mm_add_pd (n0, _mm_mul_pd (r, a));
            n1 = _mm_add_pd (n1, _mm_mul_pd (r, b));
            n2 = _mm_add_pd (n2, _mm_mul_pd (r, c));
            n3 = _mm_add_pd (n3, _mm_mul_pd (r, d));
            e0 = _mm_add_pd (e0, _mm_mul_pd (a, a));
            e1 = _mm_add_pd (e1, _mm_mul_pd (b, b));
            e2 = _mm_add_pd (e2, _mm_mul_pd (c, c));
            e3 = _mm_add_pd (e3, _mm_mul_pd (d, d));
        }
        _mm_storeu_pd (num + l, n0);
        _mm_storeu_pd (num + l + 2, n1);
        _mm_storeu_pd (num + l + 4, n2);
        _mm_storeu_pd (num + l + 6, n3);
        _mm_storeu_pd (en + l, e0);
        _mm_storeu_pd (en + l + 2, e1);
        _mm_storeu_pd (en + l + 4, e2);
        _mm_storeu_pd (en + l + 6, e3);
    }
    for (; l < L; ++l)
    {
        double nn = 0.0;
        double ee = 0.0;
        for (int64_t m = 0; m < n; ++m)
        {
            const double v = y[l + m];
            nn += ref[m] * v;
            ee += v * v;
        }
        num[l] = nn;
        en[l] = ee;
    }
}

//==============================================================================
// mirrors render._splice_positions
std::vector<double> splicePositions (const double* xm, int64_t N, const std::vector<double>& nNom,
                                     const std::vector<double>& rate, const std::vector<double>& hop, double pFirst,
                                     int64_t D, double tol, double shift)
{
    const int64_t J = (int64_t) nNom.size();
    std::vector<double> p = nNom;
    if (J == 0)
        return p;
    p[0] = pFirst;
    const int64_t nc = 2 * D + 1;
    std::vector<double> r ((size_t) nc), num ((size_t) nc), en ((size_t) nc);
    for (int64_t j = 1; j < J; ++j)
    {
        // a length beyond int64 (rates near the top of the double range) is INT64_MIN in the kernel: L < 2
        const int64_t L = numbaInt (std::floor (0.5 * (rate[(size_t) j - 1] + rate[(size_t) j]) * hop[(size_t) j] + 0.5));
        const double pf = std::floor (p[(size_t) j - 1] + 0.5);
        const int64_t pp = numbaInt (pf);
        const double frPrev = p[(size_t) j - 1] - (double) pp;
        const int64_t c0 = numbaInt (std::floor (nNom[(size_t) j] + 0.5));
        if (L < 2 || pp < 0 || L > N - pp)       // pp + L > N, written without the overflow
            continue;
        if (c0 == std::numeric_limits<int64_t>::min())
            continue;                            // a nominal position beyond int64: no candidate lies inside x
        double eRef = 0.0;
        for (int64_t m = 0; m < L; ++m)
            eRef += xm[pp + m] * xm[pp + m];
        if (eRef <= 1e-24)
            continue;
        std::fill (r.begin(), r.end(), -2.0);
        const int64_t c1 = std::max (c0 - D, L), c2 = std::min (c0 + D, N);     // c - L >= 0 and c <= N
        if (c1 <= c2)
        {
            lagSums (xm + pp, xm + (c1 - L), L, c2 - c1 + 1, num.data(), en.data());
            for (int64_t c = c1; c <= c2; ++c)
            {
                const double ec = en[(size_t) (c - c1)];
                if (ec > 1e-24)
                    r[(size_t) (c - c0 + D)] = num[(size_t) (c - c1)] / std::sqrt (eRef * ec);
            }
        }
        double best = -2.0;
        for (int64_t k = 0; k < nc; ++k)
            if (r[(size_t) k] > best)
                best = r[(size_t) k];
        if (best <= -2.0)
            continue;
        int64_t pick = -1;
        int64_t pdist = (int64_t) 1 << 30;
        for (int64_t k = 0; k < nc; ++k)
        {
            if (r[(size_t) k] < best - tol)
                continue;
            const double left = k > 0 ? r[(size_t) k - 1] : -2.0;
            const double right = k < nc - 1 ? r[(size_t) k + 1] : -2.0;
            if (r[(size_t) k] >= left && r[(size_t) k] >= right)
            {
                const int64_t dist = std::llabs (k - D);
                if (dist < pdist)
                {
                    pdist = dist;
                    pick = k;
                }
            }
        }
        if (pick < 0)
            continue;
        double frac = 0.0;
        if (0 < pick && pick < nc - 1 && r[(size_t) pick - 1] > -2.0 && r[(size_t) pick + 1] > -2.0)
        {
            const double den = r[(size_t) pick - 1] - 2.0 * r[(size_t) pick] + r[(size_t) pick + 1];
            if (den < 0.0)
            {
                frac = 0.5 * (r[(size_t) pick - 1] - r[(size_t) pick + 1]) / den;
                frac = std::min (std::max (frac, -0.5), 0.5);
            }
        }
        p[(size_t) j] = (((double) (c0 - D + pick) + shift) + frac + frPrev) - shift;
        (void) pf;
    }
    return p;
}

//==============================================================================
// mirrors render._select_grains
std::vector<int64_t> selectGrains (const std::vector<double>& want, const std::vector<uint8_t>& prot, double hyst,
                                   int64_t K, int64_t rampN)
{
    const int64_t J = (int64_t) want.size();
    std::vector<int64_t> idx ((size_t) J, 0);
    if (J == 0)
        return idx;
    int64_t iPrev = (int64_t) std::floor (want[0] + 0.5);
    if (iPrev < 0)
        iPrev = 0;
    if (iPrev > K)
        iPrev = K;
    idx[0] = iPrev;
    for (int64_t j = 1; j < J; ++j)
    {
        double f;
        if (rampN > 0)
            f = std::min (std::min (1.0, (double) j / (double) rampN), (double) (J - 1 - j) / (double) rampN);
        else
            f = 1.0;
        const double thr = 0.5 + hyst * f;
        int64_t i = iPrev + 1;
        const double e = want[(size_t) j] - (double) i;
        if (e > thr)
        {
            i = (int64_t) std::floor (want[(size_t) j] + 0.5);
        }
        else if (e < -thr)
        {
            i = (int64_t) std::floor (want[(size_t) j] + 0.5);
            if (i < iPrev)
                i = iPrev;
        }
        if (i > K)
            i = K;
        if (i == iPrev && prot[(size_t) iPrev] && iPrev < K)
            i = iPrev + 1;
        if (i > iPrev + 1)
        {
            for (int64_t k = iPrev + 1; k < i; ++k)
            {
                if (prot[(size_t) k])
                {
                    i = iPrev + 1;
                    break;
                }
            }
        }
        idx[(size_t) j] = i;
        iPrev = i;
    }
    return idx;
}

//==============================================================================
// mirrors render._window_power
void windowPower (const double* xm, int64_t N, int64_t a, int64_t n, double& e, double& d) noexcept
{
    e = 0.0;
    d = 0.0;
    for (int64_t m = std::max<int64_t> (1, a), m1 = std::min (N, a + n); m < m1; ++m)
    {
        const double v = xm[m];
        const double w = v - xm[m - 1];
        e += v * v;
        d += w * w;
    }
}

namespace
{
    // The three functions below take indices into xm (the Python's positions, whose x starts at 0).

    // mirrors render._similarity
    double similarity (const double* xm, int64_t N, int64_t pp, int64_t H, int64_t c) noexcept
    {
        if (c - H < 0 || c > N)
            return -2.0;
        double num = 0.0;
        double ea = 0.0;
        double eb = 0.0;
        for (int64_t m = 0; m < H; ++m)
        {
            const double a = xm[pp + m];
            const double b = xm[c - H + m];
            num += a * b;
            ea += a * a;
            eb += b * b;
        }
        if (ea <= 1e-24 || eb <= 1e-24)
            return -2.0;
        return num / std::sqrt (ea * eb);
    }

    struct LagWork
    {
        std::vector<double> num, en;
    };

    // mirrors render._best_continuation (the similarities of all candidates at once)
    int64_t bestContinuation (const double* xm, int64_t N, int64_t pp, int64_t H, int64_t c0, int64_t D, LagWork& work)
    {
        const int64_t c1 = std::max (c0 - D, H), c2 = std::min (c0 + D, N);     // c - H >= 0 and c <= N
        if (c2 < c1)
            return -1;
        double ea = 0.0;
        for (int64_t m = 0; m < H; ++m)
            ea += xm[pp + m] * xm[pp + m];
        if (ea <= 1e-24)
            return -1;
        const size_t L = (size_t) (c2 - c1 + 1);
        if (work.num.size() < L)
        {
            work.num.resize (L);
            work.en.resize (L);
        }
        lagSums (xm + pp, xm + (c1 - H), H, (int64_t) L, work.num.data(), work.en.data());
        double best = -2.0;
        int64_t bestC = -1;
        for (size_t l = 0; l < L; ++l)
        {
            if (work.en[l] <= 1e-24)
                continue;
            const double r = work.num[l] / std::sqrt (ea * work.en[l]);
            const int64_t c = c1 + (int64_t) l;
            if (r > best + 1e-12 || (std::abs (r - best) <= 1e-12 && std::llabs (c - c0) < std::llabs (bestC - c0)))
            {
                best = r;
                bestC = c;
            }
        }
        return bestC;
    }

    // mirrors render._steady_reach
    double steadyReach (const double* xm, int64_t N, int64_t c, int64_t B, int side, double reach, double tol) noexcept
    {
        if (B < 1)
            return 0.0;                 // a sample rate below 100 Hz (the Python's loop would not end)
        double e0, d0;
        windowPower (xm, N, c - B, 2 * B, e0, d0);
        int64_t j = 1;
        while ((double) (j * B) < reach + (double) B)
        {
            double e, d;
            windowPower (xm, N, side > 0 ? c + (j - 1) * B : c - (j + 1) * B, 2 * B, e, d);
            if (e > tol * e0 || e * tol < e0 || d > tol * d0 || d * tol < d0)
                break;
            ++j;
        }
        return pyMin (reach, (double) ((j - 1) * B));
    }
} // namespace

// mirrors render._wsola_positions
bool wsolaPositions (const double* xm, int64_t x0, int64_t N, const std::vector<double>& pNom,
                     const std::vector<uint8_t>& searchable, const std::vector<uint8_t>& slow,
                     const std::vector<int64_t>& hop, const WsolaRule& rule, std::vector<double>& out,
                     std::vector<double>& rho, const analysis::RunOptions& run)
{
    const int64_t K = (int64_t) pNom.size();
    out = pNom;
    rho.assign ((size_t) K, 1.0);
    // the index into xm where frame k reads on after frame k - 1, or -1 where the kernel leaves frame k as it is
    auto natural = [&] (int64_t k) noexcept
    {
        const int64_t H = hop[(size_t) k];
        const int64_t pp = (int64_t) std::floor (out[(size_t) k - 1] + 0.5) - x0;
        return H < 1 || pp < 0 || pp + H > N ? (int64_t) -1 : pp;
    };
    // the chain starts anew at every frame that is not searched (its position is p_nom, whatever came before)
    std::vector<int64_t> starts;
    starts.push_back (0);
    for (int64_t k = 1; k < K; ++k)
        if (searchable[(size_t) k] != 1)
            starts.push_back (k);
    starts.push_back (K);
    // a segment that was not searched (cancelled, or a worker out of memory) would keep its nominal positions: the caller
    // must not go on with them
    const bool ok = analysis::f0detail::parallelFor ((int64_t) starts.size() - 1, 4, run.numThreads, run.cancel,
                                                     [&] (int64_t b, int64_t e)
    {
        LagWork work;
        for (int64_t k = std::max<int64_t> (1, starts[(size_t) b]); k < starts[(size_t) e]; ++k)
        {
            if (searchable[(size_t) k] != 1)
                continue;
            const int64_t pp = natural (k);
            if (pp < 0)
                continue;
            const int64_t H = hop[(size_t) k];
            const double nom = pNom[(size_t) k];
            const double nat = out[(size_t) k - 1] + (double) H;
            const int64_t c0 = (int64_t) std::floor (nom + 0.5) - x0;
            const bool sl = slow[(size_t) k] == 1;
            double back = 0.0, ahead = 0.0;
            if (sl)
            {
                back = steadyReach (xm, N, c0, rule.B, -1, rule.dSlow, rule.tol);
                ahead = steadyReach (xm, N, c0, rule.B, 1, rule.dSlow, rule.tol);
            }
            if (sl && nom - pyMax (back, (double) rule.D) <= nat && nat <= nom + ahead)
            {
                out[(size_t) k] = nat;
                continue;
            }
            const int64_t c = sl && nat > nom && back > (double) rule.D
                ? bestContinuation (xm, N, pp, H, (int64_t) std::floor (nom - back + 0.5) - x0, rule.sSlow, work)
                : bestContinuation (xm, N, pp, H, c0, rule.D, work);
            if (c >= 0)
                out[(size_t) k] = (double) (c + x0);
        }
    });
    if (! ok)
        return false;
    // rho reads the final positions of both frames of a join
    return analysis::f0detail::parallelFor (K, 256, run.numThreads, run.cancel, [&] (int64_t b, int64_t e)
    {
        for (int64_t k = std::max<int64_t> (1, b); k < e; ++k)
        {
            const int64_t pp = natural (k);
            if (pp < 0)
                continue;
            const int64_t H = hop[(size_t) k];
            if (std::abs (out[(size_t) k] - out[(size_t) k - 1] - (double) H) > 1e-6)
            {
                const double r = similarity (xm, N, pp, H, (int64_t) std::floor (out[(size_t) k] + 0.5) - x0);
                rho[(size_t) k] = r == -2.0 ? 1.0 : pyMin (1.0, pyMax (0.0, r));
            }
        }
    });
}

//==============================================================================
// mirrors render._thomas
std::vector<double> thomas (const std::vector<double>& a, const std::vector<double>& b, const std::vector<double>& c,
                            const std::vector<double>& d)
{
    const size_t n = b.size();
    std::vector<double> cp (n, 0.0), dp (n, 0.0), xs (n, 0.0);
    if (n == 0)
        return xs;
    cp[0] = c[0] / b[0];
    dp[0] = d[0] / b[0];
    for (size_t i = 1; i < n; ++i)
    {
        const double m = b[i] - a[i] * cp[i - 1];
        cp[i] = i < n - 1 ? c[i] / m : 0.0;
        dp[i] = (d[i] - a[i] * dp[i - 1]) / m;
    }
    xs[n - 1] = dp[n - 1];
    for (size_t i = n - 1; i-- > 0;)
        xs[i] = dp[i] - cp[i] * xs[i + 1];
    return xs;
}

//==============================================================================
// mirrors render._ncc_lags
void nccLags (const double* xm, int64_t N, int64_t m0, int64_t h, int64_t lagLo, int64_t lagHi, double* r) noexcept
{
    const int64_t nl = lagHi - lagLo + 1;
    for (int64_t i = 0; i < nl; ++i)
        r[i] = -2.0;
    if (m0 - h < 0 || m0 + h > N)
        return;
    double ea = 0.0;
    for (int64_t m = -h; m < h; ++m)
        ea += xm[m0 + m] * xm[m0 + m];
    for (int64_t li = 0; li < nl; ++li)
    {
        const int64_t lag = lagLo + li;
        if (m0 + lag - h < 0 || m0 + lag + h > N)
            continue;
        double num = 0.0;
        double eb = 0.0;
        for (int64_t m = -h; m < h; ++m)
        {
            const double v = xm[m0 + lag + m];
            num += xm[m0 + m] * v;
            eb += v * v;
        }
        if (ea > 0.0 && eb > 0.0)
            r[li] = num / std::sqrt (ea * eb);
    }
}

// mirrors render._pulse_before (32 lags at once)
bool pulseBefore (const double* xm, int64_t N, int64_t c, double P, double rMin) noexcept
{
    const int64_t w = std::max<int64_t> (8, rhu (0.6 * P));
    const int64_t lo = std::max<int64_t> (1, rhu (0.75 * P)), hi = rhu (1.3 * P);
    if (c - w - hi < 0 || c + w > N)
        return false;
    double ea = 0.0;
    for (int64_t i = c - w; i < c + w; ++i)
        ea += xm[i] * xm[i];
    constexpr int64_t kLags = 32;
    double num[kLags], en[kLags];
    for (int64_t lag = lo; lag <= hi; lag += kLags)
    {
        const int64_t L = std::min (kLags, hi - lag + 1);
        lagSums (xm + (c - w), xm + (c - w - (lag + L - 1)), 2 * w, L, num, en);
        for (int64_t l = 0; l < L; ++l)
            if (num[l] > 0.0 && num[l] * num[l] >= rMin * rMin * ea * en[l] && en[l] >= 0.0631 * ea)
                return true;
    }
    return false;
}

// mirrors render._ncc_peak
double nccPeak (const double* xm, int64_t N, int64_t m0, int64_t h, double lag) noexcept
{
    int64_t lo = (int64_t) std::floor (lag) - 1;
    const int64_t hi = (int64_t) std::ceil (lag) + 1;
    if (lo < 1)
        lo = 1;
    if (hi < lo)
        return -2.0;
    double r[8];
    double* rp = r;
    std::vector<double> big;
    const int64_t nl = hi - lo + 1;
    if (nl > 8)
    {
        big.resize ((size_t) nl);   // cannot happen for finite lags (at most 4 lags); kept for safety
        rp = big.data();
    }
    nccLags (xm, N, m0, h, lo, hi, rp);
    int64_t k = 0;
    for (int64_t i = 1; i < nl; ++i)
        if (rp[i] > rp[k])
            k = i;
    double best = rp[k];
    if (best <= -2.0)
        return -2.0;
    if (0 < k && k < nl - 1 && rp[k - 1] > -2.0 && rp[k + 1] > -2.0)
    {
        const double den = rp[k - 1] - 2.0 * rp[k] + rp[k + 1];
        if (den < 0.0)
        {
            double fr = 0.5 * (rp[k - 1] - rp[k + 1]) / den;
            if (fr > 0.5)
                fr = 0.5;
            if (fr < -0.5)
                fr = -0.5;
            best = rp[k] - 0.25 * (rp[k - 1] - rp[k + 1]) * fr;
        }
    }
    return 1.0 < best ? 1.0 : best;      // Python min (best, 1.0)
}

// mirrors render._mark_periodicity
void markPeriodicity (const double* xm, int64_t N, const double* a, int64_t n, std::vector<double>& r1,
                      std::vector<double>& r2, std::vector<double>& rh)
{
    r1.assign ((size_t) std::max<int64_t> (n, 0), kNaN);
    r2.assign ((size_t) std::max<int64_t> (n, 0), kNaN);
    rh.assign ((size_t) std::max<int64_t> (n, 0), kNaN);
    for (int64_t i = 0; i < n - 2; ++i)
    {
        const double d1 = a[i + 1] - a[i];
        const double d2 = a[i + 2] - a[i];
        const int64_t h = (int64_t) std::floor (0.5 * d2 + 0.5);
        if (h < 2)
            continue;
        const int64_t m0 = (int64_t) std::floor (a[i] + 0.5);
        const double v1 = nccPeak (xm, N, m0, h, d1);
        const double v2 = nccPeak (xm, N, m0, h, d2);
        const double vh = nccPeak (xm, N, m0, h, 0.5 * d1);
        if (v1 > -2.0 && v2 > -2.0)
        {
            r1[(size_t) i] = v1;
            r2[(size_t) i] = v2;
            if (vh > -2.0)
                rh[(size_t) i] = vh;
        }
    }
}

// mirrors render._refine_span
void refineSpan (const double* xm, int64_t N, const double* m, int64_t n, double reg, double maxDev, double* out,
                 double shift)
{
    const int64_t K = n - 1;
    std::vector<double> r ((size_t) std::max<int64_t> (K, 0), 0.0), conf ((size_t) std::max<int64_t> (K, 0), 0.0);
    double cc[5];
    for (int64_t i = 0; i < K; ++i)
    {
        const int64_t mi = (int64_t) std::floor (m[i]);
        const int64_t d = (int64_t) std::floor (m[i + 1]) - mi;
        const int64_t h = std::max<int64_t> (2, (int64_t) std::floor (0.5 * (double) d + 0.5));
        nccLags (xm, N, mi, h, d - 2, d + 2, cc);
        int k = 0;
        for (int li = 1; li < 5; ++li)
            if (cc[li] > cc[k])
                k = li;
        if (k == 0 || k == 4 || cc[k] < 0.5)
            continue;
        const double den = cc[k - 1] - 2.0 * cc[k] + cc[k + 1];
        double frac = den == 0.0 ? 0.0 : 0.5 * (cc[k - 1] - cc[k + 1]) / den;
        frac = std::min (std::max (frac, -0.5), 0.5);
        r[(size_t) i] = ((double) (d - 2 + k) + frac) - (double) d;
        conf[(size_t) i] = cc[k] * cc[k];
    }
    std::vector<double> A ((size_t) n, 0.0), B ((size_t) n, reg), Cc ((size_t) n, 0.0), rhs ((size_t) n, 0.0);
    for (int64_t i = 0; i < K; ++i)
    {
        const double ci = conf[(size_t) i];
        B[(size_t) i] += ci;
        B[(size_t) i + 1] += ci;
        Cc[(size_t) i] -= ci;
        A[(size_t) i + 1] -= ci;
        rhs[(size_t) i] -= ci * r[(size_t) i];
        rhs[(size_t) i + 1] += ci * r[(size_t) i];
    }
    const std::vector<double> delta = thomas (A, B, Cc, rhs);
    for (int64_t i = 0; i < n; ++i)
        out[i] = (m[i] + shift) + std::min (std::max (delta[(size_t) i], -maxDev), maxDev);
}

} // namespace nazori::render::detail
