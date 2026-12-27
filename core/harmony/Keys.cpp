#include "Keys.h"

#include <algorithm>
#include <cmath>

namespace nazori::harmony
{
namespace
{
    constexpr double kInf = std::numeric_limits<double>::infinity();
    constexpr int kKeys = 24;                                            // 0..11 major, 12..23 minor (tonic = key - 12)
    constexpr int kSemitones = 5;                                        // a note may be meant as one of the five nearest

    // How much of the time each degree above the tonic is sung, from the 909 songs of POP909: 0.7 x the melodies + 0.3 x all
    // voices, and 0.005 for every note a song may borrow from outside its scale
    constexpr double kShare[2][12] = { { 0.222, 0.005, 0.170, 0.006, 0.185, 0.059, 0.006, 0.193, 0.008, 0.140, 0.007, 0.058 },
                                       { 0.227, 0.006, 0.089, 0.159, 0.007, 0.159, 0.006, 0.210, 0.044, 0.008, 0.134, 0.011 } };

    int mod12 (int x) noexcept { return ((x % 12) + 12) % 12; }
    int scaleOf (int key) noexcept { return key < 12 ? key : (key - 12 + 3) % 12; }

    struct Shares
    {
        double p[kKeys][12];
        Shares() noexcept
        {
            for (int k = 0; k < kKeys; ++k)
            {
                const int m = k / 12, tonic = k % 12;
                double sum = 0.0;
                for (const double x : kShare[m])
                    sum += x;
                for (int pc = 0; pc < 12; ++pc)
                    p[k][pc] = kShare[m][mod12 (pc - tonic)] / sum;
            }
        }
    };
    const Shares& shares() noexcept
    {
        static const Shares s;
        return s;
    }

    /** What a note says about each key under one tuning, and the pitch class it is nearest to. */
    void noteEvidence (double cents, const KeyConfig& cfg, double* e, int& nearest) noexcept
    {
        const int n0 = (int) std::floor (cents / 100.0 + 0.5);
        double g[kSemitones], sum = 0.0;
        for (int j = 0; j < kSemitones; ++j)
        {
            const double x = (cents - 100.0 * (double) (n0 + j - kSemitones / 2)) / cfg.sigmaC;
            g[j] = std::exp (-0.5 * x * x);
            sum += g[j];
        }
        for (int k = 0; k < kKeys; ++k)
        {
            double p = 0.0;
            for (int j = 0; j < kSemitones; ++j)
                p += g[j] * shares().p[k][mod12 (n0 + j - kSemitones / 2)];
            e[k] = std::log ((1.0 - cfg.outlier) * p / sum + cfg.outlier / 12.0);
        }
        nearest = mod12 (n0);
    }

    /** The song in frames: which notes sound in each. */
    struct Frames
    {
        double start = 0.0;
        size_t count = 0;
        std::vector<uint32_t> first;                                     // of 'entries', count + 1
        struct Entry { uint32_t note; float weight; };
        std::vector<Entry> entries;
        std::vector<float> price;                                        // the share of a change's price before each frame
    };

