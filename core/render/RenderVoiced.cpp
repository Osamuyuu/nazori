// The voiced layer: render._overlap_gains, _split_taps, _low_band, _ola_cells, _fresh_periods, _render_span (see
// RenderInternal.h; the harmonics are in RenderHarmonics.cpp).
#include "RenderInternal.h"
#include "../dsp/Simd2.h"

#include <algorithm>
#include <cmath>
#include <new>

namespace nazori::render::detail
{

double VoicedSpan::first() const noexcept
{
    double v = s[0] - outL (0);
    for (size_t j = 1; j < size(); ++j)
        v = pyMin (v, s[j] - outL (j));
    return std::ceil (v);
}

double VoicedSpan::last() const noexcept
{
    double v = s[0] + outR (0);
    for (size_t j = 1; j < size(); ++j)
        v = pyMax (v, s[j] + outR (j));
    return std::floor (v) + 1.0;
}

// mirrors render._overlap_gains
void overlapGains (VoicedSpan& v)
{
    const std::vector<double>& s = v.s;
    const size_t J = v.size();
    v.gain.resize (J);
    for (size_t j = 0; j < J; ++j)
    {
        const double SL = j == 0 ? s[1] - s[0] : s[j] - s[j - 1];
        const double SR = j + 1 < J ? s[j + 1] - s[j] : s[J - 1] - s[J - 2];
        v.gain[j] = (SL + SR) / (v.outL (j) + v.outR (j));
    }
}

namespace
{
    /** Output samples per block (SPAN_BLOCK), and the source samples up to which a block is made in one piece: blocks bound
        the memory, they do not change the result (every position is absolute). */
    constexpr int64_t kSpanBlock = 16384;
    constexpr int64_t kSpanSource = 2 * kSpanBlock;
    /** Marks per block of the harmonic analysis. */
    constexpr int64_t kMarkBlock = 64;

    // mirrors render._split_taps
    std::vector<double> splitTaps (double sr, double fc, double halfS)
    {
        const int64_t h = std::max<int64_t> (8, rhu (halfS * sr));
        std::vector<double> t ((size_t) h + 1, 0.0);
        t[0] = 2.0 * fc / sr;
        double total = t[0];
        for (int64_t k = 1; k <= h; ++k)
        {
            const double w = 0.42 + 0.5 * std::cos (kPi * (double) k / (double) (h + 1))
                           + 0.08 * std::cos (2.0 * kPi * (double) k / (double) (h + 1));
            t[(size_t) k] = std::sin (2.0 * kPi * fc / sr * (double) k) / (kPi * (double) k) * w;
            total += 2.0 * t[(size_t) k];
        }
        for (double& v : t)
            v /= total;
        return t;
    }

    // mirrors render._low_band for one channel: out[i] belongs to u[h + i], i = 0 .. n - 1
    void lowBand (const double* u, int64_t n, const std::vector<double>& t, double* out) noexcept
    {
        const int64_t h = (int64_t) t.size() - 1;
        const double* const mid = u + h;
        int64_t i = 0;
        for (; i + 8 <= n; i += 8)
        {
            const double* const m = mid + i;
            const __m128d t0 = _mm_set1_pd (t[0]);
            __m128d a0 = _mm_mul_pd (t0, _mm_loadu_pd (m)), a1 = _mm_mul_pd (t0, _mm_loadu_pd (m + 2));
            __m128d a2 = _mm_mul_pd (t0, _mm_loadu_pd (m + 4)), a3 = _mm_mul_pd (t0, _mm_loadu_pd (m + 6));
            for (int64_t k = 1; k <= h; ++k)
            {
                const __m128d tk = _mm_set1_pd (t[(size_t) k]);
                const double* const l = m - k;
                const double* const r = m + k;
                a0 = _mm_add_pd (a0, _mm_mul_pd (tk, _mm_add_pd (_mm_loadu_pd (l), _mm_loadu_pd (r))));
                a1 = _mm_add_pd (a1, _mm_mul_pd (tk, _mm_add_pd (_mm_loadu_pd (l + 2), _mm_loadu_pd (r + 2))));
                a2 = _mm_add_pd (a2, _mm_mul_pd (tk, _mm_add_pd (_mm_loadu_pd (l + 4), _mm_loadu_pd (r + 4))));
                a3 = _mm_add_pd (a3, _mm_mul_pd (tk, _mm_add_pd (_mm_loadu_pd (l + 6), _mm_loadu_pd (r + 6))));
            }
            _mm_storeu_pd (out + i, a0);
            _mm_storeu_pd (out + i + 2, a1);
            _mm_storeu_pd (out + i + 4, a2);
            _mm_storeu_pd (out + i + 6, a3);
        }
        for (; i < n; ++i)
        {
            double a = t[0] * mid[i];
            for (int64_t k = 1; k <= h; ++k)
                a += t[(size_t) k] * (mid[i - k] + mid[i + k]);
            out[i] = a;
        }
    }

