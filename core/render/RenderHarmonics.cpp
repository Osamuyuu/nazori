// The harmonics of a voiced span (render.py: _harm_line, _harm_analyse, _harm_delay, _harm_arcs, _harm_wanted, _harm_add,
// _harm_model; see RenderInternal.h). The loops over samples and harmonics are nested so that the SSE2 pairs
// (dsp/Simd2.h) hold two harmonics or two samples; every sum still gets its terms in the Python's order. a - b is written
// a + (-b) there: the same value, bit for bit.
#include "RenderInternal.h"
#include "../dsp/Simd2.h"

#include <algorithm>
#include <cmath>

namespace nazori::render::detail
{

namespace
{
    constexpr int kHarmRing = 5;                    // HARM_RING: marks held while averaging, 2 kHarmAvgMax + 1
    constexpr int kHarmAvgMax = 2;                  // HARM_AVG_MAX: most marks averaged on each side

    /** Work arrays of _harm_line. The phasor arrays hold a multiple of 6 harmonics. */
    struct LineWork
    {
        std::vector<double> er, ei, sr, si, ns, z;
    };

    /** Six harmonics of one channel: hr += z[t] er, hi += z[t] ei over the T samples of a half, the phasors er + i ei turned
        by sr + i si from sample to sample (ns = -si). */
    void lineOne (const double* z, int64_t T, const double* er, const double* ei, const double* sr, const double* si,
                  const double* ns, double* hr, double* hi) noexcept
    {
        __m128d r0 = _mm_loadu_pd (er), r1 = _mm_loadu_pd (er + 2), r2 = _mm_loadu_pd (er + 4);
        __m128d i0 = _mm_loadu_pd (ei), i1 = _mm_loadu_pd (ei + 2), i2 = _mm_loadu_pd (ei + 4);
        const __m128d c0 = _mm_loadu_pd (sr), c1 = _mm_loadu_pd (sr + 2), c2 = _mm_loadu_pd (sr + 4);
        const __m128d s0 = _mm_loadu_pd (si), s1 = _mm_loadu_pd (si + 2), s2 = _mm_loadu_pd (si + 4);
        const __m128d n0 = _mm_loadu_pd (ns), n1 = _mm_loadu_pd (ns + 2), n2 = _mm_loadu_pd (ns + 4);
        __m128d a0 = _mm_loadu_pd (hr), a1 = _mm_loadu_pd (hr + 2), a2 = _mm_loadu_pd (hr + 4);
        __m128d b0 = _mm_loadu_pd (hi), b1 = _mm_loadu_pd (hi + 2), b2 = _mm_loadu_pd (hi + 4);
        for (int64_t t = 0; t < T; ++t)
        {
            const __m128d x = _mm_set1_pd (z[t]);
            a0 = _mm_add_pd (a0, _mm_mul_pd (x, r0));
            b0 = _mm_add_pd (b0, _mm_mul_pd (x, i0));
            const __m128d e0 = _mm_add_pd (_mm_mul_pd (r0, c0), _mm_mul_pd (i0, n0));
            i0 = _mm_add_pd (_mm_mul_pd (r0, s0), _mm_mul_pd (i0, c0));
            r0 = e0;
            a1 = _mm_add_pd (a1, _mm_mul_pd (x, r1));
            b1 = _mm_add_pd (b1, _mm_mul_pd (x, i1));
            const __m128d e1 = _mm_add_pd (_mm_mul_pd (r1, c1), _mm_mul_pd (i1, n1));
            i1 = _mm_add_pd (_mm_mul_pd (r1, s1), _mm_mul_pd (i1, c1));
            r1 = e1;
            a2 = _mm_add_pd (a2, _mm_mul_pd (x, r2));
            b2 = _mm_add_pd (b2, _mm_mul_pd (x, i2));
            const __m128d e2 = _mm_add_pd (_mm_mul_pd (r2, c2), _mm_mul_pd (i2, n2));
            i2 = _mm_add_pd (_mm_mul_pd (r2, s2), _mm_mul_pd (i2, c2));
            r2 = e2;
        }
        _mm_storeu_pd (hr, a0);
        _mm_storeu_pd (hr + 2, a1);
        _mm_storeu_pd (hr + 4, a2);
        _mm_storeu_pd (hi, b0);
        _mm_storeu_pd (hi + 2, b1);
        _mm_storeu_pd (hi + 4, b2);
    }

