// The timing composition (DESIGN_edit.md 7.4): edit._compose_pins (the pinned onsets, ends and time handles in place,
// neighbours make room, the held spans between the pins), _play_attacks (the attack speeds inside their notes),
// compose_timing, attack_range and note_free_room. See Compose.h.
//
// The arithmetic of every value is the Python's (np.sum = npSum over the same selected elements, np.cumsum = running
// sums over every step, Python's sum () sequential), so the result is the same bit for bit (check_edit.py). What the
// Python keeps in whole arrays is made here where it is read: the weights and the wanted slopes per segment, the
// running sums of the bounds only from the first step on whose bounds have changed.
#include "ComposeInternal.h"

#include "../dsp/Numeric.h"

#include <chrono>
#include <set>

namespace nazori::edit
{

namespace
{
    using namespace detail;

    enum AnchorKind : int { kEdge = 0, kOnset = 1, kHandle = 2, kEnd = 3, kHeld = 4 };
    enum Side : int { kSideEnd = 0, kSideOnset = 1 };          // sorted as the Python's strings 'end' < 'onset'

    /** edit._Anchor */
    struct Anchor
    {
        int64_t k = 0;
        double value = 0.0;     // wanted value
        bool hard = false;      // implicit (fixed) or explicit
        int64_t note = -1;
        int kind = kEdge;
        double t = 0.0;         // take time of the anchor's source (report)
    };

    /** Scratch arrays of _distribute. */
    struct DistScratch
    {
        std::vector<double> room, inc, sel, wpos, A;
    };

    /** Scratch of stretch, reused from segment to segment. */
    struct StretchScratch
    {
        std::vector<double> out, y, sel;
        std::vector<uint8_t> free;
    };

    // mirrors edit._distribute: places the residual R on the steps of avail (weighted water filling over w > 0, then
    // the steps with w <= 0 in proportion to their room); s is updated in place; returns what could not be placed
    double distribute (std::vector<double>& s, const double* lo, const double* hi, const double* w, const uint8_t* avail,
                       double R, DistScratch& sc)
    {
        const size_t L = s.size();
        const double need = std::fabs (R);
        double left = 0.0;
        if (! (need > 0.0))
            return left;
        auto& room = sc.room;
        auto& inc = sc.inc;
        room.resize (L);
        inc.assign (L, 0.0);
        for (size_t q = 0; q < L; ++q)
        {
            const double r = avail[q] ? (R > 0 ? hi[q] - s[q] : s[q] - lo[q]) : 0.0;
            room[q] = npMaximum (r, 0.0);
        }
        // wpos = sorted ({float (x) for x in w[(w > 0) & avail]}, reverse=True): the distinct values (a handful), then
        // sorted
        auto& wpos = sc.wpos;
        wpos.clear();
        for (size_t q = 0; q < L; ++q)
            if (w[q] > 0 && avail[q] && std::find (wpos.begin(), wpos.end(), w[q]) == wpos.end())
                wpos.push_back (w[q]);
        std::sort (wpos.begin(), wpos.end(), [] (double a, double b) { return a > b; });
        // A = [np.sum (room[(w == wv) & avail]) for wv in wpos]; total = sum (A)
        auto& A = sc.A;
        A.resize (wpos.size());
        auto& sel = sc.sel;
        double total = 0.0;
        for (size_t j = 0; j < wpos.size(); ++j)
        {
            sel.clear();
            for (size_t q = 0; q < L; ++q)
                if (w[q] == wpos[j] && avail[q])
                    sel.push_back (room[q]);
            A[j] = dsp::npSum (sel.data(), sel.size());
            total = total + A[j];
        }
        if (! wpos.empty() && need <= total)
        {
            // water filling: f (alpha) = sum_w min (alpha w, 1) A_w, breakpoints alpha = 1 / w (ascending)
            double sat = 0.0;
            double slope = 0.0;
            for (size_t j = 0; j < wpos.size(); ++j)
                slope = slope + wpos[j] * A[j];
            double alpha = 0.0;
            for (size_t j = 0; j < wpos.size(); ++j)
            {
                const double wv = wpos[j];
                const double bp = 1.0 / wv;
                const double fbp = sat + bp * slope;
                if (need <= fbp || j == wpos.size() - 1)
                {
                    alpha = slope > 0 ? (need - sat) / slope : 0.0;
                    break;
                }
                sat += A[j];
                slope -= wv * A[j];
            }
            for (size_t q = 0; q < L; ++q)
                inc[q] = npMinimum (alpha * w[q], 1.0) * (w[q] > 0 ? room[q] : 0.0);
        }
        else
        {
            if (! wpos.empty())
                for (size_t q = 0; q < L; ++q)
                    inc[q] = (w[q] > 0 && avail[q]) ? room[q] : 0.0;
            const double rest = need - total;
            sel.clear();
            for (size_t q = 0; q < L; ++q)
                if (w[q] <= 0 && avail[q])
                    sel.push_back (room[q]);
            const double B = dsp::npSum (sel.data(), sel.size());
            if (B > 0.0 && rest > 0.0)
            {
                const double f = pyMin (1.0, rest / B);
                for (size_t q = 0; q < L; ++q)
                    if (w[q] <= 0 && avail[q])
                        inc[q] = room[q] * f;
                left = pyMax (0.0, rest - B);
            }
            else
            {
                left = rest;
            }
        }
        for (size_t q = 0; q < L; ++q)
            s[q] = s[q] + (R > 0 ? inc[q] : -inc[q]);
        return left;
    }

    // mirrors edit._stretch: s (the segment's slopes, in place) becomes the stretched segment's slopes
    void stretch (std::vector<double>& s, const double* lo, const double* hi, const uint8_t* rigid, double target,
                  StretchScratch& sc)
    {
        const size_t L = s.size();
        auto& out = sc.out;
        auto& y = sc.y;
        auto& sel = sc.sel;
        auto& free = sc.free;
        out.resize (L);
        y.resize (L);
        free.resize (L);
        sel.reserve (L);
        bool any = false;
        for (size_t q = 0; q < L; ++q)
        {
            free[q] = rigid[q] == 0 ? 1 : 0;
            out[q] = free[q] ? s[q] : 1.0;
            any = any || free[q];
        }
        while (any)
        {
            sel.clear();                                 // out[nonrigid & ~free]
            for (size_t q = 0; q < L; ++q)
                if (rigid[q] == 0 && ! free[q])
                    sel.push_back (out[q]);
            const double want = target - dsp::npSum (sel.data(), sel.size());
            sel.clear();                                 // s[free]
            for (size_t q = 0; q < L; ++q)
                if (free[q])
                    sel.push_back (s[q]);
            const double f = pyMax (want, 0.0) / dsp::npSum (sel.data(), sel.size());
            sel.clear();                                 // (y - x)[free]
            for (size_t q = 0; q < L; ++q)
            {
                if (! free[q])
                    continue;
                const double x = s[q] * f;
                y[q] = npMinimum (npMaximum (x, lo[q]), hi[q]);
                out[q] = y[q];
                sel.push_back (y[q] - x);
            }
            const double excess = dsp::npSum (sel.data(), sel.size());
            bool hit = false;
            any = false;
            for (size_t q = 0; q < L; ++q)
            {
                if (! free[q])
                    continue;
                const double x = s[q] * f;
                if (excess > 0.0 ? y[q] > x : excess < 0.0 ? y[q] < x : y[q] != x)
                {
                    free[q] = 0;
                    hit = true;
                }
                else
                {
                    any = true;
                }
            }
            if (! hit)
                break;
        }
        s.swap (out);
    }

    /** longest run of silence / breath steps in [a, b) (edit._longest_true_run of sb[a:b]) */
    int64_t longestQuietRun (const int8_t* cls, int64_t a, int64_t b) noexcept
    {
        int64_t best = 0, cur = 0;
        for (int64_t k = a; k < b; ++k)
        {
            cur = (cls[k] == dsp::kClsSilence || cls[k] == dsp::kClsBreath) ? cur + 1 : 0;
            best = std::max (best, cur);
        }
        return best;
    }

