// The pitch composition (DESIGN_edit.md 7.5): edit._decompose, _Decomposer, the legato transitions, _reach_pins and
// compose_pitch, speed_applies and start_percents. See Compose.h and ComposeInternal.h.
//
// The Python evaluates every rule on arrays over the take or over all voiced points of a note; here a note's level and
// shape are made where they are not 0 and the published centre is taken as the linear functional that it is (one
// weight per point, made once per note: RecordedNote::weight). The slow parts come from hannPerRunFast. Both differ from
// the Python's by rounding (check_edit.py: <= 1e-8 c); everything else is the same arithmetic in the same order.
#include "ComposeInternal.h"

#include "EditCodec.h"

#include "../dsp/Numeric.h"

#include <chrono>

namespace nazori::edit
{

using namespace detail;

namespace
{
    /** edit._full_range: (w - w[0]) / (w[-1] - w[0]) where that range is more than 1e-9 (else false, w as it was) */
    bool toFullRange (std::vector<double>& w)
    {
        const double w0 = w.front(), range = w.back() - w.front();
        if (! (range > 1e-9))
            return false;
        for (double& x : w)
            x = (x - w0) / range;
        return true;
    }

    /** the middle of the grid points [k0, k1) (k0 + k1 >= 0) */
    int64_t middle (const Decomp& d) noexcept { return (d.k0 + d.k1) / 2; }

    /** edit.start_percents of a decomposed note: c = the recording over [s0, s1) */
    void startPercentsOf (const Decomp& d, const double* c, const SungNote& sung, double step, const NoteEdit* e,
                          const ComposeConfig& cfg, double& driftPct, double& vibratoPct)
    {
        const std::vector<double> body = bodyMask (sung, d.k0, d.k1, step, cfg);
        const double* SA = d.SA.data() + (d.k0 - d.s0);
        const double* fa = d.fa.data() + (d.k0 - d.s0);
        const double* SC = d.rec->SC.data() + (d.k0 - d.s0);
        c += d.k0 - d.s0;
        std::vector<double> bw, ddc, ddn, mmc, mmn;      // over d.v & (body > 0)
        for (std::vector<double>* x : { &bw, &ddc, &ddn, &mmc, &mmn })
            x->reserve (body.size());
        for (const auto& [a, b] : d.rec->runs)
            for (int64_t i = a; i < b; ++i)
            {
                if (! (body[(size_t) i] > 0.0))
                    continue;
                const double w = body[(size_t) i] * body[(size_t) i];
                const double Dn = SA[i] - d.PA, Dc = SC[i] - d.rec->PC, Mn = fa[i] - SA[i], Mc = c[i] - SC[i];
                bw.push_back (w);
                ddc.push_back (w * Dc * Dc);
                ddn.push_back (w * Dc * Dn);
                mmc.push_back (w * Mc * Mc);
                mmn.push_back (w * Mc * Mn);
            }
        const auto sum = [] (const std::vector<double>& x) { return dsp::npSum (x.data(), x.size()); };
        const double floor2 = 1e-4 * sum (bw);
        const auto pct = [&] (double num, double den)
        {
            const double p = 100.0 * (num / den);
            return isNaN (p) ? 100.0 : pyMin (cfg.pctMax, pyMax (0.0, p));
        };
        const double dd = sum (ddc), mm = sum (mmc);
        if (! (e != nullptr && e->has (NoteProp::drift)) && dd > floor2)
            driftPct = pct (sum (ddn), dd);
        if (! (e != nullptr && e->has (NoteProp::vibrato)) && mm > floor2)
            vibratoPct = pct (sum (mmn), mm);
    }