    bool makeFrames (const std::vector<KeyNote>& notes, const KeyConfig& cfg, Frames& f)
    {
        double lo = kInf, hi = -kInf;
        for (const auto& n : notes)
        {
            lo = std::min (lo, n.t0);
            hi = std::max (hi, n.t1);
        }
        if (! (hi > lo))
            return false;
        f.start = std::floor (lo / cfg.frameS) * cfg.frameS;
        const double frames = std::ceil ((hi - f.start) / cfg.frameS);
        if (! (frames >= 1.0 && frames < 4.0e6))
            return false;
        f.count = (size_t) frames;
        f.first.assign (f.count + 1, 0);
        // twice: count, then fill
        for (const bool fill : { false, true })
        {
            std::vector<uint32_t> at;
            if (fill)
            {
                for (size_t i = 0; i < f.count; ++i)
                    f.first[i + 1] += f.first[i];
                f.entries.resize (f.first[f.count]);
                at.assign (f.first.begin(), f.first.end() - 1);
            }
            for (size_t i = 0; i < notes.size(); ++i)
            {
                const auto& n = notes[i];
                const double end = std::min (n.t1, n.t0 + cfg.longestS);
                for (auto q = (size_t) std::max (0.0, std::floor ((n.t0 - f.start) / cfg.frameS)); q < f.count; ++q)
                {
                    const double a = f.start + (double) q * cfg.frameS;
                    if (a >= end)
                        break;
                    const double w = (std::min (end, a + cfg.frameS) - std::max (n.t0, a)) / cfg.unitS * n.weight;
                    if (! (w > 0.0))
                        continue;
                    if (fill)
                        f.entries[at[q]++] = { (uint32_t) i, (float) w };
                    else
                        ++f.first[q + 1];
                }
            }
        }
        // a rest before a frame makes a change there cheaper
        f.price.assign (f.count, 1.0f);
        std::vector<uint8_t> sounds (f.count, 0);
        for (const auto& n : notes)
            for (auto q = (size_t) std::max (0.0, std::floor ((n.t0 - f.start) / cfg.frameS)); q < f.count; ++q)
            {
                if (f.start + (double) q * cfg.frameS >= n.t1)
                    break;
                sounds[q] = 1;
            }
        size_t quiet = 0;
        for (size_t q = 0; q < f.count; ++q)
        {
            if (! sounds[q])
            {
                ++quiet;
                continue;
            }
            const double r = (double) quiet * cfg.frameS;
            const double x = std::min (1.0, std::max (0.0, (r - cfg.restLoS) / (cfg.restHiS - cfg.restLoS)));
            f.price[q] = (float) (1.0 - (1.0 - cfg.rest) * x);
            quiet = 0;
        }
        return true;
    }

    /** What the frames say about each key when the song is tuned like this: the notes that sound together, each pitch class once. */
    void frameEvidence (const std::vector<KeyNote>& notes, const Frames& f, double tuning, const KeyConfig& cfg,
                        std::vector<double>& noteE, std::vector<int>& pc, std::vector<double>& e)
    {
        noteE.resize (notes.size() * kKeys);
        pc.resize (notes.size());
        for (size_t i = 0; i < notes.size(); ++i)
            noteEvidence (notes[i].cents - tuning, cfg, noteE.data() + i * kKeys, pc[i]);
        e.assign (f.count * kKeys, 0.0);
        for (size_t q = 0; q < f.count; ++q)
        {
            const uint32_t a = f.first[q], b = f.first[q + 1];
            int best[12];
            std::fill (best, best + 12, -1);
            for (uint32_t j = a; j < b; ++j)
            {
                int& x = best[pc[f.entries[j].note]];
                if (x < 0 || f.entries[j].weight > f.entries[(uint32_t) x].weight)
                    x = (int) j;
            }
            for (const int x : best)
                if (x >= 0)
                {
                    const auto& en = f.entries[(uint32_t) x];
                    const double* ne = noteE.data() + (size_t) en.note * kKeys;
                    for (int k = 0; k < kKeys; ++k)
                        e[q * kKeys + (size_t) k] += (double) en.weight * ne[k];
                }
        }
    }