    /** edit._compose_pins: the composition without the attack speeds. */
    class PinComposer
    {
    public:
        PinComposer (const AutomaticLayers& l, const std::vector<Note>& n, const Binding& b, const TakeEdits& e,
                     const ComposeConfig& c, ComposeWorkspace& w)
            : layers (l), notes (n), bind (b), edits (e), cfg (c), ws (w), step (l.step), N ((int64_t) l.n)
        {
        }

        /** u^A into ws.uA, the map into u. giving: a note whose neighbours count as released although its pins do not
            need it (noteFreeRoom), -1 = none. */
        void compose (const FieldRef& sigmaT, const double* planOutTime, int64_t giving, std::vector<double>& u,
                      TimingInfo& info);

        int64_t kof (double t) const noexcept { return gridPoint (t, step, N - 1); }
        /** The running sums of the final bounds at a grid point (the Python's clo[k], chi[k]). */
        double clo (int64_t k) const noexcept { return ws.cumLo[(size_t) k] * step; }
        double chi (int64_t k) const noexcept { return ws.cumHi[(size_t) k] * step; }
        /** The weights w of every step (diagnostics). */
        std::vector<double> allWeights();

        std::vector<HeldSpan> held;
        std::vector<SungNote> sung;
        std::vector<uint8_t> tedit;                      // per note: it has timing pins
        std::vector<Anchor> A;                           // the final anchors and the values they got; empty when nothing
        std::vector<double> U;                           // is pinned

    private:
        using Anchors = std::map<int64_t, Anchor>;
        bool nonrigid (int64_t k) const noexcept { return layers.rigidStep[(size_t) k] == 0; }
        bool absorbs (int64_t k) const noexcept
        {
            return layers.stepClass[(size_t) k] == dsp::kClsVoiced && nonrigid (k);
        }
        /** sA / s0: where (nonrigid, diff (u) / step, 1.0) */
        double slope (const std::vector<double>& u, int64_t k) const noexcept
        {
            return nonrigid (k) ? (u[(size_t) k + 1] - u[(size_t) k]) / step : 1.0;
        }
        void baseBounds (int64_t a, int64_t b);
        void runningSums();
        void changed (int64_t k) noexcept { firstChanged = std::min (firstChanged, k); }
        void explicitAnchors();
        void implicitAnchors (Anchors& anchors) const;
        void releaseNeighbours (Anchors& anchors, int64_t giving, TimingInfo& info);
        void solve (const Anchors& anchors, std::vector<double>& u, TimingInfo& info);
        void place (const std::vector<Anchor>& a, std::vector<double>& out, TimingInfo& info) const;
        void heldAnchors (const Anchor& a, double Ua, const Anchor& b, double Ub,
                          std::map<int64_t, double>& out) const;
        void segments (std::vector<double>& u, TimingInfo& info);
        void prepareWeights();
        void weights (int64_t a, int64_t b, double* w, bool zeroRigid) const;
        void notHeld (const std::vector<double>& u, TimingInfo& info) const;

        const AutomaticLayers& layers;
        const std::vector<Note>& notes;
        const Binding& bind;
        const TakeEdits& edits;
        const ComposeConfig& cfg;
        ComposeWorkspace& ws;
        const double step;
        const int64_t N;

        std::vector<Anchor> exp;                         // the explicit anchors in the order of the notes
        std::vector<std::pair<int64_t, int64_t>> owners; // (grid point, note) of the explicit anchors, sorted
        std::vector<std::pair<int64_t, int64_t>> yielding;    // the released neighbours' steps [k0, k1), sorted (nb_span)
        std::vector<std::pair<int64_t, int64_t>> stretched;   // the stretched segments' steps
        std::vector<uint8_t> isStretched;                // per anchor of A: the segment that begins there
        int64_t firstChanged = 0;                        // the first step whose bounds differ from those summed up
        /** Per note the steps of the weight rule: timing-edited w = 0 over [z0, z1), otherwise w_voiced on the voiced
            steps of [v0, v1). */
        struct NoteRanges
        {
            int64_t z0, z1, v0, v1;
        };
        std::vector<NoteRanges> ranges;
        std::vector<int64_t> prefMaxEnd, sufMinStart;    // over the notes' ranges: which can meet a segment
    };

    void PinComposer::baseBounds (int64_t a, int64_t b)
    {
        const uint8_t* rig = layers.rigidStep.data();
        const double* lo = layers.lo.data();
        const double* hi = layers.hi.data();
        double* lo2 = ws.lo2.data();
        double* hi2 = ws.hi2.data();
        for (int64_t k = a; k < b; ++k)
        {
            lo2[k] = rig[k] == 0 ? lo[k] : 1.0;
            hi2[k] = rig[k] == 0 ? hi[k] : 1.0;
        }
    }

    /** np.cumsum of the bounds (element by element), up to date again from the first step that has changed on. */
    void PinComposer::runningSums()
    {
        int64_t from = firstChanged;
        if (from >= N - 1)
            return;
        const double* lo2 = ws.lo2.data();
        const double* hi2 = ws.hi2.data();
        double* sl = ws.cumLo.data();
        double* sh = ws.cumHi.data();
        if (from <= 0)
        {
            sl[0] = sh[0] = 0.0;
            sl[1] = lo2[0];
            sh[1] = hi2[0];
            from = 1;
        }
        double rl = sl[from], rh = sh[from];
        for (int64_t k = from; k < N - 1; ++k)
        {
            rl = rl + lo2[k];
            rh = rh + hi2[k];
            sl[k + 1] = rl;
            sh[k + 1] = rh;
        }
        firstChanged = N;
    }

    // the pins of the bound edits (the first loop of _compose_pins)
    void PinComposer::explicitAnchors()
    {
        exp.clear();
        for (const auto& [ni, ei] : bind.pairs)
        {
            const NoteEdit& e = edits.notes[(size_t) ei];
            const Note& nt = notes[(size_t) ni];
            const EndPins pins = endPins (e, nt, &ws.uA, step);
            const size_t before = exp.size();
            if (pins.onset)
                exp.push_back ({ kof (nt.onset), *pins.onset, false, ni, kOnset, nt.onset });
            for (const auto& [ti, to] : e.timeHandles)
                if (nt.t0 < ti && ti < nt.t1)
                    exp.push_back ({ kof (ti), to, false, ni, kHandle, ti });
            if (pins.end)
                exp.push_back ({ kof (nt.t1), *pins.end, false, ni, kEnd, nt.t1 });
            tedit[(size_t) ni] = exp.size() > before ? 1 : 0;
        }
    }

    // the take's edges and the ends of the unedited notes that a pause of anchor_gap_s separates from their neighbour
    void PinComposer::implicitAnchors (Anchors& anchors) const
    {
        const std::vector<double>& uA = ws.uA;
        const int8_t* cls = layers.stepClass.data();
        const int64_t n30 = iround (cfg.anchorGapS / step);
        const double T = (double) (N - 1) * step;
        anchors[0] = { 0, uA[0], true, -1, kEdge, 0.0 };
        anchors[N - 1] = { N - 1, uA[(size_t) N - 1], true, -1, kEdge, T };
        const size_t nn = notes.size();
        for (size_t ni = 0; ni < nn; ++ni)
        {
            if (tedit[ni])
                continue;
            const Note& nt = notes[ni];
            const double pe = ni > 0 ? notes[ni - 1].t1 + notes[ni - 1].tail : 0.0;
            if (longestQuietRun (cls, kof (pe), kof (nt.t0 - nt.leadIn)) >= n30)
            {
                const int64_t k = kof (nt.onset);
                anchors.emplace (k, Anchor { k, uA[(size_t) k], true, (int64_t) ni, kOnset, nt.onset });   // setdefault
            }
            const double qs = ni + 1 < nn ? notes[ni + 1].t0 - notes[ni + 1].leadIn : T;
            if (longestQuietRun (cls, kof (nt.t1 + nt.tail), kof (qs)) >= n30)
            {
                const int64_t k = kof (nt.t1);
                anchors.emplace (k, Anchor { k, uA[(size_t) k], true, (int64_t) ni, kEnd, nt.t1 });
            }
        }
    }

