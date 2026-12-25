// Port of timemap.py (see TimeMap.h). Each function names its Python twin; the variables keep the Python's names, the
// loops its order (numba compiles them with fastmath off: every sum is sequential, every expression as written).
#include "TimeMap.h"

#include "../dsp/Common.h"
#include "../dsp/Simd2.h"     // two outputs of the Hann mean at a time (the same bits on every architecture)

#include <algorithm>

namespace nazori::aligner::detail
{

bool solveChain (const std::vector<int64_t>& nodeIn, const std::vector<double>& aIn, const std::vector<double>& wIn,
                 const std::vector<double>& lamIn, const std::vector<double>& loIn, const std::vector<double>& hiIn,
                 size_t K, double delta, double tol, int maxIter, ChainSolution& out, const std::atomic<bool>* cancel)
{
    // mirrors timemap.solve_chain (Mehrotra's predictor and corrector; the conditions and the elimination are
    // described there)
    const size_t m = K - 1, nd = aIn.size();
    const int64_t* node = nodeIn.data();
    const double *a = aIn.data(), *w = wIn.data(), *lam = lamIn.data();
    double sw = 0.0, sa = 0.0;
    for (size_t i = 0; i < nd; ++i)
    {
        sw += w[i];
        sa += w[i] * a[i];
    }
    std::vector<double> D (K, sa / sw), s (m, 0.0), p (m), q (m), y (m), z (m);
    for (size_t e = 0; e < m; ++e)
    {
        p[e] = -loIn[e];
        q[e] = hiIn[e];
        y[e] = kSolverStart / p[e];
        z[e] = kSolverStart / q[e];
    }
    std::vector<double> v (nd, 0.0), g1 (nd, delta), g2 (nd, delta), n1 (nd), n2 (nd);
    for (size_t i = 0; i < nd; ++i)
        n1[i] = n2[i] = kSolverStart / (w[i] * delta);
    std::vector<double> pivot (K), part (m) /* k_e / (S_e + k_e) */, grad (K), x (K), th (nd), rv (nd), b (nd), dv (nd),
        dn1 (nd), dn2 (nd), ds (m), dy (m), dz (m);
    // second-order terms of the corrector: data (c1, c2) and limits (c3, c4)
    std::vector<double> c1 (nd), c2 (nd), c3 (m), c4 (m);
    const double count = 2.0 * (double) (m + nd);
    int it = 0;
    double mu = 0.0, res = 0.0;
    for (it = 0; it <= maxIter; ++it)
    {
        if (isCancelled (cancel))
            return false;
        // residuals and mean complementarity
        std::fill (grad.begin(), grad.end(), 0.0);
        mu = 0.0;
        res = 0.0;
        for (size_t i = 0; i < nd; ++i)
        {
            rv[i] = D[(size_t) node[i]] - a[i] - (n1[i] - n2[i]) - v[i];
            grad[(size_t) node[i]] += w[i] * v[i];
            mu += w[i] * (n1[i] * g1[i] + n2[i] * g2[i]);
            res = pyMax (res, std::abs (rv[i]));
        }
        for (size_t e = 0; e < m; ++e)
        {
            const double t = lam[e] * s[e] - y[e] + z[e];
            grad[e + 1] += t;
            grad[e] -= t;
            mu += p[e] * y[e] + q[e] * z[e];
        }
        mu /= count;
        for (size_t k = 0; k < K; ++k)
            res = pyMax (res, std::abs (grad[k]));
        if ((mu < tol && res < 1e-6) || mu < 0.01 * tol || it == maxIter)
            break;
        // elimination
        std::fill (pivot.begin(), pivot.end(), 0.0);
        for (size_t i = 0; i < nd; ++i)
        {
            th[i] = 1.0 / (1.0 + n1[i] / g1[i] + n2[i] / g2[i]);
            pivot[(size_t) node[i]] += w[i] * th[i];
        }
        for (size_t e = 0; e < m; ++e)
        {
            const double spring = lam[e] + y[e] / p[e] + z[e] / q[e];
            const double t = pivot[e];
            pivot[e] = t + spring;
            part[e] = spring / (t + spring);
            pivot[e + 1] += t * part[e];
        }
        double aim = 0.0;
        std::fill (c1.begin(), c1.end(), 0.0);
        std::fill (c2.begin(), c2.end(), 0.0);
        std::fill (c3.begin(), c3.end(), 0.0);
        std::fill (c4.begin(), c4.end(), 0.0);
        double step = 1.0;
        for (int stage = 0; stage < 2; ++stage)
        {
            for (size_t k = 0; k < K; ++k)
                x[k] = -grad[k];
            for (size_t i = 0; i < nd; ++i)
            {
                const double r1 = aim / w[i] - n1[i] * g1[i] - c1[i];
                const double r2 = aim / w[i] - n2[i] * g2[i] - c2[i];
                b[i] = rv[i] - r1 / g1[i] + r2 / g2[i];
                x[(size_t) node[i]] -= w[i] * th[i] * b[i];
            }
            for (size_t e = 0; e < m; ++e)
            {
                const double t = (aim - p[e] * y[e] - c3[e]) / p[e] - (aim - q[e] * z[e] - c4[e]) / q[e];
                x[e + 1] += t;
                x[e] -= t;
            }
            for (size_t e = 0; e < m; ++e)
                x[e + 1] += part[e] * x[e];
            for (size_t k = 0; k < K; ++k)
                x[k] /= pivot[k];
            for (size_t e = m; e-- > 0;)
                x[e] += part[e] * x[e + 1];
            // the other steps, and the longest step that keeps every gap and multiplier >= 0
            step = 1.0;
            for (size_t i = 0; i < nd; ++i)
            {
                const double t = th[i] * (x[(size_t) node[i]] + b[i]);
                dv[i] = t;
                dn1[i] = (aim / w[i] - n1[i] * g1[i] - c1[i] + n1[i] * t) / g1[i];
                dn2[i] = (aim / w[i] - n2[i] * g2[i] - c2[i] - n2[i] * t) / g2[i];
                if (t > 0.0 && step * t > g1[i])
                    step = g1[i] / t;
                if (t < 0.0 && -step * t > g2[i])
                    step = -g2[i] / t;
                if (dn1[i] < 0.0 && -step * dn1[i] > n1[i])
                    step = -n1[i] / dn1[i];
                if (dn2[i] < 0.0 && -step * dn2[i] > n2[i])
                    step = -n2[i] / dn2[i];
            }
            for (size_t e = 0; e < m; ++e)
            {
                const double t = x[e + 1] - x[e];
                ds[e] = t;
                dy[e] = (aim - p[e] * y[e] - c3[e] - y[e] * t) / p[e];
                dz[e] = (aim - q[e] * z[e] - c4[e] + z[e] * t) / q[e];
                if (t < 0.0 && -step * t > p[e])
                    step = -p[e] / t;
                if (t > 0.0 && step * t > q[e])
                    step = q[e] / t;
                if (dy[e] < 0.0 && -step * dy[e] > y[e])
                    step = -y[e] / dy[e];
                if (dz[e] < 0.0 && -step * dz[e] > z[e])
                    step = -z[e] / dz[e];
            }
            if (stage == 0)
            {
                double aff = 0.0;
                for (size_t i = 0; i < nd; ++i)
                {
                    aff += w[i] * ((n1[i] + step * dn1[i]) * (g1[i] - step * dv[i])
                                   + (n2[i] + step * dn2[i]) * (g2[i] + step * dv[i]));
                    c1[i] = -dn1[i] * dv[i];
                    c2[i] = dn2[i] * dv[i];
                }
                for (size_t e = 0; e < m; ++e)
                {
                    aff += (p[e] + step * ds[e]) * (y[e] + step * dy[e]) + (q[e] - step * ds[e]) * (z[e] + step * dz[e]);
                    c3[e] = ds[e] * dy[e];
                    c4[e] = -ds[e] * dz[e];
                }
                const double t = aff / count / mu;
                aim = t * t * t * mu;
            }
        }
        step = step == 1.0 ? 0.9995 : 0.99 * step;
        for (size_t k = 0; k < K; ++k)
            D[k] += step * x[k];
        for (size_t i = 0; i < nd; ++i)
        {
            v[i] += step * dv[i];
            g1[i] -= step * dv[i];
            g2[i] += step * dv[i];
            n1[i] += step * dn1[i];
            n2[i] += step * dn2[i];
        }
        for (size_t e = 0; e < m; ++e)
        {
            s[e] += step * ds[e];
            p[e] += step * ds[e];
            q[e] -= step * ds[e];
            y[e] += step * dy[e];
            z[e] += step * dz[e];
        }
    }
    out.D = std::move (D);
    out.iterations = it;
    out.mu = mu;
    out.residual = res;
    return true;
}

//==============================================================================
bool smoothRuns (const std::vector<double>& x, const std::vector<int8_t>& kind, int64_t half, std::vector<double>& out,
                 const std::atomic<bool>* cancel)
{
    // mirrors timemap._smooth_runs
    constexpr double kPi = 3.141592653589793;     // np.pi
    const int64_t n = (int64_t) x.size();
    out = x;
    const int64_t width = 2 * half + 1;
    std::vector<double> h ((size_t) width);
    double tot = 0.0;
    for (int64_t k = -half; k <= half; ++k)
    {
        h[(size_t) (k + half)] = 1.0 + std::cos (kPi * (double) k / ((double) half + 1.0));
        tot += h[(size_t) (k + half)];
    }
    std::vector<double> ext;                       // one run with its mirrored values on either side
    int64_t a = 0;
    while (a < n)
    {
        int64_t b = a + 1;
        while (b < n && kind[(size_t) b] == kind[(size_t) a])
            ++b;
        const int64_t L = b - a;
        if (kind[(size_t) a] != kCellRigid && L > 1)
        {
            // ext[half + i] = x[a + i]; outside: j = (i + k) % (2 L), mirrored where j >= L
            ext.resize ((size_t) (L + 2 * half));
            for (int64_t i = -half; i < L + half; ++i)
            {
                int64_t j = i % (2 * L);
                if (j < 0)
                    j += 2 * L;
                if (j >= L)
                    j = 2 * L - 1 - j;
                ext[(size_t) (i + half)] = x[(size_t) (a + j)];
            }
            // acc = sum over k of h[k + half] * x[..], in the order of k: two neighbouring outputs per register
            int64_t i = 0;
            for (; i + 1 < L; i += 2)
            {
                if ((i & 4095) == 0 && isCancelled (cancel))
                    return false;
                const double* e = ext.data() + i;
                __m128d acc = _mm_setzero_pd();
                for (int64_t k = 0; k < width; ++k)
                    acc = _mm_add_pd (acc, _mm_mul_pd (_mm_set1_pd (h[(size_t) k]), _mm_loadu_pd (e + k)));
                double two[2];
                _mm_storeu_pd (two, acc);
                out[(size_t) (a + i)] = two[0] / tot;
                out[(size_t) (a + i + 1)] = two[1] / tot;
            }
            for (; i < L; ++i)
            {
                double acc = 0.0;
                for (int64_t k = 0; k < width; ++k)
                    acc += h[(size_t) k] * ext[(size_t) (i + k)];
                out[(size_t) (a + i)] = acc / tot;
            }
        }
        a = b;
    }
    return true;
}

//==============================================================================
int64_t fitMapHop (double hopS) noexcept
{
    // mirrors the hop check of timemap.fit_map (the ValueError becomes a 0 return)
    if (! (hopS > 0.0 && hopS <= analysis::kMaxHopS))
        return 0;
    const int64_t sub = iround (0.5 * hopS / kMapStepS);
    return sub < 1 || std::abs ((double) (2 * sub) * kMapStepS - hopS) > 1e-12 ? 0 : sub;
}

bool fitMap (const std::vector<int8_t>& classes, double hopS, const std::vector<double>& path,
             const std::vector<uint8_t>& evidence, const std::vector<double>& kappa,
             const std::vector<PhraseInfo>& phrases, int64_t nGrid, double slopeLo, double slopeHi,
             const AlignConfig& cfg, bool protect, std::vector<double>& tau, std::vector<uint8_t>& kept, MapStats& stats,
             const std::atomic<bool>* cancel)
{
    // mirrors timemap.fit_map
    const double dt = kMapStepS;
    const int64_t sub = fitMapHop (hopS);                        // 1 ms cells per 5 ms cell
    const double h = (double) sub * dt;
    const int64_t N = (int64_t) classes.size();
    const int64_t n = 2 * N - 1, m = 2 * N - 2;
    const int64_t nc = std::max<int64_t> (nGrid - 1, 0);
    stats = MapStats();

    // ---- data: path positions of phrases that follow their own path, the shift of those moved as a block
    std::vector<double> a ((size_t) n, 0.0), w ((size_t) n, 0.0);
    std::vector<uint8_t> fixed ((size_t) m, 0);                  // cells that are rigid whatever the data say
    int64_t first = 0, last = 0;                                 // first and last position of the path
    bool anyOwn = false;
    for (const auto& p : phrases)
    {
        if (p.rigidMove)
        {
            for (int64_t k = p.a; k < p.b; ++k)
            {
                a[(size_t) (2 * k)] = p.shiftNb;
                w[(size_t) (2 * k)] = cfg.mapBlockWeight;
            }
            for (int64_t c = std::max<int64_t> (2 * p.a - 1, 0); c < std::min<int64_t> (2 * p.b - 1, m); ++c)
                fixed[(size_t) c] = 1;
        }
        else
        {
            for (int64_t k = p.a; k < p.b; ++k)
                if (evidence[(size_t) k] && std::isfinite (path[(size_t) k]))
                {
                    a[(size_t) (2 * k)] = path[(size_t) k];
                    const double sharp = npClip (kappa[(size_t) k], cfg.mapKappaMin, 1.0);
                    w[(size_t) (2 * k)] = cfg.mapWeight * (sharp * sharp);
                    first = anyOwn ? std::min (first, 2 * k) : 2 * k;
                    last = std::max (last, 2 * k);
                    anyOwn = true;
                }
        }
    }
    if (anyOwn)
    {
        std::fill (w.begin(), w.begin() + first, 0.0);           // blocks beyond them go with them
        std::fill (w.begin() + last + 1, w.end(), 0.0);
    }
    std::fill (fixed.begin(), fixed.begin() + first, (uint8_t) 1);
    std::fill (fixed.begin() + last, fixed.end(), (uint8_t) 1);  // (no such position: one block, all have one shift)
    std::vector<size_t> data;
    for (size_t i = 0; i < w.size(); ++i)
        if (w[i] > 0.0)
            data.push_back (i);
    if (data.empty())
        return false;

    // ---- cells: kind, limits of s, stiffness
    std::vector<int8_t> kind ((size_t) m);
    std::vector<uint8_t> keep ((size_t) m);                      // consonants and short breaths: not stretched
    for (int64_t c = 0; c < m; ++c)
    {
        const int8_t cls = classes[(size_t) ((c + 1) / 2)];
        kind[(size_t) c] = cls == dsp::kClsSilence ? kCellSilence : kCellSound;
        keep[(size_t) c] = cls == dsp::kClsConsonant || cls == dsp::kClsBreath;
    }
    const int64_t edge = iround (cfg.longUnvoicedEdgeS / h);
    for (const auto& r : runs (keep))                            // _runs (unvoiced)
        if (r.second - r.first > iround (cfg.longUnvoicedS / h))
        {
            const auto in = pySlice (r.first + edge, r.second - edge, m);
            for (int64_t c = in.first; c < in.second; ++c)
            {
                kind[(size_t) c] = kCellLongUnvoiced;
                keep[(size_t) c] = 0;
            }
        }
    if (! protect)
        std::fill (keep.begin(), keep.end(), (uint8_t) 0);

    // fit (kind, rigid): D of every node (s); false when cancelled
    ChainSolution sol;
    auto fit = [&] (const std::vector<int8_t>& kinds, const std::vector<uint8_t>& rigid, std::vector<double>& d) {
        std::vector<double> lam, lo, hi;                         // of the free cells
        std::vector<int64_t> node ((size_t) n);                  // unknown of every node
        node[0] = 0;
        for (size_t c = 0; c < (size_t) m; ++c)
        {
            node[c + 1] = node[c] + (rigid[c] ? 0 : 1);
            if (rigid[c])
                continue;
            double l = slopeLo - 1.0, u = slopeHi - 1.0, stiff = 1.0;
            if (kinds[c] == kCellSilence)
            {
                l = cfg.silenceSlopeMin - 1.0;
                u = cfg.silenceSlopeMax - 1.0;
                stiff = cfg.mapStiffSilence;
            }
            else if (kinds[c] == kCellLongUnvoiced)
            {
                l = cfg.longUnvoicedSlopeLo - 1.0;
                u = cfg.longUnvoicedSlopeHi - 1.0;
            }
            else if (kinds[c] == kCellReleased)
            {
                stiff = cfg.mapStiffReleased;
            }
            lam.push_back (stiff);
            lo.push_back (l);
            hi.push_back (u);
        }
        std::vector<int64_t> dn (data.size());
        std::vector<double> da (data.size()), dw (data.size());
        for (size_t i = 0; i < data.size(); ++i)
        {
            dn[i] = node[data[i]];
            da[i] = a[data[i]] / h;
            dw[i] = w[data[i]];
        }
        if (! solveChain (dn, da, dw, lam, lo, hi, (size_t) node.back() + 1, cfg.mapDeltaS / h, kSolverTol,
                          kSolverMaxIter, sol, cancel))
            return false;
        d.resize ((size_t) n);
        for (size_t i = 0; i < d.size(); ++i)
            d[i] = sol.D[(size_t) node[i]] * h;
        stats.iterations += sol.iterations;
        return true;
    };

    // ---- which consonants give? then the map
    std::vector<double> d;
    std::vector<uint8_t> free ((size_t) m);                      // keep & ~fixed
    for (size_t c = 0; c < free.size(); ++c)
        free[c] = keep[c] && ! fixed[c];
    const auto cons = runs (free);
    if (! cons.empty())
    {
        std::vector<int8_t> soft (kind);
        for (size_t c = 0; c < soft.size(); ++c)
            if (free[c])
                soft[c] = kCellReleased;
        if (! fit (soft, fixed, d))
            return false;
        for (const auto& r : cons)
            if (std::abs (d[(size_t) r.second] - d[(size_t) r.first]) > cfg.mapReleaseS)
            {
                std::fill (kind.begin() + r.first, kind.begin() + r.second, (int8_t) kCellReleased);
                std::fill (keep.begin() + r.first, keep.begin() + r.second, (uint8_t) 0);
                ++stats.releasedRuns;
            }
    }
    stats.consonantRuns = (int64_t) cons.size();
    std::vector<uint8_t> rigid ((size_t) m);
    for (size_t c = 0; c < rigid.size(); ++c)
        rigid[c] = keep[c] || fixed[c];
    if (! fit (kind, rigid, d))
        return false;

    // ---- 1 ms grid: change of the displacement per cell, smoothed inside the runs of one kind
    std::vector<double> fine ((size_t) nc, 0.0), smooth;
    std::vector<int8_t> fkind ((size_t) nc, kCellRigid);
    kept.assign ((size_t) nc, 0);
    for (int64_t g = 0; g < std::min<int64_t> (m * sub, nc); ++g)
    {
        const size_t c = (size_t) (g / sub);
        fine[(size_t) g] = (d[c + 1] - d[c]) / (double) sub;
        fkind[(size_t) g] = rigid[c] ? (int8_t) kCellRigid : kind[c];
        kept[(size_t) g] = keep[c];
    }
    if (! smoothRuns (fine, fkind, iround (0.5 * cfg.mapSmoothS / dt), smooth, cancel))
        return false;
    tau.resize ((size_t) std::max<int64_t> (nGrid, 0));
    double run = 0.0;                                            // np.cumsum
    for (int64_t g = 0; g < nGrid; ++g)
    {
        if (g > 0)
            run += smooth[(size_t) g - 1];
        tau[(size_t) g] = (double) g * dt + (d[0] + run);
    }
    return true;
}

} // namespace nazori::aligner::detail
