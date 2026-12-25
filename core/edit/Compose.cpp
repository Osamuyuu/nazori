// Composition of the edits (see Compose.h): binding, notes as sung, strength fields, held spans, the automatic map and
// shift, the gain and formant curves, the edges, apply_edits and the reference-free plan. The pins are in
// ComposeTiming.cpp, the pitch in ComposePitch.cpp, the commands in Commands.cpp. Every expression keeps the Python's
// operation order. applyEdits works in a ComposeWorkspace (reused arrays), keeps a strength field that equals one value
// everywhere as that value (no array), fills gaps and clamps slopes in place, and takes u^A / shift^A from the automatic
// plan where the fields are its knobs: the values are the Python's bit for bit all the same (check_edit.py).
#include "ComposeInternal.h"

#include "EditCodec.h"

#include "../dsp/Numeric.h"

#include <cstring>
#include <set>

namespace nazori::edit
{

using namespace detail;

namespace
{
    struct Jump
    {
        int64_t kb, ks, nw;
    };

    // mirrors edit._apply_ramps on V in place: every jump's dV is taken from V before any ramp (dvs), as the Python
    // reads it from its unchanged input
    void applyRamps (std::vector<double>& V, const std::vector<Jump>& jumps, const std::vector<double>& dvs)
    {
        const int64_t n = (int64_t) V.size();
        for (size_t q = 0; q < jumps.size(); ++q)
        {
            const Jump& j = jumps[q];
            const double dv = dvs[q];
            if (! (0 < j.kb && j.kb < n) || j.nw <= 0 || dv == 0.0)
                continue;
            // 0 < x < 1, and 0 <= x when the ramp starts at the jump (ks >= kb: a ramp after a span; P2 fix)
            const int64_t kLo = std::max<int64_t> (j.ks >= j.kb ? j.ks : j.ks + 1, 0);
            const int64_t kHi = std::min<int64_t> (j.ks + j.nw, n);
            for (int64_t k = kLo; k < kHi; ++k)
            {
                const double x = (double) (k - j.ks) / (double) j.nw;   // (k - ks) / float (nw)
                V[(size_t) k] = V[(size_t) k] + dv * (raised (x) - (k >= j.kb ? 1.0 : 0.0));
            }
        }
    }

    struct RegionEdge
    {
        double b0, w0, b1, w1;
    };

    // mirrors edit._region_edges
    std::vector<RegionEdge> regionEdges (const std::vector<Note>& notes, size_t nGrid, double step, bool timing,
                                         double rampS)
    {
        const double T = (double) ((int64_t) nGrid - 1) * step;
        std::vector<RegionEdge> out;
        out.reserve (notes.size());
        const size_t nn = notes.size();
        for (size_t i = 0; i < nn; ++i)
        {
            const Note& nt = notes[i];
            const double si = timing ? nt.t0 - nt.leadIn : nt.t0;
            const double ei = timing ? nt.t1 + nt.tail : nt.t1;
            double pe = 0.0;
            if (i > 0)
                pe = timing ? notes[i - 1].t1 + notes[i - 1].tail : notes[i - 1].t1;
            double qs = T;
            if (i + 1 < nn)
                qs = timing ? notes[i + 1].t0 - notes[i + 1].leadIn : notes[i + 1].t0;
            const double g0 = si - pe;
            const double b0 = g0 > 0 ? 0.5 * (pe + si) : si;
            const double w0 = g0 > 0 ? pyMin (rampS, g0) : rampS;
            const double g1 = qs - ei;
            const double b1 = g1 > 0 ? 0.5 * (ei + qs) : ei;
            const double w1 = g1 > 0 ? pyMin (rampS, g1) : rampS;
            out.push_back ({ b0, w0, b1, w1 });
        }
        return out;
    }

    /** A per-note override (nothing = the Python's None). */
    using OptValue = std::optional<double>;