    /** The best way through the frames; path (optional): the key of each frame. */
    double bestPath (const std::vector<double>& e, const Frames& f, const KeyConfig& cfg, std::vector<int8_t>* path)
    {
        double s[kKeys], next[kKeys];
        std::copy (e.begin(), e.begin() + kKeys, s);
        std::vector<int8_t> from;
        if (path != nullptr)
            from.resize (f.count * kKeys);
        for (size_t q = 1; q < f.count; ++q)
        {
            int top = 0;
            for (int k = 1; k < kKeys; ++k)
                if (s[k] > s[top])
                    top = k;
            const double price = cfg.change * (double) f.price[q], rel = cfg.relative * (double) f.price[q];
            for (int k = 0; k < kKeys; ++k)
            {
                const int twin = k < 12 ? 12 + (k + 9) % 12 : (k - 12 + 3) % 12;    // the same scale's other name
                int b = k;
                double v = s[k];
                if (s[twin] - rel > v)
                {
                    v = s[twin] - rel;
                    b = twin;
                }
                if (s[top] - price > v)
                {
                    v = s[top] - price;
                    b = top;
                }
                next[k] = v + e[q * kKeys + (size_t) k];
                if (path != nullptr)
                    from[q * kKeys + (size_t) k] = (int8_t) b;
            }
            std::copy (next, next + kKeys, s);
        }
        int k = 0;
        for (int j = 1; j < kKeys; ++j)
            if (s[j] > s[k])
                k = j;
        const double score = s[k];
        if (path != nullptr)
        {
            path->resize (f.count);
            for (size_t q = f.count; q-- > 0;)
            {
                (*path)[q] = (int8_t) k;
                if (q > 0)
                    k = from[q * kKeys + (size_t) k];
            }
        }
        return score;
    }