    // mirrors edit._compose_pins
    void PinComposer::compose (const FieldRef& sigmaT, const double* planOutTime, int64_t giving,
                               std::vector<double>& u, TimingInfo& info)
    {
        auto tick = std::chrono::steady_clock::now();
        auto phase = [&] (int p)                         // diagnostics: TimingInfo::phaseMs
        {
            const auto now = std::chrono::steady_clock::now();
            info.phaseMs[p] += std::chrono::duration<double, std::milli> (now - tick).count();
            tick = now;
        };
        info = TimingInfo();
        A.clear();
        U.clear();
        yielding.clear();
        tedit.assign (notes.size(), 0);
        held = heldSpans (layers, notes, bind, edits);
        std::vector<double>& uA = ws.uA;
        // u^A: the automatic plan itself where sigma_T is its knob everywhere (bit for bit), else automatic_map
        if (planOutTime != nullptr && sigmaT.allEqual() && sigmaT.at (0) == layers.params.timingAmount)
            uA.assign (planOutTime, planOutTime + N);
        else
            automaticMapInto (layers, sigmaT, held, uA, ws);
        if (N < 2)
        {
            u = uA;
            phase (0);
            return;
        }
        explicitAnchors();
        if (exp.empty())
        {
            notHeld (uA, info);
            u = uA;
            phase (0);
            return;
        }
        sung = asSung (notes, edits, bind);
        ws.lo2.resize ((size_t) N - 1);
        ws.hi2.resize ((size_t) N - 1);
        ws.cumLo.resize ((size_t) N);
        ws.cumHi.resize ((size_t) N);
        baseBounds (0, N - 1);
        prepareWeights();
        Anchors anchors;
        implicitAnchors (anchors);
        owners.clear();
        for (const Anchor& a : exp)
            owners.emplace_back (a.k, a.note);
        std::sort (owners.begin(), owners.end());
        std::vector<Anchor> order = exp;
        std::stable_sort (order.begin(), order.end(), [] (const Anchor& a, const Anchor& b)
        {
            if (a.k != b.k)
                return a.k < b.k;
            return a.kind != b.kind ? a.kind < b.kind : a.note < b.note;   // onset, handle, end
        });
        for (const Anchor& a : order)
        {
            const auto it = anchors.find (a.k);
            if (it != anchors.end() && ! it->second.hard)   // loses to the explicit anchor already there
            {
                if (std::fabs (a.value - it->second.value) > cfg.clampReportS)
                    info.clamped.push_back (a.t);
                continue;
            }
            anchors[a.k] = a;
        }
        firstChanged = 0;
        phase (0);
        if (cfg.releaseNeighbours)
            releaseNeighbours (anchors, giving, info);
        phase (1);
        solve (anchors, u, info);
        notHeld (u, info);
        for (size_t ni = 0; ni < notes.size(); ++ni)
            if (tedit[ni])
                info.timingEdited.push_back ((int64_t) ni);
        phase (2);
    }

    // neighbours make room (owner decision 2026-12-22): when the gap between an explicitly moved / stretched note and the
    // implicit anchor of its immediate unedited neighbour cannot take the wanted span, that anchor is released; the
    // neighbour absorbs, after the gap, with its voiced non-rigid steps inside the planner's slope bounds. Its other
    // steps keep their slope and its far side its place, those of the map in which nobody gives way (u0)
    void PinComposer::releaseNeighbours (Anchors& anchors, int64_t giving, TimingInfo& info)
    {
        std::vector<Anchor> A0;
        A0.reserve (anchors.size());
        for (const auto& kv : anchors)
            A0.push_back (kv.second);
        const int64_t nn = (int64_t) notes.size();
        auto isShort = [&] (int64_t ka, int64_t kb, double need)   // the span is outside what the steps can give
        {
            runningSums();
            return ! (clo (kb) - clo (ka) - 1e-9 <= need && need <= chi (kb) - chi (ka) + 1e-9);
        };
        std::set<std::pair<int64_t, int>> released;
        for (size_t i = 0; i < A0.size();)
        {
            if (A0[i].hard)
            {
                ++i;
                continue;
            }
            size_t j = i;
            while (j + 1 < A0.size() && ! A0[j + 1].hard && A0[j + 1].note == A0[i].note)
                ++j;
            const int64_t X = A0[i].note;
            if (i > 0)
            {
                const Anchor& p = A0[i - 1];
                if (p.hard && p.kind == kEnd && p.note == X - 1 && X - 1 >= 0 && ! tedit[(size_t) p.note]
                    && (X == giving || isShort (p.k, A0[i].k, A0[i].value - p.value)))
                    released.insert ({ X - 1, kSideEnd });
            }
            if (j + 1 < A0.size())
            {
                const Anchor& q = A0[j + 1];
                if (q.hard && q.kind == kOnset && q.note == X + 1 && X + 1 < nn && ! tedit[(size_t) q.note]
                    && (X == giving || isShort (A0[j].k, q.k, q.value - A0[j].value)))
                    released.insert ({ X + 1, kSideOnset });
            }
            i = j + 1;
        }
        info.released.assign (released.begin(), released.end());
        if (released.empty())
            return;
        std::vector<double>& u0 = ws.clampF;             // (the slope clamp of u^A is done)
        TimingInfo unused;
        solve (anchors, u0, unused);
        for (const auto& s : stretched)                  // the bounds as they were
        {
            baseBounds (s.first, s.second);
            changed (s.first);
        }
        // the neighbour's last part away from the moved note
        auto farPart = [&] (int64_t n, int side)
        {
            const int64_t d = side == kSideOnset ? 1 : -1;
            while ((d > 0 ? n < sung[(size_t) n].last : n > sung[(size_t) n].first) && ! tedit[(size_t) (n + d)])
                n += d;
            return n;
        };
        for (const auto& [n, side] : released)           // take the released anchors out
        {
            const int64_t k = kof (side == kSideOnset ? notes[(size_t) n].onset : notes[(size_t) n].t1);
            const auto it = anchors.find (k);
            if (it != anchors.end() && it->second.hard && it->second.note == n
                && it->second.kind == (side == kSideOnset ? kOnset : kEnd))
                anchors.erase (it);
        }
        for (const auto& [n, side] : released)           // the far side stays where it is
        {
            const int far = side == kSideOnset ? kSideEnd : kSideOnset;
            const int64_t q = farPart (n, side);
            const double tf = far == kSideEnd ? notes[(size_t) q].t1 : notes[(size_t) q].onset;
            const int64_t k = kof (tf);
            // between two edited notes the neighbour has no side to keep: released from both sides, or no pause (a hard
            // anchor) before the edited note beyond it
            if (released.count ({ q, far }) != 0 || anchors.count (k) != 0)
                continue;
            const auto after = anchors.upper_bound (k);  // (the take's edges are anchors: there is one on each side)
            const Anchor& x = far == kSideEnd ? after->second : std::prev (after)->second;
            if (x.hard || x.note != (far == kSideEnd ? q + 1 : q - 1))
                anchors[k] = { k, u0[(size_t) k], true, q, far == kSideEnd ? kEnd : kOnset, tf };
        }
        std::set<int64_t> parts;
        for (const auto& [n, side] : released)
        {
            const int64_t f = farPart (n, side);
            for (int64_t q = std::min (n, f); q <= std::max (n, f); ++q)
                parts.insert (q);
        }
        for (const int64_t n : parts)
        {
            const int64_t k0 = kof (notes[(size_t) n].t0), k1 = kof (notes[(size_t) n].t1);
            if (k1 <= k0)
                continue;
            yielding.emplace_back (k0, k1);
            for (int64_t k = k0; k < k1; ++k)
                if (! absorbs (k))
                    ws.lo2[(size_t) k] = ws.hi2[(size_t) k] = slope (u0, k);
            changed (k0);
        }
    }

