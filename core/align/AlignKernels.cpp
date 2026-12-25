// The numba kernels of proto/nazori/align.py (and the small numpy helpers around them), ported operation for
// operation: numba compiles them with fastmath=False, so every sum is sequential in index order and every expression
// is evaluated as written; this file keeps both. Each function names its Python twin.
#include "AlignInternal.h"

#include "../dsp/Numeric.h"

#include <algorithm>
#include <cstdlib>

namespace nazori::aligner::detail
{

std::vector<std::pair<int64_t, int64_t>> runs (const std::vector<uint8_t>& mask)
{
    // mirrors align._runs
    std::vector<std::pair<int64_t, int64_t>> out;
    const size_t n = mask.size();
    size_t i = 0;
    while (i < n)
    {
        if (! mask[i])
        {
            ++i;
            continue;
        }
        size_t k = i;
        while (k < n && mask[k])
            ++k;
        out.emplace_back ((int64_t) i, (int64_t) k);
        i = k;
    }
    return out;
}

int64_t gridRatio (double hf) noexcept
{
    // mirrors align._grid_ratio (the assertion becomes a 0 return; so does a hop the Python's _iround raises on,
    // NaN / inf, and one beyond analysis::kMaxHopS, before the conversion)
    if (! (hf > 0.0 && hf <= analysis::kMaxHopS))
        return 0;
    const int64_t R = iround (hf / kMapStepS);
    if (R >= 1 && std::abs ((double) R * kMapStepS - hf) < 1e-12)
        return R;
    return 0;
}

//==============================================================================
Packed pack (const analysis::Features& f)
{
    // mirrors align._pack (and _clean)
    Packed p;
    p.n = f.n;
    p.nEnv = f.n > 0 ? f.envelope.size() / f.n : (size_t) analysis::kNCeps;
    p.nOn = f.n > 0 ? f.onset.size() / f.n : (size_t) analysis::kNOnsetBands;
    auto clean = [] (double v) { return std::isfinite (v) ? v : 0.0; };
    p.env.resize (f.envelope.size());
    std::vector<double> sq (p.nEnv);
    for (size_t i = 0; i < f.n; ++i)
    {
        const double* src = f.envelope.data() + i * p.nEnv;
        double* dst = p.env.data() + i * p.nEnv;
        for (size_t k = 0; k < p.nEnv; ++k)
        {
            dst[k] = clean (src[k]);
            sq[k] = dst[k] * dst[k];
        }
        const double nrm = std::sqrt (dsp::npSum (sq.data(), sq.size()));     // np.sqrt ((env ** 2).sum (axis=1))
        const bool ok = nrm > 1e-9;
        const double den = nrm > 1e-9 ? nrm : 1e-9;                          // np.maximum (nrm, 1e-9)
        for (size_t k = 0; k < p.nEnv; ++k)
            dst[k] = ok ? dst[k] / den : 0.0;
    }
    p.onset.resize (f.onset.size());
    for (size_t i = 0; i < f.onset.size(); ++i)
        p.onset[i] = clean (f.onset[i]);
    p.energy.resize (f.n);
    for (size_t i = 0; i < f.n; ++i)
        p.energy[i] = clean (f.energy[i]);
    p.voiced.resize (f.n);
    for (size_t i = 0; i < f.n; ++i)
        p.voiced[i] = f.voiced[i] ? 1 : 0;
    p.semitones = f.semitones;
    p.slope = f.slope;
    p.classes = f.classes;
    return p;
}

Weights makeWeights (const AlignConfig& cfg, bool usePitch, bool voicing, bool slope) noexcept
{
    // mirrors align._weights
    Weights w;
    w.w[0] = cfg.wEnv;
    w.w[1] = cfg.wOnset;
    w.w[2] = cfg.wEnergy;
    w.w[3] = voicing ? cfg.wVoicing : 0.0;
    w.w[4] = usePitch ? cfg.wPitch : 0.0;
    w.w[5] = cfg.pitchCapSt;
    w.w[6] = (usePitch && slope) ? cfg.wSlope : 0.0;
    w.w[7] = cfg.slopeCap;
    w.w[8] = cfg.silCost;
    w.w[9] = cfg.wSilmis;
    return w;
}

double CostModel::cost (int64_t i, int64_t j) const noexcept
{
    // mirrors align._cost
    const double* wt = w.w;
    const int8_t ci = t->classes[(size_t) i], cj = r->classes[(size_t) j];
    if (ci == 0 && cj == 0)
        return wt[8];
    double dot = 0.0;
    double c0 = 0.0;
    if (ci == 0 || cj == 0)
        c0 = wt[9];
    const double* et = t->env.data() + (size_t) i * t->nEnv;
    const double* er = r->env.data() + (size_t) j * r->nEnv;
    for (size_t k = 0; k < t->nEnv; ++k)
        dot += et[k] * er[k];
    double c = c0 + wt[0] * (1.0 - dot);
    double on = 0.0;
    const double* ot = t->onset.data() + (size_t) i * t->nOn;
    const double* orr = r->onset.data() + (size_t) j * r->nOn;
    for (size_t k = 0; k < t->nOn; ++k)
        on += std::abs (ot[k] - orr[k]);
    c += wt[1] * on + wt[2] * std::abs (t->energy[(size_t) i] - r->energy[(size_t) j]);
    const int8_t vi = t->voiced[(size_t) i], vj = r->voiced[(size_t) j];
    if (vi != vj)
    {
        c += wt[3];
    }
    else if (vi == 1)
    {
        if (wt[4] > 0.0)
        {
            const double a = t->semitones[(size_t) i], b = r->semitones[(size_t) j];
            if (a == a && b == b)
            {
                const double d = std::abs (a - b - poff);
                c += wt[4] * (d < wt[5] ? d : wt[5]);
            }
        }
        if (wt[6] > 0.0)
        {
            const double a = t->slope[(size_t) i], b = r->slope[(size_t) j];
            if (a == a && b == b)
            {
                const double d = std::abs (a - b);
                c += wt[6] * (d < wt[7] ? d : wt[7]);
            }
        }
    }
    return c;
}

namespace
{
    /** align._penalty */
    inline double penalty (int8_t ci, int8_t cj, double penV, double penO, double penS) noexcept
    {
        if (ci == 3 || cj == 3)
            return penV;
        if (ci == 0 && cj == 0)
            return penS;
        return penO;
    }
}

//==============================================================================
double dtwBand (const int64_t* lo, const int64_t* hi, int64_t i0, int64_t i1, int64_t M, const CostModel& cm,
                double wDiag, double wSide, double penV, double penO, double penS, double skip, const int64_t* centre,
                double priorW, const int8_t* gapT, const int8_t* gapR, double gap, std::vector<int64_t>& pi,
                std::vector<int64_t>& pj, const std::atomic<bool>* cancel)
{
    // mirrors align._dtw_band (ties keep the first candidate in the order start, diagonal, (1,0), (0,1))
    pi.clear();
    pj.clear();
    const int64_t N = i1 - i0 + 1;
    int64_t W = 0;
    for (int64_t r = 0; r < N; ++r)
        W = std::max (W, hi[i0 + r] - lo[i0 + r] + 1);
    if (N <= 0 || W <= 0)
        return kInf;
    std::vector<uint8_t> bp ((size_t) N * (size_t) W, 255);    // 0 diag, 1 from (i-1, j), 2 from (i, j-1), 3 start
    std::vector<double> prev ((size_t) W, kInf), cur ((size_t) W, kInf);
    double bestEnd = kInf;
    int64_t endR = -1, endK = -1;
    const int8_t* ct = cm.t->classes.data();
    const int8_t* cr = cm.r->classes.data();
    for (int64_t r = 0; r < N; ++r)
    {
        if ((r & 255) == 0 && isCancelled (cancel))
            return kInf;
        const int64_t i = i0 + r;
        const int64_t l = lo[i];
        std::fill (cur.begin(), cur.end(), kInf);
        const int64_t lp = r > 0 ? lo[i - 1] : 0;
        uint8_t* bpRow = bp.data() + (size_t) r * (size_t) W;
        for (int64_t k = std::max<int64_t> (0, -l); k < W; ++k)
        {
            const int64_t j = l + k;
            if (j >= M || j > hi[i])
                break;
            const double c = cm.cost (i, j);
            double p = 0.0;
            if (priorW > 0.0)
                p = priorW * (double) std::llabs (j - centre[i]);
            const double pen = penalty (ct[i], cr[j], penV, penO, penS);
            const double side = wSide * (c + p) + pen;
            double sideV = side;                       // (1,0): target advances
            if (gapR[j] == 1)
            {
                double g = wSide * c + pen;
                if (gap < g)
                    g = gap;
                sideV = g + wSide * p;
            }
            double sideH = side;                       // (0,1): reference advances
            if (gapT[i] == 1)
            {
                double g = wSide * c + pen;
                if (gap < g)
                    g = gap;
                sideH = g + wSide * p;
            }
            double best = kInf;
            uint8_t b = 255;
            if (r == 0)
            {
                best = wDiag * (c + p);
                b = 3;
            }
            else if (j == 0)
            {
                const double s = skip * (double) r + wDiag * (c + p);
                if (s < best)
                {
                    best = s;
                    b = 3;
                }
            }
            if (r > 0)
            {
                int64_t kp = j - 1 - lp;
                if (0 <= kp && kp < W && prev[(size_t) kp] < kInf)
                {
                    const double v = prev[(size_t) kp] + wDiag * (c + p);
                    if (v < best)
                    {
                        best = v;
                        b = 0;
                    }
                }
                kp = j - lp;
                if (0 <= kp && kp < W && prev[(size_t) kp] < kInf)
                {
                    const double v = prev[(size_t) kp] + sideV;
                    if (v < best)
                    {
                        best = v;
                        b = 1;
                    }
                }
            }
            if (k > 0 && cur[(size_t) k - 1] < kInf)
            {
                const double v = cur[(size_t) k - 1] + sideH;
                if (v < best)
                {
                    best = v;
                    b = 2;
                }
            }
            cur[(size_t) k] = best;
            bpRow[k] = b;
            if (best < kInf && (r == N - 1 || j == M - 1))
            {
                const double e = best + skip * (double) (N - 1 - r);
                if (e < bestEnd)
                {
                    bestEnd = e;
                    endR = r;
                    endK = k;
                }
            }
        }
        std::swap (prev, cur);
    }
    if (endR < 0)
        return kInf;
    // back-track
    int64_t r = endR, k = endK;
    while (true)
    {
        const int64_t i = i0 + r;
        const int64_t j = lo[i] + k;
        pi.push_back (i);
        pj.push_back (j);
        const uint8_t b = bp[(size_t) r * (size_t) W + (size_t) k];
        if (b == 3 || b == 255)
            break;
        if (b == 0)
        {
            --r;
            k = j - 1 - lo[i0 + r];
        }
        else if (b == 1)
        {
            --r;
            k = j - lo[i0 + r];
        }
        else
        {
            --k;
        }
    }
    std::reverse (pi.begin(), pi.end());
    std::reverse (pj.begin(), pj.end());
    return bestEnd;
}

std::vector<double> lagScan (const std::vector<int64_t>& rows, const int64_t* centre, int64_t Ls, int64_t M,
                             const CostModel& cm, double cap, const std::atomic<bool>* cancel)
{
    // mirrors align._lag_scan
    std::vector<double> out ((size_t) (2 * Ls + 1));
    for (int64_t li = 0; li < 2 * Ls + 1; ++li)
    {
        if ((li & 15) == 0 && isCancelled (cancel))
            return out;
        const int64_t l = li - Ls;
        double acc = 0.0;
        for (size_t n = 0; n < rows.size(); ++n)
        {
            const int64_t i = rows[n];
            const int64_t j = centre[i] + l;
            if (j < 0 || j >= M)
            {
                acc += cap;
            }
            else
            {
                const double c = cm.cost (i, j);
                acc += c < cap ? c : cap;
            }
        }
        out[(size_t) li] = acc / (double) std::max<size_t> (rows.size(), 1);
    }
    return out;
}

RowSums rowSums (const std::vector<int64_t>& rows, const std::vector<int64_t>& cols, int64_t half, int64_t step,
                 int64_t minFrames, const CostModel& cm)
{
    // mirrors align._row_sums (order statistics number int (0.05 (k - 1)) and k // 2, no interpolation)
    const int64_t M = (int64_t) cm.r->n;
    const int8_t* cr = cm.r->classes.data();
    std::vector<double> buf;
    buf.reserve ((size_t) (std::min (2 * half, M) / step + 2));
    RowSums s;
    for (size_t n = 0; n < rows.size(); ++n)
    {
        const int64_t i = rows[n];
        buf.clear();
        for (int64_t j = std::max<int64_t> (0, cols[n] - half); j < std::min<int64_t> (M, cols[n] + half + 1); j += step)
            if (cr[j] != 0)
                buf.push_back (cm.cost (i, j));
        const int64_t k = (int64_t) buf.size();
        if (k < minFrames)
            continue;
        const auto mid = buf.begin() + k / 2, low = buf.begin() + (int64_t) (0.05 * (double) (k - 1));
        std::nth_element (buf.begin(), mid, buf.end());              // q = np.sort (buf[:k]): two of its values
        const double q50 = *mid;
        std::nth_element (buf.begin(), low, mid == low ? buf.end() : mid);
        s.path += cm.cost (i, cols[n]);
        s.q05 += *low;
        s.q50 += q50;
    }
    return s;
}

double movedRatio (const std::vector<int64_t>& rows, const std::vector<int64_t>& cols, int64_t lo, int64_t hi,
                   const CostModel& cm) noexcept
{
    // mirrors align._moved_ratio
    const int64_t M = (int64_t) cm.r->n;
    const int8_t* cr = cm.r->classes.data();
    const size_t n = rows.size();
    double own = 0.0;
    for (size_t q = 0; q < n; ++q)
        own += cm.cost (rows[q], cols[q]);
    double best = kInf;
    int64_t moves = 0;
    for (int64_t k = lo; k <= hi; k += kMoveStep)
        for (const int64_t sign : { -1, 1 })
        {
            double s = 0.0;
            size_t m = 0;
            for (size_t q = 0; q < n; ++q)
            {
                const int64_t j = cols[q] + sign * k;
                if (0 <= j && j < M && cr[j] != 0)
                {
                    s += cm.cost (rows[q], j);
                    ++m;
                }
            }
            if (2 * m >= n)
            {
                ++moves;
                best = pyMin (best, s / (double) m);
            }
        }
    if (moves < kMovesMin)
        return 1.0;
    return pyMin (own / (double) n / pyMax (best, 1e-9), 2.0);
}

std::pair<double, double> melodyFit (const std::vector<int64_t>& rows, const std::vector<int64_t>& cols, int64_t lo,
                                     int64_t hi, const std::vector<double>& stT, const std::vector<double>& stR,
                                     double interval, double cap, int64_t minPairs) noexcept
{
    // mirrors align._melody_fit
    const int64_t M = (int64_t) stR.size();
    double own = 0.0;
    int64_t pairs = 0;
    for (size_t q = 0; q < rows.size(); ++q)
    {
        const double d = stT[(size_t) rows[q]] - stR[(size_t) cols[q]];
        if (d == d)
        {
            own += pyMin (std::abs (d - interval), cap);
            ++pairs;
        }
    }
    double best = kInf;
    int64_t moves = 0;
    for (int64_t k = lo; k <= hi; k += kMoveStep)
        for (const int64_t sign : { -1, 1 })
        {
            double s = 0.0;
            int64_t m = 0;
            for (size_t q = 0; q < rows.size(); ++q)
            {
                const int64_t j = cols[q] + sign * k;
                if (0 <= j && j < M)
                {
                    const double d = stT[(size_t) rows[q]] - stR[(size_t) j];
                    if (d == d)
                    {
                        s += pyMin (std::abs (d - interval), cap);
                        ++m;
                    }
                }
            }
            if (m >= minPairs && 2 * m >= pairs)
            {
                ++moves;
                best = pyMin (best, s / (double) m);
            }
        }
    if (pairs < minPairs || moves < kMovesMin)
        return { 0.0, 0.0 };
    return { own / (double) pairs, best };
}

double alike (const Packed& p, const std::vector<int64_t>& frames, int64_t lo, int64_t hi)
{
    // mirrors align._alike
    std::vector<uint8_t> own (p.n + (size_t) hi, 0);
    for (const int64_t i : frames)
        own[(size_t) i] = 1;
    double best = 1.0;
    for (int64_t k = lo; k <= hi; k += kMoveStep)
    {
        double s = 0.0;
        int64_t m = 0;
        for (const int64_t i : frames)
            if (own[(size_t) (i + k)])
            {
                double dot = 0.0;
                const double *a = p.env.data() + (size_t) i * p.nEnv, *b = p.env.data() + (size_t) (i + k) * p.nEnv;
                for (size_t c = 0; c < p.nEnv; ++c)
                    dot += a[c] * b[c];
                s += 1.0 - dot;
                ++m;
            }
        if (m >= kAlikeMin && (double) m >= kAlikeShare * (double) frames.size())
            best = pyMin (best, s / (double) m);
    }
    return best;
}

std::vector<double> sharpness (const std::vector<int64_t>& rows, const std::vector<int64_t>& cols, const CostModel& cm)
{
    // mirrors align._sharpness
    const int64_t N = (int64_t) cm.t->n, M = (int64_t) cm.r->n;
    std::vector<double> val ((size_t) N, 0.0), out ((size_t) N, 0.0);
    std::vector<uint8_t> has ((size_t) N, 0);
    for (size_t n = 0; n < rows.size(); ++n)
    {
        const int64_t i = rows[n], j = cols[n];
        if (j < 0 || j >= M)
            continue;
        double best = kInf;
        for (const int64_t side : { 1, -1 })
        {
            double acc = 0.0;
            int cnt = 0;
            for (int64_t d = kSharpFrom; d <= kSharpTo; ++d)
            {
                const int64_t jj = j + side * d;
                if (0 <= jj && jj < M)
                {
                    acc += cm.cost (i, jj);
                    ++cnt;
                }
            }
            if (cnt > 0 && acc / (double) cnt < best)
                best = acc / (double) cnt;
        }
        if (best < kInf)
        {
            val[(size_t) i] = best - cm.cost (i, j);
            has[(size_t) i] = 1;
        }
    }
    for (int64_t i = 0; i < N; ++i)
    {
        double acc = 0.0;
        int cnt = 0;
        for (int64_t k = std::max<int64_t> (0, i - kSharpAvg); k < std::min<int64_t> (N, i + kSharpAvg + 1); ++k)
            if (has[(size_t) k])
            {
                acc += val[(size_t) k];
                ++cnt;
            }
        if (cnt > 0)
            out[(size_t) i] = acc / (double) cnt;
    }
    return out;
}

void smoothContour (const std::vector<double>& st, int64_t half, int64_t bridge, std::vector<double>& out,
                    std::vector<double>& slope)
{
    // mirrors align._smooth_contour
    const int64_t n = (int64_t) st.size();
    out.assign ((size_t) n, kNaN);
    slope.assign ((size_t) n, kNaN);
    std::vector<double> z ((size_t) n), y ((size_t) n);
    int64_t i = 0;
    while (i < n)
    {
        if (st[(size_t) i] != st[(size_t) i])
        {
            ++i;
            continue;
        }
        const int64_t a = i;
        int64_t last = i;
        z[0] = st[(size_t) a];
        int64_t k = i + 1;
        while (k < n && k - last <= bridge + 1)
        {
            if (st[(size_t) k] == st[(size_t) k])
            {
                const double sl = st[(size_t) last], sk = st[(size_t) k];
                for (int64_t g = last + 1; g <= k; ++g)
                    z[(size_t) (g - a)] = sl + (sk - sl) * (double) (g - last) / (double) (k - last);
                last = k;
            }
            ++k;
        }
        const int64_t L = last + 1 - a;
        for (int64_t g = 0; g < L; ++g)
        {
            const int64_t m = std::min (half, std::min (g, L - 1 - g));
            double acc = 0.0;
            for (int64_t q = g - m; q <= g + m; ++q)
                acc += z[(size_t) q];
            y[(size_t) g] = acc / (double) (2 * m + 1);
        }
        for (int64_t g = 0; g < L; ++g)
            if (st[(size_t) (a + g)] == st[(size_t) (a + g)])
            {
                out[(size_t) (a + g)] = y[(size_t) g];
                const int64_t lo = std::max<int64_t> (g - 1, 0), hi = std::min<int64_t> (g + 1, L - 1);
                slope[(size_t) (a + g)] = hi > lo ? (y[(size_t) hi] - y[(size_t) lo]) / (double) (hi - lo) : 0.0;
            }
        i = last + 1;
    }
}

double longRunShare (const std::vector<int64_t>& pi, const std::vector<int64_t>& pj, size_t first, size_t last,
                     const std::vector<uint8_t>& skip, int64_t runMin) noexcept
{
    // mirrors align._long_run_share
    int64_t steps = 0, longSteps = 0, run = 0;
    for (size_t k = first + 1; k < last; ++k)
    {
        if (skip[(size_t) pi[k]] || skip[(size_t) pi[k - 1]])
        {
            if (run >= runMin)
                longSteps += run;
            run = 0;
            continue;
        }
        ++steps;
        if (pi[k] - pi[k - 1] == 1 && pj[k] - pj[k - 1] == 1)
        {
            if (run >= runMin)
                longSteps += run;
            run = 0;
        }
        else
        {
            ++run;
        }
    }
    if (run >= runMin)
        longSteps += run;
    return steps > 0 ? (double) longSteps / (double) steps : 0.0;
}

std::vector<double> subframe (const std::vector<int64_t>& rows, const std::vector<int64_t>& jrep, int64_t half,
                              const CostModel& cm)
{
    // mirrors align._subframe
    const int64_t N = (int64_t) cm.t->n;
    const int64_t M = (int64_t) cm.r->n;
    const int8_t* ct = cm.t->classes.data();
    const int8_t* cr = cm.r->classes.data();
    std::vector<double> out (rows.size(), 0.0);
    for (size_t n = 0; n < rows.size(); ++n)
    {
        const int64_t i = rows[n];
        const int64_t j = jrep[n];
        if (ct[i] == 0 && (j < 0 || j >= M || cr[j] == 0))
            continue;
        double cl[3] = { 0.0, 0.0, 0.0 };
        bool ok = true;
        for (int li = 0; li < 3; ++li)
        {
            const int64_t l = li - 1;
            double acc = 0.0, wsum = 0.0;
            for (int64_t m = -half; m <= half; ++m)
            {
                const int64_t ii = i + m;
                const int64_t jj = j + m + l;
                if (ii < 0 || ii >= N || jj < 0 || jj >= M)
                    continue;
                const double wt = 1.0 - (double) std::llabs (m) / ((double) half + 1.0);
                acc += wt * cm.cost (ii, jj);
                wsum += wt;
            }
            if (wsum <= 0.0)
            {
                ok = false;
                break;
            }
            cl[li] = acc / wsum;
        }
        if (! ok)
            continue;
        const double den = cl[0] - 2.0 * cl[1] + cl[2];
        if (den <= 1e-12)
            continue;
        double d = 0.5 * (cl[0] - cl[2]) / den;
        if (d > 0.5)
            d = 0.5;
        else if (d < -0.5)
            d = -0.5;
        out[n] = d;
    }
    return out;
}

void tricube (const double* tt, const double* dd, size_t n, double L, double* out) noexcept
{
    // mirrors align._tricube (sums in index order m = a .. b)
    for (size_t i = 0; i < n; ++i)
    {
        size_t a = i;
        while (a > 0 && tt[i] - tt[a - 1] < L)
            --a;
        size_t b = i;
        while (b + 1 < n && tt[b + 1] - tt[i] < L)
            ++b;
        double sw = 0.0, sv = 0.0;
        for (size_t m = a; m <= b; ++m)
        {
            const double u = std::abs (tt[m] - tt[i]) / L;
            if (u < 1.0)
            {
                const double q = 1.0 - u * u * u;
                const double wq = q * q * q;
                sw += wq;
                sv += wq * dd[m];
            }
        }
        out[i] = sv / sw;
    }
}

std::vector<double> clampFwdBwd (const std::vector<double>& target, const double* lo, const double* hi, double dt,
                                 int64_t g0, int64_t g1)
{
    // mirrors align._clamp_fwd_bwd
    std::vector<double> fwd (target), bwd (target), out (target);
    for (int64_t k = g0 + 1; k <= g1; ++k)
    {
        const double a = fwd[(size_t) k - 1] + lo[k - 1] * dt;
        const double b = fwd[(size_t) k - 1] + hi[k - 1] * dt;
        const double v = target[(size_t) k];
        fwd[(size_t) k] = v < a ? a : (v > b ? b : v);
    }
    for (int64_t k = g1 - 1; k >= g0; --k)
    {
        const double a = bwd[(size_t) k + 1] - hi[k] * dt;
        const double b = bwd[(size_t) k + 1] - lo[k] * dt;
        const double v = target[(size_t) k];
        bwd[(size_t) k] = v < a ? a : (v > b ? b : v);
    }
    for (int64_t k = g0; k <= g1; ++k)
        out[(size_t) k] = 0.5 * (fwd[(size_t) k] + bwd[(size_t) k]);
    return out;
}

} // namespace nazori::aligner::detail