    bool usable (const KeyNote& n) noexcept
    {
        return std::isfinite (n.t0) && std::isfinite (n.t1) && n.t1 > n.t0 && std::isfinite (n.cents) && std::fabs (n.cents) < 1.0e6
            && std::isfinite (n.weight) && n.weight > 0.0;
    }
} // namespace

//==============================================================================
const KeySpan* KeyMap::at (double t) const noexcept
{
    if (spans.empty())
        return nullptr;
    size_t i = 0;
    while (i + 1 < spans.size() && t >= spans[i + 1].t0)
        ++i;
    return &spans[i];
}

KeyMap KeyMap::from (double dt) const
{
    KeyMap m = *this;
    for (auto& s : m.spans)
    {
        s.t0 -= dt;
        s.t1 -= dt;
    }
    return m;
}

KeyMap KeyMap::window (double t0, double t1, double pad) const
{
    KeyMap m;
    m.tuningCents = tuningCents;
    m.evidence = evidence;
    for (const auto& s : spans)
    {
        if ((s.t1 <= t0 - pad && &s != &spans.back()) || (s.t0 >= t1 + pad && ! m.spans.empty()))
            continue;
        KeySpan x = s;
        x.t0 = m.spans.empty() ? -kInf : std::round ((s.t0 - t0) * 1000.0) / 1000.0;
        x.t1 = kInf;
        if (! m.spans.empty())
            m.spans.back().t1 = x.t0;
        m.spans.push_back (x);
    }
    return m;
}

KeyMap KeyMap::rounded() const
{
    KeyMap m = *this;
    m.tuningCents = std::round (tuningCents);
    m.evidence = std::min (24.0, 4.0 * std::floor (evidence / 4.0));
    m.spans.clear();
    for (auto s : spans)
    {
        s.margin = std::isfinite (s.margin) ? std::min (8.0, 0.5 * std::round (2.0 * s.margin)) : s.margin;
        if (! m.spans.empty())
        {
            s.t0 = std::round (s.t0 * 1000.0) / 1000.0;
            if (! (s.t0 > m.spans.back().t0))                            // (the one before it has no millisecond of its own)
            {
                s.t0 = m.spans.back().t0;
                m.spans.pop_back();
                if (! m.spans.empty() && m.spans.back().scale == s.scale && m.spans.back().minor == s.minor)
                {
                    m.spans.back().t1 = s.t1;
                    continue;
                }
            }
            if (! m.spans.empty())
                m.spans.back().t1 = s.t0;
        }
        m.spans.push_back (s);
    }
    return m;
}

std::vector<KeyNote> oneVoice (const std::vector<std::vector<KeyNote>>& takes)
{
    std::vector<KeyNote> out;
    std::vector<std::pair<double, double>> sung;                         // where one sings already: sorted, apart from each other
    for (const auto& take : takes)
    {
        std::vector<std::pair<double, double>> add;
        for (const auto& n : take)
        {
            if (! (n.t1 > n.t0))
                continue;
            double covered = 0.0;
            auto it = std::lower_bound (sung.begin(), sung.end(), n.t0, [] (const auto& s, double t) { return s.second <= t; });
            for (; it != sung.end() && it->first < n.t1; ++it)
                covered += std::min (n.t1, it->second) - std::max (n.t0, it->first);
            if (covered > 0.3 * (n.t1 - n.t0))
                continue;
            out.push_back (n);
            add.push_back ({ n.t0, n.t1 });
        }
        sung.insert (sung.end(), add.begin(), add.end());
        std::sort (sung.begin(), sung.end());
        size_t k = 0;
        for (const auto& s : sung)
            if (k > 0 && s.first <= sung[k - 1].second)
                sung[k - 1].second = std::max (sung[k - 1].second, s.second);
            else
                sung[k++] = s;
        sung.resize (k);
    }
    return out;
}

bool sameKeys (const KeyMap& before, const KeyMap& now) noexcept
{
    if (before.spans.size() != now.spans.size() || std::fabs (before.tuningCents - now.tuningCents) > 4.0
        || before.evidence != now.evidence)
        return false;
    for (size_t i = 0; i < now.spans.size(); ++i)
    {
        const auto &a = before.spans[i], &b = now.spans[i];
        if (a.scale != b.scale || a.minor != b.minor || (i > 0 && std::fabs (a.t0 - b.t0) > 0.5) || a.other != b.other
            || (a.margin != b.margin && std::fabs (a.margin - b.margin) > 1.0))
            return false;
    }
    return true;
}

bool inScale (int scale, int pitchClass) noexcept
{
    constexpr uint32_t kMajor = 0xAB5;                                   // 0 2 4 5 7 9 11
    return ((kMajor >> mod12 (pitchClass - scale)) & 1u) != 0;
}

double scaleSteps (int semitone, int scale) noexcept
{
    constexpr double kStep[12] = { 0.0, 0.5, 1.0, 1.5, 2.0, 3.0, 3.5, 4.0, 4.5, 5.0, 5.5, 6.0 };
    const int x = semitone - scale, pc = mod12 (x);
    return 7.0 * (double) ((x - pc) / 12) + kStep[pc];
}

double logShare (int scale, bool minor, int pitchClass) noexcept
{
    const int key = minor ? 12 + (mod12 (scale) + 9) % 12 : mod12 (scale);
    return std::log (shares().p[key][mod12 (pitchClass)]);
}

double logShare (const KeySpan& s, int pitchClass) noexcept
{
    const double p = logShare (s.scale, s.minor, pitchClass);
    if (s.other < 0 || ! (s.margin < 30.0))
        return p;
    const double w = 1.0 / (1.0 + std::exp (std::max (0.0, s.margin)));
    return std::log ((1.0 - w) * std::exp (p) + w * std::exp (logShare (s.other, s.minor, pitchClass)));
}

//==============================================================================
bool findKeys (const std::vector<KeyNote>& given, KeyMap& out, const KeyConfig& cfg)
{
    out = KeyMap();
    std::vector<KeyNote> notes;
    notes.reserve (given.size());
    for (const auto& n : given)
        if (usable (n))
            notes.push_back (n);
    std::stable_sort (notes.begin(), notes.end(), [] (const KeyNote& a, const KeyNote& b) { return a.t0 < b.t0; });
    Frames f;
    if (notes.empty() || ! makeFrames (notes, cfg, f))
        return false;

    // the tuning with the best way through the song; it also has to put the notes near its semitones
    double tuning = 0.0, bestScore = -kInf;
    std::vector<double> noteE, e;
    std::vector<int> pc;
    for (int i = -10; i < 10; ++i)
    {
        const double t = 5.0 * (double) i;
        double fit = 0.0;
        for (const auto& n : notes)
        {
            const double x = n.cents - t, off = x - 100.0 * std::floor (x / 100.0 + 0.5);
            const double u = off / cfg.sigmaC;
            fit -= 0.5 * u * u * n.weight * std::min (n.t1 - n.t0, cfg.longestS) / cfg.unitS;
        }
        const double p = t / cfg.tuningSigmaC;
        fit -= std::min (0.5 * p * p, cfg.tuningFloor);
        frameEvidence (notes, f, t, cfg, noteE, pc, e);
        const double score = fit + bestPath (e, f, cfg, nullptr);
        if (score > bestScore)
        {
            bestScore = score;
            tuning = t;
        }
    }
    std::vector<int8_t> path;
    frameEvidence (notes, f, tuning, cfg, noteE, pc, e);
    bestPath (e, f, cfg, &path);

    // between the steps of 5 cents: the middle of what the notes are off
    {
        std::vector<std::pair<double, double>> off;
        double sum = 0.0;
        for (const auto& n : notes)
        {
            const double x = n.cents - tuning, d = x - 100.0 * std::floor (x / 100.0 + 0.5);
            const double w = n.weight * std::min (n.t1 - n.t0, cfg.longestS);
            if (std::fabs (d) <= 40.0)
            {
                off.push_back ({ d, w });
                sum += w;
            }
        }
        std::sort (off.begin(), off.end());
        double acc = 0.0;
        for (const auto& [d, w] : off)
            if ((acc += w) >= 0.5 * sum)
            {
                tuning += std::max (-5.0, std::min (5.0, d));
                break;
            }
    }
    out.tuningCents = tuning;

    // the spans: the relative key is another name of the same scale, no change; the name is the one that fits most of it
    for (size_t a = 0; a < f.count;)
    {
        const int scale = scaleOf (path[a]);
        size_t b = a;
        double sum[kKeys] = {};
        for (; b < f.count && scaleOf (path[b]) == scale; ++b)
            for (int k = 0; k < kKeys; ++k)
                sum[k] += e[b * kKeys + (size_t) k];
        KeySpan s;
        s.scale = scale;
        const double major = sum[scale], minor = sum[12 + (scale + 9) % 12];
        s.minor = minor > major;
        double other = -kInf;
        for (int k = 0; k < kKeys; ++k)
            if (scaleOf (k) != scale && sum[k] > other)
            {
                other = sum[k];
                s.other = scaleOf (k);
            }
        s.margin = std::max (major, minor) - other;
        // it starts with the note nearest to the frame
        double t = f.start + (double) a * cfg.frameS;
        double nearest = 0.2;
        const double at = t;
        for (auto it = std::lower_bound (notes.begin(), notes.end(), at - 0.2, [] (const KeyNote& n, double x) { return n.t0 < x; });
             it != notes.end() && it->t0 <= at + 0.2; ++it)
            if (std::fabs (it->t0 - at) < nearest)
            {
                nearest = std::fabs (it->t0 - at);
                t = it->t0;
            }
        s.t0 = a == 0 ? -kInf : t;
        s.t1 = kInf;
        if (! out.spans.empty())
            out.spans.back().t1 = s.t0;
        out.spans.push_back (s);
        a = b;
    }
    for (const auto& n : notes)
        out.evidence += keyFit (*out.at (0.5 * (n.t0 + n.t1)), tuning, n.cents) * std::min (n.t1 - n.t0, cfg.longestS) / cfg.unitS;
    return true;
}

double keyFit (const KeySpan& key, double tuningCents, double cents) noexcept
{
    constexpr double kSigma = 35.0, kOther = 0.1;                        // (kOther: notes that lie anywhere)
    const double x = cents - tuningCents;
    const int n0 = (int) std::floor (x / 100.0);
    double p = 0.0;
    for (int n = n0 - 1; n <= n0 + 2; ++n)
    {
        const double d = (x - 100.0 * n) / kSigma;
        p += std::exp (logShare (key, n) - 0.5 * d * d);
    }
    return std::log ((1.0 - kOther) * 1200.0 * p / (kSigma * 2.5066282746310002) + kOther);
}

} // namespace nazori::harmony