    // _compose_pins from "ks = sorted (anchors)" on
    void PinComposer::solve (const Anchors& anchors, std::vector<double>& u, TimingInfo& info)
    {
        std::vector<Anchor> A0;
        A0.reserve (anchors.size());
        for (const auto& kv : anchors)
            A0.push_back (kv.second);
        const size_t m = A0.size();
        // ---- stretched segments: consecutive anchors of one timing-edited note, at least one explicit
        auto sameNote = [&] (int64_t ka, int64_t kb)     // one edited note has explicit anchors at both
        {
            const auto first = [&] (int64_t k)
            {
                return std::lower_bound (owners.begin(), owners.end(), std::make_pair (k, (int64_t) -1));
            };
            for (auto p = first (ka); p != owners.end() && p->first == ka; ++p)
                for (auto q = first (kb); q != owners.end() && q->first == kb; ++q)
                    if (p->second == q->second)
                        return true;
            return false;
        };
        std::vector<uint8_t> str (m, 0);
        stretched.clear();
        for (size_t i = 0; i + 1 < m; ++i)
        {
            const int64_t k0 = A0[i].k, k1 = A0[i + 1].k;
            if ((A0[i].hard && A0[i + 1].hard) || ! sameNote (k0, k1))
                continue;
            str[i] = 1;
            stretched.emplace_back (k0, k1);
            for (int64_t k = k0; k < k1; ++k)
                if (absorbs (k))
                {
                    ws.lo2[(size_t) k] = npMinimum (ws.lo2[(size_t) k], cfg.stretchLo);
                    ws.hi2[(size_t) k] = npMaximum (ws.hi2[(size_t) k], cfg.stretchHi);
                }
            changed (k0);
        }
        runningSums();
        std::vector<double> U0;
        place (A0, U0, info);
        // ---- held spans: the pins come first; between them the map returns to what a protected area or a note's own
        // strength says as soon as the slope bounds allow, and leaves it as late as they allow
        A.clear();
        U.clear();
        isStretched.clear();
        std::map<int64_t, double> points;
        for (size_t i = 0; i < m; ++i)
        {
            A.push_back (A0[i]);
            U.push_back (U0[i]);
            isStretched.push_back (str[i]);
            if (str[i] || i + 1 >= m || (A0[i].hard && A0[i + 1].hard))
                continue;
            points.clear();
            heldAnchors (A0[i], U0[i], A0[i + 1], U0[i + 1], points);
            for (const auto& [k, v] : points)
            {
                A.push_back ({ k, ws.uA[(size_t) k], true, -1, kHeld, (double) k * step });
                U.push_back (v);
                isStretched.push_back (0);
            }
        }
        segments (u, info);
        info.nMonotoneRepairs = planner::detail::monotoneRepair (u, step, layers.config.monotoneMinSlope);
    }

    // placement of the pinned points, each between the nearest points that have their place already (implicit anchors,
    // pins placed before), the ones still to come counting as free steps, the least change of place first: a moved note
    // (its automatic length) as a whole, the ends of a stretched note one by one, time handles last
    void PinComposer::place (const std::vector<Anchor>& a, std::vector<double>& out, TimingInfo& info) const
    {
        const double tol = 1e-9;
        const int64_t m = (int64_t) a.size();
        const std::vector<double>& uA = ws.uA;
        out.assign ((size_t) m, 0.0);
        std::vector<uint8_t> has ((size_t) m, 0);
        for (int64_t q = 0; q < m; ++q)
            if (a[(size_t) q].hard)
            {
                out[(size_t) q] = a[(size_t) q].value;
                has[(size_t) q] = 1;
            }
        auto spanMin = [&] (int64_t i, int64_t j) { return clo (a[(size_t) j].k) - clo (a[(size_t) i].k); };
        auto spanMax = [&] (int64_t i, int64_t j) { return chi (a[(size_t) j].k) - chi (a[(size_t) i].k); };
        auto reach = [&] (int64_t q, double& lo, double& hi)       // interval of anchor q from the nearest placed ones
        {
            lo = -kInf;
            hi = kInf;
            int64_t p = q - 1;
            while (p >= 0 && ! has[(size_t) p])
                --p;
            if (p >= 0)
            {
                lo = out[(size_t) p] + spanMin (p, q);
                hi = out[(size_t) p] + spanMax (p, q);
            }
            p = q + 1;
            while (p < m && ! has[(size_t) p])
                ++p;
            if (p < m)
            {
                lo = pyMax (lo, out[(size_t) p] - spanMax (q, p));
                hi = pyMin (hi, out[(size_t) p] - spanMin (q, p));
            }
        };
        auto put = [&] (int64_t q, double v)
        {
            out[(size_t) q] = v;
            has[(size_t) q] = 1;
            if (std::fabs (v - a[(size_t) q].value) > cfg.clampReportS)
                info.clamped.push_back (a[(size_t) q].t);
        };
        auto putAlone = [&] (int64_t q)                            // place_alone: the nearest value it can take
        {
            double lo, hi;
            reach (q, lo, hi);
            put (q, lo > hi + tol ? 0.5 * (lo + hi) : pyMin (pyMax (a[(size_t) q].value, lo), hi));
        };
        std::vector<double> dev ((size_t) m);                      // whole microseconds: equal moves are equal, whatever
        for (int64_t q = 0; q < m; ++q)                            // their last bits
            dev[(size_t) q] = std::floor (std::fabs (a[(size_t) q].value - uA[(size_t) a[(size_t) q].k]) * 1e6 + 0.5);
        std::map<int64_t, double> endAt;
        for (const Anchor& e : exp)
            if (e.kind == kEnd)
                endAt[e.k] = e.value;
        struct Unit
        {
            double dev;                                            // (change of place, first, last anchor)
            int64_t i, j;
            bool operator< (const Unit& o) const noexcept
            {
                return dev != o.dev ? dev < o.dev : i != o.i ? i < o.i : j < o.j;
            }
        };
        std::vector<Unit> units;
        for (int64_t i = 0; i < m;)
        {
            const Anchor& first = a[(size_t) i];
            if (first.hard)
            {
                ++i;
                continue;
            }
            int64_t j = i;
            while (j + 1 < m && ! a[(size_t) j + 1].hard && a[(size_t) j + 1].note == first.note)
                ++j;
            const Anchor& last = a[(size_t) j];
            const auto touching = endAt.find (first.k);
            const bool along = first.kind == kOnset && touching != endAt.end()
                               && std::fabs (touching->second - first.value) <= tol;
            bool whole = ! along && std::fabs ((last.value - first.value) - (uA[(size_t) last.k] - uA[(size_t) first.k]))
                                        <= cfg.moveTolS;
            for (int64_t q = i; q < j && whole; ++q)
            {
                const double d = a[(size_t) q + 1].value - a[(size_t) q].value;
                whole = spanMin (q, q + 1) - tol <= d && d <= spanMax (q, q + 1) + tol;
            }
            if (whole)
            {
                double most = dev[(size_t) i];
                for (int64_t q = i + 1; q <= j; ++q)
                    most = pyMax (most, dev[(size_t) q]);
                units.push_back ({ most, i, j });
            }
            else
            {
                for (int64_t q = i; q <= j; ++q)
                    if (a[(size_t) q].kind != kHandle)
                        units.push_back ({ dev[(size_t) q], q, q });
            }
            i = j + 1;
        }
        std::sort (units.begin(), units.end());
        for (const Unit& un : units)
        {
            double dlo = -kInf, dhi = kInf;                        // the shifts that suit every point of the unit
            for (int64_t q = un.i; q <= un.j; ++q)
            {
                double lo, hi;
                reach (q, lo, hi);
                dlo = pyMax (dlo, lo - a[(size_t) q].value);
                dhi = pyMin (dhi, hi - a[(size_t) q].value);
            }
            if (un.j > un.i && dlo <= dhi + tol)
            {
                const double d = dlo <= dhi ? pyMin (pyMax (0.0, dlo), dhi) : 0.5 * (dlo + dhi);
                for (int64_t q = un.i; q <= un.j; ++q)
                    put (q, a[(size_t) q].value + d);
            }
            else
            {
                for (int64_t q = un.i; q <= un.j; ++q)
                    if (a[(size_t) q].kind != kHandle)
                        putAlone (q);
            }
        }
        for (int64_t q = 0; q < m; ++q)
            if (! has[(size_t) q])
                putAlone (q);
    }