    // mirrors render._fresh_periods (idx, a and the marks' noise in, the period of every cell out)
    std::vector<int64_t> freshPeriods (const std::vector<int64_t>& idx, const std::vector<double>& a,
                                       const std::vector<double>& noise, double reach, double ratioMax)
    {
        const int64_t J = (int64_t) idx.size();
        std::vector<int64_t> out (idx);
        int64_t side = -1;
        for (int64_t j = 1; j < J - 1; ++j)
        {
            const int64_t i = idx[(size_t) j];
            const double ni = noise[(size_t) i];
            if (i != idx[(size_t) j - 1] || ni <= 0.0)
                continue;
            for (int64_t t = 0; t < 6; ++t)
            {
                const int64_t c = i + (t % 2 == 0 ? side : -side) * (2 + t / 2);
                if (c < 1 || c > (int64_t) noise.size() - 2 || std::abs (a[(size_t) c] - a[(size_t) i]) > reach)
                    continue;
                const double nc = noise[(size_t) c];
                if (nc > ratioMax * ni || nc * ratioMax < ni)
                    continue;
                bool isFree = true;
                for (int64_t q = std::max<int64_t> (0, j - 3); q < std::min (J, j + 4); ++q)
                    if (q != j && (q < j ? out[(size_t) q] : idx[(size_t) q]) == c)
                        isFree = false;
                if (isFree)
                {
                    out[(size_t) j] = c;
                    side = -side;
                    break;
                }
            }
        }
        return out;
    }

    /** Work arrays of a block, for one thread. */
    struct BlockWork
    {
        GrainWork grain;
        HarmWork harm;
        HarmRow rowA, rowB;
        std::vector<double> u, low, out;                // source, its low band, the block's output: channel after channel
        std::vector<double*> uc, oc;                    // the channels of u and out
        std::vector<double> cell[2], taps;              // _ola_cells: this cell and the one before it
        Channels x;
    };