    // mirrors edit._field into V; false (V untouched): no override and no area, the field is 'base' everywhere
    // (np.full (n, base))
    bool fieldInto (size_t n, double step, double base, const std::vector<Note>& notes,
                    const std::vector<OptValue>& values, const std::vector<ProtectedArea>& areas, bool timing,
                    double rampS, std::vector<double>& V)
    {
        bool anyValue = false;
        for (const OptValue& v : values)
            anyValue = anyValue || v.has_value();
        if (! anyValue && areas.empty())
            return false;
        V.assign (n, base);
        std::map<int64_t, double> widths;
        std::set<int64_t> starts, ends;                  // edges where a held span begins / ends
        const std::vector<RegionEdge> reg = regionEdges (notes, n, step, timing, rampS);
        const int64_t N = (int64_t) n;
        for (size_t i = 0; i < values.size(); ++i)
        {
            if (! values[i])
                continue;
            const RegionEdge& r = reg[i];
            const int64_t k0 = gridPoint (r.b0, step, N), k1 = gridPoint (r.b1, step, N);
            for (int64_t k = k0; k < k1; ++k)
                V[(size_t) k] = *values[i];
            widths.emplace (k0, r.w0);                   // setdefault
            widths.emplace (k1, r.w1);
            if (timing)                                  // (in a gap a centred ramp stays in the gap, outside the span)
            {
                const auto touch = [&] (size_t j)        // notes j and j + 1 leave no gap between tail and lead-in
                {
                    return notes[j].t1 + notes[j].tail >= notes[j + 1].t0 - notes[j + 1].leadIn;
                };
                if (i > 0 && touch (i - 1))
                    starts.insert (k0);
                if (i + 1 < notes.size() && touch (i))
                    ends.insert (k1);
            }
        }
        for (const ProtectedArea& a : areas)
        {
            const int64_t k0 = gridPoint (a.t0, step, N), k1 = gridPoint (a.t1, step, N);
            if (k1 > k0)
            {
                std::fill (V.begin() + k0, V.begin() + k1, 0.0);
                widths[k0] = rampS;
                widths[k1] = rampS;
                starts.insert (k0);
                ends.erase (k0);
                ends.insert (k1);
                starts.erase (k1);
            }
        }
        std::vector<Jump> jumps;
        std::vector<double> dvs;
        for (int64_t kb = 1; kb < N; ++kb)
        {
            if (! (V[(size_t) kb] != V[(size_t) kb - 1]))
                continue;
            const auto it = widths.find (kb);
            const double w = it != widths.end() ? it->second : rampS;
            const int64_t nw = std::max<int64_t> (1, iround (w / step));
            const bool begins = starts.count (kb) != 0, stops = ends.count (kb) != 0;
            // centred on the edge, outside a held span (before its first point, from its end on)
            const int64_t ks = begins == stops ? kb - iround (0.5 * (double) nw) : begins ? kb - nw : kb;
            jumps.push_back ({ kb, ks, nw });
            dvs.push_back (V[(size_t) kb] - V[(size_t) kb - 1]);
        }
        if (jumps.empty())
            return true;
        applyRamps (V, jumps, dvs);
        for (double& x : V)                              // np.clip (..., 0.0, None)
            x = (x < 0.0) ? 0.0 : x;
        return true;
    }
}

namespace detail
{

// mirrors edit.strength_fields
Fields fieldsInto (const AutomaticLayers& layers, const std::vector<Note>& notes, const Binding& bind,
                   const TakeEdits& edits, const ComposeConfig& cfg, ComposeWorkspace& ws)
{
    const size_t n = layers.n;
    const planner::Params& p = layers.params;
    std::vector<OptValue> vt (notes.size()), vp (notes.size()), vd (notes.size());
    auto clip01 = [] (double x) { return pyMin (pyMax (x, 0.0), 1.0); };   // min (max (float (v), 0.0), 1.0)
    for (const auto& [ni, ei] : bind.pairs)
    {
        const NoteEdit& e = edits.notes[(size_t) ei];
        if (e.has (NoteProp::timingStrength))
            vt[(size_t) ni] = clip01 (e.timingStrength);
        if (e.has (NoteProp::pitchStrength))
            vp[(size_t) ni] = clip01 (e.pitchStrength);
        if (e.has (NoteProp::detail))
            vd[(size_t) ni] = clip01 (e.detail);
    }
    std::vector<ProtectedArea> areas;
    for (const ProtectedArea& a : edits.protectedAreas)
        if (a.t1 > a.t0)
            areas.push_back (a);
    Fields f { { nullptr, p.timingAmount, n }, { nullptr, p.pitchAmount, n }, { nullptr, p.detail, n } };
    if (fieldInto (n, layers.step, p.timingAmount, notes, vt, areas, true, cfg.rampTimingS, ws.fieldT))
        f.T.v = ws.fieldT.data();
    if (fieldInto (n, layers.step, p.pitchAmount, notes, vp, areas, false, cfg.rampPitchS, ws.fieldP))
        f.P.v = ws.fieldP.data();
    if (fieldInto (n, layers.step, p.detail, notes, vd, {}, false, cfg.rampPitchS, ws.fieldD))
        f.D.v = ws.fieldD.data();
    return f;
}

} // namespace detail

//==============================================================================
// ComposeConfig

namespace
{
    struct CfgField
    {
        const char* name;
        double ComposeConfig::*real;
        bool ComposeConfig::*flag;
    };
    const CfgField kComposeFields[] = {
        { "bind_min_ratio", &ComposeConfig::bindMinRatio, nullptr },
        { "ramp_timing_s", &ComposeConfig::rampTimingS, nullptr },
        { "ramp_pitch_s", &ComposeConfig::rampPitchS, nullptr },
        { "ramp_gain_s", &ComposeConfig::rampGainS, nullptr },
        { "anchor_gap_s", &ComposeConfig::anchorGapS, nullptr },
        { "w_silence", &ComposeConfig::wSilence, nullptr },
        { "w_breath", &ComposeConfig::wBreath, nullptr },
        { "w_voiced", &ComposeConfig::wVoiced, nullptr },
        { "breath_long_s", &ComposeConfig::breathLongS, nullptr },
        { "stretch_lo", &ComposeConfig::stretchLo, nullptr },
        { "stretch_hi", &ComposeConfig::stretchHi, nullptr },
        { "attack_max_s", &ComposeConfig::attackMaxS, nullptr },
        { "attack_frac", &ComposeConfig::attackFrac, nullptr },
        { "release_max_s", &ComposeConfig::releaseMaxS, nullptr },
        { "release_frac", &ComposeConfig::releaseFrac, nullptr },
        { "body_ramp_s", &ComposeConfig::bodyRampS, nullptr },
        { "zone_max_s", &ComposeConfig::zoneMaxS, nullptr },
        { "zone_note_frac", &ComposeConfig::zoneNoteFrac, nullptr },
        { "zone_smooth_s", &ComposeConfig::zoneSmoothS, nullptr },
        { "centre_raise_max", &ComposeConfig::centreRaiseMax, nullptr },
        { "centre_tol_c", &ComposeConfig::centreTolC, nullptr },
        { "zone_stand_out", &ComposeConfig::zoneStandOut, nullptr },
        { "zone_least_move_c", &ComposeConfig::zoneLeastMoveC, nullptr },
        { "zone_small_s", &ComposeConfig::zoneSmallS, nullptr },
        { "zone_lo", &ComposeConfig::zoneLo, nullptr },
        { "zone_hi", &ComposeConfig::zoneHi, nullptr },
        { "centre_limit_c", &ComposeConfig::centreLimitC, nullptr },
        { "pct_max", &ComposeConfig::pctMax, nullptr },
        { "gain_min_db", &ComposeConfig::gainMinDb, nullptr },
        { "gain_max_db", &ComposeConfig::gainMaxDb, nullptr },
        { "clamp_report_s", &ComposeConfig::clampReportS, nullptr },
        { "move_tol_s", &ComposeConfig::moveTolS, nullptr },
        { "held_tol_s", &ComposeConfig::heldTolS, nullptr },
        { "release_neighbours", nullptr, &ComposeConfig::releaseNeighbours },
        { "kappa_min", &ComposeConfig::kappaMin, nullptr },
        { "kappa_max", &ComposeConfig::kappaMax, nullptr },
        { "attack_speed_min", &ComposeConfig::attackSpeedMin, nullptr },
        { "attack_speed_max", &ComposeConfig::attackSpeedMax, nullptr },
        { "ramp_formant_s", &ComposeConfig::rampFormantS, nullptr },
        { "formant_max_c", &ComposeConfig::formantMaxC, nullptr },
    };
}

std::vector<std::pair<std::string, double>> ComposeConfig::fields() const
{
    std::vector<std::pair<std::string, double>> v;
    for (const auto& f : kComposeFields)
        v.emplace_back (f.name, f.real != nullptr ? this->*f.real : ((this->*f.flag) ? 1.0 : 0.0));
    return v;
}

bool ComposeConfig::set (const std::string& name, double value, std::string* error)
{
    for (const auto& f : kComposeFields)
    {
        if (name != f.name)
            continue;
        if (f.real != nullptr)
        {
            this->*f.real = value;
            return true;
        }
        if (value != 0.0 && value != 1.0)
        {
            if (error) *error = "ComposeConfig." + name + ": a bool must be 0 or 1";
            return false;
        }
        this->*f.flag = value != 0.0;
        return true;
    }
    if (error) *error = "ComposeConfig has no field " + name;
    return false;
}

bool ComposeConfig::valid (std::string* why) const
{
    for (const auto& f : kComposeFields)
    {
        if (f.real == nullptr)
            continue;
        const double v = this->*f.real;
        if (! isFinite (v))
        {
            if (why) *why = std::string ("ComposeConfig: ") + f.name + " is not finite";
            return false;
        }
        const size_t len = std::strlen (f.name);
        if (len > 2 && std::strcmp (f.name + len - 2, "_s") == 0 && ! (v >= 0.0 && v <= 1e3))
        {
            if (why) *why = std::string ("ComposeConfig: ") + f.name + " outside [0, 1e3] s";
            return false;
        }
    }
    if (! (zoneLo < zoneHi))
    {
        if (why) *why = "ComposeConfig: zone_lo must be below zone_hi";
        return false;
    }
    if (! (kappaMin > 0.0 && kappaMin <= kappaMax) || ! (attackSpeedMin > 0.0 && attackSpeedMin <= attackSpeedMax))
    {
        if (why) *why = "ComposeConfig: kappa / attack speed limits must be positive and ordered";
        return false;
    }
    return true;
}

//==============================================================================
// Binding

std::vector<int64_t> Binding::orphans() const
{
    std::vector<int64_t> o;
    for (size_t i = 0; i < editNote.size(); ++i)
        if (editNote[i] < 0)
            o.push_back ((int64_t) i);
    return o;
}

// mirrors edit.bind_edits
Binding bindEdits (const std::vector<Note>& notes, const std::vector<NoteEdit>& edits, double minRatio)
{
    const size_t nn = notes.size(), ne = edits.size();
    std::vector<double> t0s (nn);
    for (size_t i = 0; i < nn; ++i)
        t0s[i] = notes[i].t0;
    struct Pair
    {
        double negOv, dc;
        int64_t ei, ni;
    };
    std::vector<Pair> pairs;
    for (size_t ei = 0; ei < ne; ++ei)
    {
        const NoteEdit& e = edits[ei];
        const double le = e.t1 - e.t0;
        if (! (le > 0.0))
            continue;
        const int64_t i0 = std::max<int64_t> (0, (int64_t) dsp::searchSortedRight (t0s.data(), nn, e.t0) - 1);
        for (size_t ni = (size_t) i0; ni < nn; ++ni)
        {
            const Note& n = notes[ni];
            if (n.t0 >= e.t1)
                break;
            const double ov = pyMin (e.t1, n.t1) - pyMax (e.t0, n.t0);
            if (! (ov > 0.0))
                continue;
            const double m = pyMin (le, n.t1 - n.t0);
            if (! (m > 0.0 && ov >= minRatio * m))
                continue;
            const double dc = std::fabs (n.centre - e.centreWhenEdited);
            pairs.push_back ({ -ov, dc == dc ? dc : kInf, (int64_t) ei, (int64_t) ni });
        }
    }
    std::sort (pairs.begin(), pairs.end(), [] (const Pair& a, const Pair& b)
    {
        if (a.negOv != b.negOv)
            return a.negOv < b.negOv;
        if (a.dc != b.dc)
            return a.dc < b.dc;
        if (a.ei != b.ei)
            return a.ei < b.ei;
        return a.ni < b.ni;
    });
    Binding b;
    b.noteEdit.assign (nn, -1);
    b.editNote.assign (ne, -1);
    for (const Pair& p : pairs)
    {
        if (b.noteEdit[(size_t) p.ni] < 0 && b.editNote[(size_t) p.ei] < 0)
        {
            b.noteEdit[(size_t) p.ni] = p.ei;
            b.editNote[(size_t) p.ei] = p.ni;
        }
    }
    for (size_t ni = 0; ni < nn; ++ni)
        if (b.noteEdit[ni] >= 0)
            b.pairs.emplace_back ((int64_t) ni, b.noteEdit[ni]);
    return b;
}

//==============================================================================
// Notes as sung, notes that the event's border has cut

// mirrors edit._as_sung
std::vector<SungNote> asSung (const std::vector<Note>& notes, const TakeEdits& edits, const Binding& bind)
{
    std::vector<double> cuts;
    for (const BoundaryEdit& b : edits.boundaries)
        if (b.kind == BoundaryEdit::split)
            cuts.push_back (b.t);
    std::vector<const NoteEdit*> of (notes.size(), nullptr);
    for (const auto& [ni, ei] : bind.pairs)
        of[(size_t) ni] = &edits.notes[(size_t) ei];
    std::vector<SungNote> out (notes.size());
    for (size_t i = 0; i < notes.size(); ++i)
    {
        const Note& nt = notes[i];
        const bool part = i > 0 && notes[i - 1].softAfter && nt.softBefore
                          && std::any_of (cuts.begin(), cuts.end(),
                                          [&] (double t) { return std::fabs (t - nt.t0) <= kSplitTolS; });
        SungNote s;
        s.first = part ? out[i - 1].first : (int64_t) i;
        s.last = (int64_t) i;
        const size_t f = (size_t) s.first;
        s.t0 = of[f] != nullptr && cutEnds (*of[f], notes[f]).start ? of[f]->t0 : notes[f].t0;
        s.t1 = of[i] != nullptr && cutEnds (*of[i], nt).end ? of[i]->t1 : nt.t1;
        for (size_t q = f; q <= i; ++q)
            out[q] = s;
    }
    return out;
}

namespace detail
{

// mirrors edit._cut
CutEnds cutEnds (const NoteEdit& e, const Note& nt) noexcept
{
    const double tol = 0.5 * dsp::kMapStepS;
    return { nt.t0 - e.t0 > tol, e.t1 - nt.t1 > tol };
}

// mirrors edit._end_pins
EndPins endPins (const NoteEdit& e, const Note& nt, const std::vector<double>* uA, double step)
{
    const CutEnds cut = cutEnds (e, nt);
    EndPins r;
    if (e.has (NoteProp::onsetOut))
        r.onset = e.onsetOut;
    if (e.has (NoteProp::endOut))
        r.end = e.endOut;
    if (! cut.any())
        return r;
    std::vector<std::pair<double, double>> pts;          // the edit's pins: onset, handles by time, end
    if (r.onset)
        pts.emplace_back (e.t0, *r.onset);
    std::vector<std::pair<double, double>> hs (e.timeHandles.begin(), e.timeHandles.end());
    std::sort (hs.begin(), hs.end());
    pts.insert (pts.end(), hs.begin(), hs.end());
    if (r.end)
        pts.emplace_back (e.t1, *r.end);
    auto border = [&] (double x) -> std::optional<double>
    {
        const std::pair<double, double>* a = nullptr;    // the last pin at or before x, the first one after it
        const std::pair<double, double>* b = nullptr;
        for (const auto& p : pts)
        {
            if (p.first <= x)
                a = &p;
            else if (p.first > x && b == nullptr)
                b = &p;
        }
        if (a != nullptr && b != nullptr)
            return a->second + (x - a->first) / (b->first - a->first) * (b->second - a->second);
        const std::pair<double, double>* p = a != nullptr ? a : b;
        if (p == nullptr)
            return std::nullopt;
        if (p->first == x || ! (nt.t0 <= p->first && p->first <= nt.t1))   // (beyond the border the map goes on with
            return p->second + (x - p->first);                             // slope 1)
        if (uA == nullptr)
            return std::nullopt;
        const int64_t last = (int64_t) uA->size() - 1;
        return p->second + ((*uA)[(size_t) gridPoint (x, step, last)] - (*uA)[(size_t) gridPoint (p->first, step, last)]);
    };
    if (cut.start)
        r.onset = border (nt.t0);
    if (cut.end)
        r.end = border (nt.t1);
    return r;
}

} // namespace detail

//==============================================================================
// Strength fields

// mirrors edit.strength_fields (the array interface)
void strengthFields (const AutomaticLayers& layers, const std::vector<Note>& notes, const Binding& bind,
                     const TakeEdits& edits, const ComposeConfig& cfg, StrengthFields& out)
{
    ComposeWorkspace ws;
    const Fields f = fieldsInto (layers, notes, bind, edits, cfg, ws);
    f.T.materialise (out.sigmaT);
    f.P.materialise (out.sigmaP);
    f.D.materialise (out.D);
}

//==============================================================================
// Held spans and the automatic map

// mirrors edit.held_spans
std::vector<HeldSpan> heldSpans (const AutomaticLayers& layers, const std::vector<Note>& notes, const Binding& bind,
                                 const TakeEdits& edits)
{
    const int64_t N = (int64_t) layers.n;
    auto kof = [&] (double t) { return gridPoint (t, layers.step, N - 1); };
    std::vector<std::pair<int64_t, int64_t>> spans, areas;
    for (const ProtectedArea& a : edits.protectedAreas)
        if (a.t1 > a.t0)
            spans.emplace_back (kof (a.t0), kof (a.t1));
    std::sort (spans.begin(), spans.end());
    for (const auto& a : spans)
    {
        if (! areas.empty() && a.first <= areas.back().second)
            areas.back().second = std::max (areas.back().second, a.second);
        else if (a.second > a.first)
            areas.push_back (a);
    }
    std::vector<HeldSpan> out;
    for (const auto& a : areas)
        out.push_back ({ a.first, a.second, 0.0, -1 });
    for (const auto& [ni, ei] : bind.pairs)
    {
        const NoteEdit& e = edits.notes[(size_t) ei];
        if (! e.has (NoteProp::timingStrength))
            continue;
        const Note& nt = notes[(size_t) ni];
        int64_t k = kof (nt.t0 - nt.leadIn);
        const int64_t k1 = kof (nt.t1 + nt.tail);
        const double v = pyMin (pyMax (e.timingStrength, 0.0), 1.0);
        for (size_t q = 0; q <= areas.size(); ++q)
        {
            const std::pair<int64_t, int64_t> a = q < areas.size() ? areas[q] : std::make_pair (N, N);
            if (std::min (a.first, k1) > k)
                out.push_back ({ k, std::min (a.first, k1), v, ni });
            k = std::max (k, a.second);
        }
    }
    std::stable_sort (out.begin(), out.end(), [] (const HeldSpan& a, const HeldSpan& b)
    {
        return a.k0 != b.k0 ? a.k0 < b.k0 : a.k1 < b.k1;
    });
    return out;
}

namespace
{
    /** The running sums of the automatic map's slope bounds, as the Python has them (np.cumsum (...) * step). */
    struct BoundSums
    {
        const double* lo;
        const double* hi;
        double step;