    /** lineOne for two channels, two harmonics at once. */
    void lineTwo (const double* za, const double* zb, int64_t T, const double* er, const double* ei, const double* sr,
                  const double* si, const double* ns, double* hra, double* hia, double* hrb, double* hib) noexcept
    {
        __m128d r0 = _mm_loadu_pd (er), i0 = _mm_loadu_pd (ei);
        const __m128d c0 = _mm_loadu_pd (sr), s0 = _mm_loadu_pd (si), n0 = _mm_loadu_pd (ns);
        __m128d r1 = _mm_loadu_pd (er + 2), i1 = _mm_loadu_pd (ei + 2);
        const __m128d c1 = _mm_loadu_pd (sr + 2), s1 = _mm_loadu_pd (si + 2), n1 = _mm_loadu_pd (ns + 2);
        __m128d a0 = _mm_loadu_pd (hra), b0 = _mm_loadu_pd (hia), c = _mm_loadu_pd (hrb), d = _mm_loadu_pd (hib);
        __m128d a1 = _mm_loadu_pd (hra + 2), b1 = _mm_loadu_pd (hia + 2), e = _mm_loadu_pd (hrb + 2),
                f = _mm_loadu_pd (hib + 2);
        for (int64_t t = 0; t < T; ++t)
        {
            const __m128d x = _mm_set1_pd (za[t]);
            const __m128d y = _mm_set1_pd (zb[t]);
            a0 = _mm_add_pd (a0, _mm_mul_pd (x, r0));
            b0 = _mm_add_pd (b0, _mm_mul_pd (x, i0));
            c = _mm_add_pd (c, _mm_mul_pd (y, r0));
            d = _mm_add_pd (d, _mm_mul_pd (y, i0));
            const __m128d e0 = _mm_add_pd (_mm_mul_pd (r0, c0), _mm_mul_pd (i0, n0));
            i0 = _mm_add_pd (_mm_mul_pd (r0, s0), _mm_mul_pd (i0, c0));
            r0 = e0;
            a1 = _mm_add_pd (a1, _mm_mul_pd (x, r1));
            b1 = _mm_add_pd (b1, _mm_mul_pd (x, i1));
            e = _mm_add_pd (e, _mm_mul_pd (y, r1));
            f = _mm_add_pd (f, _mm_mul_pd (y, i1));
            const __m128d e1 = _mm_add_pd (_mm_mul_pd (r1, c1), _mm_mul_pd (i1, n1));
            i1 = _mm_add_pd (_mm_mul_pd (r1, s1), _mm_mul_pd (i1, c1));
            r1 = e1;
        }
        _mm_storeu_pd (hra, a0);
        _mm_storeu_pd (hra + 2, a1);
        _mm_storeu_pd (hia, b0);
        _mm_storeu_pd (hia + 2, b1);
        _mm_storeu_pd (hrb, c);
        _mm_storeu_pd (hrb + 2, e);
        _mm_storeu_pd (hib, d);
        _mm_storeu_pd (hib + 2, f);
    }