    // mirrors render._ola_cells; x: the high band, positions as in olaBlock; the cells j0 .. j1
    void olaCells (const Channels& x, double* const* y, int C, int64_t M, int64_t o0, const VoicedSpan& v, int half,
                   double beta, int64_t j0, int64_t j1, BlockWork& w)
    {
        const std::vector<double>& dst = v.s;
        const int64_t J = (int64_t) v.size();
        const double L0 = v.L[0], R1 = v.R[(size_t) J - 1];
        const double dst0 = dst[0], dst1 = dst[(size_t) J - 1];
        // the first and the last cell (as long as a grain is wide) only as far as the block or their join reads them
        auto from = [&] (int64_t j) noexcept
        {
            if (j > 0)
                return (int64_t) std::ceil (v.cen[(size_t) j - 1] - 2.0 * v.hw[(size_t) j - 1]);
            const double join = std::ceil (v.cen[0] - 2.0 * v.hw[0]);
            return (int64_t) std::max (std::ceil (dst0 - L0), std::min ((double) o0, join));
        };
        auto to = [&] (int64_t j) noexcept
        {
            if (j < J - 1)
                return (int64_t) std::floor (v.cen[(size_t) j] + 2.0 * v.hw[(size_t) j]);
            const double join = std::floor (v.cen[(size_t) J - 2] + 2.0 * v.hw[(size_t) J - 2]);
            return (int64_t) std::min (std::floor (dst1 + R1), std::max ((double) (o0 + M - 1), join));
        };
        w.taps.resize (std::max (w.taps.size(), (size_t) (2 * half)));
        int64_t len[2] = { 0, 0 }, first[2] = { 0, 0 }, last[2] = { 0, 0 };
        for (int64_t j = j0; j <= j1; ++j)
        {
            const int z = (int) (j & 1);
            const int64_t q0 = from (j), q1 = to (j);
            first[z] = q0;
            last[z] = q1;
            len[z] = std::max<int64_t> (0, q1 - q0 + 1);
            if ((int64_t) w.cell[z].size() < C * len[z])
                w.cell[z].resize ((size_t) (C * len[z]));
            const double off = v.cellSrc ((size_t) j) - dst[(size_t) j];
            const double fo = std::floor (off);
            const double mu = off - fo;
            const bool exact = mu == 0.0;
            if (! exact)
                fdTaps (mu, half, beta, w.taps.data());
            for (int c = 0; c < C; ++c)
                readShifted (x.in[(size_t) c], x.N, q0 + (int64_t) fo - x.x0, len[z], exact, w.taps.data(), half,
                             w.cell[z].data() + c * len[z]);
            const double* const bz = w.cell[z].data();
            // the cell's own part: after the join before it, up to the join after it
            const int64_t a = j == 0 ? q0 : (int64_t) std::floor (v.cen[(size_t) j - 1] + v.hw[(size_t) j - 1]) + 1;
            const int64_t b = j == J - 1 ? q1 : (int64_t) std::ceil (v.cen[(size_t) j] - v.hw[(size_t) j]) - 1;
            const int64_t qa0 = std::max (a, o0), qb0 = std::min (b, o0 + M - 1);
            for (int64_t q = qa0; q <= qb0; ++q)
            {
                double g = 1.0;
                if (j == 0 && (double) q < dst0)
                    g = L0 > 0.0 ? 0.5 * (1.0 + std::cos (kPi * ((double) q - dst0) / L0)) : 0.0;
                if (j == J - 1 && (double) q > dst1)
                    g = R1 > 0.0 ? 0.5 * (1.0 + std::cos (kPi * ((double) q - dst1) / R1)) : 0.0;
                for (int c = 0; c < C; ++c)
                    y[c][q - o0] += g * bz[c * len[z] + q - q0];
            }
            if (j == j0)
                continue;
            // the join with the cell before
            const int p = 1 - z;
            const double* const bp = w.cell[p].data();
            const double ce = v.cen[(size_t) j - 1];
            const double h = v.hw[(size_t) j - 1];
            const int64_t qa = std::max ((int64_t) std::ceil (ce - h), o0);
            const int64_t qb = std::min ((int64_t) std::floor (ce + h), o0 + M - 1);
            if (qb < qa)
                continue;
            double sab = 0.0;
            double saa = 0.0;
            double sbb = 0.0;
            for (int64_t q = std::max (first[p], first[z]); q <= std::min (last[p], last[z]); ++q)
            {
                double ab = 0.0;                        // channels first: two equal channels give the mono result
                double aa = 0.0;
                double bb = 0.0;
                for (int c = 0; c < C; ++c)
                {
                    const double va = bp[c * len[p] + q - first[p]];
                    const double vb = bz[c * len[z] + q - first[z]];
                    ab += va * vb;
                    aa += va * va;
                    bb += vb * vb;
                }
                sab += ab;
                saa += aa;
                sbb += bb;
            }
            double rho = 0.0;
            if (saa > 0.0 && sbb > 0.0)
                rho = pyMin (1.0, pyMax (0.0, sab / std::sqrt (saa * sbb)));
            for (int64_t q = qa; q <= qb; ++q)
            {
                const double r = pyMin (1.0, pyMax (0.0, ((double) q - (ce - h)) / (2.0 * h)));
                const double th = 0.5 * kPi * (0.5 - 0.5 * std::cos (kPi * r));
                const double wa = std::cos (th);
                const double wb = std::sin (th);
                const double g = 1.0 / std::sqrt (1.0 + 2.0 * rho * wa * wb);
                // (absurd options can make a join reach past a cell: nothing is read there)
                const bool inP = q >= first[p] && q <= last[p], inZ = q >= first[z] && q <= last[z];
                for (int c = 0; c < C; ++c)
                    y[c][q - o0] += g * (wa * (inP ? bp[c * len[p] + q - first[p]] : 0.0)
                                         + wb * (inZ ? bz[c * len[z] + q - first[z]] : 0.0));
            }
        }
    }