        double clo (int64_t k) const noexcept { return lo[k] * step; }
        double chi (int64_t k) const noexcept { return hi[k] * step; }
    };

    // mirrors edit._room_between: a span of which nothing is left has k1 < k0
    std::vector<HeldSpan> roomBetween (const AutomaticLayers& layers, const std::vector<HeldSpan>& held,
                                       const BoundSums& c)
    {
        std::vector<HeldSpan> out = held;
        std::vector<size_t> done;
        for (size_t iq = 0; iq < out.size(); ++iq)
        {
            HeldSpan& q = out[iq];
            while (! done.empty())
            {
                HeldSpan& p = out[done.back()];
                const bool gp = p.note >= 0 || q.note < 0, gq = q.note >= 0 || p.note < 0;
                int64_t a = p.k1, b = q.k0;
                for (int64_t j = 0; j < std::max (p.k1 - p.k0, q.k1 - q.k0) + 2; ++j)
                {
                    a = p.k1 - (gp ? j : 0);
                    b = q.k0 + (gq ? j : 0);
                    if (a < p.k0 || b > q.k1)
                        break;
                    const double need = heldPosition (layers, q, b) - heldPosition (layers, p, a);
                    if (c.clo (b) - c.clo (a) - 1e-9 <= need && need <= c.chi (b) - c.chi (a) + 1e-9)
                        break;
                }
                p.k1 = a;
                q.k0 = b;
                if (p.k1 >= p.k0)
                    break;
                done.pop_back();                         // nothing left of the earlier one: on to the one before it
            }
            if (q.k0 <= q.k1)
                done.push_back (iq);
        }
        return out;
    }

