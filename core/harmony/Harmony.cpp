#include "Harmony.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace nazori::harmony
{
namespace
{
    constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
    constexpr double kInf = std::numeric_limits<double>::infinity();
    constexpr double kSqrt2Pi = 2.5066282746310002;
    constexpr int kCand = 5;                                             // the semitones two below .. two above what was sung

    /** The interval between two voices of a pop song by its size mod 12 (0: unison or octave): thirds, then fourths, sixths and
        fifths; seconds, sevenths and the tritone are rare. */
    constexpr double kInterval[12] = { 0.160, 0.012, 0.035, 0.190, 0.170, 0.130, 0.020, 0.090, 0.055, 0.075, 0.030, 0.013 };

    int nearestSemitone (double cents) noexcept { return (int) std::floor (cents / 100.0 + 0.5); }
    double gauss (double x, double sigma) noexcept { return std::exp (-0.5 * (x / sigma) * (x / sigma)) / (sigma * kSqrt2Pi); }

    double logKey (const KeyMap* keys, double t, int semitone, double floorShare) noexcept
    {
        const KeySpan* s = keys != nullptr ? keys->at (t) : nullptr;
        return s == nullptr ? std::log (1.0 / 12.0) : std::max (std::log (floorShare), logShare (*s, semitone));
    }

    double weightedMedian (std::vector<std::pair<double, double>>& x)
    {
        std::sort (x.begin(), x.end());
        double sum = 0.0, acc = 0.0;
        for (const auto& [v, w] : x)
            sum += w;
        for (const auto& [v, w] : x)
            if ((acc += w) >= 0.5 * sum)
                return v;
        return 0.0;
    }

    /** A note of the reference under a note of the take: what it sings there (a long one may move on under an ornament). */
    struct Under
    {
        int lead = -1;
        double share = 0.0;                                              // of the take's note, voiced
        double centre = kNaN;
        int semitone = kNoSemitone;
    };

    /** What is known of a note before anything is decided. */
    struct Fact
    {
        size_t k0 = 0, k1 = 0;                                           // its grid points
        double seconds = 0.0;                                            // voiced
        double steady = 1.0;
        int most = -1;                                                   // of 'leads': what most of it is sung with, -1: none
        double together = 0.0;                                           // the share of its voiced time with that semitone
        double cover = 0.0;                                              // ... with any sounding reference
        double matched = 0.0;                                            // ... in the same syllable
        double interval = kNaN;                                          // sung - reference over that note (median, cents)
        std::vector<Under> leads;
        const Under* with (int lead) const noexcept
        {
            for (const auto& u : leads)
                if (u.lead == lead)
                    return &u;
            return nullptr;
        }
    };

    /** The likeliest semitone of a pitch x (on the song's tuning, the singer's own offset taken out). */
    int semitoneOf (const Input& in, double x, double t, const Config& cfg) noexcept
    {
        const int n0 = nearestSemitone (x);
        double best = -kInf;
        int n = n0;
        for (int j = n0 - 1; j <= n0 + 1; ++j)
        {
            const double d = (x - 100.0 * j) / cfg.sigmaC, s = -0.5 * d * d + logKey (in.keys, t, j, cfg.floorShare);
            if (s > best)
            {
                best = s;
                n = j;
            }
        }
        return n;
    }

    /** The reference's notes as semitones: near to what is sung, in the key. own: its singer's offset from the tuning. */
    std::vector<int> referenceSemitones (const Input& in, const std::vector<double>& centre, const std::vector<double>& at,
                                         const Config& cfg, double& own)
    {
        std::vector<int> n (centre.size(), kNoSemitone);
        const double tuning = in.keys != nullptr ? in.keys->tuningCents : 0.0;
        own = 0.0;
        for (int pass = 0; pass < 2; ++pass)
        {
            std::vector<std::pair<double, double>> off;
            for (size_t i = 0; i < centre.size(); ++i)
            {
                if (! std::isfinite (centre[i]))
                    continue;
                n[i] = semitoneOf (in, centre[i] - tuning - own, at[i], cfg);
                off.push_back ({ centre[i] - tuning - 100.0 * n[i], 1.0 });
            }
            const double count = (double) off.size();
            own = weightedMedian (off) * count / (count + cfg.shrink);
        }
        return n;
    }

    /** What a line is: a double, a harmony, or neither (speech, another song). */
    enum : uint8_t { kDouble = 0, kHarmony = 1, kNeither = 2, kStates = 3 };

    /** The state of every note: the best way through them; a change costs less at a rest. inAnyKey: as if every note were in a key of the song, which is known well: the most a key map can do
        for a harmony. */
    std::vector<uint8_t> linesOf (const Input& in, const std::vector<Fact>& facts, const std::vector<double>& sung, const Config& cfg,
                                  bool inAnyKey = false)
    {
        const auto& notes = *in.notes;
        const size_t n = notes.size();
        std::vector<uint8_t> state (n, in.mode == Mode::on ? kHarmony : kDouble);
        if (in.mode != Mode::automatic || n == 0)
            return state;
        const double evidence = inAnyKey ? kInf : in.keys != nullptr ? in.keys->evidence : 0.0;
        const double tuning = in.keys != nullptr ? in.keys->tuningCents : 0.0;
        const double entry = std::max (cfg.entryLeast, cfg.entry - cfg.perNat * evidence);
        const double song = std::min (1.0, std::max (0.0, evidence / cfg.songNats));
        double s[kStates] = { 0.0, in.prior - entry, inAnyKey ? -kInf : 0.0 };
        std::vector<uint8_t> from (kStates * n, 0);
        for (size_t i = 0; i < n; ++i)
        {
            if (i > 0)
            {
                const double rest = std::min (1.0, std::max (0.0, (notes[i].t0 - notes[i - 1].t1) / cfg.restS));
                const double price = cfg.changeLegato + (cfg.changeRest - cfg.changeLegato) * rest;
                const auto top = (uint8_t) (std::max_element (s, s + kStates) - s);
                const double best = s[top];
                for (uint8_t a = 0; a < (inAnyKey ? kNeither : kStates); ++a)
                {
                    const double x = best - (a == kHarmony ? std::max (price, entry) : price);
                    from[kStates * i + a] = x > s[a] ? top : a;
                    s[a] = std::max (s[a], x);
                }
            }
            const Fact& f = facts[i];
            const double weight = std::min (1.0, f.seconds / 0.25);
            const KeySpan* key = in.keys != nullptr ? in.keys->at (0.5 * (notes[i].t0 + notes[i].t1)) : nullptr;
            if (key != nullptr && std::isfinite (sung[i]) && ! inAnyKey)               // against the pitch of anything
            {
                const double fit = weight * keyFit (*key, tuning, sung[i]);
                s[kDouble] += fit;
                s[kHarmony] += fit;
            }
            if (! std::isfinite (f.interval))
                continue;
            const double words = weight * (f.matched * song * cfg.sameWords - (1.0 - f.matched) * cfg.otherWords);
            s[kDouble] += words;
            s[kHarmony] += words;
            const double d = f.interval - 1200.0 * std::floor (f.interval / 1200.0 + 0.5);      // within half an octave
            double h = 0.0, sum = 0.0;
            for (int j = -7; j <= 7; ++j)
            {
                const int size = std::abs (j);                          // (mod 12 both ways: a fifth above = a fourth below)
                const double share = 0.5 * (kInterval[size % 12] + kInterval[(12 - size) % 12]);
                h += share * gauss (d - 100.0 * j, cfg.harmonySigmaC);
            }
            for (int j = 0; j < 12; ++j)
                sum += kInterval[j];
            s[kDouble] += weight * std::log ((1.0 - cfg.doubleOther) * 1200.0 * gauss (d, cfg.doubleSigmaC) + cfg.doubleOther);
            s[kHarmony] += weight * std::log ((1.0 - cfg.harmonyOther) * 1200.0 * h / sum + cfg.harmonyOther);
        }
        uint8_t at = (uint8_t) (std::max_element (s, s + kStates) - s);
        for (size_t i = n; i-- > 0;)
        {
            state[i] = at;
            at = i > 0 ? from[kStates * i + at] : at;
        }
        return state;
    }
} // namespace

double middleOf (std::vector<double>& v, double range, double* steady)
{
    std::vector<double> work;
    work.reserve (v.size());
    for (const double x : v)
        if (std::isfinite (x))
            work.push_back (x);
    if (work.empty())
        return kNaN;
    std::nth_element (work.begin(), work.begin() + (std::ptrdiff_t) (work.size() / 2), work.end());
    const double m = work[work.size() / 2];
    std::vector<std::pair<double, double>> weighted;
    weighted.reserve (work.size());
    for (size_t i = 0; i < v.size(); ++i)
    {
        if (! std::isfinite (v[i]))
            continue;
        v[i] -= 1200.0 * std::floor ((v[i] - m) / 1200.0 + 0.5);
        const double x = ((double) i + 0.5) / (double) v.size();
        weighted.push_back ({ v[i], 0.1 + 4.0 * x * (1.0 - x) });
    }
    const double middle = weightedMedian (weighted);
    if (steady != nullptr)
    {
        double sum = 0.0, near = 0.0;
        for (const auto& [x, w] : weighted)
        {
            sum += w;
            near += std::fabs (x - middle) <= range ? w : 0.0;
        }
        *steady = near / sum;
    }
    return middle;
}

//==============================================================================
Harmony findHarmony (const Input& in, std::vector<double>* follow, std::vector<uint8_t>* governs, const Config& cfg)
{
    Harmony out;
    if (follow != nullptr)
        follow->clear();
    if (governs != nullptr)
        governs->clear();
    if (in.keys != nullptr)
        out.keys = *in.keys;
    if (in.mode == Mode::off || in.notes == nullptr || in.notes->empty() || in.target == nullptr || in.size == 0)
        return out;
    const auto& notes = *in.notes;
    const size_t n = notes.size(), N = in.size;
    static const std::vector<edit::Note> kNone;
    const auto& lead = in.referenceNotes != nullptr && in.reference != nullptr && in.with != nullptr ? *in.referenceNotes : kNone;
    const auto gridOf = [&] (double t) { return (size_t) std::min ((double) N, std::max (0.0, std::ceil (t / in.step - 1e-6))); };

    std::vector<double> part;
    // which note of the reference sounds at a grid point ('with' seldom runs backwards, and then not far)
    std::vector<int32_t> under;
    std::vector<double> reference;                                       // its pitch, slips put right
    std::vector<double> leadAt (lead.size(), kNaN), leadCentre (lead.size(), kNaN);     // take time of its middle; its pitch
    if (! lead.empty())
    {
        reference.assign (in.reference, in.reference + N);
        under.assign (N, -1);
        size_t l = 0;
        std::vector<size_t> first (lead.size(), N), last (lead.size(), 0);
        for (size_t k = 0; k < N; ++k)
        {
            const double at = in.with[k];
            while (l > 0 && at < lead[l - 1].t1)
                --l;
            while (l < lead.size() && at >= lead[l].t1)
                ++l;
            if (l < lead.size() && at >= lead[l].t0 && std::isfinite (reference[k]))
            {
                under[k] = (int32_t) l;
                first[l] = std::min (first[l], k);
                last[l] = k;
            }
        }
        for (size_t i = 0; i < lead.size(); ++i)
        {
            if (first[i] == N)
                continue;
            leadAt[i] = 0.5 * (double) (first[i] + last[i]) * in.step;
            part.assign (last[i] - first[i] + 1, kNaN);
            for (size_t k = first[i]; k <= last[i]; ++k)
                if (under[k] == (int32_t) i)
                    part[k - first[i]] = reference[k];
            leadCentre[i] = middleOf (part);
            for (size_t k = first[i]; k <= last[i]; ++k)
                if (under[k] == (int32_t) i)
                    reference[k] = part[k - first[i]];
        }
    }
    const double tuning = in.keys != nullptr ? in.keys->tuningCents : 0.0;
    double leadOwn = 0.0;
    const std::vector<int> leadSemitone = referenceSemitones (in, leadCentre, leadAt, cfg, leadOwn);

    std::vector<Fact> facts (n);
    std::vector<double> sung (n, kNaN), diff;
    for (size_t i = 0; i < n; ++i)
    {
        Fact& f = facts[i];
        f.k0 = gridOf (notes[i].t0);
        f.k1 = std::max (f.k0, gridOf (notes[i].t1));
        size_t voiced = 0, covered = 0, same = 0;
        std::map<int, size_t> count;                                     // points per note of the reference
        for (size_t k = f.k0; k < f.k1; ++k)
        {
            if (! std::isfinite (in.target[k]))
                continue;
            ++voiced;
            same += in.matched == nullptr || in.matched[k] != 0 ? 1 : 0;
            if (under.empty() || under[k] < 0)
                continue;
            ++covered;
            ++count[under[k]];
        }
        f.seconds = (double) voiced * in.step;
        if (voiced == 0)
            continue;
        part.assign (in.target + f.k0, in.target + f.k1);
        sung[i] = middleOf (part, cfg.steadyC, &f.steady);
        f.cover = (double) covered / (double) voiced;
        f.matched = (double) same / (double) voiced;
        const std::vector<double> mineHere = part;                       // (slips put right)
        for (const auto& [l, c] : count)
        {
            Under u;
            u.lead = l;
            u.share = (double) c / (double) voiced;
            part.assign (f.k1 - f.k0, kNaN);
            for (size_t k = f.k0; k < f.k1; ++k)
                if (under[k] == l)
                    part[k - f.k0] = reference[k];
            u.centre = middleOf (part);
            // its note's semitone unless it is somewhere else just here
            u.semitone = leadSemitone[(size_t) l];
            if (std::fabs (u.centre - leadCentre[(size_t) l]) > cfg.moved)
                u.semitone = semitoneOf (in, u.centre - tuning - leadOwn, 0.5 * (notes[i].t0 + notes[i].t1), cfg);
            if (f.most < 0 || u.share > f.leads[(size_t) f.most].share)
                f.most = (int) f.leads.size();
            f.leads.push_back (u);
        }
        for (const auto& u : f.leads)                                    // (a note the search has cut in two is still one)
            f.together += u.semitone == f.leads[(size_t) f.most].semitone ? u.share : 0.0;
        if (f.most < 0 || f.cover < cfg.leastCover)
            continue;
        diff.clear();
        for (size_t k = f.k0; k < f.k1; ++k)
            if (std::isfinite (mineHere[k - f.k0]) && under[k] == f.leads[(size_t) f.most].lead)
                diff.push_back (mineHere[k - f.k0] - reference[k]);
        std::nth_element (diff.begin(), diff.begin() + (std::ptrdiff_t) (diff.size() / 2), diff.end());
        f.interval = diff[diff.size() / 2];
    }

    const std::vector<uint8_t> state = linesOf (in, facts, sung, cfg);
    if (in.mode != Mode::off)
    {
        const auto isHarmony = [] (uint8_t x) { return x == kHarmony; };
        const auto compared = [] (const Fact& f) { return std::isfinite (f.interval); };
        const std::vector<uint8_t> most = in.mode == Mode::automatic ? linesOf (in, facts, sung, cfg, true) : state;
        out.dependsOnKeys = std::any_of (state.begin(), state.end(), isHarmony) || std::any_of (most.begin(), most.end(), isHarmony)
                         || std::none_of (facts.begin(), facts.end(), compared);
    }
    out.notes.resize (n);
    std::vector<size_t> mine;                                            // the notes of a harmony
    for (size_t i = 0; i < n; ++i)
    {
        HarmonyNote& h = out.notes[i];
        h.t0 = notes[i].t0;
        h.t1 = notes[i].t1;
        h.sung = sung[i];
        h.listed = notes[i].centre;
        h.interval = facts[i].interval;
        h.seconds = facts[i].seconds;
        if (facts[i].most >= 0 && facts[i].cover >= cfg.leastCover)
            h.reference = facts[i].leads[(size_t) facts[i].most].semitone;
        if (state[i] == kHarmony && std::isfinite (h.sung) && facts[i].seconds > 0.0)
        {
            h.harmony = true;
            h.passing = (notes[i].softBefore || notes[i].softAfter)
                     && (notes[i].t1 - notes[i].t0 < cfg.passingS || facts[i].steady < cfg.steadyShare);
            mine.push_back (i);
        }
        else if (state[i] == kDouble && std::isfinite (facts[i].interval))
            out.doubleSeconds += facts[i].seconds;
    }
    if (mine.empty())
        return out;

    // the semitones: the best way through the notes, twice (the second time without the singer's own offset)
    const size_t m = mine.size();
    double mean = 0.0;
    for (const double x : kInterval)
        mean += x / 12.0;
    std::vector<double> e (m * kCand), steps (m * kCand), fw (m * kCand), bw (m * kCand);
    std::vector<int> base (m);
    double own = 0.0;
    for (int pass = 0; pass < 2; ++pass)
    {
        for (size_t q = 0; q < m; ++q)
        {
            const HarmonyNote& h = out.notes[mine[q]];
            const double mid = 0.5 * (h.t0 + h.t1), x = h.sung - tuning - own;
            const KeySpan* key = in.keys != nullptr ? in.keys->at (mid) : nullptr;
            base[q] = nearestSemitone (x) - kCand / 2;
            for (int j = 0; j < kCand; ++j)
            {
                const int s = base[q] + j;
                const double d = (x - 100.0 * s) / cfg.sigmaC;
                double v = -0.5 * d * d + logKey (in.keys, mid, s, cfg.floorShare);
                for (const auto& u : facts[mine[q]].leads)
                    if (u.semitone != kNoSemitone)
                        v += cfg.wInterval * u.share * std::log (kInterval[std::abs (s - u.semitone) % 12] / mean);
                e[q * kCand + (size_t) j] = v;
                steps[q * kCand + (size_t) j] = h.reference == kNoSemitone ? kNaN
                    : key != nullptr ? scaleSteps (s, key->scale) - scaleSteps (h.reference, key->scale)
                                     : (double) (s - h.reference) * 7.0 / 12.0;
            }
        }
        const auto price = [&] (size_t q, int a, int b)                  // from candidate a of note q - 1 to b of note q
        {
            const double x = steps[(q - 1) * kCand + (size_t) a], y = steps[q * kCand + (size_t) b];
            return std::isfinite (x) && std::isfinite (y) ? cfg.wSteps * std::min (std::fabs (x - y), cfg.stepsMax) : 0.0;
        };
        for (size_t q = 0; q < m; ++q)
            for (int b = 0; b < kCand; ++b)
            {
                double best = q == 0 ? 0.0 : -kInf;
                for (int a = 0; q > 0 && a < kCand; ++a)
                    best = std::max (best, fw[(q - 1) * kCand + (size_t) a] - price (q, a, b));
                fw[q * kCand + (size_t) b] = best + e[q * kCand + (size_t) b];
            }
        for (size_t q = m; q-- > 0;)
            for (int a = 0; a < kCand; ++a)
            {
                double best = q + 1 == m ? 0.0 : -kInf;
                for (int b = 0; q + 1 < m && b < kCand; ++b)
                    best = std::max (best, bw[(q + 1) * kCand + (size_t) b] + e[(q + 1) * kCand + (size_t) b] - price (q + 1, a, b));
                bw[q * kCand + (size_t) a] = best;
            }
        std::vector<std::pair<double, double>> off;
        for (size_t q = 0; q < m; ++q)
        {
            HarmonyNote& h = out.notes[mine[q]];
            double top = -kInf, second = -kInf;
            for (int j = 0; j < kCand; ++j)
            {
                const double v = fw[q * kCand + (size_t) j] + bw[q * kCand + (size_t) j];
                if (v > top)
                {
                    second = top;
                    top = v;
                    h.semitone = base[q] + j;
                }
                else
                    second = std::max (second, v);
            }
            h.margin = top - second;
            off.push_back ({ h.sung - tuning - 100.0 * h.semitone, facts[mine[q]].seconds });
        }
        own = weightedMedian (off) * (double) m / ((double) m + cfg.shrink);
    }

    // what is followed, and the interval in steps of the scale
    const double songTuning = tuningOfSong (tuning, cfg);
    std::map<int, double> degrees;
    double compared = 0.0;
    for (const size_t i : mine)
    {
        HarmonyNote& h = out.notes[i];
        const Fact& f = facts[i];
        out.harmonySeconds += f.seconds;
        const bool together = h.reference != kNoSemitone && f.together >= cfg.together;
        h.line = ! together || f.matched < 0.5;
        const double interval = 100.0 * (h.semitone - h.reference);
        h.wanted = together ? f.leads[(size_t) f.most].centre + interval : 100.0 * h.semitone + songTuning;
        h.follow = h.line ? h.wanted : interval;
        if (h.reference == kNoSemitone)
            continue;
        const KeySpan* key = in.keys != nullptr ? in.keys->at (0.5 * (h.t0 + h.t1)) : nullptr;
        const int scale = key != nullptr ? key->scale : ((h.reference % 12) + 12) % 12;
        const double d = scaleSteps (h.semitone, scale) - scaleSteps (h.reference, scale);
        // a note outside the scale: the third stays a third (3 and 4 semitones are 2 steps, 8 and 9 are 5 ...)
        h.steps = (int) std::lround (d);
        if (std::fabs (d - std::floor (d) - 0.5) < 0.01)
        {
            constexpr int kSteps[12] = { 0, 1, 1, 2, 2, 3, 3, 4, 5, 5, 6, 6 };
            const int size = std::abs (h.semitone - h.reference), s = 7 * (size / 12) + kSteps[size % 12];
            h.steps = h.semitone < h.reference ? -s : s;
        }
        degrees[h.steps] += f.seconds;
        compared += f.seconds;
    }
    for (const auto& [s, seconds] : degrees)
        if (seconds > out.mainShare * compared)
        {
            out.mainSteps = s;
            out.mainShare = seconds / compared;
        }

    if (follow != nullptr && governs != nullptr)
    {
        follow->assign (N, kNaN);
        governs->assign (N, 0);
        for (const size_t i : mine)
        {
            const HarmonyNote& h = out.notes[i];
            const Fact& f = facts[i];                                    // (no line: there is a reference under it)
            // up to halfway to the notes beside it
            const size_t a = i == 0 ? 0 : (facts[i - 1].k1 + f.k0) / 2, b = i + 1 == n ? N : (f.k1 + facts[i + 1].k0) / 2;
            std::fill (governs->begin() + (std::ptrdiff_t) std::min (a, b), governs->begin() + (std::ptrdiff_t) b, (uint8_t) (h.line ? 2 : 1));
            if (h.passing)
                continue;
            for (size_t k = f.k0; k < f.k1; ++k)
                if (h.line)
                    (*follow)[k] = h.follow;
                else if (const Under* u = under[k] >= 0 ? f.with (under[k]) : nullptr; u != nullptr && u->semitone == h.reference)
                    (*follow)[k] = reference[k] + h.follow;
        }
    }
    return out;
}

double tuningOfSong (double tuningCents, const Config& cfg) noexcept
{
    return tuningCents > 0.0 ? std::max (0.0, tuningCents - cfg.tuningDead) : std::min (0.0, tuningCents + cfg.tuningDead);
}

void addKeyNotes (std::vector<KeyNote>& out, const std::vector<edit::Note>& notes, const std::vector<double>& stability, double dt)
{
    out.reserve (out.size() + notes.size());
    for (size_t i = 0; i < notes.size(); ++i)
        if (std::isfinite (notes[i].centre))
            out.push_back ({ notes[i].t0 + dt, notes[i].t1 + dt, notes[i].centre, i < stability.size() ? stability[i] : 1.0 });
}

} // namespace nazori::harmony