    /** What the blocks of all spans share. */
    struct SpanRule
    {
        const Channels& x;
        const RenderOptions& opts;
        std::vector<double> taps;                       // _split_taps
        std::vector<double> table;                      // sinc table, for spans with a formant shift
        WantedRule wanted;
    };

    /** The index of the first of n values that is not less than (upper: that is greater than) v; value (j) must not
        decrease (np.searchsorted). */
    template <typename Value>
    int64_t searchBy (int64_t n, double v, bool upper, Value&& value) noexcept
    {
        int64_t lo = 0, hi = n;
        while (lo < hi)
        {
            const int64_t m = lo + (hi - lo) / 2;
            const double x = value (m);
            if (upper ? x <= v : x < v)
                lo = m + 1;
            else
                hi = m;
        }
        return lo;
    }

    // mirrors one pass of render._render_span's loop over its blocks: the output positions q0 .. q1 - 1 of span v, added to y
    // (index 0 = position o0)
    void renderBlock (const VoicedSpan& v, const SpanRule& rule, double* const* y, int64_t o0, int64_t q0, int64_t q1,
                      BlockWork& w)
    {
        const RenderOptions& o = rule.opts;
        const int C = (int) rule.x.in.size();
        const int64_t J = (int64_t) v.size();
        const std::vector<double>& s = v.s;
        int64_t g0 = std::min (J - 1, (int64_t) dsp::searchSortedLeft (s.data(), s.size(), (double) q0 - v.right));
        int64_t g1 = std::max (g0 + 1, (int64_t) dsp::searchSortedRight (s.data(), s.size(), (double) (q1 - 1) + v.left));
        int64_t j0 = 0, j1 = 0;
        if (v.twoBand)                                  // cells whose joins (or own part) reach into the block
        {
            j0 = searchBy (J - 1, (double) q0, false, [&] (int64_t j) { return v.cen[(size_t) j] + v.hw[(size_t) j]; });
            j1 = searchBy (J - 1, (double) (q1 - 1), true, [&] (int64_t j) { return v.cen[(size_t) j] - v.hw[(size_t) j]; });
            g0 = std::min (g0, j0);
            g1 = std::max (g1, j1 + 1);
        }
        const int64_t h = v.twoBand ? (int64_t) rule.taps.size() - 1 : 0;
        double lo = kInf, hi = -kInf;
        for (int64_t j = g0; j < g1; ++j)
        {
            const double a = v.src[(size_t) j], b = v.cellSrc ((size_t) j);
            lo = pyMin (lo, std::min (a, b) - v.reachL[(size_t) j]);
            hi = pyMax (hi, std::max (a, b) + v.reachR[(size_t) j]);
        }
        // the source has nothing beyond its ends, its low band nothing more than h samples beyond them
        lo = std::max (std::floor (lo) - (double) (v.half + 1), (double) (rule.x.x0 - h));
        hi = std::min (std::ceil (hi) + (double) (v.half + 2), (double) (rule.x.x0 + rule.x.N + h));
        const int64_t p0 = (int64_t) lo;
        const int64_t np = hi > lo ? (int64_t) hi - p0 : 0;
        if (np > kSpanSource && q1 - q0 > 256)
        {
            const int64_t mid = q0 + (q1 - q0) / 2;
            renderBlock (v, rule, y, o0, q0, mid, w);
            renderBlock (v, rule, y, o0, mid, q1, w);
            return;
        }
        // ---- u = the source, without its harmonics where the span has a model of them
        const int64_t nu = np + 2 * h;
        w.u.assign ((size_t) (C * nu), 0.0);
        const int64_t c0 = std::max (p0 - h, rule.x.x0), c1 = std::min (p0 + np + h, rule.x.x0 + rule.x.N);
        std::vector<double*>& up = w.uc;
        up.resize ((size_t) C);
        for (int c = 0; c < C; ++c)
        {
            up[(size_t) c] = w.u.data() + c * nu;
            if (c1 > c0)
                std::copy (rule.x.in[(size_t) c] + (c0 - rule.x.x0), rule.x.in[(size_t) c] + (c1 - rule.x.x0),
                           up[(size_t) c] + (c0 - (p0 - h)));
        }
        const Harmonics& hm = v.hm;
        if (! hm.none())
        {
            const std::vector<double>& a = v.a;
            const int64_t nm = (int64_t) a.size();
            const int64_t i0 = std::max<int64_t> (0, (int64_t) dsp::searchSortedRight (a.data(), a.size(), (double) (p0 - h)) - 1);
            const int64_t i1 = std::min (nm, (int64_t) dsp::searchSortedLeft (a.data(), a.size(), (double) (p0 + np + h)) + 1);
            auto row = [&] (int64_t i, HarmRow& r)
            {
                const int64_t K = hm.K[(size_t) i];
                const size_t at = (size_t) hm.off[(size_t) i];
                r.reset (C, K);
                for (int c = 0; c < C; ++c)
                    for (int64_t n = 0; n < K; ++n)
                    {
                        r.re[(size_t) (c * K + n)] = -hm.gate[at + (size_t) n] * hm.Hr[(size_t) c][at + (size_t) n];
                        r.im[(size_t) (c * K + n)] = -hm.gate[at + (size_t) n] * hm.Hi[(size_t) c][at + (size_t) n];
                    }
            };
            for (int64_t i = i0; i + 1 < i1; ++i)
            {
                if (i == i0)
                    row (i, w.rowA);
                row (i + 1, w.rowB);
                harmPeriod (up.data(), C, nu, p0 - h, a[(size_t) i], a[(size_t) i + 1], w.rowA, w.rowB, w.harm);
                std::swap (w.rowA, w.rowB);
            }
        }
        // ---- the grains
        const int64_t m = q1 - q0;
        w.out.assign ((size_t) (C * m), 0.0);
        std::vector<double*>& op = w.oc;
        op.resize ((size_t) C);
        for (int c = 0; c < C; ++c)
            op[(size_t) c] = w.out.data() + c * m;
        Channels& xs = w.x;
        xs.in.assign ((size_t) C, nullptr);
        xs.N = np;
        xs.x0 = p0;
        if (v.twoBand)
        {
            if ((int64_t) w.low.size() < C * np)
                w.low.resize ((size_t) (C * np));
            for (int c = 0; c < C; ++c)
            {
                double* const low = w.low.data() + c * np;
                lowBand (up[(size_t) c], np, rule.taps, low);
                double* const high = up[(size_t) c] + h;            // (u itself is not read again)
                for (int64_t i = 0; i < np; ++i)
                    high[i] = high[i] - low[i];
                xs.in[(size_t) c] = low;
            }
            olaBlock (xs, op.data(), C, m, q0, v.src.data() + g0, s.data() + g0, v.L.data() + g0, v.R.data() + g0,
                      v.gain.data() + g0, g1 - g0, o.fdHalfLow, o.fdBeta, w.grain);
            for (int c = 0; c < C; ++c)
                xs.in[(size_t) c] = up[(size_t) c] + h;
            olaCells (xs, op.data(), C, m, q0, v, o.fdHalf, o.fdBeta, j0, j1, w);
        }
        else
        {
            for (int c = 0; c < C; ++c)
                xs.in[(size_t) c] = up[(size_t) c];
            for (int64_t j = g0; j < g1; ++j)
                if (v.rho.empty() || v.rho[(size_t) j] == 1.0)
                    olaBlock (xs, op.data(), C, m, q0, v.src.data() + j, s.data() + j, v.L.data() + j, v.R.data() + j,
                              v.gain.data() + j, 1, o.fdHalf, o.fdBeta, w.grain);
            if (! v.rho.empty())
                for (int64_t j = g0; j < g1; ++j)
                    if (v.rho[(size_t) j] != 1.0)
                        olaFormantGrain (xs, op.data(), C, m, q0, v.src[(size_t) j], s[(size_t) j], v.outL ((size_t) j),
                                         v.outR ((size_t) j), v.rho[(size_t) j], v.gain[(size_t) j], rule.table, o.sincQ,
                                         o.fdHalf, w.grain);
        }
        // ---- the harmonics at the output's pitch
        if (! hm.none())
        {
            const int64_t w0 = std::max<int64_t> (0, (int64_t) dsp::searchSortedRight (s.data(), s.size(), (double) q0) - 1);
            const int64_t w1 = std::min (J - 1, (int64_t) dsp::searchSortedLeft (s.data(), s.size(), (double) q1));
            auto row = [&] (int64_t j, HarmRow& r)
            {
                harmWanted (hm, C, v.idx[(size_t) j], v.rr ((size_t) j), v.KJ[(size_t) j], rule.wanted, w.harm, r);
            };
            for (int64_t j = w0; j < w1; ++j)
            {
                if (j == w0)
                    row (j, w.rowA);
                row (j + 1, w.rowB);
                harmPeriod (op.data(), C, m, q0, s[(size_t) j], s[(size_t) j + 1], w.rowA, w.rowB, w.harm);
                std::swap (w.rowA, w.rowB);
            }
        }
        // ---- the span's fades
        if (v.fadeIn > 0.0 && (double) q0 < s[0] + v.fadeIn)
            for (int64_t i = 0; i < m; ++i)
            {
                const double g = 1.0 - raisedCosRamp (((double) (q0 + i) - s[0]) / v.fadeIn);
                for (int c = 0; c < C; ++c)
                    op[(size_t) c][i] *= g;
            }
        if (v.fadeOut > 0.0 && (double) q1 > s[(size_t) J - 1] - v.fadeOut)
            for (int64_t i = 0; i < m; ++i)
            {
                const double g = 1.0 - raisedCosRamp ((s[(size_t) J - 1] - (double) (q0 + i)) / v.fadeOut);
                for (int c = 0; c < C; ++c)
                    op[(size_t) c][i] *= g;
            }
        for (int c = 0; c < C; ++c)
        {
            double* const yc = y[c] + (q0 - o0);
            for (int64_t i = 0; i < m; ++i)
                yc[i] += op[(size_t) c][i];
        }
    }