    // mirrors edit._cut_to_held on u in place: the held spans get their positions, the points between them are cut to
    // the paths at the lower / upper slope bound from the held point before and to the one after
    void cutToHeld (const AutomaticLayers& layers, const std::vector<HeldSpan>& kept, const BoundSums& c,
                    std::vector<double>& u)
    {
        const int64_t N = (int64_t) u.size();
        std::vector<std::pair<int64_t, int64_t>> fixed;
        for (const HeldSpan& h : kept)
        {
            if (h.k1 < h.k0)
                continue;
            fixed.emplace_back (h.k0, h.k1);
            for (int64_t k = h.k0; k <= h.k1; ++k)       // (of two spans with the same point the later one's value)
                u[(size_t) k] = heldPosition (layers, h, k);
        }
        if (fixed.empty())
            return;
        std::sort (fixed.begin(), fixed.end());
        auto between = [&] (int64_t p, int64_t q)        // the points p < k < q, p = -1 / q = N: no held point there
        {
            const double xp = p >= 0 ? u[(size_t) p] : 0.0, lp = p >= 0 ? c.clo (p) : 0.0, hp = p >= 0 ? c.chi (p) : 0.0;
            const double xq = q < N ? u[(size_t) q] : 0.0, lq = q < N ? c.clo (q) : 0.0, hq = q < N ? c.chi (q) : 0.0;
            for (int64_t k = p + 1; k < q; ++k)
            {
                const double cl = c.clo (k), ch = c.chi (k);
                const double lower = npMaximum (p >= 0 ? xp + (cl - lp) : -kInf, q < N ? xq - (hq - ch) : -kInf);
                const double upper = npMinimum (p >= 0 ? xp + (ch - hp) : kInf, q < N ? xq - (lq - cl) : kInf);
                u[(size_t) k] = npMinimum (npMaximum (u[(size_t) k], lower), upper);
            }
        };
        int64_t last = -1;
        for (const auto& f : fixed)
        {
            if (f.first > last)
                between (last, f.first);
            last = std::max (last, f.second);
        }
        between (last, N);
    }
}

namespace detail
{

bool FieldRef::allEqual() const noexcept
{
    if (v == nullptr)
        return c == c;                                   // np.all (f == f[0]): false for NaN
    if (n == 0)
        return true;
    if (! (v[0] == v[0]))
        return false;
    for (size_t k = 1; k < n; ++k)
        if (! (v[k] == v[0]))
            return false;
    return true;
}

bool FieldRef::anyNonZero() const noexcept
{
    if (v == nullptr)
        return c != 0.0;
    for (size_t k = 0; k < n; ++k)
        if (v[k] != 0.0)
            return true;
    return false;
}

void FieldRef::materialise (std::vector<double>& out) const
{
    if (v != nullptr)
        out.assign (v, v + n);
    else
        out.assign (n, c);
}

// plan.fill_gaps in place (the arithmetic of planner::detail::fillGaps)
void fillGapsInPlace (double* x, const uint8_t* valid, size_t n, double holdGapS, double rampS, double stepS) noexcept
{
    size_t k = 0;
    while (k < n)
    {
        if (valid[k])
        {
            ++k;
            continue;
        }
        const int64_t a = (int64_t) k;
        while (k < n && ! valid[k])
            ++k;
        const int64_t b = (int64_t) k;
        const bool hasL = a > 0, hasR = b < (int64_t) n;
        if (! (hasL || hasR))
        {
            for (int64_t q = a; q < b; ++q)
                x[q] = 0.0;                              // out = where (valid, shift, 0.0), nothing to fill from
            break;
        }
        const double L = (double) (b - a) * stepS;
        const double left = hasL ? x[a - 1] : 0.0;
        const double right = hasR ? x[b] : 0.0;
        if (L < holdGapS)
        {
            if (hasL && hasR)
            {
                const double den = (double) (b - a + 1);
                for (int64_t q = 1; q <= b - a; ++q)
                    x[a + q - 1] = left + (right - left) * ((double) q / den);
            }
            else
            {
                for (int64_t q = a; q < b; ++q)
                    x[q] = hasL ? left : right;
            }
            continue;
        }
        const double ramp = (hasL && hasR) ? pyMin (rampS, 0.5 * L) : pyMin (rampS, L);
        const double spanEnd = (double) (b - a + 1) * stepS;
        for (int64_t q = 1; q <= b - a; ++q)
        {
            const double tt = (double) q * stepS;
            double seg = 0.0;
            if (hasL && tt < ramp)
                seg = seg + left * 0.5 * (1.0 + std::cos (kPi * tt / ramp));
            if (hasR)
            {
                const double tr = spanEnd - tt;
                if (tr < ramp)
                    seg = seg + right * 0.5 * (1.0 + std::cos (kPi * tr / ramp));
            }
            x[a + q - 1] = seg;
        }
    }
}

// mirrors edit.automatic_map (the slope clamp of plan.slope_clamp / _slope_clamp_fb in place, its bounds evaluated per
// step from the unclamped map)
void automaticMapInto (const AutomaticLayers& layers, const FieldRef& sigmaT, const std::vector<HeldSpan>& held,
                       std::vector<double>& u, ComposeWorkspace& ws)
{
    const planner::PlanConfig& cfg = layers.config;
    const double step = layers.step;
    const size_t N = layers.n;
    u.resize (N);
    for (size_t k = 0; k < N; ++k)
    {
        const double a = sigmaT.at (k) * layers.gFull[k];
        u[k] = (double) k * step + snapTo0 (a, cfg.snapTimeS);   // t + where (|a| < snap, 0, a)
    }
    if (N > 1 && ! sigmaT.allEqual() && cfg.slopeClamp)
    {
        // where sigma_T is constant over a step, t + sigma g_full is inside the bounds by the planner's convexity
        // argument (up to slope_clamp's own 1e-9 tolerance): that step's bounds widen to its own slope, so only the
        // ramps can start the clamp
        auto widened = [&] (size_t k, double uk, double uk1, double& lo, double& hi)
        {
            const bool cst = sigmaT.at (k) == sigmaT.at (k + 1);
            const double s = (uk1 - uk) / step;
            lo = (cst && s < layers.lo[k] - 1e-9) ? s + 1e-9 : layers.lo[k];
            hi = (cst && s > layers.hi[k] + 1e-9) ? s - 1e-9 : layers.hi[k];
        };
        if (! held.empty())                              // (from the map before the clamp)
        {
            ws.cumLo.resize (N);
            ws.cumHi.resize (N);
            ws.cumLo[0] = ws.cumHi[0] = 0.0;
            double sl = 0.0, sh = 0.0;
            for (size_t k = 0; k + 1 < N; ++k)
            {
                double lo, hi;
                widened (k, u[k], u[k + 1], lo, hi);
                sl = k == 0 ? lo : sl + lo;              // np.cumsum
                sh = k == 0 ? hi : sh + hi;
                ws.cumLo[k + 1] = sl;
                ws.cumHi[k + 1] = sh;
            }
        }
        // slope_clamp widens every bound by 1e-9
        auto bounds = [&] (size_t k, double uk, double uk1, double& lo, double& hi)
        {
            widened (k, uk, uk1, lo, hi);
            lo = lo - 1e-9;
            hi = hi + 1e-9;
        };
        bool inside = true;
        for (size_t k = 0; k + 1 < N && inside; ++k)
        {
            double lo, hi;
            bounds (k, u[k], u[k + 1], lo, hi);
            const double du = u[k + 1] - u[k];
            inside = (du >= lo * step) && (du <= hi * step);
        }
        if (! inside)
        {
            std::vector<double>& F = ws.clampF;          // the forward pass uf
            F.resize (N);
            F[0] = u[0];
            for (size_t k = 0; k + 1 < N; ++k)
            {
                double lo, hi;
                bounds (k, u[k], u[k + 1], lo, hi);
                const double a = F[k] + lo * step;
                const double b = F[k] + hi * step;
                double v = u[k + 1];
                if (v < a)
                    v = a;
                else if (v > b)
                    v = b;
                F[k + 1] = v;
            }
            // the backward pass ub, averaged into u as it goes (u[k] is read before it is written; the bounds need the
            // unclamped u[k + 1], kept in uNext)
            double ubNext = u[N - 1];
            double uNext = u[N - 1];
            u[N - 1] = 0.5 * (F[N - 1] + ubNext);
            for (size_t kk = N - 1; kk-- > 0;)
            {
                const double uk = u[kk];
                double lo, hi;
                bounds (kk, uk, uNext, lo, hi);
                const double a = ubNext - hi * step;
                const double b = ubNext - lo * step;
                double v = uk;
                if (v < a)
                    v = a;
                else if (v > b)
                    v = b;
                u[kk] = 0.5 * (F[kk] + v);
                ubNext = v;
                uNext = uk;
            }
        }
        // the clamp spreads a jump over both sides of it. Every map that keeps the held spans and the bounds lies
        // between the bounds' paths from the span before and to the span after; the clamped map cut to these paths is at
        // every point the one closest to it, so the neighbours of a held span move no more than they must
        if (! held.empty())
        {
            const BoundSums c { ws.cumLo.data(), ws.cumHi.data(), step };
            cutToHeld (layers, roomBetween (layers, held, c), c, u);
        }
    }
    if (sigmaT.anyNonZero())
        planner::detail::monotoneRepair (u, step, cfg.monotoneMinSlope);
}

// mirrors edit.automatic_shift (plan.compose_shift point by point)
void automaticShiftInto (const AutomaticLayers& layers, const FieldRef& sigmaP, const FieldRef& D,
                         std::vector<double>& h)
{
    const size_t N = layers.n;
    h.resize (N);
    for (size_t k = 0; k < N; ++k)
        h[k] = planner::composeShift (layers.slow[k], layers.fast[k], sigmaP.at (k), D.at (k), layers.config.snapCents);
}

} // namespace detail

// mirrors edit.automatic_map (the array interface)
std::vector<double> automaticMap (const AutomaticLayers& layers, const std::vector<double>& sigmaT,
                                  const std::vector<HeldSpan>& held)
{
    ComposeWorkspace ws;
    std::vector<double> u;
    automaticMapInto (layers, { sigmaT.data(), 0.0, sigmaT.size() }, held, u, ws);
    return u;
}

// mirrors edit.automatic_shift (the array interface)
std::vector<double> automaticShift (const AutomaticLayers& layers, const std::vector<double>& sigmaP,
                                    const std::vector<double>& D)
{
    std::vector<double> h;
    automaticShiftInto (layers, { sigmaP.data(), 0.0, sigmaP.size() }, { D.data(), 0.0, D.size() }, h);
    return h;
}

// mirrors edit.grid_energy (its values on [k0, k1))
void gridEnergy (const AutomaticLayers& layers, int64_t k0, int64_t k1, double* e)
{
    const int64_t R = iround (layers.featHop / layers.step);
    for (int64_t k = k0; k < k1; ++k)
        e[k - k0] = layers.energy.empty() ? 0.0 : layers.energy[(size_t) frameOfGridPoint (k, R, layers.energy.size())];
}

//==============================================================================
// Gain

namespace
{
    // mirrors edit._span_curve into V (its capacity kept): base everywhere, vals[i] over spans[i] = [k0, k1),
    // raised-cosine ramps of nw points per edge of an edited note: centred on an edge a neighbour's span touches
    // (gap <= 0), else outside the span over min (nw, gap) points (nw without a neighbour on that side); jumps at one
    // grid point: the first one listed kept. The ramps are added in place, each jump's dV taken from the curve before
    // any ramp (as _apply_ramps reads its unchanged input): the values of _apply_ramps on a copy
    void spanCurveInto (int64_t n, double base, const std::vector<std::pair<int64_t, int64_t>>& spans,
                        const std::map<int64_t, double>& vals, int64_t nw, std::vector<double>& V)
    {
        V.assign ((size_t) n, base);
        for (const auto& [ni, v] : vals)                 // the dict's order: bind order = note order
            for (int64_t k = spans[(size_t) ni].first; k < spans[(size_t) ni].second; ++k)
                V[(size_t) k] = v;
        std::vector<Jump> jumps;
        const int64_t nn = (int64_t) spans.size();
        const int64_t half = iround (0.5 * (double) nw);
        for (const auto& kv : vals)                      // sorted (vals)
        {
            const int64_t ni = kv.first;
            const int64_t k0 = spans[(size_t) ni].first, k1 = spans[(size_t) ni].second;
            if (ni > 0 && spans[(size_t) ni - 1].second >= k0)
            {
                jumps.push_back ({ k0, k0 - half, nw });
            }
            else
            {
                const int64_t w0 = ni > 0 ? std::min (nw, k0 - spans[(size_t) ni - 1].second) : nw;
                jumps.push_back ({ k0, k0 - w0, w0 });
            }
            if (ni + 1 < nn && spans[(size_t) ni + 1].first <= k1)
            {
                jumps.push_back ({ k1, k1 - half, nw });
            }
            else
            {
                const int64_t w1 = ni + 1 < nn ? std::min (nw, spans[(size_t) ni + 1].first - k1) : nw;
                jumps.push_back ({ k1, k1, w1 });
            }
        }
        std::vector<Jump> js;
        std::set<int64_t> seen;
        for (const Jump& j : jumps)
            if (seen.insert (j.kb).second)
                js.push_back (j);
        std::vector<double> dvs (js.size(), 0.0);
        for (size_t q = 0; q < js.size(); ++q)
            if (0 < js[q].kb && js[q].kb < n && js[q].nw > 0)
                dvs[q] = V[(size_t) js[q].kb] - V[(size_t) js[q].kb - 1];
        applyRamps (V, js, dvs);
    }