    // mirrors edit._held_anchors: the grid points and output times that keep the map between the anchors a (at Ua) and b
    // (at Ub) as close to u^A on the held spans as the slope bounds allow
    void PinComposer::heldAnchors (const Anchor& a, double Ua, const Anchor& b, double Ub,
                                   std::map<int64_t, double>& out) const
    {
        const double tol = 1e-9;
        const std::vector<double>& uA = ws.uA;
        std::vector<double> d;
        for (const HeldSpan& h : held)
        {
            const int64_t k0 = std::max (h.k0, a.k + 1), k1 = std::min (h.k1, b.k - 1);
            if ((h.note >= 0 && tedit[(size_t) h.note]) || k1 < k0)
                continue;
            const int64_t n = k1 - k0 + 1;
            d.resize ((size_t) n);
            int64_t j = 0;
            for (int64_t q = 0; q < n; ++q)
            {
                const int64_t k = k0 + q;
                const double lower = npMaximum (Ua + (clo (k) - clo (a.k)), Ub - (chi (b.k) - chi (k)));
                const double upper = npMinimum (Ua + (chi (k) - chi (a.k)), Ub - (clo (b.k) - clo (k)));
                double x = npMinimum (npMaximum (uA[(size_t) k], lower), upper) - uA[(size_t) k];
                if (std::fabs (x) <= tol)
                    x = 0.0;
                d[(size_t) q] = x;
                if (std::fabs (x) < std::fabs (d[(size_t) j]))      // (the first of equal ones)
                    j = q;
            }
            int64_t e = j;
            while (e + 1 < n && std::fabs (d[(size_t) e + 1] - d[(size_t) j]) <= tol)
                ++e;
            for (const int64_t q : { (int64_t) 0, j, e, n - 1 })
                out[k0 + q] = uA[(size_t) (k0 + q)] + d[(size_t) q];
        }
    }

    // the segments between the anchors, then the released neighbours' share
    void PinComposer::segments (std::vector<double>& u, TimingInfo& info)
    {
        const double tol = 1e-9;
        const std::vector<double>& uA = ws.uA;
        u = uA;
        DistScratch sc;
        StretchScratch str;
        std::vector<double> s, w, zeros;
        std::vector<uint8_t> avail, absorb;
        size_t cursor = 0;                               // segments come in increasing k: walk the released ranges
        for (size_t i = 0; i + 1 < A.size(); ++i)
        {
            const int64_t k0 = A[i].k, k1 = A[i + 1].k;
            if (k1 <= k0)
                continue;
            const double off = U[i] - uA[(size_t) k0], off1 = U[i + 1] - uA[(size_t) k1];
            if (A[i].hard && A[i + 1].hard && std::fabs (off1 - off) <= tol)
            {
                if (off != 0.0 || off1 != 0.0)           // a held span that had to give way
                    for (int64_t q = 0; q <= k1 - k0; ++q)
                        u[(size_t) (k0 + q)] = uA[(size_t) (k0 + q)]
                                               + (off + (off1 - off) * ((double) q / (double) (k1 - k0)));
                ++info.copiedSegments;
                continue;
            }
            const size_t L = (size_t) (k1 - k0);
            const double* lo = ws.lo2.data() + k0;
            const double* hi = ws.hi2.data() + k0;
            s.resize (L);
            w.resize (L);
            avail.resize (L);
            absorb.resize (L);
            bool anyNb = false;
            double nRigid = 0.0;
            for (size_t q = 0; q < L; ++q)
            {
                const int64_t k = k0 + (int64_t) q;
                while (cursor < yielding.size() && yielding[cursor].second <= k)
                    ++cursor;
                const bool nb = cursor < yielding.size() && yielding[cursor].first <= k;
                const bool nr = nonrigid (k);
                s[q] = slope (uA, k);
                avail[q] = (nr && ! nb) ? 1 : 0;         // nr & ~nbs
                absorb[q] = (nb && absorbs (k)) ? 1 : 0; // nb_abs
                anyNb = anyNb || nb;
                nRigid += nr ? 0.0 : 1.0;
            }
            weights (k0, k1, w.data(), false);
            if (isStretched[i])
                stretch (s, lo, hi, layers.rigidStep.data() + k0, (U[i + 1] - U[i]) / step - nRigid, str);
            for (size_t q = 0; q < L; ++q)
                s[q] = npMinimum (npMaximum (s[q], lo[q]), hi[q]);
            const double R = (U[i + 1] - U[i]) / step - dsp::npSum (s.data(), L);
            // stage A: the 7.4 projection over everything but a released neighbour (the gap first)
            double left = distribute (s, lo, hi, w.data(), avail.data(), R, sc);
            if (left > 0.0 && anyNb)
            {
                // stage B: what the gap could not take, on the neighbour's voiced non-rigid steps, by room
                zeros.assign (L, 0.0);
                left = distribute (s, lo, hi, zeros.data(), absorb.data(), R > 0 ? left : -left, sc);
                ++info.neighbourSegments;
            }
            // what is left is rounding and the 1e-9 per step that slope_clamp accepts beyond the bounds: evenly
            const double even = (R > 0 ? left : -left) / (double) (k1 - k0);
            double run = 0.0;
            for (size_t q = 0; q < L; ++q)
            {
                const double sq = s[q] + even;
                run = q == 0 ? sq : run + sq;            // np.cumsum (s)
                u[(size_t) k0 + 1 + q] = U[i] + step * run;
            }
            u[(size_t) k1] = U[i + 1];                   // seg[-1] = U[i + 1]
            u[(size_t) k0] = U[i];
            ++info.projectedSegments;
            info.unplaced = pyMax (info.unplaced, left);
        }
    }

    void PinComposer::prepareWeights()
    {
        const size_t nn = notes.size();
        ranges.resize (nn);
        prefMaxEnd.resize (nn);
        sufMinStart.resize (nn);
        for (size_t ni = 0; ni < nn; ++ni)
        {
            const Note& nt = notes[ni];
            NoteRanges& r = ranges[ni];
            r = { 0, 0, 0, 0 };
            if (tedit[ni])
            {
                r.z0 = kof (nt.t0 - nt.leadIn);
                r.z1 = kof (nt.t1 + nt.tail);
            }
            else
            {
                r.v0 = kof (nt.t0);
                r.v1 = kof (nt.t1);
            }
            const int64_t end = tedit[ni] ? r.z1 : r.v1;
            prefMaxEnd[ni] = ni > 0 ? std::max (prefMaxEnd[ni - 1], end) : end;
        }
        for (size_t ni = nn; ni-- > 0;)
        {
            const int64_t start = tedit[ni] ? ranges[ni].z0 : ranges[ni].v0;
            sufMinStart[ni] = ni + 1 < nn ? std::min (sufMinStart[ni + 1], start) : start;
        }
    }

    /** The weights of the steps [a, b) in w[0 .. b - a), the Python's rules in its order: silence w_silence, a breath
        longer than breath_long_s w_breath, per note 0 over a timing-edited note from its lead-in to its tail or w_voiced
        on an unedited note's voiced steps, 0 on rigid steps. The projection never reads the weight of a rigid step (it is
        not available there), so it leaves the last rule out (zeroRigid false). */
    void PinComposer::weights (int64_t a, int64_t b, double* w, bool zeroRigid) const
    {
        const int8_t* cls = layers.stepClass.data();
        for (int64_t k = a; k < b; ++k)
            w[k - a] = cls[k] == dsp::kClsSilence ? cfg.wSilence : 0.0;
        const int64_t nb = iround (cfg.breathLongS / step);
        for (int64_t k = a; k < b;)
        {
            if (cls[k] != dsp::kClsBreath)
            {
                ++k;
                continue;
            }
            int64_t ra = k, rb = k;
            while (ra > 0 && cls[ra - 1] == dsp::kClsBreath)
                --ra;
            while (rb < N - 1 && cls[rb] == dsp::kClsBreath)
                ++rb;
            if (rb - ra > nb)
                for (int64_t q = std::max (ra, a); q < std::min (rb, b); ++q)
                    w[q - a] = cfg.wBreath;
            k = rb;
        }
        // the notes whose ranges can meet [a, b), in index order: from the first whose prefix maximum of the range
        // ends passes a, while the suffix minimum of the range starts is below b
        const size_t first = (size_t) (std::upper_bound (prefMaxEnd.begin(), prefMaxEnd.end(), a) - prefMaxEnd.begin());
        for (size_t ni = first; ni < ranges.size() && sufMinStart[ni] < b; ++ni)
        {
            const NoteRanges& r = ranges[ni];
            for (int64_t k = std::max (r.z0, a); k < std::min (r.z1, b); ++k)
                w[k - a] = 0.0;
            for (int64_t k = std::max (r.v0, a); k < std::min (r.v1, b); ++k)
                if (cls[k] == dsp::kClsVoiced)
                    w[k - a] = cfg.wVoiced;
        }
        if (zeroRigid)
            for (int64_t k = a; k < b; ++k)
                if (! nonrigid (k))
                    w[k - a] = 0.0;
    }