    /** render._render_span's conditions before its harmonic model. */
    void spanKind (VoicedSpan& v, double sr, const RenderOptions& o) noexcept
    {
        v.twoBand = v.rho.empty() && 0.0 < o.hfSplitHz && o.hfSplitHz < 0.45 * sr;
        v.fresh = false;
        if (v.twoBand && o.hfFreshS > 0.0)
            for (size_t j = 1; j < v.idx.size() && ! v.fresh; ++j)
                v.fresh = v.idx[j] == v.idx[j - 1];
    }

    bool wantsHarmonics (const VoicedSpan& v, const RenderOptions& o) noexcept
    {
        if (! o.harmFix || v.size() <= 3 || v.a.size() <= 3)
            return false;
        if (! v.rho.empty() || v.fresh)
            return true;
        for (double r : v.ratio)
            if (r != 1.0)
                return true;
        return false;
    }

    /** What render._render_span works out per grain before its blocks. */
    void spanArrays (VoicedSpan& v, double sr, const RenderOptions& o, const PowFn& pw)
    {
        const std::vector<double>& s = v.s;
        const size_t J = v.size();
        if (! v.hm.none())
        {
            v.KJ.resize (J);
            for (size_t j = 0; j < J; ++j)
            {
                const double SL = j == 0 ? s[1] - s[0] : s[j] - s[j - 1];
                const double SR = j + 1 < J ? s[j + 1] - s[j] : s[J - 1] - s[J - 2];
                const double T = 0.5 * (SL + SR);
                const double top = std::floor ((double) (v.hm.K[(size_t) v.idx[j]] - 1) / v.rr (j));
                v.KJ[j] = std::max<int64_t> (0, std::min (numbaInt (0.48 * T), numbaInt (top)));
            }
        }
        v.src.resize (J);
        for (size_t j = 0; j < J; ++j)
            v.src[j] = v.a[(size_t) v.idx[j]];
        if (v.fresh && ! v.hm.none())
        {
            const std::vector<int64_t> at = freshPeriods (v.idx, v.a, v.hm.noise, o.hfFreshS * sr, pw (10.0, 0.1 * o.hfFreshDb));
            v.cell.resize (J);
            for (size_t j = 0; j < J; ++j)
                v.cell[j] = v.a[(size_t) at[j]];
        }
        v.left = v.outL (0);
        v.right = v.outR (0);
        double rhoMax = 1.0;
        for (size_t j = 0; j < J; ++j)
        {
            v.left = pyMax (v.left, v.outL (j));
            v.right = pyMax (v.right, v.outR (j));
            if (! v.rho.empty())
                rhoMax = pyMax (rhoMax, v.rho[j]);
        }
        v.half = v.rho.empty() ? o.fdHalf : numbaInt (std::ceil ((double) o.fdHalf * rhoMax));
        v.reachL = v.L;
        v.reachR = v.R;
        if (! v.twoBand)
            return;
        v.cen.resize (J - 1);
        v.hw.resize (J - 1);
        for (size_t j = 0; j + 1 < J; ++j)
        {
            const double S = s[j + 1] - s[j];
            v.cen[j] = s[j] + o.hfPos * S;
            v.hw[j] = std::max (0.5 * std::min (o.hfFadeS * sr, o.hfFadeRel * S), 1.0);
            v.reachL[j + 1] = std::max (v.reachL[j + 1], s[j + 1] - (v.cen[j] - 2.0 * v.hw[j]));
            v.reachR[j] = std::max (v.reachR[j], v.cen[j] + 2.0 * v.hw[j] - s[j]);
        }
    }