    // mirrors edit.gain_db into out (capacity kept); a run of equal gains takes the first one's value (the same input)
    void gainDbInto (const std::vector<double>& g, std::vector<double>& out)
    {
        out.resize (g.size());
        for (size_t i = 0; i < g.size(); ++i)
        {
            if (i > 0 && g[i] == g[i - 1])
            {
                out[i] = out[i - 1];
                continue;
            }
            out[i] = g[i] > 0.0 ? 20.0 * std::log10 (g[i] > 1e-300 ? g[i] : 1e-300) : -kInf;
        }
    }
}

// mirrors edit.gain_curve: 10^(dB / 20) (dB clipped to [gainMinDb, gainMaxDb]; P2: a non-finite value is ignored) or 0
// (mute, wins over gain) over the note's lead-in .. tail, rampGainS ramps (_span_curve), clipped at 0
bool gainCurve (const AutomaticLayers& layers, const std::vector<Note>& notes, const Binding& bind,
                const TakeEdits& edits, const ComposeConfig& cfg, std::vector<double>& gain)
{
    const int64_t n = (int64_t) layers.n;
    const double step = layers.step;
    std::map<int64_t, double> vals;
    for (const auto& [ni, ei] : bind.pairs)
    {
        const NoteEdit& e = edits.notes[(size_t) ei];
        if (e.has (NoteProp::mute))
            vals[ni] = 0.0;
        else if (e.has (NoteProp::gain) && isFinite (e.gainDb))
            vals[ni] = std::pow (10.0, pyMin (pyMax (e.gainDb, cfg.gainMinDb), cfg.gainMaxDb) / 20.0);
    }
    gain.clear();
    if (vals.empty())
        return false;
    const int64_t nw = std::max<int64_t> (1, iround (cfg.rampGainS / step));
    std::vector<std::pair<int64_t, int64_t>> spans (notes.size());
    for (size_t i = 0; i < notes.size(); ++i)
        spans[i] = { gridPoint (notes[i].t0 - notes[i].leadIn, step, n), gridPoint (notes[i].t1 + notes[i].tail, step, n) };
    spanCurveInto (n, 1.0, spans, vals, nw, gain);
    for (double& x : gain)
        x = (x < 0.0) ? 0.0 : x;                         // np.clip (..., 0.0, None)
    return true;
}

// mirrors edit.formant_curve
bool formantCurve (const AutomaticLayers& layers, const std::vector<Note>& notes, const Binding& bind,
                   const TakeEdits& edits, const ComposeConfig& cfg, std::vector<double>& formant)
{
    const int64_t n = (int64_t) layers.n;
    const double step = layers.step;
    std::map<int64_t, double> vals;
    for (const auto& [ni, ei] : bind.pairs)
    {
        const NoteEdit& e = edits.notes[(size_t) ei];
        if (e.has (NoteProp::formant) && isFinite (e.formantCents))
            vals[ni] = pyMin (pyMax (e.formantCents, -cfg.formantMaxC), cfg.formantMaxC);
    }
    formant.clear();
    if (vals.empty())
        return false;
    const int64_t nw = std::max<int64_t> (1, iround (cfg.rampFormantS / step));
    std::vector<std::pair<int64_t, int64_t>> spans (notes.size());
    for (size_t i = 0; i < notes.size(); ++i)
    {
        int64_t k0, k1;
        spanGrid (notes[i].t0, notes[i].t1, step, (size_t) n, k0, k1);
        spans[i] = { k0, k1 };
    }
    spanCurveInto (n, 0.0, spans, vals, nw, formant);
    return true;
}

// mirrors edit.gain_db
std::vector<double> gainDb (const std::vector<double>& g)
{
    std::vector<double> out;
    gainDbInto (g, out);
    return out;
}

// mirrors edit.apply_gain (one channel)
void applyGain (double* y, size_t n, double sr, const std::vector<double>& outTime, double step,
                const std::vector<double>& g, int64_t outStart)
{
    if (g.empty() || outTime.empty())
        return;
    const size_t N = outTime.size();
    std::vector<double> inTime (N);
    for (size_t k = 0; k < N; ++k)
        inTime[k] = (double) k * step;                   // np.arange (len (out_time)) * step_s
    for (size_t q = 0; q < n; ++q)
    {
        const double uq = ((double) q + (double) outStart) / sr;   // (np.arange (n) + out_start) / float (sr)
        const double tin = dsp::npInterp (uq, outTime.data(), inTime.data(), N);
        const double gq = dsp::npInterp (tin, inTime.data(), g.data(), N);
        y[q] = y[q] * gq;
    }
}

// mirrors edit.plan_is_identity
bool planIsIdentity (const std::vector<double>& outTime, const std::vector<double>& shiftCents, double step,
                     const std::vector<double>& gainLin, const std::vector<double>& formantCents)
{
    for (double s : shiftCents)
        if (! (s == 0.0))
            return false;
    for (size_t k = 0; k < outTime.size(); ++k)
        if (! (outTime[k] == (double) k * step))
            return false;
    for (double g : gainLin)
        if (! (g == 1.0))
            return false;
    for (double f : formantCents)                         // (P2) np.all (fc == 0.0) when present
        if (! (f == 0.0))
            return false;
    return true;
}

//==============================================================================
// The seam

// mirrors edit.final_edges
EdgeFields finalEdges (const std::vector<double>& u, double step)
{
    EdgeFields e;
    if (u.empty())
        return e;
    const double tLast = (double) ((int64_t) u.size() - 1) * step;
    const double dvH = u[0];
    const double dvT = u[u.size() - 1] - tLast;
    e.headDispAfterMs = dvH * 1e3;
    e.headGapS = pyMax (0.0, dvH);
    e.headLostS = pyMax (0.0, -dvH);
    e.tailDispAfterMs = dvT * 1e3;
    e.tailGapS = pyMax (0.0, -dvT);
    e.tailLostS = pyMax (0.0, dvT);
    return e;
}

// mirrors edit.apply_edits
bool applyEdits (const AutomaticLayers& layers, const std::vector<Note>& notes, const TakeEdits& edits,
                 EditResult& out, std::string* error, const ComposeConfig& cfg, const SegConfig& segCfg,
                 EditDebug* debug, ComposeWorkspace* workspace, const AutomaticPlanView* plan)
{
    auto reset = [&]
    {
        out.identity = false;
        out.outTime.clear();                             // the vectors keep their capacity
        out.shiftCents.clear();
        out.gainLin.clear();
        out.gainDb.clear();
        out.formantCents.clear();
        out.edges = EdgeFields();
        out.report = EditReport();
    };
    auto fail = [&] (const std::string& m)
    {
        if (error)
            *error = "applyEdits: " + m;
        reset();
        return false;
    };
    reset();
    if (edits.empty())
    {
        out.identity = true;
        return true;
    }
    if (! layers.consistent())
        return fail ("the automatic layers are missing or inconsistent");
    if (const char* why = checkEdits (edits))
        return fail (why);
    std::string why;
    if (! cfg.valid (&why) || ! segCfg.valid (&why))
        return fail (why);
    ComposeWorkspace localWs;
    ComposeWorkspace& ws = workspace != nullptr ? *workspace : localWs;
    if (workspace != nullptr && ! ws.decomp.cache)
        ws.decomp.cache = std::make_shared<DecompCache>();   // only a caller's workspace keeps a cache
    const size_t N = layers.n;
    const bool planOk = plan != nullptr && plan->n == N;
    const double* planOut = planOk ? plan->outTime : nullptr;
    const double* planShift = planOk ? plan->shiftCents : nullptr;
    const TakeEdits ed = edits.canonical();
    const Binding bind = bindEdits (notes, ed.notes, cfg.bindMinRatio);
    const Fields f = fieldsInto (layers, notes, bind, ed, cfg, ws);
    TimingInfo tinfo;
    composeTimingInto (layers, f.T, notes, bind, ed, cfg, ws, out.outTime, &tinfo, debug != nullptr, planOut);
    if (debug)
        debug->uAuto = ws.uA;
    PitchInfo pinfo;
    composePitchInto (layers, f.P, f.D, notes, bind, ed, cfg, segCfg, out.shiftCents, debug ? &debug->shiftAuto : nullptr,
                      pinfo, debug != nullptr, ws, planShift);
    const std::vector<double>& u = out.outTime;
    for (size_t k = 0; k + 1 < u.size(); ++k)
        if (! (u[k + 1] - u[k] > 0.0))
            return fail ("final out_time not strictly increasing");
    if (gainCurve (layers, notes, bind, ed, cfg, out.gainLin))   // in the result's own arrays (capacity kept)
        gainDbInto (out.gainLin, out.gainDb);
    else
        out.gainLin.clear();
    formantCurve (layers, notes, bind, ed, cfg, out.formantCents);   // (P2) empty when no note has a formant edit
    out.edges = finalEdges (u, layers.step);
    EditReport& rep = out.report;
    rep.bound = (int) bind.pairs.size();
    for (int64_t i : bind.orphans())
        rep.orphans.push_back (ed.notes[(size_t) i]);
    rep.clampedAnchors = tinfo.clamped;
    std::stable_sort (rep.clampedAnchors.begin(), rep.clampedAnchors.end(),
                      [] (double a, double b) { return a < b || (! isNaN (a) && isNaN (b)); });
    rep.released = tinfo.released;                       // (phase E2) already sorted as the Python sorts it
    for (const auto& [ni, x] : pinfo.centreMissing)
        rep.limits.push_back ({ ni, EditLimit::centre, x });
    for (const auto& [ni, x] : tinfo.notHeld)
        rep.limits.push_back ({ ni, ni >= 0 ? EditLimit::timingStrength : EditLimit::protectedArea, x });
    for (const auto& [ni, x] : pinfo.noTransition)
        rep.limits.push_back ({ ni, EditLimit::transitionIn, x });
    for (const auto& [ni, x] : tinfo.attackSkipped)
        rep.limits.push_back ({ ni, EditLimit::attack, x });
    std::stable_sort (rep.limits.begin(), rep.limits.end(), [] (const EditLimit& a, const EditLimit& b)
    {                                                    // (note, the property's Python name, how much)
        return a.note != b.note ? a.note < b.note : a.kind != b.kind ? a.kind < b.kind : a.amount < b.amount;
    });
    if (debug)
    {
        debug->canonicalEdits = ed;
        debug->binding = bind;
        f.T.materialise (debug->fields.sigmaT);
        f.P.materialise (debug->fields.sigmaP);
        f.D.materialise (debug->fields.D);
        debug->timing = std::move (tinfo);
        debug->pitch = std::move (pinfo);
    }
    return true;
}

// not in edit.py (Compose.h)
void prepareWorkspace (const AutomaticLayers& layers, const std::vector<Note>& notes, ComposeWorkspace& ws,
                       const SegConfig& segCfg, EditResult* result)
{
    const size_t N = layers.n;
    for (std::vector<double>* v : { &ws.uA, &ws.clampF, &ws.lo2, &ws.hi2, &ws.cumLo, &ws.cumHi, &ws.delta, &ws.shape,
                                    &ws.gain })
        v->assign (N, 0.0);                              // the take-sized scratch arrays, their pages written once
    if (result != nullptr)
    {
        for (std::vector<double>* v : { &result->outTime, &result->shiftCents, &result->gainLin, &result->gainDb,
                                        &result->formantCents })
        {
            v->assign (N, 0.0);                          // capacity N, pages written; left empty
            v->clear();
        }
    }
    if (layers.energy.empty() || layers.c.size() != N)
        return;                                          // nothing is cached without the energy
    if (! ws.decomp.cache)
        ws.decomp.cache = std::make_shared<DecompCache>();
    DecompCache* cache = ws.decomp.cache.get();
    cache->next (N);
    DecompScratch scratch;
    for (const Note& nt : notes)
    {
        int64_t k0, k1;
        spanGrid (nt.t0, nt.t1, layers.step, N, k0, k1);
        recordedNote (layers, nt.t0, nt.t1, k0, k1, segCfg, cache, scratch);
    }
    cache->dropUnused();
}

//==============================================================================
// Job::noReference

// mirrors edit.reference_free_plan
bool referenceFreePlan (const SegInput& tgt, const std::vector<planner::OctaveSpan>& tgtOctave,
                        const planner::Params& params, const planner::PlanConfig& config,
                        std::vector<double>& outTime, std::vector<double>& shiftCents, std::vector<uint8_t>& rigid,
                        AutomaticLayers& layers, std::string* error)
{
    auto fail = [&] (const char* m)
    {
        if (error)
            *error = std::string ("referenceFreePlan: ") + m;
        return false;
    };
    std::string why;
    if (! config.valid (&why))
        return fail (why.c_str());
    if (! (isFinite (tgt.featureHopS) && tgt.featureHopS <= 1e3 && iround (tgt.featureHopS / dsp::kMapStepS) >= 1))
        return fail ("the feature hop must be finite and at least half a grid step");
    if (! (isFinite (tgt.f0HopS) && tgt.f0HopS > 0.0))
        return fail ("the F0 hop must be finite and positive");
    if (tgt.numFrames > 0 && (tgt.classes == nullptr || tgt.energy == nullptr))
        return fail ("the target's frame classes and energy are needed");
    if (octaveSpanUnusable (tgtOctave))
        return fail ("an octave span's period is too long (math.log2 (0): the Python raises)");
    const planner::Params P = planner::validateParams (params);
    const double step = dsp::kMapStepS;
    const size_t N = gridSize (tgt, step);
    if (N == 0)
        return fail ("the take's duration is not usable");
    if (tgt.numFrames == 0 && N > 1)
        return fail ("a take without feature frames (edit._step_class: IndexError)");
    std::vector<double> t (N);
    for (size_t k = 0; k < N; ++k)
        t[k] = (double) k * step;
    planner::TakeInput ti;
    ti.featureHopS = tgt.featureHopS;
    ti.classes = tgt.classes;
    ti.numFrames = tgt.numFrames;
    planner::AlignmentInput al;                          // identity alignment without rigid cells
    al.stepS = step;
    al.tau = t.data();
    al.size = N;
    std::vector<uint8_t> rg;
    std::string rsrc;
    if (P.protect && tgt.numFrames > 0)
        rg = planner::detail::gridRigid (al, ti, N, rsrc);
    else
        rg.assign (N, 0);
    AutomaticLayers L;
    L.step = step;
    L.n = N;
    L.c = foldedCentsAt (tgt.f0HopS, tgt.f0Cents, tgt.numF0Frames, t.data(), N, tgtOctave);
    double vLo, vHi;
    P.slopeLimits (vLo, vHi);
    planner::detail::slopeBounds (t.data(), N, rg, tgt.classes, tgt.numFrames, tgt.featureHopS, step, vLo, vHi,
                                  config.monotoneMinSlope, config.edgeMaxSlope, L.lo, L.hi);
    const size_t M = N > 0 ? N - 1 : 0;
    L.rigidStep.assign (rg.begin(), rg.begin() + (std::ptrdiff_t) M);
    L.stepClass.resize (M);
    const int64_t R = iround (tgt.featureHopS / dsp::kMapStepS);
    for (size_t g = 0; g < M; ++g)
        L.stepClass[g] = tgt.classes[frameOfGridPoint ((int64_t) g, R, tgt.numFrames)];
    L.gFull.assign (N, 0.0);
    L.slow.assign (N, 0.0);
    L.fast.assign (N, 0.0);
    L.wp.assign (N, 0.0);
    L.r.assign (N, kNaN);
    L.rigid = rg;
    L.ok.assign (N, 0);
    L.voicedT.resize (N);
    for (size_t k = 0; k < N; ++k)
        L.voicedT[k] = isFinite (L.c[k]) ? 1 : 0;
    L.energy.assign (tgt.energy, tgt.energy + tgt.numFrames);
    L.classes.assign (tgt.classes, tgt.classes + tgt.numFrames);
    L.featHop = tgt.featureHopS;
    L.params = P;
    L.config = config;
    L.gated = true;
    L.state = planner::PlanState::referenceNotCovering;
    L.noReference = true;
    L.K = 0.0;
    outTime = t;
    shiftCents.assign (N, 0.0);
    rigid = std::move (rg);
    layers = std::move (L);
    return true;
}

} // namespace nazori::edit