    std::vector<double> PinComposer::allWeights()
    {
        std::vector<double> w ((size_t) (N - 1));
        weights (0, N - 1, w.data(), true);
        return w;
    }

    /** edit._covered: the grid points of the given notes, from their lead-in to their tail. */
    Mask covered (const AutomaticLayers& layers, const std::vector<Note>& notes, const std::vector<uint8_t>& which)
    {
        Mask out (layers.n, 0);
        for (size_t ni = 0; ni < notes.size(); ++ni)
        {
            if (! which[ni])
                continue;
            int64_t k0, k1;
            spanGrid (notes[ni].t0 - notes[ni].leadIn, notes[ni].t1 + notes[ni].tail, layers.step, layers.n - 1, k0, k1);
            for (int64_t k = k0; k <= k1; ++k)
                out[(size_t) k] = 1;
        }
        return out;
    }

    // mirrors edit._not_held
    void PinComposer::notHeld (const std::vector<double>& u, TimingInfo& info) const
    {
        if (held.empty())
            return;
        const Mask own = covered (layers, notes, tedit);
        for (const HeldSpan& h : held)
        {
            double d = 0.0;
            for (int64_t k = h.k0; k <= h.k1; ++k)
                if (! own[(size_t) k])
                    d = npMaximum (d, std::fabs (u[(size_t) k] - heldPosition (layers, h, k)));
            if (d > cfg.heldTolS)
                info.notHeld.emplace_back (h.note, d);
        }
    }

    /** edit._Attack: what an attack speed changes in a map u: [k0, kAtt] plays alpha times as fast, [kAtt, k1] (k1 = the
        note's next time handle or its end) takes the difference. */
    struct Attack
    {
        int64_t k0 = 0, kAtt = 0, k1 = 0;
        double t = 0.0;                                  // take time of the attack's end
        double fixed = 0.0, free = 0.0;                  // attackTerms
        std::vector<double> lo, hi;                      // slope bounds of the steps [k0, k1): a stretched note's
        double least = 0.0, most = 0.0;                  // the output times that the attack's end can reach
        double along = 0.0;                              // share of the attack's delay left at the event's border when
                                                         // that has cut the note, else 0

        /** The speed at which the attack that starts at uOn ends at uAtt. */
        double alpha (double uOn, double uAtt, double step) const noexcept
        {
            const double left = (uAtt - uOn) / step - fixed;
            return left > 0.0 ? free / left : kInf;
        }
        /** Where the attack that starts at uOn ends at the speed al. */
        double endAt (double uOn, double al, double step) const noexcept { return uOn + step * (fixed + free / al); }
    };

    // mirrors edit._attack_of: false = None
    bool attackOf (const AutomaticLayers& layers, const std::vector<double>& uA, const std::vector<double>& u,
                   const Note& nt, double length, const NoteEdit* e, const ComposeConfig& cfg, Attack& a)
    {
        const double step = layers.step;
        const int64_t N = (int64_t) layers.n;
        a = Attack();
        a.k0 = gridPoint (nt.onset, step, N - 1);
        a.k1 = gridPoint (nt.t1, step, N - 1);
        const double u0 = u[(size_t) a.k0];
        AttackTerms terms;
        const bool any = attackTerms (layers, uA, nt, length, u0, u[(size_t) a.k1], cfg, terms);
        int64_t firstHandle = N;
        if (e != nullptr)
            for (const auto& h : e->timeHandles)
                if (nt.t0 < h.first && h.first < nt.t1)
                    firstHandle = std::min (firstHandle, gridPoint (h.first, step, N - 1));
        if (! any || terms.free <= 0.0 || (firstHandle < N && firstHandle <= terms.kAtt)
            || (e != nullptr && cutEnds (*e, nt).start))
            return false;
        a.kAtt = terms.kAtt;
        a.t = terms.t;
        a.fixed = terms.fixed;
        a.free = terms.free;
        if (firstHandle < N)
            a.k1 = firstHandle;
        const size_t L = (size_t) (a.k1 - a.k0);
        a.lo.resize (L);
        a.hi.resize (L);
        for (size_t q = 0; q < L; ++q)
        {
            const size_t k = (size_t) a.k0 + q;
            const bool nr = layers.rigidStep[k] == 0;
            const bool voi = nr && layers.stepClass[k] == dsp::kClsVoiced;
            const double l = nr ? layers.lo[k] : 1.0, h = nr ? layers.hi[k] : 1.0;
            a.lo[q] = voi ? npMinimum (l, cfg.stretchLo) : l;
            a.hi[q] = voi ? npMaximum (h, cfg.stretchHi) : h;
        }
        if (a.k1 == N - 1 && e != nullptr && cutEnds (*e, nt).end)   // what follows goes on beyond the border
        {
            double end = e->t1;
            for (const auto& h : e->timeHandles)
                if (h.first >= nt.t1)
                    end = pyMin (end, h.first);
            a.along = (end - nt.t1) / (end - (double) a.kAtt * step);
        }
        const size_t j = (size_t) (a.kAtt - a.k0);
        const double u1 = u[(size_t) a.k1], uAtt = a.along * u[(size_t) a.kAtt];
        a.least = pyMax (u0 + step * dsp::npSum (a.lo.data(), j),
                         (u1 - step * dsp::npSum (a.hi.data() + j, L - j) - uAtt) / (1.0 - a.along));
        a.most = pyMin (u0 + step * dsp::npSum (a.hi.data(), j),
                        (u1 - step * dsp::npSum (a.lo.data() + j, L - j) - uAtt) / (1.0 - a.along));
        return ! (a.most - a.least <= cfg.clampReportS);
    }

    /** The speed that an edit asks for, inside the limits; 1 without one. */
    double attackSpeed (const NoteEdit* e, const ComposeConfig& cfg) noexcept
    {
        if (e == nullptr || ! e->has (NoteProp::attack) || ! isFinite (e->attack))
            return 1.0;
        return pyMin (pyMax (e->attack, cfg.attackSpeedMin), cfg.attackSpeedMax);
    }

