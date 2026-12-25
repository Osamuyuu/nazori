// Scales, scale snap and key suggestion (see Scales.h). Mirrors proto/nazori/edit.py function by function.
#include "Scales.h"

#include "../dsp/Numeric.h"
#include "../plan/PlannerParts.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace nazori::edit
{

namespace
{
    using planner::detail::iround;

    constexpr double kPi = 3.141592653589793;      // np.pi / math.pi

    inline bool isFinite (double x) noexcept { return x - x == 0.0; }

    /** Python's int % 12 (non-negative). */
    inline int mod12 (int64_t x) noexcept { return (int) (((x % 12) + 12) % 12); }

    // edit.SCALES (pitch classes relative to the tonic), in its order
    constexpr ScaleInfo kScales[] = {
        { "major", 7, { 0, 2, 4, 5, 7, 9, 11 } },
        { "natural_minor", 7, { 0, 2, 3, 5, 7, 8, 10 } },
        { "harmonic_minor", 7, { 0, 2, 3, 5, 7, 8, 11 } },
        { "melodic_minor", 7, { 0, 2, 3, 5, 7, 9, 11 } },
        { "ionian", 7, { 0, 2, 4, 5, 7, 9, 11 } },
        { "dorian", 7, { 0, 2, 3, 5, 7, 9, 10 } },
        { "phrygian", 7, { 0, 1, 3, 5, 7, 8, 10 } },
        { "lydian", 7, { 0, 2, 4, 6, 7, 9, 11 } },
        { "mixolydian", 7, { 0, 2, 4, 5, 7, 9, 10 } },
        { "aeolian", 7, { 0, 2, 3, 5, 7, 8, 10 } },
        { "locrian", 7, { 0, 1, 3, 5, 6, 8, 10 } },
        { "chromatic", 12, { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11 } },
    };
    constexpr size_t kScaleCount = sizeof (kScales) / sizeof (kScales[0]);

    // edit.KEY_PROFILES
    const std::array<std::array<double, 12>, 2> kKrumhansl = { {
        { 6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88 },
        { 6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17 },
    } };
    const std::array<std::array<double, 12>, 2> kTemperley = { {
        { 0.748, 0.060, 0.488, 0.082, 0.670, 0.460, 0.096, 0.715, 0.104, 0.366, 0.057, 0.400 },
        { 0.712, 0.084, 0.474, 0.618, 0.049, 0.460, 0.105, 0.747, 0.404, 0.067, 0.133, 0.330 },
    } };

    const char* const kPitchClassNames[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };

    /** np.mod (x, y) for float64 (numpy's npy_remainder: fmod with the sign of the divisor). */
    inline double npMod (double x, double y) noexcept
    {
        double m = std::fmod (x, y);
        if (m != 0.0)
        {
            if ((y < 0.0) != (m < 0.0))
                m += y;
        }
        else
        {
            m = std::copysign (0.0, y);
        }
        return m;
    }

    // mirrors edit._pearson
    double pearson (const std::array<double, 12>& x, const std::array<double, 12>& y) noexcept
    {
        const double mx = dsp::npSum (x.data(), 12) / 12.0;   // np.mean
        const double my = dsp::npSum (y.data(), 12) / 12.0;
        std::array<double, 12> xm, ym, a, b, c;
        for (int i = 0; i < 12; ++i)
        {
            xm[(size_t) i] = x[(size_t) i] - mx;
            ym[(size_t) i] = y[(size_t) i] - my;
        }
        for (int i = 0; i < 12; ++i)
        {
            a[(size_t) i] = xm[(size_t) i] * xm[(size_t) i];
            b[(size_t) i] = ym[(size_t) i] * ym[(size_t) i];
            c[(size_t) i] = xm[(size_t) i] * ym[(size_t) i];
        }
        const double d = std::sqrt (dsp::npSum (a.data(), 12) * dsp::npSum (b.data(), 12));
        return d > 0.0 ? dsp::npSum (c.data(), 12) / d : 0.0;
    }
}

size_t scaleCount() noexcept
{
    return kScaleCount;
}

const ScaleInfo& scaleAt (size_t index) noexcept
{
    return kScales[index < kScaleCount ? index : kScaleCount - 1];
}

const ScaleInfo* findScale (const char* name) noexcept
{
    if (name == nullptr)
        return nullptr;
    for (const ScaleInfo& s : kScales)
        if (std::strcmp (s.name, name) == 0)
            return &s;
    return nullptr;
}

// mirrors edit.scale_mask
uint32_t scaleMask (int tonic, const int* relative, size_t count) noexcept
{
    uint32_t m = 0;
    for (size_t i = 0; i < count; ++i)
        m |= 1u << mod12 ((int64_t) tonic + relative[i]);
    return m;
}

uint32_t scaleMask (int tonic, const ScaleInfo& scale) noexcept
{
    return scaleMask (tonic, scale.degrees, (size_t) scale.count);
}

uint32_t scaleMask (int tonic, const char* scaleName) noexcept
{
    const ScaleInfo* s = findScale (scaleName);
    return s != nullptr ? scaleMask (tonic, *s) : 0u;
}

// mirrors edit.scale_snap
double scaleSnap (double cents, uint32_t mask, double tuningCents) noexcept
{
    mask &= kChromaticMask;
    const double c = cents;
    if (mask == 0 || ! isFinite (c))
        return c;
    const double x = (c - tuningCents) / 100.0;
    if (! isFinite (x) || std::fabs (x) > 1e15)
        return c;                                        // no integer grid there (Python: an unbounded walk)
    int64_t lo = (int64_t) std::floor (x);
    while (! ((mask >> mod12 (lo)) & 1u))
        --lo;
    int64_t hi = (int64_t) std::ceil (x);
    while (! ((mask >> mod12 (hi)) & 1u))
        ++hi;
    const int64_t s = (x - (double) lo) < ((double) hi - x) ? lo : hi;
    return tuningCents + 100.0 * (double) s;
}

// mirrors edit.snap_centre
double snapCentre (double cents, SnapMode mode, uint32_t mask, double tuningCents, double ghostCentre,
                   double start) noexcept
{
    if (mode == SnapMode::free)
        return (double) iround (cents);
    if (mode == SnapMode::ghost && isFinite (ghostCentre))
        return ghostCentre;
    if (mode == SnapMode::relative && isFinite (start))
    {
        const double off = start - scaleSnap (start, mask, tuningCents);
        return scaleSnap (cents - off, mask, tuningCents) + off;
    }
    return scaleSnap (cents, mask, tuningCents);
}

const std::array<std::array<double, 12>, 2>& keyProfile (KeyProfile profile) noexcept
{
    return profile == KeyProfile::krumhansl ? kKrumhansl : kTemperley;
}

const char* pitchClassName (int pc) noexcept
{
    return kPitchClassNames[mod12 (pc)];
}

std::string keyName (int tonic, int mode)
{
    return std::string (pitchClassName (tonic)) + (mode == 0 ? " major" : " minor");
}

// mirrors edit.estimate_tuning
double estimateTuning (const double* centres, const double* weights, size_t n) noexcept
{
    try
    {
        std::vector<double> ws, ps, pc;
        for (size_t i = 0; i < n; ++i)
        {
            const double c = centres[i], w = weights[i];
            if (! (isFinite (c) && isFinite (w) && w > 0.0))
                continue;
            const double ang = (2.0 * kPi / 100.0) * npMod (c, 100.0);
            ws.push_back (w);
            ps.push_back (w * std::sin (ang));
            pc.push_back (w * std::cos (ang));
        }
        if (ws.empty())
            return 0.0;
        const double s = dsp::npSum (ps.data(), ps.size());
        const double co = dsp::npSum (pc.data(), pc.size());
        if (std::hypot (s, co) <= 1e-9 * dsp::npSum (ws.data(), ws.size()))
            return 0.0;
        return 100.0 * std::atan2 (s, co) / (2.0 * kPi);
    }
    catch (...)
    {
        return 0.0;                                      // no memory for the selection
    }
}

// mirrors edit.pitch_class_profile
std::array<double, 12> pitchClassProfile (const double* centres, const double* weights, size_t n,
                                          double tuningCents) noexcept
{
    std::array<double, 12> h {};
    for (size_t i = 0; i < n; ++i)
    {
        const double c = centres[i], w = weights[i];
        if (isFinite (c) && isFinite (w) && w > 0.0)
        {
            const double x = (c - tuningCents) / 100.0;
            if (! isFinite (x) || std::fabs (x) > 1e15)
                continue;
            h[(size_t) mod12 (iround (x))] += w;
        }
    }
    return h;
}

// mirrors edit.suggest_key
bool suggestKey (const double* centres, const double* weights, size_t n, KeySuggestion& out, KeyProfile profile,
                 double tuningCents)
{
    const double tun = isFinite (tuningCents) ? tuningCents : estimateTuning (centres, weights, n);
    const std::array<double, 12> h = pitchClassProfile (centres, weights, n, tun);
    bool flat = true;
    for (double x : h)
        flat = flat && x == h[0];
    if (! (dsp::npSum (h.data(), 12) > 0.0) || flat)
        return false;
    std::vector<KeyCandidate> rows;
    rows.reserve (24);
    const auto& prof = keyProfile (profile);
    for (int mi = 0; mi < 2; ++mi)
        for (int t = 0; t < 12; ++t)
        {
            std::array<double, 12> p;
            for (int i = 0; i < 12; ++i)
                p[(size_t) i] = prof[(size_t) mi][(size_t) mod12 (i - t)];   // np.roll (p, t)
            KeyCandidate k;
            k.score = pearson (h, p);
            k.tonic = t;
            k.mode = mi;
            k.mask = scaleMask (t, mi == 0 ? "major" : "natural_minor");
            rows.push_back (k);
        }
    std::stable_sort (rows.begin(), rows.end(), [] (const KeyCandidate& a, const KeyCandidate& b)
    {
        if (-a.score != -b.score)                        // key (-r, tonic, mode)
            return -a.score < -b.score;
        if (a.tonic != b.tonic)
            return a.tonic < b.tonic;
        return a.mode < b.mode;
    });
    KeySuggestion s;
    s.tonic = rows[0].tonic;
    s.mode = rows[0].mode;
    s.tuningCents = tun;
    s.score = rows[0].score;
    s.mask = rows[0].mask;
    for (size_t i = 0; i < 3; ++i)
        s.top[i] = rows[i];
    s.ranking = std::move (rows);
    s.pcp = h;
    out = std::move (s);
    return true;
}

// mirrors edit.segment_contour
bool segmentContour (const SegInput& in, const std::vector<planner::OctaveSpan>& spans, std::vector<double>& c1,
                     std::vector<double>& e1, std::string* error)
{
    auto fail = [&] (const char* m)
    {
        if (error)
            *error = m;
        return false;
    };
    if (! (in.f0HopS > 0.0 && isFinite (in.f0HopS) && in.featureHopS > 0.0 && isFinite (in.featureHopS)))
        return fail ("the hops are not finite and positive");
    if ((in.numF0Frames > 0 && in.f0Cents == nullptr) || in.numFrames == 0 || in.energy == nullptr)
        return fail ("missing arrays");
    if (octaveSpanUnusable (spans))
        return fail ("an octave span's period is unusable");
    const double h = in.f0HopS, H = in.featureHopS;
    std::vector<double> fc (in.f0Cents, in.f0Cents + in.numF0Frames);
    if (! spans.empty())
    {
        std::vector<double> tf (fc.size());
        for (size_t k = 0; k < tf.size(); ++k)
            tf[k] = (double) k * h;                      // np.arange (len (fc), dtype=float64) * h
        planner::detail::foldOctaveSpans (fc, tf, spans);
    }
    const double step = dsp::kMapStepS;
    const size_t N = gridSize (in, step);
    const planner::F0Input trk { h, fc.data(), fc.size() };
    const int64_t R = iround (H / step);
    c1.resize (N);
    e1.resize (N);
    for (size_t k = 0; k < N; ++k)
    {
        c1[k] = planner::detail::centsAt (trk, (double) k * step);   // _cents_at (trk, t)
        e1[k] = in.energy[frameOfGridPoint ((int64_t) k, R, in.numFrames)];
    }
    return true;
}

// mirrors edit.note_stability
std::vector<double> noteStability (const SegInput& take, const std::vector<planner::OctaveSpan>& spans,
                                   const std::vector<Note>& notes, const SegConfig& cfg, double stabilityC)
{
    std::vector<double> out (notes.size(), 1.0);
    if (! (stabilityC > 0.0) || ! isFinite (stabilityC))
        return out;                                      // stab_c None: ones
    std::vector<double> c1, e1;
    if (! segmentContour (take, spans, c1, e1))
        return {};
    const double step = dsp::kMapStepS;
    const int64_t nw = planner::detail::nWindow (cfg.centreLpS, step);
    HannTables tables;
    std::vector<uint8_t> v;
    std::vector<double> xs, lp, w, t1v;
    for (size_t i = 0; i < notes.size(); ++i)
    {
        const Note& nt = notes[i];
        int64_t k0, k1;
        spanGrid (nt.t0, nt.t1, step, c1.size(), k0, k1);
        if (k1 <= k0)
            continue;
        const size_t L = (size_t) (k1 - k0);
        const double* seg = c1.data() + k0;
        v.resize (L);
        bool any = false;
        for (size_t q = 0; q < L; ++q)
        {
            v[q] = isFinite (seg[q]) ? 1 : 0;
            any = any || v[q];
        }
        if (! any)
            continue;
        xs.resize (L);
        lp.resize (L);
        w.resize (L);
        for (size_t q = 0; q < L; ++q)
            xs[q] = v[q] ? seg[q] : 0.0;                 // np.where (v, seg, 0.0)
        hannPerRunFast (xs.data(), v.data(), L, nw, lp.data(), &tables);   // plan.hann_per_run (within 1e-8 c)
        centreWeights (e1.data() + k0, step, nt.t0, nt.t1, k0, k1, cfg, w.data());
        for (size_t q = 0; q < L; ++q)
            if (! v[q])
                w[q] = 0.0;                              // np.where (v, centre_weights (...), 0.0)
        const double sw = dsp::npSum (w.data(), L);
        if (! (sw > 0.0))
            continue;
        t1v.resize (L);
        for (size_t q = 0; q < L; ++q)
            t1v[q] = v[q] ? w[q] * lp[q] : 0.0;
        const double P = dsp::npSum (t1v.data(), L) / sw;
        for (size_t q = 0; q < L; ++q)
        {
            const double d = lp[q] - P;
            t1v[q] = v[q] ? w[q] * (d * d) : 0.0;        // w * (lp - P) ** 2
        }
        const double rms = std::sqrt (dsp::npSum (t1v.data(), L) / sw);
        out[i] = 1.0 / (1.0 + std::pow (rms / stabilityC, 2.0));
    }
    return out;
}

// mirrors edit.ghost_key
bool ghostKey (const std::vector<GhostNote>& ghosts, const std::vector<double>* stability, KeySuggestion& out,
               KeyProfile profile, double tuningCents)
{
    std::vector<double> c (ghosts.size()), w (ghosts.size());
    for (size_t i = 0; i < ghosts.size(); ++i)
    {
        const double st = (stability != nullptr && i < stability->size()) ? (*stability)[i] : 1.0;
        c[i] = ghosts[i].centre;
        w[i] = (ghosts[i].u1 - ghosts[i].u0) * st;
    }
    return suggestKey (c.data(), w.data(), c.size(), out, profile, tuningCents);
}

} // namespace nazori::edit