    /** A span's arrays into the parity tool's (RenderDebug). */
    void debugSpan (const VoicedSpan& v, RenderDebug& d)
    {
        const size_t J = v.size();
        d.gSrc.insert (d.gSrc.end(), v.src.begin(), v.src.end());
        d.gDst.insert (d.gDst.end(), v.s.begin(), v.s.end());
        d.gL.insert (d.gL.end(), v.L.begin(), v.L.end());
        d.gR.insert (d.gR.end(), v.R.begin(), v.R.end());
        d.gG.insert (d.gG.end(), v.gain.begin(), v.gain.end());
        d.gRatio.insert (d.gRatio.end(), v.ratio.begin(), v.ratio.end());
        for (size_t j = 0; j < J; ++j)
        {
            d.gRho.push_back (v.rho.empty() ? 1.0 : v.rho[j]);
            d.gCell.push_back (v.cellSrc (j));
        }
        d.fadeIn.push_back (v.fadeIn);
        d.fadeOut.push_back (v.fadeOut);
        const Harmonics& h = v.hm;
        d.spanHarm.push_back ((int64_t) h.K.size());
        d.hK.insert (d.hK.end(), h.K.begin(), h.K.end());
        d.hRot.insert (d.hRot.end(), h.rot.begin(), h.rot.end());
        d.hNoise.insert (d.hNoise.end(), h.noise.begin(), h.noise.end());
        d.hGate.insert (d.hGate.end(), h.gate.begin(), h.gate.end());
        d.hLev.insert (d.hLev.end(), h.lev.begin(), h.lev.end());
        d.hArc.insert (d.hArc.end(), h.arc.begin(), h.arc.end());
        for (const std::vector<double>& c : h.Hr)
            d.hHr.insert (d.hHr.end(), c.begin(), c.end());
        for (const std::vector<double>& c : h.Hi)
            d.hHi.insert (d.hHi.end(), c.begin(), c.end());
    }
} // namespace

// mirrors render._render_span for every span
bool renderSpans (std::vector<VoicedSpan>& spans, const Channels& xHi, double* const* y, int64_t M, int64_t o0, double sr,
                  const RenderOptions& o, const PowFn& pw, const analysis::RunOptions& run, RenderDebug* dbg)
{
    using analysis::f0detail::parallelFor;
    const int C = (int) xHi.in.size();
    // ---- the spans that reach into the window, and which part of it
    struct Live { VoicedSpan* v; int64_t q0, q1; };
    std::vector<Live> live;
    for (VoicedSpan& v : spans)
    {
        const double q0 = std::max (v.first(), (double) o0), q1 = std::min (v.last(), (double) (o0 + M));
        if (q1 > q0)
            live.push_back ({ &v, (int64_t) q0, (int64_t) q1 });
    }
    // ---- the models of the harmonics (render._harm_model), then what the blocks need per grain
    std::vector<HarmMarks> marks (live.size());
    const int64_t nLive = (int64_t) live.size();
    bool ok = parallelFor (nLive, 1, run.numThreads, run.cancel, [&] (int64_t b, int64_t e)
    {
        for (int64_t k = b; k < e; ++k)
        {
            VoicedSpan& v = *live[(size_t) k].v;
            spanKind (v, sr, o);
            if (wantsHarmonics (v, o))
                harmStart (v, C, sr, o, v.hm, marks[(size_t) k]);
        }
    });
    if (! ok)
        return false;
    struct Part { size_t k; int64_t b, e; };
    std::vector<Part> parts;
    for (size_t k = 0; k < live.size(); ++k)
        for (int64_t b = 0, nm = (int64_t) live[k].v->hm.K.size(); b < nm; b += kMarkBlock)
            parts.push_back ({ k, b, std::min (nm, b + kMarkBlock) });
    const int64_t nParts = (int64_t) parts.size();
    const Atan2Fn at2 { dbg != nullptr ? dbg->atan2Fn : nullptr };
    const double step = pw (10.0, 0.1 * o.harmStepDb);
    ok = parallelFor (nParts, 1, run.numThreads, run.cancel, [&] (int64_t b, int64_t e)
    {
        for (int64_t p = b; p < e; ++p)
        {
            VoicedSpan& v = *live[parts[(size_t) p].k].v;
            harmAnalyse (xHi, v.a, parts[(size_t) p].b, parts[(size_t) p].e, sr, o, step, v.hm, marks[parts[(size_t) p].k]);
        }
    });
    ok = ok && parallelFor (nLive, 1, run.numThreads, run.cancel, [&] (int64_t b, int64_t e)
    {
        for (int64_t k = b; k < e; ++k)
            if (! live[(size_t) k].v->hm.none())
                harmDelay (live[(size_t) k].v->a, sr, o, at2, live[(size_t) k].v->hm, marks[(size_t) k]);
    });
    marks = std::vector<HarmMarks>();
    ok = ok && parallelFor (nParts, 1, run.numThreads, run.cancel, [&] (int64_t b, int64_t e)
    {
        for (int64_t p = b; p < e; ++p)
            harmArcs (live[parts[(size_t) p].k].v->hm, at2, parts[(size_t) p].b, parts[(size_t) p].e);
    });
    ok = ok && parallelFor (nLive, 1, run.numThreads, run.cancel, [&] (int64_t b, int64_t e)
    {
        for (int64_t k = b; k < e; ++k)
        {
            VoicedSpan& v = *live[(size_t) k].v;
            if (! v.hm.none())
                harmArcSides (v.hm);
            spanArrays (v, sr, o, pw);
        }
    });
    if (! ok)
        return false;
    if (dbg != nullptr && dbg->keep)
        for (const Live& l : live)
            debugSpan (*l.v, *dbg);
    // ---- the output, block by block: each one gets its spans in their order
    SpanRule rule { xHi, o, {}, {}, wantedRule (o, pw) };
    for (const Live& l : live)
    {
        if (l.v->twoBand && rule.taps.empty())
            rule.taps = splitTaps (sr, o.hfSplitHz, o.hfFirS);
        if (! l.v->rho.empty() && rule.table.empty())
            rule.table = sincTable (o.fdHalf, o.fdBeta, o.sincQ);
    }
    const int64_t nBlocks = (M + kSpanBlock - 1) / kSpanBlock;
    std::vector<int64_t> at ((size_t) nBlocks + 1, 0);          // the spans of block b: list[at[b]] .. list[at[b + 1] - 1]
    for (const Live& l : live)
        for (int64_t b = (l.q0 - o0) / kSpanBlock; b <= (l.q1 - 1 - o0) / kSpanBlock; ++b)
            ++at[(size_t) b + 1];
    for (size_t b = 0; b < (size_t) nBlocks; ++b)
        at[b + 1] += at[b];
    std::vector<uint32_t> list ((size_t) at[(size_t) nBlocks]);
    {
        std::vector<int64_t> next (at.begin(), at.end() - 1);
        for (size_t k = 0; k < live.size(); ++k)
            for (int64_t b = (live[k].q0 - o0) / kSpanBlock; b <= (live[k].q1 - 1 - o0) / kSpanBlock; ++b)
                list[(size_t) next[(size_t) b]++] = (uint32_t) k;
    }
    const int64_t grain = std::max<int64_t> (1, nBlocks / (8 * (int64_t) std::max (1, run.numThreads)));
    return parallelFor (nBlocks, grain, run.numThreads, run.cancel, [&] (int64_t b, int64_t e)
    {
        BlockWork work;
        for (int64_t k = b; k < e && ! run.isCancelled(); ++k)
            for (int64_t i = at[(size_t) k]; i < at[(size_t) k + 1]; ++i)
            {
                const Live& l = live[list[(size_t) i]];
                renderBlock (*l.v, rule, y, o0, std::max (l.q0, o0 + k * kSpanBlock), std::min (l.q1, o0 + (k + 1) * kSpanBlock),
                             work);
            }
    });
}

} // namespace nazori::render::detail