    // mirrors edit._play_attacks: u with every note's own attack speed, in place (what is read of u is read before
    // anything is written). infoArrays: the attacks' bounds into info's
    void playAttacks (const AutomaticLayers& layers, const std::vector<double>& uA, std::vector<double>& u,
                      const std::vector<Note>& notes, const Binding& bind, const TakeEdits& edits,
                      const ComposeConfig& cfg, TimingInfo& info, bool infoArrays)
    {
        const double step = layers.step;
        struct Play
        {
            Attack a;
            double uOn, uAtt, uEnd;
        };
        std::vector<Play> plays;
        std::vector<SungNote> sung;
        for (const auto& [ni, ei] : bind.pairs)
        {
            const NoteEdit& e = edits.notes[(size_t) ei];
            const double al = attackSpeed (&e, cfg);
            if (al == 1.0)
                continue;
            if (sung.empty())
                sung = asSung (notes, edits, bind);
            Attack a;
            if (! attackOf (layers, uA, u, notes[(size_t) ni], sung[(size_t) ni].length(), &e, cfg, a))
            {
                info.attackSkipped.emplace_back (ni, al);
                continue;
            }
            const double uOn = u[(size_t) a.k0], wanted = a.endAt (uOn, al, step);
            const double uAtt = pyMin (pyMax (wanted, a.least), a.most);
            if (std::fabs (uAtt - wanted) > cfg.clampReportS)
                info.clamped.push_back (a.t);
            info.attack.push_back ({ ni, a.kAtt, wanted });
            if (infoArrays)
            {
                if (info.lo2.empty())
                {
                    info.lo2 = layers.lo;
                    info.hi2 = layers.hi;
                    for (size_t k = 0; k < layers.rigidStep.size(); ++k)
                        if (layers.rigidStep[k] != 0)
                            info.lo2[k] = info.hi2[k] = 1.0;
                }
                std::copy (a.lo.begin(), a.lo.end(), info.lo2.begin() + (std::ptrdiff_t) a.k0);
                std::copy (a.hi.begin(), a.hi.end(), info.hi2.begin() + (std::ptrdiff_t) a.k0);
            }
            const double uEnd = u[(size_t) a.k1] + a.along * (uAtt - u[(size_t) a.kAtt]);
            plays.push_back ({ std::move (a), uOn, uAtt, uEnd });
        }
        if (plays.empty())
            return;
        std::vector<double> s;
        StretchScratch str;
        for (const Play& p : plays)
        {
            const Attack& a = p.a;
            auto part = [&] (int64_t k0, int64_t k1, double U0, double U1)
            {
                const size_t L = (size_t) (k1 - k0), q0 = (size_t) (k0 - a.k0);
                const uint8_t* rigid = layers.rigidStep.data() + k0;
                double nRigid = 0.0;
                s.resize (L);
                for (size_t q = 0; q < L; ++q)
                {
                    s[q] = (uA[(size_t) k0 + q + 1] - uA[(size_t) k0 + q]) / step;
                    nRigid += rigid[q] != 0 ? 1.0 : 0.0;
                }
                const double want = (U1 - U0) / step;
                stretch (s, a.lo.data() + q0, a.hi.data() + q0, rigid, want - nRigid, str);
                const double even = (want - dsp::npSum (s.data(), L)) / (double) (k1 - k0);   // (rounding, evenly)
                double run = 0.0;
                for (size_t q = 0; q < L; ++q)
                {
                    const double sq = s[q] + even;
                    run = q == 0 ? sq : run + sq;
                    u[(size_t) k0 + 1 + q] = U0 + step * run;
                }
                u[(size_t) k1] = U1;
            };
            part (a.k0, a.kAtt, p.uOn, p.uAtt);
            part (a.kAtt, a.k1, p.uAtt, p.uEnd);
        }
        info.nMonotoneRepairs += planner::detail::monotoneRepair (u, step, layers.config.monotoneMinSlope);
    }
}

namespace detail
{

// mirrors edit._attack_terms
bool attackTerms (const AutomaticLayers& layers, const std::vector<double>& uA, const Note& nt, double length,
                  double uOn, double uEnd, const ComposeConfig& cfg, AttackTerms& out)
{
    const double step = layers.step;
    const int64_t N = (int64_t) layers.n;
    const double ta = nt.onset + pyMin (cfg.attackMaxS, cfg.attackFrac * length);
    const int64_t kOn = gridPoint (nt.onset, step, N - 1), kEnd = gridPoint (nt.t1, step, N - 1);
    const int64_t kAtt = gridPoint (ta, step, N - 1);
    if (! (kOn < kAtt && kAtt < kEnd))
        return false;
    std::vector<double> all, att;                        // the slopes of the non-rigid steps
    all.reserve ((size_t) (kEnd - kOn));
    att.reserve ((size_t) (kAtt - kOn));
    double rAll = 0.0, rAtt = 0.0;
    for (int64_t k = kOn; k < kEnd; ++k)
    {
        if (layers.rigidStep[(size_t) k] == 0)
        {
            const double sa = (uA[(size_t) k + 1] - uA[(size_t) k]) / step;
            all.push_back (sa);
            if (k < kAtt)
                att.push_back (sa);
        }
        else
        {
            rAll += 1.0;
            if (k < kAtt)
                rAtt += 1.0;
        }
    }
    const double sAll = dsp::npSum (all.data(), all.size()), sAtt = dsp::npSum (att.data(), att.size());
    const double rho = sAll > 0.0 ? ((uEnd - uOn) / step - rAll) / sAll : 1.0;
    out = { kAtt, ta, rAtt, rho * sAtt };
    return true;
}

// mirrors edit.compose_timing
void composeTimingInto (const AutomaticLayers& layers, const FieldRef& sigmaT, const std::vector<Note>& notes,
                        const Binding& bind, const TakeEdits& edits, const ComposeConfig& cfg, ComposeWorkspace& ws,
                        std::vector<double>& u, TimingInfo* info, bool infoArrays, const double* planOutTime)
{
    TimingInfo local;
    TimingInfo& inf = info != nullptr ? *info : local;
    PinComposer pins (layers, notes, bind, edits, cfg, ws);
    pins.compose (sigmaT, planOutTime, -1, u, inf);
    if (infoArrays && ! pins.A.empty())
    {
        for (size_t i = 0; i < pins.A.size(); ++i)
        {
            const Anchor& a = pins.A[i];
            inf.anchors.push_back ({ a.k, a.value, pins.U[i], a.hard, a.note, a.kind });
        }
        inf.weights = pins.allWeights();
        inf.lo2 = ws.lo2;
        inf.hi2 = ws.hi2;
    }
    const auto start = std::chrono::steady_clock::now();
    playAttacks (layers, ws.uA, u, notes, bind, edits, cfg, inf, infoArrays);
    inf.phaseMs[3] = std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - start).count();
}

// mirrors edit.note_free_room
bool noteFreeRoomInto (const AutomaticLayers& layers, const FieldRef& sigmaT, const std::vector<Note>& notes,
                       const Binding& bind, const TakeEdits& edits, int64_t ni, const ComposeConfig& cfg,
                       ComposeWorkspace& ws, const double* planOutTime, FreeRoom& out)
{
    out = FreeRoom();
    const int64_t nn = (int64_t) notes.size(), N = (int64_t) layers.n;
    if (ni < 0 || ni >= nn || N < 2)
        return false;
    const Note& nt = notes[(size_t) ni];
    std::vector<double> u;
    TimingInfo info;
    PinComposer nowPins (layers, notes, bind, edits, cfg, ws);
    nowPins.compose (sigmaT, planOutTime, -1, u, info);
    const int64_t kon = nowPins.kof (nt.onset), ken = nowPins.kof (nt.t1);
    const double on = u[(size_t) kon], en = u[(size_t) ken];
    out.previousPinned = ni > 0 && nowPins.tedit[(size_t) ni - 1];
    out.nextPinned = ni + 1 < nn && nowPins.tedit[(size_t) ni + 1];
    NoteEdit ends;
    ends.onsetOut = on;
    ends.endOut = en;
    const TakeEdits ed2 = editNoteCommand (edits, notes, ni, NoteProp::onsetOut | NoteProp::endOut, ends, 0, &u,
                                           layers.step);
    const Binding b2 = bindEdits (notes, ed2.notes, cfg.bindMinRatio);
    // the points nearest to the note that a held span keeps on either side (none in notes placed by hand)
    std::vector<uint8_t> placed = nowPins.tedit;
    placed[(size_t) ni] = 1;
    int64_t kFrom = 0, kTo = N - 1;
    {
        const std::vector<HeldSpan> held = heldSpans (layers, notes, b2, ed2);
        if (! held.empty())
        {
            const Mask own = covered (layers, notes, placed);
            for (const HeldSpan& h : held)
            {
                for (int64_t k = std::min (h.k1, kon - 1); k >= h.k0 && k > kFrom; --k)
                    if (! own[(size_t) k])
                    {
                        kFrom = k;
                        break;
                    }
                for (int64_t k = std::max (h.k0, ken + 1); k <= h.k1 && k < kTo; ++k)
                    if (! own[(size_t) k])
                    {
                        kTo = k;
                        break;
                    }
            }
        }
    }
    struct Bound
    {
        double lo = -kInf, hi = kInf;
        RoomEnd by = RoomEnd::edge;
    };
    struct Limits
    {
        Bound before, after;                             // (at the take's edge: nothing there to absorb)
        double least = 1.0, most = 1.0;                  // length by the note's own parts
    };
    PinComposer pins (layers, notes, b2, ed2, cfg, ws);
    std::vector<double> v;
    auto limits = [&] (int64_t giving, Limits& r)
    {
        pins.compose (sigmaT, planOutTime, giving, v, info);
        if (pins.A.empty())
            return false;                                // (the edits do not bind to the note: the Python raises)
        // what keeps the point that the room is read from: an anchor or, nearer to the note, a held span
        auto what = [&] (const Anchor& a, bool isHeld, bool before)
        {
            if (isHeld)
                return RoomEnd::held;
            if (! a.hard)
                return RoomEnd::pinned;
            return a.note >= 0 || (before ? ni > 0 : ni + 1 < nn) ? RoomEnd::unedited : RoomEnd::edge;
        };
        const Anchor* prev = nullptr;
        const Anchor* next = nullptr;
        std::vector<int64_t> own;
        for (const Anchor& a : pins.A)
        {
            if (a.kind == kHeld)
                continue;
            if (a.k < kon)
                prev = &a;
            else if (a.k <= ken)
                own.push_back (a.k);
            else if (next == nullptr)
                next = &a;
        }
        if (prev != nullptr)
        {
            const int64_t k = std::max (prev->k, kFrom);
            r.before = { v[(size_t) k] + (pins.clo (kon) - pins.clo (k)), v[(size_t) k] + (pins.chi (kon) - pins.chi (k)),
                         what (*prev, kFrom > prev->k, true) };
        }
        if (next != nullptr)
        {
            const int64_t k = std::min (next->k, kTo);
            r.after = { v[(size_t) k] - (pins.chi (k) - pins.chi (ken)), v[(size_t) k] - (pins.clo (k) - pins.clo (ken)),
                        what (*next, kTo < next->k, false) };
        }
        for (size_t i = 0; i + 1 < own.size(); ++i)
        {
            const int64_t p = own[i], q = own[i + 1];
            const double span = v[(size_t) q] - v[(size_t) p];
            const double least = (pins.clo (q) - pins.clo (p)) / span, most = (pins.chi (q) - pins.chi (p)) / span;
            r.least = i == 0 ? least : pyMax (r.least, least);
            r.most = i == 0 ? most : pyMin (r.most, most);
        }
        return true;
    };
    Limits first, second;
    if (! limits (-1, first) || ! limits (ni, second))   // (a side gives way only where its gap is too small)
        return false;
    /** What ends the place of one end of the note on its two sides: the bound on the earlier and on the later side. */
    struct Side
    {
        Bound lo, hi;
    };
    // (min (a[0], b[0]), max (a[1], b[1])), each with its reason
    auto wider = [] (const Bound& a, const Bound& b) { return Side { b.lo < a.lo ? b : a, b.hi > a.hi ? b : a }; };
    auto earlier = [] (const Side& s, double by)
    {
        Side r = s;
        r.lo.lo -= by;
        r.hi.hi -= by;
        return r;
    };
    // what both sides allow, 'now' always included (rounding), and which of the two ends it
    auto room = [] (double now, const Side& a, const Side& b, double& earliest, double& latest, RoomEnd& earliestBy,
                    RoomEnd& latestBy)
    {
        earliest = pyMin (now, pyMax (a.lo.lo, b.lo.lo));
        latest = pyMax (now, pyMin (a.hi.hi, b.hi.hi));
        earliestBy = b.lo.lo > a.lo.lo ? b.lo.by : a.lo.by;
        latestBy = b.hi.hi < a.hi.hi ? b.hi.by : a.hi.by;
    };
    const double ln = en - on;
    out.onset = on;
    out.end = en;
    RoomEnd unused1, unused2;
    room (on, { first.before, first.before }, earlier ({ first.after, first.after }, ln), out.ownEarliest, out.ownLatest,
          unused1, unused2);
    const Side before = wider (first.before, second.before), after = wider (first.after, second.after);
    room (on, before, earlier (after, ln), out.releasedEarliest, out.releasedLatest, out.releasedEarliestBy,
          out.releasedLatestBy);
    const double shortest = first.least * ln, longest = first.most * ln;
    const Bound front { en - longest, en - shortest, RoomEnd::stretch };
    const Bound back { on + shortest, on + longest, RoomEnd::stretch };
    room (on, before, { front, front }, out.frontEarliest, out.frontLatest, out.frontEarliestBy, out.frontLatestBy);
    room (en, after, { back, back }, out.backEarliest, out.backLatest, out.backEarliestBy, out.backLatestBy);
    return true;
}

// mirrors edit.attack_range
bool attackRangeInto (const AutomaticLayers& layers, const FieldRef& sigmaT, const std::vector<Note>& notes,
                      const Binding& bind, const TakeEdits& edits, int64_t ni, const ComposeConfig& cfg,
                      ComposeWorkspace& ws, const double* planOutTime, AttackRange& out)
{
    out = AttackRange();
    if (ni < 0 || ni >= (int64_t) notes.size() || layers.n < 1)
        return false;
    std::vector<double> u;
    TimingInfo info;
    PinComposer pins (layers, notes, bind, edits, cfg, ws);
    pins.compose (sigmaT, planOutTime, -1, u, info);
    const int64_t ei = bind.noteEdit[(size_t) ni];
    const NoteEdit* e = ei >= 0 ? &edits.notes[(size_t) ei] : nullptr;
    const Note& nt = notes[(size_t) ni];
    const double length = asSung (notes, edits, bind)[(size_t) ni].length(), step = layers.step;
    out.attackTime = nt.onset + pyMin (cfg.attackMaxS, cfg.attackFrac * length);
    out.attackNow = out.attackEarliest = out.attackLatest = u[(size_t) pins.kof (out.attackTime)];
    Attack a;
    if (! attackOf (layers, ws.uA, u, nt, length, e, cfg, a))
        return true;
    auto clip = [&] (double x) { return pyMin (pyMax (x, cfg.attackSpeedMin), cfg.attackSpeedMax); };
    const double uOn = u[(size_t) a.k0], al = attackSpeed (e, cfg);
    out.available = true;
    out.alphaMin = clip (a.alpha (uOn, a.most, step));
    out.alphaMax = clip (a.alpha (uOn, a.least, step));
    out.attackEarliest = a.endAt (uOn, out.alphaMax, step);
    out.attackLatest = a.endAt (uOn, out.alphaMin, step);
    if (al != 1.0)
    {
        const double wanted = a.endAt (uOn, al, step);
        out.attackNow = pyMin (pyMax (wanted, a.least), a.most);
        out.alphaNow = out.attackNow == wanted ? al : a.alpha (uOn, out.attackNow, step);
    }
    return true;
}

} // namespace detail

// mirrors edit.note_free_room (the array interface)
bool noteFreeRoom (const AutomaticLayers& layers, const std::vector<double>& sigmaT, const std::vector<Note>& notes,
                   const Binding& bind, const TakeEdits& edits, int64_t ni, const ComposeConfig& cfg, FreeRoom& out)
{
    ComposeWorkspace ws;
    const FieldRef f { sigmaT.data(), 0.0, sigmaT.size() };
    return sigmaT.size() == layers.n && noteFreeRoomInto (layers, f, notes, bind, edits, ni, cfg, ws, nullptr, out);
}

// mirrors edit.attack_range (the array interface)
bool attackRange (const AutomaticLayers& layers, const std::vector<double>& sigmaT, const std::vector<Note>& notes,
                  const Binding& bind, const TakeEdits& edits, int64_t ni, const ComposeConfig& cfg, AttackRange& out)
{
    ComposeWorkspace ws;
    const FieldRef f { sigmaT.data(), 0.0, sigmaT.size() };
    return sigmaT.size() == layers.n && attackRangeInto (layers, f, notes, bind, edits, ni, cfg, ws, nullptr, out);
}

} // namespace nazori::edit