    /** The start of edit.start_percents: the pinned values, 100 for the others; true when both are pinned. */
    bool pinnedPercents (const NoteEdit* e, const ComposeConfig& cfg, double& driftPct, double& vibratoPct)
    {
        const bool pinD = e != nullptr && e->has (NoteProp::drift), pinM = e != nullptr && e->has (NoteProp::vibrato);
        driftPct = pinD ? pyMin (cfg.pctMax, pyMax (0.0, e->driftPct)) : 100.0;
        vibratoPct = pinM ? pyMin (cfg.pctMax, pyMax (0.0, e->vibratoPct)) : 100.0;
        return pinD && pinM;
    }
}

namespace detail
{

//==============================================================================
// Decomposition

double RecordedNote::centre (const double* x) const noexcept
{
    // sum of weight (x - x0): exactly x0 for a constant x, as the Python's quotient of sums is
    const double x0 = x[runs.front().first];
    double total = 0.0;
    for (const auto& [a, b] : runs)
    {
        double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
        int64_t i = a;
        for (; i + 4 <= b; i += 4)
        {
            s0 += weight[(size_t) i] * (x[i] - x0);
            s1 += weight[(size_t) i + 1] * (x[i + 1] - x0);
            s2 += weight[(size_t) i + 2] * (x[i + 2] - x0);
            s3 += weight[(size_t) i + 3] * (x[i + 3] - x0);
        }
        for (; i < b; ++i)
            s0 += weight[(size_t) i] * (x[i] - x0);
        total += (s0 + s1) + (s2 + s3);
    }
    return x0 + total;
}

void DecompCache::next (size_t takePoints)
{
    if (points > takePoints || entries.size() > 65536)
    {
        entries.clear();
        points = 0;
    }
    ++generation;
}

void DecompCache::dropUnused()
{
    for (auto it = entries.begin(); it != entries.end();)
    {
        if (it->second.generation != generation)
        {
            points -= it->second.note->sv.size();
            it = entries.erase (it);
        }
        else
        {
            ++it;
        }
    }
}

std::shared_ptr<const RecordedNote> recordedNote (const AutomaticLayers& layers, double t0, double t1, int64_t s0,
                                                  int64_t s1, const SegConfig& segCfg, DecompCache* cache,
                                                  DecompScratch& scratch)
{
    const double step = layers.step;
    int64_t k0, k1;
    spanGrid (t0, t1, step, layers.n, k0, k1);
    k0 = std::max (k0, s0);
    k1 = std::min (k1, s1);
    const double* c = layers.c.data();
    bool any = false;
    for (int64_t k = k0; k < k1 && ! any; ++k)
        any = isFinite (c[k]);
    if (! any)
        return nullptr;
    const size_t S = (size_t) (s1 - s0), L = (size_t) (k1 - k0);
    const int64_t nw = planner::detail::nWindow (layers.config.lpWindowS, dsp::kMapStepS);
    const int64_t nwc = planner::detail::nWindow (segCfg.centreLpS, step);
    uint64_t fp = 0;
    const bool keep = cache != nullptr && ! layers.energy.empty();
    if (keep)
    {
        // what the result depends on: the spans, the constants, c over the note as sung and the energy frames that the
        // note's grid points map to (grid_energy)
        const int64_t R = iround (layers.featHop / layers.step);
        const int64_t f0 = frameOfGridPoint (k0, R, layers.energy.size());
        const int64_t f1 = frameOfGridPoint (k1 - 1, R, layers.energy.size());
        const double head[10] = { t0, t1, step, segCfg.centreTaper, segCfg.centreELo, segCfg.centreEHi, (double) nw,
                                  (double) nwc, (double) R, (double) f0 };
        fp = xxh64 (reinterpret_cast<const uint8_t*> (head), sizeof head, kEditsHashSeed);
        fp = xxh64 (reinterpret_cast<const uint8_t*> (c + s0), S * sizeof (double), fp);
        fp = xxh64 (reinterpret_cast<const uint8_t*> (layers.energy.data() + f0), (size_t) (f1 - f0 + 1) * sizeof (double),
                    fp);
        const auto it = cache->entries.find ({ k0, k1, s0, s1 });
        if (it != cache->entries.end() && it->second.fingerprint == fp)
        {
            it->second.generation = cache->generation;
            return it->second.note;
        }
    }
    auto r = std::make_shared<RecordedNote>();
    r->sv.resize (S);
    std::vector<double> x (S);
    for (size_t i = 0; i < S; ++i)
    {
        r->sv[i] = isFinite (c[s0 + (int64_t) i]) ? 1 : 0;
        x[i] = r->sv[i] ? c[s0 + (int64_t) i] : 0.0;
    }
    r->SC.resize (S);
    hannPerRunFast (x.data(), r->sv.data(), S, nw, r->SC.data(), &scratch.slow);   // plan.hann_per_run (slow)
    // the published centre: sum w lp / sum w with lp = hann_per_run (x, v, nwc), w = the centre weights where voiced.
    // lp at k is a sum over the window's points divided by the sum of its weights there (den), so the weight of the
    // point m is the same window's sum of w / den around m; without any weight it is the voiced points' mean
    const uint8_t* v = r->sv.data() + (k0 - s0);
    r->runs = planner::detail::trueRuns (v, L);
    std::vector<double> e1 (L), w (L);
    gridEnergy (layers, k0, k1, e1.data());
    centreWeights (e1.data(), step, t0, t1, k0, k1, segCfg, w.data());
    size_t voiced = 0;
    for (size_t i = 0; i < L; ++i)
    {
        voiced += v[i] ? 1 : 0;
        if (! v[i])
            w[i] = 0.0;
    }
    const double sw = dsp::npSum (w.data(), L);
    r->weight.assign (L, 1.0 / (double) voiced);
    if (sw > 0.0)
    {
        const std::vector<double> h = planner::detail::hannWeights (nwc);
        std::vector<double> W (h.size() + 1, 0.0), den (L, 1.0), g (L, 0.0);
        for (size_t j = 0; j < h.size(); ++j)
            W[j + 1] = W[j] + h[j];
        const int64_t half = nwc / 2;
        for (const auto& [a, b] : r->runs)
            for (int64_t m = a; m < b; ++m)
            {
                den[(size_t) m] = W[(size_t) (half + std::min (half, b - 1 - m) + 1)]
                                  - W[(size_t) (half - std::min (half, m - a))];
                g[(size_t) m] = w[(size_t) m] / den[(size_t) m];
            }
        hannPerRunFast (g.data(), v, L, nwc, r->weight.data(), &scratch.centre);
        for (const auto& [a, b] : r->runs)
            for (int64_t m = a; m < b; ++m)
                r->weight[(size_t) m] = r->weight[(size_t) m] * den[(size_t) m] / sw;
    }
    r->PC = r->centre (c + k0);
    if (keep)
    {
        DecompCache::Entry& slot = cache->entries[{ k0, k1, s0, s1 }];
        cache->points += S - (slot.note != nullptr ? slot.note->sv.size() : 0);
        slot = { fp, cache->generation, r };
    }
    return r;
}

// mirrors edit._decompose
bool decompose (const AutomaticLayers& layers, const double* fA, double t0, double t1, int64_t s0, int64_t s1,
                const SegConfig& segCfg, const double* lift, DecompCache* cache, DecompScratch& scratch, Decomp& d)
{
    d = Decomp();
    spanGrid (t0, t1, layers.step, layers.n, d.k0, d.k1);
    d.s0 = s0;
    d.s1 = s1;
    d.rec = recordedNote (layers, t0, t1, s0, s1, segCfg, cache, scratch);
    if (d.rec == nullptr)
        return false;
    const size_t S = (size_t) (s1 - s0);
    const std::vector<uint8_t>& sv = d.rec->sv;
    d.fa.assign (fA, fA + S);
    if (lift != nullptr)
        for (size_t i = 0; i < S; ++i)
            d.fa[i] = fA[i] + lift[i];
    std::vector<double>& x = scratch.x;
    x.resize (S);
    for (size_t i = 0; i < S; ++i)
        x[i] = sv[i] ? d.fa[i] : 0.0;
    d.SA.resize (S);
    hannPerRunFast (x.data(), sv.data(), S, planner::detail::nWindow (layers.config.lpWindowS, dsp::kMapStepS),
                    d.SA.data(), &scratch.slow);
    d.PA = d.rec->centre (d.fa.data() + (d.k0 - s0));
    d.autoCentre = lift == nullptr ? d.PA : d.rec->centre (fA + (d.k0 - s0));
    return true;
}

// mirrors edit._body_mask
std::vector<double> bodyMask (const SungNote& sung, int64_t k0, int64_t k1, double step, const ComposeConfig& cfg)
{
    const double A = pyMin (cfg.attackMaxS, cfg.attackFrac * sung.length());
    const double Rl = pyMin (cfg.releaseMaxS, cfg.releaseFrac * sung.length());
    const double wa = pyMin (cfg.bodyRampS, A), wr = pyMin (cfg.bodyRampS, Rl);
    const double b0 = sung.t0 + A, b1 = sung.t1 - Rl;
    const size_t L = (size_t) (k1 - k0);
    if (b1 <= b0)
        return std::vector<double> (L, 0.0);
    std::vector<double> m (L, 1.0);
    for (size_t i = 0; i < L; ++i)
    {
        const double t = (double) (k0 + (int64_t) i) * step;   // np.arange (k0, k1, dtype=float64) * step
        if (wa > 0 && t < b0)
            m[i] = raised ((t - (b0 - wa)) / wa);
        if (wr > 0 && t >= b1)
            m[i] = m[i] * raised (((b1 + wr) - t) / wr);
    }
    return m;
}

// mirrors edit._pct
double pctFactor (double x, const ComposeConfig& cfg) noexcept { return pyMin (pyMax (x, 0.0), cfg.pctMax) / 100.0; }

// mirrors edit._lean
Lean lean (const NoteEdit& e, const Note& nt, const ComposeConfig& cfg) noexcept
{
    const double rec = nt.centre - e.centreWhenEdited;
    if (! cutEnds (e, nt).any() || ! (std::fabs (rec) <= cfg.centreLimitC))   // (no pitch, or none when it was edited)
        return {};
    return { rec, rec * (e.has (NoteProp::drift) ? pctFactor (e.driftPct, cfg) : 1.0) };
}

// mirrors edit._pinned_centre
double pinnedCentre (const NoteEdit& e, const Note& nt, const Decomp& d, const ComposeConfig& cfg) noexcept
{
    const Lean l = lean (e, nt, cfg);
    if (! e.has (NoteProp::centre))
        return d.autoCentre + (l.left - l.rec);
    const double PC = d.rec->PC - l.rec;
    return pyMin (pyMax (e.centre, PC - cfg.centreLimitC), PC + cfg.centreLimitC) + l.left;
}

//==============================================================================
// Decomposer

Decomposer::Decomposer (const AutomaticLayers& l, const double* shift, const FieldRef& sP, const FieldRef& d,
                        const std::vector<Note>& ns, const TakeEdits& edits, const Binding& bind,
                        const ComposeConfig& c, const SegConfig& sc, DecompCache* cacheOrNull)
    : layers (l), shiftA (shift), notes (ns), cfg (c), segCfg (sc), sung (asSung (ns, edits, bind)), sigmaP (sP), D (d),
      cache (cacheOrNull != nullptr ? cacheOrNull : &own), note_ (ns.size()), whole_ (ns.size()), level_ (ns.size())
{
    setEdits (edits, bind);
}

void Decomposer::setEdits (const TakeEdits& edits, const Binding& bind)
{
    edit_.assign (notes.size(), nullptr);
    for (const auto& [ni, ei] : bind.pairs)
        edit_[(size_t) ni] = &edits.notes[(size_t) ei];
}

// mirrors edit._Decomposer.level
const Decomposer::Level& Decomposer::level (int64_t ni)
{
    const SungNote& sg = sung[(size_t) ni];
    Level& l = level_[(size_t) sg.first];
    if (l.made)
        return l;
    l.made = true;
    if (sigmaP.v == nullptr)
        return l;                                        // one strength everywhere
    int64_t s0, s1;
    spanGrid (sg.t0, sg.t1, layers.step, layers.n, s0, s1);
    if (s1 <= s0)
        return l;
    const auto [least, most] = std::minmax_element (sigmaP.v + s0, sigmaP.v + s1);
    if (*least == *most)
        return l;
    const auto rec = recordedNote (layers, sg.t0, sg.t1, s0, s1, segCfg, cache, scratch);
    if (rec == nullptr)
        return l;
    std::vector<double> x ((size_t) (s1 - s0));
    for (int64_t k = s0; k < s1; ++k)
        x[(size_t) (k - s0)] = unit (k);
    l.set = true;
    l.top = *most;
    l.L = rec->centre (x.data());
    return l;
}

// mirrors edit._Decomposer.lift
double Decomposer::liftOf (const Level& l, int64_t k) const noexcept
{
    if (! l.set)
        return 0.0;
    const double sP = sigmaP.at ((size_t) k);
    return sP * unit (k) + (l.top - sP) * l.L - shiftA[k];
}

// mirrors edit._Decomposer.levelled
bool Decomposer::levelled (int64_t ni)
{
    const NoteEdit* e = edit (ni);
    return e != nullptr && (e->has (NoteProp::centre) || e->has (NoteProp::drift)) && hasLevel (ni);
}

// mirrors edit._Decomposer._of, made once
Decomp* Decomposer::made (Slot& slot, double t0, double t1, int64_t ni)
{
    if (slot.made)
        return slot.d.get();
    slot.made = true;
    const SungNote& sg = sung[(size_t) ni];
    int64_t s0, s1;
    spanGrid (sg.t0, sg.t1, layers.step, layers.n, s0, s1);
    const Level& l = level (ni);
    std::vector<double>& f = scratch.curve;
    std::vector<double>& up = scratch.lift;
    f.resize ((size_t) std::max<int64_t> (s1 - s0, 0));
    for (int64_t k = s0; k < s1; ++k)
        f[(size_t) (k - s0)] = fA (k);
    if (l.set)
    {
        up.resize (f.size());
        for (int64_t k = s0; k < s1; ++k)
            up[(size_t) (k - s0)] = liftOf (l, k);
    }
    auto d = std::make_unique<Decomp>();
    if (decompose (layers, f.data(), t0, t1, s0, s1, segCfg, l.set ? up.data() : nullptr, cache, scratch, *d))
        slot.d = std::move (d);
    return slot.d.get();
}

Decomp* Decomposer::note (int64_t ni)
{
    return made (note_[(size_t) ni], notes[(size_t) ni].t0, notes[(size_t) ni].t1, ni);
}

Decomp* Decomposer::whole (int64_t ni)
{
    const SungNote& sg = sung[(size_t) ni];
    return sg.first == sg.last ? note (ni) : made (whole_[(size_t) sg.first], sg.t0, sg.t1, ni);
}

// mirrors edit._Decomposer.about
std::pair<double, double> Decomposer::about (int64_t ni)
{
    const SungNote& sg = sung[(size_t) ni];
    for (const int64_t j : { sg.first, sg.last })
    {
        const NoteEdit* e = edit (j);
        if (e == nullptr || ! cutEnds (*e, notes[(size_t) j]).any())
            continue;
        if (const Decomp* d = note (j))
        {
            const double rec = lean (*e, notes[(size_t) j], cfg).rec;
            return { d->PA - rec, d->rec->PC - rec };
        }
    }
    const Decomp* d = whole (ni);                        // (the caller's note has a pitch, so this one has)
    return { d->PA, d->rec->PC };
}

// mirrors edit._Decomposer.join
bool Decomposer::join (int64_t i, const std::vector<double>& moves, Join& out)
{
    const double step = layers.step;
    const bool split = sung[(size_t) i].first == sung[(size_t) i + 1].first;
    Decomp* da = split ? note (i) : whole (i);
    Decomp* db = split ? note (i + 1) : whole (i + 1);
    if (da == nullptr || db == nullptr)
        return false;
    out.da = da;
    out.db = db;
    out.b = notes[(size_t) i].t1;
    out.kb = gridPoint (out.b, step, (int64_t) layers.n - 1);
    const auto into = [&] (int64_t n)
    {
        return iround (pyMin (cfg.zoneMaxS, cfg.zoneNoteFrac * sung[(size_t) n].length()) / step);
    };
    out.z0 = std::max (out.kb - into (i), middle (*da));
    out.z1 = std::min (out.kb + into (i + 1), middle (*db));
    const double la = lift (i, out.z0), lb = lift (i + 1, std::max (out.z1 - 1, out.kb));
    const double ma = moves[(size_t) i] + (levelled (i) ? la : 0.0);
    const double mb = moves[(size_t) i + 1] + (levelled (i + 1) ? lb : 0.0);
    out.Pa = da->PA - la;
    out.Pb = db->PA - lb;
    out.change = mb - ma;
    return true;
}

// mirrors edit._pitch_move
std::pair<double, double> Decomposer::pitchMove (int64_t ni)
{
    const NoteEdit& e = *edit (ni);
    const Decomp& d = *note (ni);
    const double P = pinnedCentre (e, notes[(size_t) ni], d, cfg);
    const double base = levelled (ni) ? d.PA : d.autoCentre;
    if (! e.has (NoteProp::drift))
        return { P - base, 0.0 };
    const auto [PA, PC] = about (ni);
    const double move = P - pctFactor (e.driftPct, cfg) * (d.rec->PC - PC) - PA;
    return { move, P - base - move };
}

//==============================================================================
// Legato transitions

// mirrors edit._stands_out for the step d = Pb - Pa
double Decomposer::standsOut (const Join& j)
{
    double r = 0.0;
    for (Decomp* x : { j.da, j.db })
    {
        if (x->movement < 0.0)
        {
            std::vector<double> m2;
            m2.reserve (x->fa.size());
            for (size_t i = 0; i < x->fa.size(); ++i)
                if (x->rec->sv[i])
                {
                    const double m = x->fa[i] - x->SA[i];
                    m2.push_back (m * m);
                }
            x->movement = std::sqrt (dsp::npMean (m2.data(), m2.size()));
        }
        r += x->movement;
    }
    return pyMin (pyMax (std::fabs (j.Pb - j.Pa) / pyMax (r, cfg.zoneLeastMoveC) - cfg.zoneStandOut, 0.0), 1.0);
}

// mirrors edit._progress at the points kk: false = None
bool Decomposer::progress (double P0, double P1, const std::vector<int64_t>& kk, std::vector<double>& p) const
{
    const size_t m = kk.size();
    if (m < 2)
        return false;
    p.resize (m);
    for (size_t q = 0; q < m; ++q)
        p[q] = npClip ((fA (kk[q]) - P0) / (P1 - P0), 0.0, 1.0);
    std::vector<double> back = p;                        // np.minimum.accumulate (p[::-1])[::-1]
    for (size_t q = m - 1; q-- > 0;)
        back[q] = npMinimum (back[q + 1], p[q]);
    double most = p[0];
    for (size_t q = 0; q < m; ++q)
    {
        most = q == 0 ? p[0] : npMaximum (most, p[q]);
        p[q] = npClip ((0.5 * (most + back[q]) - cfg.zoneLo) / (cfg.zoneHi - cfg.zoneLo), 0.0, 1.0);
    }
    return toFullRange (p);
}

namespace
{
    // mirrors edit._smooth_progress
    std::vector<double> smoothProgress (const std::vector<double>& W, int64_t nh)
    {
        const std::vector<double> h = planner::detail::hannWeights (2 * nh + 1);
        std::vector<double> X ((size_t) nh, 0.0), num (W.size(), 0.0);
        X.insert (X.end(), W.begin(), W.end());
        X.insert (X.end(), (size_t) nh, 1.0);
        double den = 0.0;
        for (size_t j = 0; j < h.size(); ++j)
        {
            for (size_t i = 0; i < num.size(); ++i)
                num[i] += h[j] * X[j + i];
            den += h[j];
        }
        for (double& x : num)
            x = x / den;
        return num;
    }
}

// mirrors edit._zone_blend: false = None
bool Decomposer::zoneBlend (const Join& j, double q, int64_t& g0, std::vector<double>& W) const
{
    const double step = layers.step;
    const int64_t kb = j.kb, z0 = j.z0, z1 = j.z1, midA = middle (*j.da), midB = middle (*j.db);
    int64_t nh = std::min (std::min (iround (cfg.zoneSmallS / step), kb - midA), midB - kb);
    std::vector<double> small;                           // the raised cosine over b -+ zone_small_s; empty = None
    const int64_t gSmall = kb - nh;
    if (nh >= 1)
    {
        small.resize ((size_t) (2 * nh));
        const double from = j.b - (double) nh * step, width = 2.0 * (double) nh * step;
        for (int64_t i = 0; i < 2 * nh; ++i)
            small[(size_t) i] = raised (((double) (gSmall + i) * step - from) / width);
    }
    const auto takeSmall = [&]
    {
        g0 = gSmall;
        W.swap (small);
        return ! W.empty();
    };
    if (q == 0.0)
        return takeSmall();
    std::vector<int64_t> kk;
    kk.reserve ((size_t) std::max<int64_t> (z1 - z0, 0));
    for (int64_t k = z0; k < z1; ++k)
        if (layers.voicedT[(size_t) k])
            kk.push_back (k);
    std::vector<double> w;
    if (! progress (j.Pa, j.Pb, kk, w))
        return takeSmall();
    const double d = j.Pb - j.Pa;
    const double grow = pyMin (pyMax (std::fabs (d + j.change) / std::fabs (d) - 1.0, 0.0), 1.0);
    nh = grow > 0.0 ? std::max<int64_t> (std::min (std::min (iround (0.5 * cfg.zoneSmoothS / step), z0 - midA), midB - z1), 0)
                    : 0;
    g0 = z0 - nh;
    std::vector<double> xp (kk.size()), at ((size_t) (z1 - z0 + 2 * nh));
    for (size_t i = 0; i < xp.size(); ++i)
        xp[i] = (double) kk[i];
    for (size_t i = 0; i < at.size(); ++i)
        at[i] = (double) (g0 + (int64_t) i);
    W.resize (at.size());
    dsp::npInterp (at.data(), at.size(), xp.data(), w.data(), xp.size(), W.data());
    if (nh >= 1)
    {
        const std::vector<double> smooth = smoothProgress (W, nh);
        for (size_t i = 0; i < W.size(); ++i)
            W[i] = W[i] + grow * (smooth[i] - W[i]);
    }
    if (q == 1.0 || small.empty())
        return true;
    const int64_t a0 = std::min (g0, gSmall);
    const int64_t a1 = std::max (g0 + (int64_t) W.size(), gSmall + (int64_t) small.size());
    const auto whole = [] (int64_t g, const std::vector<double>& x, int64_t k)   // 0 before and 1 after its points
    {
        return k < g ? 0.0 : k >= g + (int64_t) x.size() ? 1.0 : x[(size_t) (k - g)];
    };
    std::vector<double> mix ((size_t) (a1 - a0));
    for (int64_t k = a0; k < a1; ++k)
        mix[(size_t) (k - a0)] = (1.0 - q) * whole (gSmall, small, k) + q * whole (g0, W, k);
    g0 = a0;
    W.swap (mix);
    return true;
}

// mirrors edit._around
void Decomposer::voicedAround (const Join& j, int64_t nz, std::vector<int64_t>& kk) const
{
    kk.clear();
    const int64_t from = std::max (j.kb - nz, middle (*j.da)), to = std::min (j.kb + nz, middle (*j.db));
    kk.reserve ((size_t) std::max<int64_t> (to - from, 0));
    for (int64_t k = from; k < to; ++k)
        if (layers.voicedT[(size_t) k])
            kk.push_back (k);
}

// mirrors edit._reshaped_transition: false = None
bool Decomposer::reshaped (const Join& j, double q, const std::vector<int64_t>& KK, const std::vector<double>& tq,
                           std::vector<double>& change) const
{
    if (q == 0.0)
        return false;
    const double step = layers.step;
    std::vector<int64_t> kk;
    std::vector<double> p;
    voicedAround (j, iround (cfg.zoneMaxS / step), kk);
    if (! progress (j.Pa, j.Pb, kk, p))
        return false;
    const double d = j.Pb - j.Pa;
    std::vector<double> xp (kk.size()), w (KK.size()), dw (KK.size());
    for (size_t i = 0; i < kk.size(); ++i)
        xp[i] = (double) kk[i] * step;
    dsp::npInterp (tq.data(), tq.size(), xp.data(), p.data(), xp.size(), dw.data());
    toFullRange (dw);
    change.resize (KK.size());
    for (size_t i = 0; i < KK.size(); ++i)
    {
        const double at = (double) KK[i] * step;
        dsp::npInterp (&at, 1, xp.data(), p.data(), xp.size(), &w[i]);
        const double by = dw[i] - w[i];
        change[i] = q * (by * d - std::fabs (by) * (fA (KK[i]) - (j.Pa + w[i] * d)));
    }
    return true;
}

// mirrors edit._transition: false = None
bool Decomposer::transition (const Join& j, double kp, Zone& out)
{
    out = Zone();
    const double step = layers.step;
    const double q = standsOut (j);
    int64_t g0 = 0;
    std::vector<double> W;
    if (! zoneBlend (j, q, g0, W))
        return false;
    std::vector<int64_t> KK;
    std::vector<double> w, change;
    if (kp == 1.0)
    {
        KK.reserve (W.size());
        w.reserve (W.size());
        for (size_t i = 0; i < W.size(); ++i)
            if (layers.voicedT[(size_t) g0 + i])
            {
                KK.push_back (g0 + (int64_t) i);
                w.push_back (W[i]);
            }
        if (KK.size() < 2)
            return false;
    }
    else
    {
        voicedAround (j, iround (cfg.zoneMaxS / (pyMin (kp, 1.0) * step)), KK);
        if (KK.size() < 2)
            return false;
        const size_t m = KK.size();
        std::vector<double> tq (m), t1 (m), w1 (m), xp (W.size());
        for (size_t i = 0; i < m; ++i)
        {
            t1[i] = (double) KK[i] * step;
            tq[i] = j.b + (t1[i] - j.b) * kp;
        }
        for (size_t i = 0; i < W.size(); ++i)
            xp[i] = (double) (g0 + (int64_t) i) * step;
        w.resize (m);
        dsp::npInterp (tq.data(), m, xp.data(), W.data(), W.size(), w.data());
        dsp::npInterp (t1.data(), m, xp.data(), W.data(), W.size(), w1.data());
        toFullRange (w);
        toFullRange (w1);
        const bool any = reshaped (j, q, KK, tq, change)
                         && std::any_of (change.begin(), change.end(), [] (double x) { return x != 0.0; });
        if (! any && (j.change == 0.0 || std::equal (w.begin(), w.end(), w1.begin())))
            return false;
    }
    out.first = KK.front();
    out.end = KK.back() + 1;
    out.w.assign ((size_t) (out.end - out.first), 0.0);
    if (! change.empty())
        out.change.assign (out.w.size(), 0.0);
    for (size_t i = 0; i < KK.size(); ++i)
    {
        out.w[(size_t) (KK[i] - out.first)] = w[i];
        if (! change.empty())
            out.change[(size_t) (KK[i] - out.first)] = change[i];
    }
    return true;
}

// mirrors edit.speed_applies
bool Decomposer::speedApplies (int64_t i, const std::vector<double>& moves)
{
    if (! (0 < i && i < (int64_t) notes.size() && notes[(size_t) i - 1].softAfter && notes[(size_t) i].softBefore))
        return false;
    Join j;
    Zone z;
    return join (i - 1, moves, j) && (transition (j, cfg.kappaMin, z) || transition (j, cfg.kappaMax, z));
}

// mirrors edit.start_percents on _Decomposer.curve (ni): the note's own decomposition
void Decomposer::startPercents (int64_t ni, const NoteEdit* e, double& driftPct, double& vibratoPct)
{
    if (pinnedPercents (e, cfg, driftPct, vibratoPct))
        return;
    if (const Decomp* d = note (ni))
        startPercentsOf (*d, layers.c.data() + d->s0, sung[(size_t) ni], layers.step, e, cfg, driftPct, vibratoPct);
}

//==============================================================================
// Levels and shapes of the edited notes

// step 3 of edit.compose_pitch: what the drift and vibrato amounts change over the whole note as sung
void PitchComposer::shapeOf (int64_t ni, const NoteEdit& e, const Decomp& d)
{
    const ComposeConfig& cfg = dec.cfg;
    const auto [PA, PC] = dec.about (ni);
    const double* c = dec.layers.c.data() + d.s0;
    const RecordedNote& r = *d.rec;
    const double kd = pctFactor (e.driftPct, cfg), kv = pctFactor (e.vibratoPct, cfg);
    const bool drift = e.has (NoteProp::drift), vibrato = e.has (NoteProp::vibrato);
    const std::vector<double> body = bodyMask (dec.sung[(size_t) ni], d.s0, d.s1, dec.layers.step, cfg);
    std::vector<double>& x = shapes[(size_t) ni];
    x.assign (body.size(), 0.0);
    for (size_t i = 0; i < x.size(); ++i)
    {
        if (! r.sv[i])
            continue;
        const double DA = d.SA[i] - PA, MA = d.fa[i] - d.SA[i];
        const double D2 = drift ? kd * (r.SC[i] - PC) : DA;
        const double M2 = vibrato ? kv * (c[i] - r.SC[i]) : MA;
        x[i] = body[i] * ((D2 - DA) + (M2 - MA));
    }
    anyShape = true;
}

// mirrors edit.compose_pitch from the edits to the levels (steps 2 to 5)
bool PitchComposer::solve (const std::vector<std::pair<int64_t, int64_t>>& pairs, const TakeEdits& edits)
{
    const ComposeConfig& cfg = dec.cfg;
    const std::vector<Note>& notes = dec.notes;
    const std::vector<SungNote>& sung = dec.sung;
    const size_t nn = notes.size();
    edited.clear();
    lifted.clear();
    missing.clear();
    noTransition.clear();
    zones.clear();
    kappaZones.clear();
    reshaped.clear();
    moves.assign (nn, 0.0);
    aside.assign (nn, 0.0);
    moved.assign (nn, 0);
    shapes.assign (nn, {});
    zone.assign (nn > 0 ? nn - 1 : 0, Zone());
    anyShape = false;
    std::vector<std::pair<int64_t, const NoteEdit*>> ped;
    std::vector<double> kap (nn, 1.0);                   // P2 F3: per soft separation (i, i + 1) its speed
    bool anyKap = false;
    for (const auto& [ni, ei] : pairs)
    {
        const NoteEdit& e = edits.notes[(size_t) ei];
        if (e.set & NoteProp::kPitchPins)
            ped.emplace_back (ni, &e);
        if (e.has (NoteProp::transitionIn) && isFinite (e.transitionIn))
        {
            const double kp = pyMin (pyMax (e.transitionIn, cfg.kappaMin), cfg.kappaMax);
            if (kp != 1.0 && ni > 0 && notes[(size_t) ni - 1].softAfter && notes[(size_t) ni].softBefore)
            {
                kap[(size_t) ni - 1] = kp;
                anyKap = true;
            }
            else if (kp != 1.0)
            {
                noTransition.emplace_back (ni, 0.0);
            }
        }
    }
    levels = moves;
    if (ped.empty() && ! anyKap)
        return false;
    // steps 2, 3: the edited notes' moves (level) and what their drift and vibrato amounts change (shape)
    for (const auto& [ni, e] : ped)
    {
        const Decomp* d = dec.note (ni);
        if (d == nullptr)
            continue;
        std::tie (moves[(size_t) ni], aside[(size_t) ni]) = dec.pitchMove (ni);
        moved[(size_t) ni] = 1;
        edited.push_back (ni);
        if (e->has (NoteProp::drift) || e->has (NoteProp::vibrato))
            shapeOf (ni, *e, *d);
    }
    for (const int64_t ni : edited)
        if (dec.levelled (ni))
            lifted.push_back (ni);
    // step 4: the blends at the legato separations next to an edited note (P2: or with a transition speed kappa != 1)
    std::vector<double> steps (nn, -1.0);                // by how much the edits change the step at a zone
    std::vector<int64_t> before (nn + 1, 0);             // the edited notes before note n
    for (size_t n = 0; n < nn; ++n)
        before[n + 1] = before[n] + (moved[n] ? 1 : 0);
    for (int64_t i = 0; i + 1 < (int64_t) nn; ++i)
    {
        double kp = kap[(size_t) i];
        if (! (notes[(size_t) i].softAfter && notes[(size_t) i + 1].softBefore))
            continue;
        const bool split = sung[(size_t) i].first == sung[(size_t) i + 1].first;
        const int64_t n0 = split ? i : sung[(size_t) i].first, n1 = split ? i + 1 : sung[(size_t) i + 1].last;
        if (! (kp != 1.0 || before[(size_t) n1 + 1] > before[(size_t) n0]))
            continue;
        Join j;
        Zone& z = zone[(size_t) i];
        const bool joined = dec.join (i, moves, j);
        bool any = joined && dec.transition (j, kp, z);
        if (kp != 1.0 && ! any)                          // nothing to run faster or slower: as without the speed
        {
            noTransition.emplace_back (i + 1, joined ? j.Pb - j.Pa : 0.0);
            kp = 1.0;
            any = joined && dec.transition (j, 1.0, z);
        }
        if (! any)
        {
            z = Zone();
            continue;
        }
        steps[(size_t) i] = std::fabs (j.change);
        (kp == 1.0 ? zones : kappaZones).push_back ({ i, z.first, z.end });
        if (! z.change.empty())
        {
            reshaped.push_back (i);
            anyShape = true;
        }
    }
    firstK.resize (nn + 1);
    for (size_t n = 0; n < nn; ++n)
        firstK[n] = gridPoint (notes[n].t0, dec.layers.step, (int64_t) dec.layers.n);
    firstK[nn] = (int64_t) dec.layers.n;
    // step 5: the levels that bring the measured centres to the pins (a note without a pinned centre has none to reach)
    struct Row
    {
        int64_t i;
        std::vector<std::pair<int64_t, double>> share;   // (note, the centre of what its level gives to note i)
        double own, want, lim;
    };
    std::vector<Row> rows;
    for (const int64_t ni : edited)
    {
        if (! dec.edit (ni)->has (NoteProp::centre))
            continue;
        const Decomp& d = *dec.note (ni);
        const SungNote& sg = sung[(size_t) ni];
        const int64_t loN = sg.first > 0 ? sung[(size_t) sg.first - 1].first : 0;
        const int64_t hiN = sg.last + 1 < (int64_t) nn ? sung[(size_t) sg.last + 1].last : (int64_t) nn - 1;
        Row r { ni, {}, 0.0, moves[(size_t) ni], 0.0 };
        double lifts = 0.0;                              // (the lifts take part in the blends like the levels)
        bool near = false;
        for (const int64_t n : lifted)
        {
            if (n < loN || n > hiN)
                continue;
            near = true;
            lifts += shareCentre (d, n, true);
        }
        if (near)
        {
            double all = 0.0;
            if (std::find (lifted.begin(), lifted.end(), ni) != lifted.end())
            {
                buf.resize ((size_t) (d.k1 - d.k0));
                for (int64_t k = d.k0; k < d.k1; ++k)
                    buf[(size_t) (k - d.k0)] = dec.lift (ni, k);
                all = d.rec->centre (buf.data());
            }
            r.want += all - lifts;
        }
        r.share.reserve ((size_t) (hiN - loN + 1));
        for (int64_t n = loN; n <= hiN; ++n)
            if (moved[(size_t) n])
                r.share.emplace_back (n, shareCentre (d, n, false));
        for (const auto& [n, x] : r.share)
            if (n == ni)
                r.own = x;
        double most = 0.0;
        bool first = true;
        for (const int64_t i : { sg.first - 1, ni - 1, ni, sg.last })
            if (hasZone (i))
            {
                most = first ? steps[(size_t) i] : pyMax (most, steps[(size_t) i]);
                first = false;
            }
        r.lim = cfg.centreRaiseMax * most;
        rows.push_back (std::move (r));
    }
    // mirrors edit._reach_pins
    levels = moves;
    const auto given = [&] (const Row& r, bool own)      // sum of share[j] y[j], without the note's own unless 'own'
    {
        double s = 0.0;
        for (const auto& [j, c] : r.share)
            if (own || j != r.i)
                s = s + c * levels[(size_t) j];
        return s;
    };
    for (int sweep = 0; sweep < 100; ++sweep)
    {
        double change = 0.0;
        for (const Row& r : rows)
        {
            const double m = moves[(size_t) r.i];
            double x = (r.want - given (r, false)) / pyMax (r.own, 0.1);
            x = pyMin (pyMax (x, m - r.lim), m + r.lim);
            change = pyMax (change, std::fabs (x - levels[(size_t) r.i]));
            levels[(size_t) r.i] = x;
        }
        if (change < 1e-9)
            break;
    }
    for (const Row& r : rows)
    {
        const double x = r.want - given (r, true);
        if (std::fabs (x) > cfg.centreTolC)
            missing.emplace_back (r.i, x);
    }
    return true;
}

// share () of compose_pitch: progress (first - 1) (1 - progress (last)), inside a note with splits also
// progress (ni - 1) (1 - progress (ni)); progress is 0 before and 1 after its zone, a step without one
void PitchComposer::share (int64_t ni, int64_t a, int64_t b, double* x, int64_t& lo, int64_t& hi) const
{
    const SungNote& sg = dec.sung[(size_t) ni];
    const auto begins = [&] (int64_t i) { return hasZone (i) ? zone[(size_t) i].first : firstK[(size_t) (i + 1)]; };
    const auto stops = [&] (int64_t i) { return hasZone (i) ? zone[(size_t) i].end : firstK[(size_t) (i + 1)]; };
    lo = std::max (a, begins (sg.first - 1));
    hi = std::min (b, stops (sg.last));
    if (ni > sg.first)
        lo = std::max (lo, begins (ni - 1));
    if (ni < sg.last)
        hi = std::min (hi, stops (ni));
    if (hi <= lo)
    {
        hi = lo;
        return;
    }
    std::fill (x + (lo - a), x + (hi - a), 1.0);
    const auto times = [&] (int64_t i, bool after)
    {
        if (! hasZone (i))
            return;
        const Zone& z = zone[(size_t) i];
        for (int64_t k = std::max (lo, z.first); k < std::min (hi, z.end); ++k)
        {
            const double w = z.w[(size_t) (k - z.first)];
            x[k - a] = x[k - a] * (after ? w : 1.0 - w);
        }
    };
    times (sg.first - 1, true);
    times (sg.last, false);
    if (ni > sg.first)
        times (ni - 1, true);
    if (ni < sg.last)
        times (ni, false);
}

double PitchComposer::shareCentre (const Decomp& d, int64_t n, bool lift)
{
    buf.assign ((size_t) (d.k1 - d.k0), 0.0);
    int64_t lo, hi;
    share (n, d.k0, d.k1, buf.data(), lo, hi);
    if (lo >= hi)
        return 0.0;
    if (lift)
        for (int64_t k = lo; k < hi; ++k)
            buf[(size_t) (k - d.k0)] *= dec.lift (n, k);
    return d.rec->centre (buf.data());
}

void PitchComposer::addTo (int64_t a, int64_t b, double* level, double* shape)
{
    const Mask& vt = dec.layers.voicedT;
    size_t nextLifted = 0;
    for (const int64_t ni : edited)
    {
        while (nextLifted < lifted.size() && lifted[nextLifted] < ni)
            ++nextLifted;
        const bool up = nextLifted < lifted.size() && lifted[nextLifted] == ni;
        const Decomp& d = *dec.note (ni);
        const SungNote& sg = dec.sung[(size_t) ni];
        int64_t from = d.s0, to = d.s1;
        if (hasZone (sg.first - 1))
            from = std::min (from, zone[(size_t) sg.first - 1].first);
        if (hasZone (sg.last))
            to = std::max (to, zone[(size_t) sg.last].end);
        from = std::max (from, a);
        to = std::min (to, b);
        if (to <= from)
            continue;
        buf.resize (std::max (buf.size(), (size_t) (to - from)));
        int64_t lo, hi;
        share (ni, from, to, buf.data(), lo, hi);
        const double y = levels[(size_t) ni];
        const double* x = buf.data() - from;             // (x[k])
        if (up)
            for (int64_t k = lo; k < hi; ++k)
                level[k - a] += x[k] * (y + dec.lift (ni, k));
        else
            for (int64_t k = lo; k < hi; ++k)
                level[k - a] += x[k] * y;
        const std::vector<double>& s = shapes[(size_t) ni];
        if (s.empty())
            continue;
        // mirrors edit._held_shape: beyond the note as sung its first / last voiced value
        const std::vector<uint8_t>& sv = d.rec->sv;
        int64_t v0 = 0, v1 = (int64_t) sv.size() - 1;
        while (! sv[(size_t) v0])
            ++v0;
        while (! sv[(size_t) v1])
            --v1;
        for (int64_t k = lo; k < hi; ++k)
            if (vt[(size_t) k])
                shape[k - a] += x[k] * s[(size_t) std::min (std::max (k - d.s0, v0), v1)];
    }
    for (const int64_t i : reshaped)
    {
        const Zone& z = zone[(size_t) i];
        for (int64_t k = std::max (a, z.first); k < std::min (b, z.end); ++k)
            shape[k - a] += z.change[(size_t) (k - z.first)];
    }
}

double PitchComposer::shapeCentre (int64_t ni, const double* shape, int64_t a)
{
    if (! anyShape)
        return 0.0;
    const Decomp* d = dec.note (ni);
    if (d == nullptr)
        return 0.0;
    const double* x = shape + (d->k0 - a);
    if (aside[(size_t) ni] == 0.0 && std::all_of (x, x + (d->k1 - d->k0), [] (double v) { return v == 0.0; }))
        return 0.0;
    return d->rec->centre (x) - aside[(size_t) ni];
}

std::vector<int64_t> PitchComposer::shapeNotes() const
{
    std::vector<uint8_t> in = moved;
    for (int64_t i = 0; i < (int64_t) zone.size(); ++i)
        if (hasZone (i))
            for (int64_t n = dec.sung[(size_t) i].first; n <= dec.sung[(size_t) i + 1].last; ++n)
                in[(size_t) n] = 1;
    std::vector<int64_t> out;
    for (size_t n = 0; n < in.size(); ++n)
        if (in[n])
            out.push_back ((int64_t) n);
    return out;
}

//==============================================================================
// The curve

// mirrors edit._voice_beside_notes
void voiceBesideNotes (double* delta, const Mask& voiced, const std::vector<Note>& notes, double step,
                       const ComposeConfig& cfg)
{
    const int64_t N = (int64_t) voiced.size();
    const auto run = [&] (int64_t a, int64_t b)          // voiced points [a, b) of no note
    {
        const bool left = a > 0 && voiced[(size_t) a - 1], right = b < N && voiced[(size_t) b];
        if (! left && ! right)
            return;
        const double e0 = left ? delta[a - 1] : delta[b], e1 = right ? delta[b] : delta[a - 1];
        if (e0 == e1)
        {
            std::fill (delta + a, delta + b, e0);
            return;
        }
        const double half = pyMin (cfg.zoneSmallS / step, 0.5 * (double) (b - a));
        for (int64_t k = a; k < b; ++k)
        {
            const double w = npClip (((double) k + 0.5 - 0.5 * (double) (a + b) + half) / (2.0 * half), 0.0, 1.0);
            delta[k] = e0 + (e1 - e0) * (0.5 - 0.5 * std::cos (kPi * w));
        }
    };
    int64_t from = 0;                                    // the points [from, the next note) belong to no note
    for (size_t i = 0; i <= notes.size(); ++i)
    {
        int64_t k0 = N, k1 = N;
        if (i < notes.size())
        {
            spanGrid (notes[i].t0, notes[i].t1, step, (size_t) N, k0, k1);
            if (k1 <= k0)
                continue;
        }
        for (int64_t k = from; k < k0;)
        {
            if (! voiced[(size_t) k])
            {
                ++k;
                continue;
            }
            const int64_t a = k;
            while (k < k0 && voiced[(size_t) k])
                ++k;
            run (a, k);
        }
        from = std::max (from, k1);
    }
}

// mirrors edit.compose_pitch
void composePitchInto (const AutomaticLayers& layers, const FieldRef& sigmaP, const FieldRef& D,
                       const std::vector<Note>& notes, const Binding& bind, const TakeEdits& edits,
                       const ComposeConfig& cfg, const SegConfig& segCfg, std::vector<double>& shift,
                       std::vector<double>* shiftAOut, PitchInfo& info, bool infoArrays, ComposeWorkspace& ws,
                       const double* planShift)
{
    const size_t N = layers.n;
    info = PitchInfo();
    auto tick = std::chrono::steady_clock::now();
    const auto phase = [&] (int p)                       // diagnostics: PitchInfo::phaseMs
    {
        const auto now = std::chrono::steady_clock::now();
        info.phaseMs[p] += std::chrono::duration<double, std::milli> (now - tick).count();
        tick = now;
    };
    if (planShift != nullptr && sigmaP.allEqual() && sigmaP.at (0) == layers.params.pitchAmount && D.allEqual()
        && D.at (0) == layers.params.detail)
        shift.assign (planShift, planShift + N);
    else
        automaticShiftInto (layers, sigmaP, D, shift);
    if (shiftAOut != nullptr)
        *shiftAOut = shift;
    phase (0);
    DecompCache* cache = ws.decomp.cache.get();
    if (cache != nullptr)
        cache->next (N);
    Decomposer dec (layers, shift.data(), sigmaP, D, notes, edits, bind, cfg, segCfg, cache);
    PitchComposer pitch (dec);
    const bool any = pitch.solve (bind.pairs, edits);
    info.noTransition = pitch.noTransition;
    info.centreMissing = pitch.missing;
    phase (1);
    if (! any)
        return;                                          // shift = shift^A
    std::vector<double>& delta = ws.delta;
    delta.assign (N, 0.0);
    if (pitch.hasShape())
        ws.shape.assign (N, 0.0);
    pitch.addTo (0, (int64_t) N, delta.data(), ws.shape.data());
    if (infoArrays)
    {
        info.edited = pitch.edited;
        info.zones = pitch.zones;
        info.kappaZones = pitch.kappaZones;
        info.lifted = pitch.lifted;
        for (const int64_t ni : pitch.edited)
        {
            const Decomp& d = *dec.note (ni);
            info.pAuto.push_back (d.autoCentre);
            info.pRec.push_back (d.rec->PC);
            info.pFinal.push_back (pinnedCentre (*dec.edit (ni), notes[(size_t) ni], d, cfg));
            info.raise.push_back (pitch.levels[(size_t) ni] - pitch.moves[(size_t) ni]);
        }
        if (pitch.hasShape())
            for (const int64_t ni : pitch.shapeNotes())
                if (const double x = pitch.shapeCentre (ni, ws.shape.data(), 0); x != 0.0)
                    info.shapeCentres.emplace_back (ni, x);
    }
    if (pitch.hasShape())
        for (size_t k = 0; k < N; ++k)
            delta[k] = delta[k] + ws.shape[k];
    phase (2);
    const planner::PlanConfig& cfgp = layers.config;
    voiceBesideNotes (delta.data(), layers.voicedT, notes, layers.step, cfg);
    fillGapsInPlace (delta.data(), layers.voicedT.data(), N, cfgp.holdGapS, cfgp.rampS, layers.step);
    for (size_t k = 0; k < N; ++k)
        shift[k] = snapTo0 (shift[k] + delta[k], cfgp.snapCents);   // shift^A + delta, snapped
    if (infoArrays)
        info.delta = delta;
    phase (3);
}

std::vector<NotePitch> describePitch (const AutomaticLayers& layers, const FieldRef& sigmaP, const FieldRef& D,
                                      const double* shift, const std::vector<Note>& notes, const Binding& bind,
                                      const TakeEdits& edits, const ComposeConfig& cfg, const SegConfig& segCfg)
{
    std::vector<NotePitch> out (notes.size());
    std::vector<double> shiftA, level, shape, x;
    automaticShiftInto (layers, sigmaP, D, shiftA);
    Decomposer dec (layers, shiftA.data(), sigmaP, D, notes, edits, bind, cfg, segCfg, nullptr);
    PitchComposer pitch (dec);
    pitch.solve (bind.pairs, edits);
    if (pitch.hasShape())
    {
        level.assign (layers.n, 0.0);
        shape.assign (layers.n, 0.0);
        pitch.addTo (0, (int64_t) layers.n, level.data(), shape.data());
    }
    std::vector<double> moves (notes.size(), 0.0);       // (edit.speed_applies: of any edit, not only of pitch pins)
    for (const auto& p : bind.pairs)
        if (dec.note (p.first) != nullptr)
            moves[(size_t) p.first] = dec.pitchMove (p.first).first;
    for (size_t i = 0; i < notes.size(); ++i)
    {
        const auto ni = (int64_t) i;
        NotePitch& r = out[i];
        dec.startPercents (ni, dec.edit (ni), r.driftStart, r.vibratoStart);
        r.speedApplies = dec.speedApplies (ni, moves);
        const Decomp* d = dec.note (ni);
        if (d == nullptr)
            continue;
        x.resize ((size_t) (d->k1 - d->k0));
        for (int64_t k = d->k0; k < d->k1; ++k)
            x[(size_t) (k - d->k0)] = layers.c[(size_t) k] + shift[(size_t) k];
        r.centre = d->rec->centre (x.data()) - pitch.shapeCentre (ni, shape.data(), 0);
        r.autoCentre = d->autoCentre;
    }
    return out;
}

} // namespace detail

// mirrors edit.speed_applies
bool speedApplies (const AutomaticLayers& layers, const std::vector<double>& sigmaP, const std::vector<double>& D,
                   const std::vector<double>& shiftA, const std::vector<Note>& notes, const Binding& bind,
                   const TakeEdits& edits, int64_t i, const ComposeConfig& cfg, const SegConfig& segCfg)
{
    if (! (0 < i && i < (int64_t) notes.size()))
        return false;
    Decomposer dec (layers, shiftA.data(), { sigmaP.data(), 0.0, sigmaP.size() }, { D.data(), 0.0, D.size() }, notes,
                    edits, bind, cfg, segCfg, nullptr);
    std::vector<double> moves (notes.size(), 0.0);
    for (const int64_t ni : { i - 1, i })
        if (dec.edit (ni) != nullptr && dec.note (ni) != nullptr)
            moves[(size_t) ni] = dec.pitchMove (ni).first;
    return dec.speedApplies (i, moves);
}

// mirrors edit.start_percents
void startPercents (const AutomaticLayers& layers, const double* fA, const Note& note, const NoteEdit* e,
                    const ComposeConfig& cfg, const SegConfig& segCfg, double& driftPct, double& vibratoPct,
                    const SungNote* sung)
{
    if (pinnedPercents (e, cfg, driftPct, vibratoPct))
        return;
    const SungNote sg = sung != nullptr ? *sung : SungNote { 0, 0, note.t0, note.t1 };
    int64_t s0, s1;
    spanGrid (sg.t0, sg.t1, layers.step, layers.n, s0, s1);
    DecompScratch scratch;
    Decomp d;
    if (decompose (layers, fA + s0, note.t0, note.t1, s0, s1, segCfg, nullptr, nullptr, scratch, d))
        startPercentsOf (d, layers.c.data() + s0, sg, layers.step, e, cfg, driftPct, vibratoPct);
}

} // namespace nazori::edit