    /** render._harm_line: Hr, Hi [c * stride + n] for the harmonics n = 0 .. K - 1 (0-based), 0 beyond them (stride: a
        multiple of 12, at least K). */
    void harmLine (const Channels& x, double a, double L, double R, int64_t K, int64_t stride, double* Hr, double* Hi,
                   LineWork& w)
    {
        const int C = (int) x.in.size();
        std::fill (Hr, Hr + C * stride, 0.0);
        std::fill (Hi, Hi + C * stride, 0.0);
        const int64_t KP = (K + 11) / 12 * 12;              // whole blocks of 6 (one channel) and 4 (two channels)
        for (std::vector<double>* v : { &w.er, &w.ei, &w.sr, &w.si, &w.ns })
            if ((int64_t) v->size() < std::max<int64_t> (KP, 1))
                v->resize ((size_t) std::max<int64_t> (KP, 1));
        double sw = 0.0;
        const int64_t mid = (int64_t) std::ceil (a);
        for (int side = 0; side < 2; ++side)
        {
            const double P = side == 0 ? L : R;
            const int64_t t0 = side == 0 ? (int64_t) std::ceil (a - L) : mid;
            const int64_t t1 = side == 0 ? mid - 1 : (int64_t) std::floor (a + R);
            if (t1 < t0)
                continue;
            const double b = 2.0 * kPi * ((double) t0 - a) / P;
            const double d = 2.0 * kPi / P;
            const double br = std::cos (b), bi = -std::sin (b);
            const double dr = std::cos (d), di = -std::sin (d);
            w.er[0] = br;
            w.ei[0] = bi;
            w.sr[0] = dr;
            w.si[0] = di;
            for (int64_t n = 1; n < KP; ++n)
            {
                w.er[(size_t) n] = w.er[(size_t) n - 1] * br - w.ei[(size_t) n - 1] * bi;
                w.ei[(size_t) n] = w.er[(size_t) n - 1] * bi + w.ei[(size_t) n - 1] * br;
                w.sr[(size_t) n] = w.sr[(size_t) n - 1] * dr - w.si[(size_t) n - 1] * di;
                w.si[(size_t) n] = w.sr[(size_t) n - 1] * di + w.si[(size_t) n - 1] * dr;
            }
            for (int64_t n = 0; n < KP; ++n)
                w.ns[(size_t) n] = -w.si[(size_t) n];
            // the windowed samples of the half per channel (0 outside x, where the Python adds nothing)
            const int64_t T = t1 - t0 + 1;
            if ((int64_t) w.z.size() < C * T)
                w.z.resize ((size_t) (C * T));
            for (int64_t t = 0; t < T; ++t)
            {
                const double win = 0.5 * (1.0 + std::cos (kPi * ((double) (t0 + t) - a) / P));
                sw += win;
                const int64_t i = t0 + t - x.x0;
                const bool inside = i >= 0 && i < x.N;
                for (int c = 0; c < C; ++c)
                    w.z[(size_t) (c * T + t)] = inside ? win * x.in[(size_t) c][i] : 0.0;
            }
            int c = 0;
            for (; c + 2 <= C; c += 2)
                for (int64_t n = 0; n < KP; n += 4)
                    lineTwo (w.z.data() + c * T, w.z.data() + (c + 1) * T, T, w.er.data() + n, w.ei.data() + n,
                             w.sr.data() + n, w.si.data() + n, w.ns.data() + n, Hr + c * stride + n, Hi + c * stride + n,
                             Hr + (c + 1) * stride + n, Hi + (c + 1) * stride + n);
            for (; c < C; ++c)
                for (int64_t n = 0; n < KP; n += 6)
                    lineOne (w.z.data() + c * T, T, w.er.data() + n, w.ei.data() + n, w.sr.data() + n, w.si.data() + n,
                             w.ns.data() + n, Hr + c * stride + n, Hi + c * stride + n);
        }
        for (int c = 0; c < C; ++c)
        {
            if (sw > 0.0)
                for (int64_t n = 0; n < K; ++n)
                {
                    Hr[c * stride + n] *= 2.0 / sw;
                    Hi[c * stride + n] *= 2.0 / sw;
                }
            std::fill (Hr + c * stride + std::max<int64_t> (K, 0), Hr + c * stride + std::max (K, KP), 0.0);    // the harmonics that filled up the blocks
            std::fill (Hi + c * stride + std::max<int64_t> (K, 0), Hi + c * stride + std::max (K, KP), 0.0);
        }
    }
} // namespace

//==============================================================================
// mirrors render._harm_model up to the call of _harm_analyse
bool harmStart (const VoicedSpan& v, int C, double sr, const RenderOptions& o, Harmonics& hm, HarmMarks& mk)
{
    const std::vector<double>& a = v.a;
    const size_t nm = a.size();
    hm = Harmonics();
    mk = HarmMarks();
    mk.PL.resize (nm);
    mk.PR.resize (nm);
    for (size_t i = 0; i < nm; ++i)
    {
        mk.PL[i] = i == 0 ? a[1] - a[0] : a[i] - a[i - 1];
        mk.PR[i] = i + 1 < nm ? a[i + 1] - a[i] : a[nm - 1] - a[nm - 2];
    }
    std::vector<int64_t> K (nm), off (nm + 1, 0);
    int64_t KM = 0;
    for (size_t i = 0; i < nm; ++i)
    {
        const double P = 0.5 * (mk.PL[i] + mk.PR[i]);
        K[i] = std::max<int64_t> (0, std::min (numbaInt (o.harmFmaxHz / sr * P) + 2, numbaInt (0.48 * P)));
        off[i + 1] = off[i] + K[i];
        KM = std::max (KM, K[i]);
    }
    if (KM < 2)
        return false;
    mk.use.resize (nm);
    mk.m.resize (nm);
    mk.nHf.resize (nm);
    mk.cr.assign (nm, 0.0);
    mk.ci.assign (nm, 0.0);
    for (size_t i = 0; i < nm; ++i)
    {
        const double P = 0.5 * (mk.PL[i] + mk.PR[i]);
        mk.use[i] = std::max (mk.PL[i], mk.PR[i]) < 1.2 * std::min (mk.PL[i], mk.PR[i]) ? 1 : 0;
        mk.m[i] = (int64_t) std::min (std::max (rhuD (o.harmAvgS * sr / P), 1.0), (double) kHarmAvgMax);
        mk.nHf[i] = std::max<int64_t> (0, numbaInt (std::ceil (o.hfSplitHz / sr * P)) - 1);
    }
    const size_t J = v.s.size();
    for (int side = 0; side < 2; ++side)
        for (size_t j = 0; j < J; ++j)
        {
            const double S = side == 0 ? (j == 0 ? v.s[1] - v.s[0] : v.s[j] - v.s[j - 1])
                                       : (j + 1 < J ? v.s[j + 1] - v.s[j] : v.s[J - 1] - v.s[J - 2]);
            const size_t i = (size_t) v.idx[j];
            const double q = S * v.ratio[j] / (side == 0 ? mk.PL[i] : mk.PR[i]);
            if (q >= 1.2 || q <= 1.0 / 1.2)
                mk.use[i] = 0;
        }
    for (int64_t i = 0; i <= v.idx[0]; ++i)
        mk.use[(size_t) i] = 0;
    for (size_t i = (size_t) v.idx[J - 1]; i < nm; ++i)
        mk.use[i] = 0;
    const size_t total = (size_t) off[nm];
    hm.rot.assign (nm, 0.0);
    hm.noise.assign (nm, 0.0);
    hm.gate.assign (total, 0.0);
    hm.lev.assign (total, 0.0);
    hm.arc.assign (total, 0.0);
    zeros (hm.Hr, C, (int64_t) total);
    zeros (hm.Hi, C, (int64_t) total);
    hm.K.swap (K);
    hm.off.swap (off);
    return true;
}

// mirrors render._harm_analyse
void harmAnalyse (const Channels& x, const std::vector<double>& a, int64_t b, int64_t e, double sr, const RenderOptions& o,
                  double step, Harmonics& hm, HarmMarks& mk)
{
    const int C = (int) x.in.size();
    const int64_t nm = (int64_t) a.size();
    int64_t KM = 0;                                         // the most harmonics of a mark read here
    for (int64_t i = std::max<int64_t> (0, b - kHarmAvgMax); i < std::min (nm, e + kHarmAvgMax); ++i)
        KM = std::max (KM, hm.K[(size_t) i]);
    const int64_t stride = (KM + 11) / 12 * 12;
    std::vector<double> ringR ((size_t) (kHarmRing * C * stride)), ringI (ringR.size());
    auto lineR = [&] (int64_t i) { return ringR.data() + (i % kHarmRing) * C * stride; };
    auto lineI = [&] (int64_t i) { return ringI.data() + (i % kHarmRing) * C * stride; };
    std::vector<double> pw ((size_t) KM), p2 ((size_t) KM), coh ((size_t) KM);
    std::vector<double*> Hr ((size_t) C), Hi ((size_t) C);
    LineWork lw;
    int64_t nxt = std::max<int64_t> (0, b - kHarmAvgMax);
    for (int64_t i = b; i < e; ++i)
    {
        for (; nxt <= std::min (nm - 1, i + kHarmAvgMax); ++nxt)
            harmLine (x, a[(size_t) nxt], mk.PL[(size_t) nxt], mk.PR[(size_t) nxt], hm.K[(size_t) nxt], stride, lineR (nxt),
                      lineI (nxt), lw);
        const size_t si = (size_t) i;
        const int64_t Kn = hm.K[si];
        const size_t at = (size_t) hm.off[si];
        for (int c = 0; c < C; ++c)
        {
            Hr[(size_t) c] = hm.Hr[(size_t) c].data() + at;
            Hi[(size_t) c] = hm.Hi[(size_t) c].data() + at;
        }
        double* const gate = hm.gate.data() + at;
        double* const lev = hm.lev.data() + at;
        const double P = mk.PL[si] + mk.PR[si];
        const int64_t mi = mk.m[si];
        double wt = 0.0;
        double w2 = 0.0;
        double last = 0.0;                                  // weight of the mark before, 0 if it is left out
        std::fill (pw.begin(), pw.begin() + Kn, 0.0);
        for (int64_t q = -mi; q <= mi; ++q)
        {
            const int64_t j = i + q;
            if (j < 0 || j >= nm || std::abs ((mk.PL[(size_t) j] + mk.PR[(size_t) j]) / P - 1.0) >= 0.2
                || (j != i && mk.use[(size_t) j] == 0))
            {
                last = 0.0;
                continue;
            }
            const double w = 0.5 + 0.5 * std::cos (kPi * (double) q / ((double) mi + 1.0));
            wt += w;
            w2 += w * w + w * last / 3.0;
            last = w;
            const double* const vr = lineR (j);
            const double* const vi = lineI (j);
            for (int64_t n = 0; n < Kn; ++n)
            {
                double en = 0.0;                            // channels first: two equal channels give the mono result
                for (int c = 0; c < C; ++c)
                {
                    const double r = vr[c * stride + n], m = vi[c * stride + n];
                    Hr[(size_t) c][n] += w * r;
                    Hi[(size_t) c][n] += w * m;
                    en += r * r + m * m;
                }
                pw[(size_t) n] += w * en;
            }
        }
        double pmax = 0.0;
        const double byNoise = pyMin (1.0, w2 / (wt * wt));
        const double period = 0.5 * P;
        for (int64_t n = 0; n < Kn; ++n)
        {
            double p = 0.0;
            for (int c = 0; c < C; ++c)
            {
                Hr[(size_t) c][n] /= wt;
                Hi[(size_t) c][n] /= wt;
                p += Hr[(size_t) c][n] * Hr[(size_t) c][n] + Hi[(size_t) c][n] * Hi[(size_t) c][n];
            }
            coh[(size_t) n] = byNoise < 0.999
                ? pyMax (0.0, (p / pyMax (pw[(size_t) n] / wt, 1e-300) - byNoise) / (1.0 - byNoise)) : 0.0;
            p /= (double) C;
            p2[(size_t) n] = p;
            pmax = pyMax (pmax, p);
            lev[n] = 0.5 * std::log (pyMax (p, 1e-300));
            if (mk.use[si] == 1)
            {
                // taper [i, n]: out over the top quarter below harm_fmax_hz
                const double f = (double) (n + 1) * sr / period;
                gate[n] = raisedCosRamp ((f / o.harmFmaxHz - 0.75) / 0.25) * pyMin (1.0, coh[(size_t) n] / o.harmGate);
            }
        }
        const double* const zr0 = lineR (i);
        const double* const zi0 = lineI (i);
        if (0 < i && i < nm - 1)                            // (the first and the last mark are not in use)
        {
            const double* const br = lineR (i - 1);
            const double* const bi = lineI (i - 1);
            const double* const ar = lineR (i + 1);
            const double* const ai = lineI (i + 1);
            for (int64_t n = 0; n < Kn; ++n)
            {
                double e0 = 0.0;
                double e1 = 0.0;
                double e2 = 0.0;
                for (int c = 0; c < C; ++c)
                {
                    const int64_t k = c * stride + n;
                    e0 += br[k] * br[k] + bi[k] * bi[k];
                    e1 += zr0[k] * zr0[k] + zi0[k] * zi0[k];
                    e2 += ar[k] * ar[k] + ai[k] * ai[k];
                }
                const double low = step * pyMin (e0, e2);
                if (e1 > low)
                    gate[n] *= low / e1;
            }
        }
        for (int c = 0; c < C; ++c)
        {
            double en = 0.0;
            for (int64_t n = mk.nHf[si]; n < Kn; ++n)
            {
                const double dr = zr0[c * stride + n] - gate[n] * Hr[(size_t) c][n];
                const double di = zi0[c * stride + n] - gate[n] * Hi[(size_t) c][n];
                en += dr * dr + di * di;
            }
            hm.noise[si] += en;
        }
        for (int64_t n = 0; n < Kn - 1; ++n)
        {
            if (pyMin (p2[(size_t) n], p2[(size_t) n + 1]) <= 1e-6 * pmax)
                continue;
            double w = (pyMin (coh[(size_t) n], coh[(size_t) n + 1]) - 0.75) / 0.25;
            if (w <= 0.0)
                continue;
            w = pyMin (w, 1.0);
            w = w * w;
            double zr = 0.0;
            double zi = 0.0;
            for (int c = 0; c < C; ++c)
            {
                const double* const hr = Hr[(size_t) c];
                const double* const hi = Hi[(size_t) c];
                zr += hr[n + 1] * hr[n] + hi[n + 1] * hi[n];
                zi += hi[n + 1] * hr[n] - hr[n + 1] * hi[n];
            }
            const double az = std::sqrt (zr * zr + zi * zi);
            if (az > 0.0)
            {
                mk.cr[si] += w * zr / az;
                mk.ci[si] += w * zi / az;
            }
        }
    }
}

// mirrors render._harm_model after the call of _harm_analyse: noise, then _harm_delay
void harmDelay (const std::vector<double>& a, double sr, const RenderOptions& o, const Atan2Fn& at2, Harmonics& hm,
                const HarmMarks& mk) noexcept
{
    const size_t nm = a.size();
    for (size_t i = 0; i < nm; ++i)
        if (mk.use[i] == 0)
            hm.noise[i] = 0.0;
    const double w = o.harmRefS * sr;
    size_t j0 = 0;
    double prev = 0.0;
    int64_t turns = 0;
    for (size_t i = 0; i < nm; ++i)
    {
        while (j0 < i && a[j0] <= a[i] - w)
            ++j0;
        double sre = 0.0;
        double sim = 0.0;
        for (size_t j = j0; j < nm && a[j] < a[i] + w; ++j)
        {
            const double b = 0.5 + 0.5 * std::cos (kPi * (a[j] - a[i]) / w);
            sre += b * mk.cr[j];
            sim += b * mk.ci[j];
        }
        const double ang = at2 (sim, sre);
        if (i > 0)
        {
            if (ang - prev > kPi)
                --turns;
            else if (ang - prev < -kPi)
                ++turns;
        }
        prev = ang;
        hm.rot[i] = -(ang + 2.0 * kPi * (double) turns);
    }
}

// mirrors render._harm_arcs, in two steps: each mark's own arcs (independent of the others) ...
void harmArcs (Harmonics& hm, const Atan2Fn& at2, int64_t b, int64_t e) noexcept
{
    const size_t C = hm.Hr.size();
    for (int64_t i = b; i < e; ++i)
    {
        const size_t at = (size_t) hm.off[(size_t) i];
        const double c_ = std::cos (hm.rot[(size_t) i]), s_ = std::sin (hm.rot[(size_t) i]);
        for (int64_t n = 0; n < hm.K[(size_t) i] - 1; ++n)
        {
            double zr = 0.0;
            double zi = 0.0;
            for (size_t c = 0; c < C; ++c)
            {
                const double* const hr = hm.Hr[c].data() + at;
                const double* const hi = hm.Hi[c].data() + at;
                zr += hr[n + 1] * hr[n] + hi[n + 1] * hi[n];
                zi += hi[n + 1] * hr[n] - hr[n + 1] * hi[n];
            }
            hm.arc[at + (size_t) n] = at2 (zr * s_ + zi * c_, zr * c_ - zi * s_);
        }
    }
}

// ... then the side each one keeps from the mark before
void harmArcSides (Harmonics& hm) noexcept
{
    const double lim = 1.25 * kPi;
    for (size_t i = 1; i < hm.K.size(); ++i)
    {
        const double* const before = hm.arc.data() + hm.off[i - 1];
        double* const arc = hm.arc.data() + hm.off[i];
        for (int64_t n = 0; n < hm.K[i] - 1; ++n)
        {
            const double p = n < hm.K[i - 1] ? before[n] : 0.0;
            double v = arc[n];
            if (v - p > kPi && v - 2.0 * kPi >= -lim)
                v -= 2.0 * kPi;
            else if (v - p < -kPi && v + 2.0 * kPi <= lim)
                v += 2.0 * kPi;
            arc[n] = v;
        }
    }
}

//==============================================================================
void HarmRow::reset (int C, int64_t k)
{
    K = k;
    re.assign ((size_t) (C * k), 0.0);
    im.assign ((size_t) (C * k), 0.0);
}

// mirrors the body of render._harm_add's loop over the periods
void harmPeriod (double* const* y, int C, int64_t M, int64_t o0, double p0, double p1, const HarmRow& A, const HarmRow& B,
                 HarmWork& w)
{
    const double T = p1 - p0;
    const int64_t kn = std::max (A.K, B.K);
    const int64_t q0 = std::max ((int64_t) std::ceil (p0), o0);
    const int64_t q1 = std::min ((int64_t) std::ceil (p1) - 1, o0 + M - 1);
    const int64_t n = q1 - q0 + 1;
    if (T <= 0.0 || kn <= 0 || n <= 0)
        return;
    const int64_t np = (n + 1) / 2 * 2;                     // whole pairs (a last odd sample gets a neighbour nobody reads)
    if ((int64_t) w.h.size() < np)
        for (std::vector<double>* v : { &w.h, &w.cr, &w.ci, &w.nci, &w.er, &w.ei })
            v->resize ((size_t) np);
    if ((int64_t) w.acc.size() < C * np)
        w.acc.resize ((size_t) (C * np));
    double* const h = w.h.data();
    double* const cr = w.cr.data();
    double* const ci = w.ci.data();
    double* const nci = w.nci.data();
    double* const er = w.er.data();
    double* const ei = w.ei.data();
    for (int64_t i = 0; i < np; ++i)
    {
        const double ph = ((double) (q0 + i) - p0) / T;
        h[i] = 0.5 - 0.5 * std::cos (kPi * ph);
        cr[i] = std::cos (2.0 * kPi * ph);
        ci[i] = std::sin (2.0 * kPi * ph);
        nci[i] = -ci[i];
        er[i] = cr[i];
        ei[i] = ci[i];
    }
    std::fill (w.acc.begin(), w.acc.begin() + C * np, 0.0);
    for (int64_t k = 0; k < kn; ++k)
        for (int c = 0; c < C; ++c)
        {
            // s += (ar + h dr) er - (ai + h di) ei
            const double ar = k < A.K ? A.re[(size_t) (c * A.K + k)] : 0.0;
            const double ai = k < A.K ? A.im[(size_t) (c * A.K + k)] : 0.0;
            const double dr = (k < B.K ? B.re[(size_t) (c * B.K + k)] : 0.0) - ar;
            const double di = (k < B.K ? B.im[(size_t) (c * B.K + k)] : 0.0) - ai;
            const __m128d vr = _mm_set1_pd (ar), vdr = _mm_set1_pd (dr);
            const __m128d vi = _mm_set1_pd (-ai), vdi = _mm_set1_pd (-di);
            double* const s = w.acc.data() + c * np;
            if (c + 1 < C)
            {
                for (int64_t i = 0; i < np; i += 2)
                {
                    const __m128d hh = _mm_loadu_pd (h + i);
                    const __m128d re = _mm_mul_pd (_mm_add_pd (vr, _mm_mul_pd (hh, vdr)), _mm_loadu_pd (er + i));
                    const __m128d im = _mm_mul_pd (_mm_add_pd (vi, _mm_mul_pd (hh, vdi)), _mm_loadu_pd (ei + i));
                    _mm_storeu_pd (s + i, _mm_add_pd (_mm_loadu_pd (s + i), _mm_add_pd (re, im)));
                }
                continue;
            }
            for (int64_t i = 0; i < np; i += 2)             // the last channel: then the phasors go on to the next harmonic
            {
                const __m128d hh = _mm_loadu_pd (h + i);
                const __m128d r = _mm_loadu_pd (er + i);
                const __m128d m = _mm_loadu_pd (ei + i);
                const __m128d re = _mm_mul_pd (_mm_add_pd (vr, _mm_mul_pd (hh, vdr)), r);
                const __m128d im = _mm_mul_pd (_mm_add_pd (vi, _mm_mul_pd (hh, vdi)), m);
                _mm_storeu_pd (s + i, _mm_add_pd (_mm_loadu_pd (s + i), _mm_add_pd (re, im)));
                const __m128d cc = _mm_loadu_pd (cr + i);
                _mm_storeu_pd (er + i, _mm_add_pd (_mm_mul_pd (r, cc), _mm_mul_pd (m, _mm_loadu_pd (nci + i))));
                _mm_storeu_pd (ei + i, _mm_add_pd (_mm_mul_pd (r, _mm_loadu_pd (ci + i)), _mm_mul_pd (m, cc)));
            }
        }
    for (int c = 0; c < C; ++c)
    {
        double* const yc = y[c] + (q0 - o0);
        const double* const s = w.acc.data() + c * np;
        for (int64_t i = 0; i < n; ++i)
            yc[i] += s[i];
    }
}

//==============================================================================
WantedRule wantedRule (const RenderOptions& o, const PowFn& pw)
{
    WantedRule r;
    r.dip = o.harmDipDb * std::log (10.0) / 20.0;
    r.reach = o.harmPowerReach;
    r.gmax = pw (10.0, o.harmMaxDb / 20.0);
    return r;
}

// mirrors the body of render._harm_wanted's loop over the grains
void harmWanted (const Harmonics& hm, int C, int64_t i, double rr, int64_t kj, const WantedRule& o, HarmWork& w, HarmRow& W)
{
    W.reset (C, std::max<int64_t> (kj, 0));
    if (kj < 1)
        return;
    const int64_t Kn = hm.K[(size_t) i];
    const size_t at = (size_t) hm.off[(size_t) i];
    const double* const lev = hm.lev.data() + at;
    const double* const gate = hm.gate.data() + at;
    const double* const arc = hm.arc.data() + at;
    if ((int64_t) w.s.size() < Kn + 2)
        for (std::vector<double>* v : { &w.s, &w.d, &w.X })
            v->resize ((size_t) Kn + 2);
    if ((int64_t) w.g.size() < kj)
        for (std::vector<double>* v : { &w.g, &w.ga, &w.lv, &w.vv, &w.Y })
            v->resize ((size_t) kj);
    double* const s = w.s.data();
    double* const d = w.d.data();
    double* const X = w.X.data();
    double* const g_ = w.g.data();
    double* const ga = w.ga.data();
    double* const lv = w.lv.data();
    double* const vv = w.vv.data();
    double* const Y = w.Y.data();
    double loP = 0.0;
    const int64_t top = (int64_t) std::floor ((double) kj * rr + 1e-9);
    for (int64_t n = 1; n <= Kn; ++n)                       // s, d, X: 1-based like the harmonics
    {
        const double l = lev[n - 1];
        s[n] = 1 < n && n < Kn ? 0.25 * lev[n - 2] + 0.5 * l + 0.25 * lev[n] : l;
        d[n] = l - s[n];
        const double g2 = gate[n - 1] * gate[n - 1];
        X[n] = g2 * std::exp (2.0 * d[n]);
        if (n <= top)
            loP += g2 * std::exp (2.0 * l);
    }
    auto below = [Kn] (double g) noexcept                   // the source harmonic below g, at least 1, at most Kn - 1
    {
        return std::max<int64_t> (1, std::min ((int64_t) std::floor (g + 1e-9), Kn - 1));
    };
    for (int64_t k = 1; k <= kj; ++k)
    {
        const double g = (double) k * rr;
        const int64_t n = below (g);
        const double u = pyMin (1.0, pyMax (0.0, g - (double) n));
        const double t = pyMin (1.0, pyMax (0.0, (u - 0.4) / 0.2));
        const double v = t * t * (3.0 - 2.0 * t);
        double dev = 0.5 * ((1.0 - u) * d[n] + u * d[n + 1]) + 0.5 * ((1.0 - v) * d[n] + v * d[n + 1]);
        dev -= o.dip * 4.0 * u * (1.0 - u) * std::sin (arc[n - 1]);
        g_[k - 1] = g;
        vv[k - 1] = v;
        ga[k - 1] = (1.0 - u) * gate[n - 1] + u * gate[n];
        lv[k - 1] = (1.0 - u) * s[n] + u * s[n + 1] + dev;
        Y[k - 1] = ga[k - 1] * ga[k - 1] * std::exp (2.0 * dev);
    }
    double outP = 0.0;
    for (int64_t k = 1; k <= kj; ++k)
    {
        if (ga[k - 1] <= 0.0)
            continue;
        const double g = g_[k - 1];
        double sx = 0.0;
        double wx = 0.0;
        for (int64_t n = std::max<int64_t> (1, (int64_t) std::ceil (g - o.reach)),
                     n1 = std::min (Kn, (int64_t) std::floor (g + o.reach)); n <= n1; ++n)
        {
            const double b = 1.0 - std::abs ((double) n - g) / o.reach;
            sx += b * X[n];
            wx += b;
        }
        double sy = 0.0;
        double wy = 0.0;
        for (int64_t q = std::max<int64_t> (1, numbaInt (std::ceil ((g - o.reach) / rr))),
                     q1 = std::min (kj, numbaInt (std::floor ((g + o.reach) / rr))); q <= q1; ++q)
        {
            const double b = pyMax (0.0, 1.0 - std::abs (g_[q - 1] - g) / o.reach);
            sy += b * Y[q - 1];
            wy += b;
        }
        if (sx > 0.0 && sy > 0.0)
            lv[k - 1] += 0.5 * std::log (pyMin (2.0, pyMax (0.5, (sx / wx) / (sy / wy))));
        if (k == 1)
            lv[0] = pyMax (lv[0], lev[0]);
        outP += ga[k - 1] * ga[k - 1] * std::exp (2.0 * lv[k - 1]);
    }
    double lam = 1.0;
    if (loP > 0.0 && outP > 0.0)
        lam = pyMin (o.gmax, pyMax (1.0 / o.gmax, std::sqrt (loP / outP)));
    const double rot = hm.rot[(size_t) i];
    for (int64_t k = 1; k <= kj; ++k)
    {
        if (ga[k - 1] <= 0.0)
            continue;
        const int64_t n = below (g_[k - 1]);
        const double v = vv[k - 1];
        const double st = arc[n - 1] - rot;
        const double f0 = lam * ga[k - 1] * (1.0 - v) * std::exp (pyMin (lv[k - 1] - lev[n - 1], 60.0));
        const double f1 = lam * ga[k - 1] * v * std::exp (pyMin (lv[k - 1] - lev[n], 60.0));
        const double ar = f0 * std::cos (v * st), ai = f0 * std::sin (v * st);
        const double br = f1 * std::cos ((v - 1.0) * st), bi = f1 * std::sin ((v - 1.0) * st);
        for (int c = 0; c < C; ++c)
        {
            const double* const hr = hm.Hr[(size_t) c].data() + at;
            const double* const hi = hm.Hi[(size_t) c].data() + at;
            W.re[(size_t) (c * kj + k - 1)] = hr[n - 1] * ar - hi[n - 1] * ai + hr[n] * br - hi[n] * bi;
            W.im[(size_t) (c * kj + k - 1)] = hr[n - 1] * ai + hi[n - 1] * ar + hr[n] * bi + hi[n] * br;
        }
    }
}

} // namespace nazori::render::detail
