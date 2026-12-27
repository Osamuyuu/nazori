// The editor's commands (DESIGN_edit.md 5.3, 8.2): each takes the edits and gives the edits after the command (see
// Compose.h). What plays stays where it plays: a split or a merge pins it there (_pin_where_it_plays, _fit_attack,
// _fit_centres). _fit_centres composes the pitch of the notes concerned several times; here the decompositions of these
// notes stay over the turns and the curve is made only where it is compared.
#include "ComposeInternal.h"

#include "Scales.h"

#include "../dsp/Numeric.h"

namespace nazori::edit
{

using namespace detail;

namespace
{
    constexpr int kFitSteps = 10;                        // edit.FIT_STEPS
    constexpr double kFitTolC = 1e-6;                    // edit.FIT_TOL_C
    constexpr double kMergeTolS = 0.001;                 // edit.MERGE_TOL_S: parts that would move by more get handles

    /** NoteEdit.with_props of one value property. */
    void pinValue (NoteEdit& e, uint32_t bit, double v)
    {
        e.set |= bit;
        if (double* f = e.field (bit))
            *f = v;
    }

    /** The plan that the owner sees, on the grid of the layers. */
    struct Played
    {
        const std::vector<double>& outTime;
        double step;

        // mirrors edit._plays_at
        double at (double t) const noexcept
        {
            return outTime[(size_t) gridPoint (t, step, (int64_t) outTime.size() - 1)];
        }
    };

    // mirrors edit._remembered
    double remembered (double centre, double before = 0.0) noexcept { return isFinite (centre) ? centre : before; }

    // mirrors edit._touch
    bool touch (const std::vector<Note>& notes, int64_t i) noexcept
    {
        return 0 <= i && i + 1 < (int64_t) notes.size() && notes[(size_t) i + 1].t0 <= notes[(size_t) i].t1;
    }

    // mirrors edit._onset_after; edit (n): the edit of note n or nullptr
    template <typename EditOf>
    std::optional<double> onsetAfter (const EditOf& edit, const std::vector<Note>& notes, int64_t i)
    {
        const NoteEdit* e = touch (notes, i) ? edit (i + 1) : nullptr;
        return e != nullptr ? endPins (*e, notes[(size_t) i + 1]).onset : std::nullopt;
    }

    // mirrors edit._with_ends on e in place; to: the output times given (nothing: that end is not set)
    void withEnds (NoteEdit& e, const Note& nt, const EndPins& was, const EndPins& to)
    {
        for (const bool start : { true, false })
        {
            const std::optional<double>& given = start ? to.onset : to.end;
            if (! given)
                continue;
            const uint32_t bit = start ? NoteProp::onsetOut : NoteProp::endOut;
            double u = *given;
            const CutEnds cut = cutEnds (e, nt);
            if (start ? cut.start : cut.end)
            {
                const double x = start ? nt.t0 : nt.t1;
                const std::optional<double>& before = start ? was.onset : was.end;
                const double by = before ? u - *before : 0.0;
                std::vector<std::pair<double, double>> hs;
                for (const auto& [t, v] : e.timeHandles)
                    if (t != x)
                        hs.emplace_back (t, (start ? t < x : t > x) ? v + by : v);
                hs.emplace_back (x, u);
                std::stable_sort (hs.begin(), hs.end());
                e.timeHandles = std::move (hs);
                if (! e.has (bit))
                    continue;
                u = *e.field (bit) + by;
            }
            pinValue (e, bit, u);
        }
    }

    // mirrors edit._with_pitch on e in place: the properties 'bits' (without the ends) with their values
    void withPitch (NoteEdit& e, const Note& nt, uint32_t bits, const NoteEdit& values, uint32_t clearFlags = 0)
    {
        const ComposeConfig cfg;
        std::optional<double> centre;
        if (bits & NoteProp::centre)
            centre = values.centre;
        else if (e.has (NoteProp::centre))
            centre = e.centre + lean (e, nt, cfg).left;
        if (cutEnds (e, nt).any() && ! centre && ! (e.set & NoteProp::kPitchPins))   // (a drift about what is left)
            e.centreWhenEdited = remembered (nt.centre, e.centreWhenEdited);
        for (uint32_t bit = 1; bit <= NoteProp::kAll; bit <<= 1)
            if (bits & bit & ~(uint32_t) (NoteProp::centre | NoteProp::kTimingPins))
                pinValue (e, bit, bit & NoteProp::kFlags ? 1.0 : *values.field (bit));
        e.set &= ~(clearFlags & NoteProp::kFlags);
        if (centre)
            pinValue (e, NoteProp::centre, *centre - lean (e, nt, cfg).left);
    }

    // mirrors edit._pin_where_it_plays on e in place
    void pinWhereItPlays (NoteEdit& e, const Note& nt, const Played& plan, bool ownEnd = false)
    {
        for (auto& [t, v] : e.timeHandles)
            if (nt.t0 < t && t < nt.t1)
                v = plan.at (t);
        EndPins to { plan.at (nt.onset), plan.at (nt.t1) };
        if (ownEnd && e.has (NoteProp::endOut) && ! cutEnds (e, nt).end)
            to.end.reset();
        withEnds (e, nt, {}, to);
    }

    // mirrors edit._settle_neighbours
    void settleNeighbours (TakeEdits& ed, const std::vector<Note>& notes, const Binding& bind, int64_t first,
                           int64_t last, const Played& plan)
    {
        const auto settle = [&] (int64_t q, int64_t j, uint32_t bit)
        {
            const int64_t ej = touch (notes, q) ? bind.noteEdit[(size_t) j] : -1;
            if (ej >= 0 && ed.notes[(size_t) ej].has (bit))
                pinWhereItPlays (ed.notes[(size_t) ej], notes[(size_t) j], plan, j < first);
        };
        settle (first - 1, first - 1, NoteProp::endOut);
        settle (last, last + 1, NoteProp::onsetOut);
    }

    // mirrors edit._fit_attack on e, the edit of note ni of 'notes', in place
    void fitAttack (const TakeEdits& edits, NoteEdit& e, const std::vector<Note>& notes, int64_t ni, const Played& plan,
                    const AutomaticLayers& layers)
    {
        const Note& nt = notes[(size_t) ni];
        if (! e.has (NoteProp::attack) || ! isFinite (e.attack) || e.attack == 1.0 || cutEnds (e, nt).start)
            return;
        const ComposeConfig cfg;
        const TakeEdits ed = edits.canonical();
        const Binding bind = bindEdits (notes, ed.notes);
        ComposeWorkspace ws;
        const Fields f = fieldsInto (layers, notes, bind, ed, cfg, ws);
        automaticMapInto (layers, f.T, heldSpans (layers, notes, bind, ed), ws.uA, ws);
        const double length = asSung (notes, ed, bind)[(size_t) ni].length();
        const double uOn = plan.at (nt.onset), uEnd = plan.at (nt.t1);
        AttackTerms a;
        if (! attackTerms (layers, ws.uA, nt, length, uOn, uEnd, cfg, a))
            return;
        const double left = (plan.outTime[(size_t) a.kAtt] - uOn) / layers.step - a.fixed;
        if (left > 0.0 && a.free > 0.0)
            pinValue (e, NoteProp::attack, a.free / left);
    }

    /** A note whose centre is fitted and the span (s) in which its level counts. */
    struct FitSpan
    {
        int64_t note;
        double t0, t1;
    };

    // mirrors edit._fit_centres
    TakeEdits fitCentres (const TakeEdits& edits, const std::vector<Note>& notes, const std::vector<FitSpan>& spans,
                          const std::vector<double>& finalShift, const AutomaticLayers& layers, const SegConfig& segCfg)
    {
        const ComposeConfig cfg;
        const double step = layers.step;
        TakeEdits ed = edits.canonical();
        const Binding bind = bindEdits (notes, ed.notes);   // (the centres do not change it, nor the strengths)
        ComposeWorkspace ws;
        const Fields f = fieldsInto (layers, notes, bind, ed, cfg, ws);
        std::vector<double> shiftA;
        automaticShiftInto (layers, f.P, f.D, shiftA);
        std::vector<uint8_t> phrase (notes.size(), 0);   // the legato neighbours: no other edit reaches these notes
        const auto legato = [&] (size_t a) { return notes[a].softAfter && notes[a + 1].softBefore; };
        for (const FitSpan& s : spans)
        {
            size_t a = (size_t) s.note, b = a;
            while (a > 0 && legato (a - 1))
                --a;
            while (b + 1 < notes.size() && legato (b))
                ++b;
            std::fill (phrase.begin() + (std::ptrdiff_t) a, phrase.begin() + (std::ptrdiff_t) b + 1, (uint8_t) 1);
        }
        Binding near = bind;
        near.pairs.erase (std::remove_if (near.pairs.begin(), near.pairs.end(),
                                          [&] (const std::pair<int64_t, int64_t>& p) { return ! phrase[(size_t) p.first]; }),
                          near.pairs.end());
        Decomposer dec (layers, shiftA.data(), f.P, f.D, notes, ed, near, cfg, segCfg, nullptr);
        PitchComposer pitch (dec);
        std::vector<double> off (spans.size(), 0.0), move (spans.size(), 0.0), level, shape, d;
        for (int turn = 0; turn <= kFitSteps; ++turn)
        {
            dec.setEdits (ed, near);
            pitch.solve (near.pairs, ed);
            TakeEdits next = ed;
            double rest = 0.0;
            for (size_t s = 0; s < spans.size(); ++s)
            {
                const Note& nt = notes[(size_t) spans[s].note];
                const int64_t ei = bind.noteEdit[(size_t) spans[s].note];
                if (ei < 0)
                    continue;
                int64_t k0, k1;
                spanGrid (turn == 0 ? nt.t0 : spans[s].t0, turn == 0 ? nt.t1 : spans[s].t1, step, layers.n, k0, k1);
                level.assign ((size_t) (k1 - k0), 0.0);  // the curve of these pins at the points [k0, k1)
                shape.assign (level.size(), 0.0);
                if (k1 > k0)
                    pitch.addTo (k0, k1, level.data(), shape.data());
                NoteEdit& e = next.notes[(size_t) ei];
                if (turn == 0)
                {
                    d.resize (level.size());
                    for (int64_t k = k0; k < k1; ++k)
                        d[(size_t) (k - k0)] = layers.c[(size_t) k] + finalShift[(size_t) k];
                    const Decomp* n = dec.note (spans[s].note);
                    NoteEdit v;
                    v.centre = (n != nullptr ? n->rec->centre (d.data()) : kNaN)
                               - pitch.shapeCentre (spans[s].note, shape.data(), k0);
                    withPitch (e, nt, NoteProp::centre, v);
                    rest = kInf;
                    continue;
                }
                const std::vector<double> body = bodyMask (dec.sung[(size_t) spans[s].note], k0, k1, step, cfg);
                d.clear();
                for (int64_t k = k0; k < k1; ++k)
                {
                    const size_t q = (size_t) (k - k0);
                    if (! layers.voicedT[(size_t) k] || ! (body[q] >= 0.5))
                        continue;
                    const double c = layers.c[(size_t) k];
                    const double h = snapTo0 (shiftA[(size_t) k] + (level[q] + shape[q]), layers.config.snapCents);
                    d.push_back ((c + finalShift[(size_t) k]) - (c + h));
                }
                if (d.empty())
                    continue;
                const double m = dsp::npMedianInPlace (d.data(), d.size());
                const double gain = move[s] != 0.0 ? pyMin (pyMax ((off[s] - m) / move[s], 0.5), 4.0) : 1.0;
                off[s] = m;
                move[s] = m / gain;
                pinValue (e, NoteProp::centre, ed.notes[(size_t) ei].centre + move[s]);
                rest = pyMax (rest, std::fabs (m));
            }
            if (rest < kFitTolC)
                break;
            ed = std::move (next);
        }
        return ed;
    }

    /** The published centre of the recording on [a, b) (the Python's span_centre (layers.c, grid_energy (layers), ...)). */
    double recordedCentre (const AutomaticLayers& layers, double a, double b, const SegConfig& segCfg)
    {
        int64_t k0, k1;
        spanGrid (a, b, layers.step, layers.n, k0, k1);
        std::vector<double> e ((size_t) std::max<int64_t> (k1 - k0, 0));
        gridEnergy (layers, k0, k1, e.data());
        return spanCentre (layers.c.data(), layers.n, e.data(), layers.step, a, b, segCfg);
    }

    /** Whether a note's edit places it in time: a pin, a handle or an attack speed. */
    bool timed (const NoteEdit& e) noexcept
    {
        return (e.set & NoteProp::kTimingPins) != 0 || ! e.timeHandles.empty() || e.has (NoteProp::attack);
    }

    /** The edits without the ones at the indices a and b (-1: none). */
    std::vector<NoteEdit> without (const std::vector<NoteEdit>& edits, int64_t a, int64_t b = -1)
    {
        std::vector<NoteEdit> r;
        for (size_t j = 0; j < edits.size(); ++j)
            if ((int64_t) j != a && (int64_t) j != b)
                r.push_back (edits[j]);
        return r;
    }

    // mirrors edit._note_edit_of: (index of note i's edit or -1, that edit or a new empty one for the note)
    std::pair<int64_t, NoteEdit> noteEditOf (const TakeEdits& ed, const std::vector<Note>& notes, const Binding& bind,
                                             int64_t i)
    {
        const int64_t ei = bind.noteEdit[(size_t) i];
        if (ei >= 0)
            return { ei, ed.notes[(size_t) ei] };
        NoteEdit e;
        e.t0 = notes[(size_t) i].t0;
        e.t1 = notes[(size_t) i].t1;
        e.centreWhenEdited = remembered (notes[(size_t) i].centre);
        return { -1, e };
    }

    // mirrors edit._without_idle_handles on e in place
    void dropIdleHandles (NoteEdit& e, const Note& nt)
    {
        for (const bool start : { true, false })
        {
            const CutEnds cut = cutEnds (e, nt);
            if (! (start ? cut.start : cut.end))
                continue;
            const double x = start ? nt.t0 : nt.t1;
            NoteEdit less = e;
            less.timeHandles.erase (std::remove_if (less.timeHandles.begin(), less.timeHandles.end(),
                                                    [&] (const std::pair<double, double>& h) { return h.first == x; }),
                                    less.timeHandles.end());
            const EndPins with = endPins (e, nt), wo = endPins (less, nt);
            const std::optional<double>& u = start ? with.onset : with.end;
            const std::optional<double>& v = start ? wo.onset : wo.end;
            if (u && v && std::fabs (*u - *v) <= 1e-9)
                e = std::move (less);
        }
    }

    // mirrors edit.merge_command; plan and layers nullptr = the Python's None
    TakeEdits merge (const TakeEdits& edits, const std::vector<Note>& notes, int64_t i, const Played* plan,
                     const std::vector<double>* finalShift, const AutomaticLayers* layers, const SegConfig& segCfg)
    {
        TakeEdits ed = edits.canonical();
        if (i < 0 || i + 1 >= (int64_t) notes.size())
            return ed;
        const Note& a = notes[(size_t) i];
        const Note& b = notes[(size_t) i + 1];
        std::vector<BoundaryEdit> bnd;
        for (const BoundaryEdit& x : ed.boundaries)
            if (! (x.kind == BoundaryEdit::split && a.t1 - 1e-9 <= x.t && x.t <= b.t0 + 1e-9))
                bnd.push_back (x);
        const bool unsplit = bnd.size() < ed.boundaries.size();
        if (! unsplit)
            bnd.push_back ({ 0.5 * (a.t1 + b.t0), BoundaryEdit::merge });
        const Binding bind = bindEdits (notes, ed.notes);
        const int64_t ea = bind.noteEdit[(size_t) i], eb = bind.noteEdit[(size_t) i + 1];
        const auto editOr = [&] (int64_t e, const Note& nt)
        {
            NoteEdit r;
            r.t0 = nt.t0;
            r.t1 = nt.t1;
            return e >= 0 ? ed.notes[(size_t) e] : r;
        };
        const NoteEdit A = editOr (ea, a), B = editOr (eb, b);
        const bool first = a.t1 - a.t0 >= b.t1 - b.t0;   // the first is the longer one
        NoteEdit m = (first ? A : B).without (NoteProp::onsetOut | NoteProp::endOut | NoteProp::attack
                                              | NoteProp::transitionIn);
        m.t0 = pyMin (A.t0, a.t0);
        m.t1 = pyMax (B.t1, b.t1);
        m.timeHandles = A.timeHandles;
        m.timeHandles.insert (m.timeHandles.end(), B.timeHandles.begin(), B.timeHandles.end());
        if (A.has (NoteProp::attack))
            pinValue (m, NoteProp::attack, A.attack);
        if (A.has (NoteProp::transitionIn))
            pinValue (m, NoteProp::transitionIn, A.transitionIn);
        const auto result = [&]
        {
            TakeEdits r;
            r.notes = without (ed.notes, ea, eb);
            if (m.set != 0 || ! m.timeHandles.empty())
                r.notes.push_back (m);
            r.boundaries = bnd;
            r.protectedAreas = ed.protectedAreas;
            return r.canonical();
        };
        if (plan == nullptr || layers == nullptr)
        {
            if (A.has (NoteProp::onsetOut))
                pinValue (m, NoteProp::onsetOut, A.onsetOut);
            if (B.has (NoteProp::endOut))
                pinValue (m, NoteProp::endOut, B.endOut);
            return result();
        }
        Note n = a;
        n.t1 = b.t1;
        n.tail = b.tail;
        n.softAfter = b.softAfter;
        n.origin = 2;
        n.centre = recordedCentre (*layers, a.t0, b.t1, segCfg);
        std::vector<Note> merged = notes;
        merged[(size_t) i] = n;
        merged.erase (merged.begin() + (std::ptrdiff_t) i + 1);
        m.centreWhenEdited = remembered (n.centre, m.centreWhenEdited);
        const bool cutStart = cutEnds (A, a).start, cutEnd = cutEnds (B, b).end;
        if (unsplit && (cutStart || cutEnd))             // (splitCommand: about the whole)
            m.centreWhenEdited = (cutStart ? A : B).centreWhenEdited;
        if (timed (A) || timed (B))
        {
            // what is not played now, and what the event's border has cut off, stays
            const auto editOf = [&] (int64_t q) -> const NoteEdit*
            {
                const int64_t e = bind.noteEdit[(size_t) q];
                return e >= 0 ? &ed.notes[(size_t) e] : nullptr;
            };
            const bool idle = onsetAfter (editOf, notes, i + 1).has_value();
            if (B.has (NoteProp::endOut) && (idle || cutEnd))
                pinValue (m, NoteProp::endOut, B.endOut);
            if (A.has (NoteProp::onsetOut) && cutStart)
                pinValue (m, NoteProp::onsetOut, A.onsetOut);
            settleNeighbours (ed, notes, bind, i, i + 1, *plan);
            pinWhereItPlays (m, n, *plan, true);
            const TakeEdits trial = result();
            const ComposeConfig cfg;
            const Binding tb = bindEdits (merged, trial.notes);
            ComposeWorkspace ws;
            const Fields f = fieldsInto (*layers, merged, tb, trial, cfg, ws);
            std::vector<double> u;
            composeTimingInto (*layers, f.T, merged, tb, trial, cfg, ws, u, nullptr, false, nullptr);
            const int64_t last = (int64_t) layers->n - 1;
            std::vector<double> inner { a.t1 };
            if (gridPoint (a.t1, layers->step, last) != gridPoint (b.t0, layers->step, last))
                inner.push_back (b.t0);
            const bool moved = std::any_of (inner.begin(), inner.end(), [&] (double x)
            {
                return std::fabs (u[(size_t) gridPoint (x, layers->step, last)] - plan->at (x)) > kMergeTolS;
            });
            if (moved)
            {
                for (const double x : inner)
                    m.timeHandles.emplace_back (x, plan->at (x));
                std::stable_sort (m.timeHandles.begin(), m.timeHandles.end());
            }
            fitAttack (trial, m, merged, i, *plan, *layers);
        }
        if (! (m.has (NoteProp::centre) || m.has (NoteProp::drift)) || isNaN (n.centre))
            return result();                             // (a vibrato amount alone: the level stays the automatic one)
        pinValue (m, NoteProp::centre, n.centre);
        const Note& longer = first ? a : b;
        return fitCentres (result(), merged, { { i, longer.t0, longer.t1 } }, *finalShift, *layers, segCfg);
    }

    /** The plan is one of these layers. */
    bool fits (const AutomaticLayers& layers, const std::vector<double>& finalOutTime,
               const std::vector<double>& finalShift)
    {
        return layers.consistent() && finalOutTime.size() == layers.n && finalShift.size() == layers.n;
    }
}

// mirrors edit.note_at
int64_t noteAt (const std::vector<Note>& notes, double t) noexcept
{
    for (size_t i = 0; i < notes.size(); ++i)
        if (notes[i].t0 <= t && t < notes[i].t1)
            return (int64_t) i;
    return -1;
}

// mirrors edit.split_command
TakeEdits splitCommand (const TakeEdits& edits, const std::vector<Note>& notes, double t,
                        const std::vector<double>& finalOutTime, const std::vector<double>& finalShift,
                        const AutomaticLayers& layers, double f0Hop, const SegConfig& segCfg)
{
    const double ts = (double) iround (t / f0Hop) * f0Hop;
    TakeEdits ed = edits.canonical();
    TakeEdits out = ed;
    out.boundaries.push_back ({ ts, BoundaryEdit::split });
    const int64_t i = noteAt (notes, ts);
    if (i < 0 || ! (notes[(size_t) i].t0 < ts && ts < notes[(size_t) i].t1))
        return out.canonical();
    const Binding bind = bindEdits (notes, ed.notes);
    const int64_t ei = bind.noteEdit[(size_t) i];
    if (ei < 0)
        return out.canonical();
    if (! fits (layers, finalOutTime, finalShift))
        return ed;
    const Played plan { finalOutTime, layers.step };
    const NoteEdit e = ed.notes[(size_t) ei];
    const Note nt = notes[(size_t) i];
    Note n1 = nt, n2 = nt;
    n1.t1 = ts;
    n1.tail = 0.0;
    n1.softAfter = true;
    n1.origin = 1;
    n1.centre = recordedCentre (layers, nt.t0, ts, segCfg);
    n2.t0 = ts;
    n2.onset = ts;
    n2.leadIn = 0.0;
    n2.softBefore = true;
    n2.origin = 1;
    n2.centre = recordedCentre (layers, ts, nt.t1, segCfg);
    NoteEdit h1 = e, h2 = e.without (NoteProp::attack | NoteProp::transitionIn);
    h1.t0 = pyMin (e.t0, nt.t0);
    h1.t1 = ts;
    h2.t0 = ts;
    h2.t1 = pyMax (e.t1, nt.t1);
    h1.timeHandles.clear();
    h2.timeHandles.clear();
    for (const auto& x : e.timeHandles)
    {
        if (x.first < ts)
            h1.timeHandles.push_back (x);
        if (x.first > ts)
            h2.timeHandles.push_back (x);
    }
    if (! cutEnds (h1, n1).any())                        // (a half that the event's border has cut: still about the whole)
        h1.centreWhenEdited = remembered (n1.centre, h1.centreWhenEdited);
    if (! cutEnds (h2, n2).any())
        h2.centreWhenEdited = remembered (n2.centre, h2.centreWhenEdited);
    if (timed (e))
    {
        const auto editOf = [&] (int64_t q) -> const NoteEdit*
        {
            const int64_t x = bind.noteEdit[(size_t) q];
            return x >= 0 ? &ed.notes[(size_t) x] : nullptr;
        };
        const bool idle = onsetAfter (editOf, notes, i).has_value();
        settleNeighbours (ed, notes, bind, i, i, plan);
        pinWhereItPlays (h1, n1, plan);
        pinWhereItPlays (h2, n2, plan, idle);
    }
    std::vector<FitSpan> pitch;
    if (e.has (NoteProp::centre) || e.has (NoteProp::drift))
    {
        if (! isNaN (n1.centre))
        {
            pitch.push_back ({ i, n1.t0, n1.t1 });
            pinValue (h1, NoteProp::centre, n1.centre);
        }
        if (! isNaN (n2.centre))
        {
            pitch.push_back ({ i + 1, n2.t0, n2.t1 });
            pinValue (h2, NoteProp::centre, n2.centre);
        }
    }
    std::vector<Note> parts = notes;
    parts[(size_t) i] = n1;
    parts.insert (parts.begin() + (std::ptrdiff_t) i + 1, n2);
    out.notes = without (ed.notes, ei);
    out.notes.push_back (h1);
    out.notes.push_back (h2);
    fitAttack (out, h1, parts, i, plan, layers);
    out.notes[out.notes.size() - 2] = h1;
    return pitch.empty() ? out.canonical() : fitCentres (out, parts, pitch, finalShift, layers, segCfg);
}

// mirrors edit.merge_command
TakeEdits mergeCommand (const TakeEdits& edits, const std::vector<Note>& notes, int64_t i,
                        const std::vector<double>& finalOutTime, const std::vector<double>& finalShift,
                        const AutomaticLayers& layers, const SegConfig& segCfg)
{
    if (! fits (layers, finalOutTime, finalShift))
        return edits.canonical();
    const Played plan { finalOutTime, layers.step };
    return merge (edits, notes, i, &plan, &finalShift, &layers, segCfg);
}

TakeEdits mergeCommand (const TakeEdits& edits, const std::vector<Note>& notes, int64_t i)
{
    return merge (edits, notes, i, nullptr, nullptr, nullptr, SegConfig());
}

// mirrors edit.reset_note
TakeEdits resetNote (const TakeEdits& edits, const std::vector<Note>& notes, int64_t i, uint32_t bits)
{
    const TakeEdits ed = edits.canonical();
    if (i < 0 || i >= (int64_t) notes.size())
        return ed;
    const Binding bind = bindEdits (notes, ed.notes);
    const int64_t ei = bind.noteEdit[(size_t) i];
    if (ei < 0)
        return ed;
    NoteEdit e2 = ed.notes[(size_t) ei].without (bits);
    if (bits & NoteProp::kTimingPins)
        e2.timeHandles.clear();                          // a timing reset (박자) takes the time handles too
    if (! (e2.set & NoteProp::kPitchPins))
        e2.set &= ~(uint32_t) NoteProp::macroPitch;      // (P2) the flag marks pitch pins; none left, no flag
    TakeEdits r;
    r.notes = without (ed.notes, ei);
    if (e2.set != 0 || ! e2.timeHandles.empty())
        r.notes.push_back (std::move (e2));
    r.boundaries = ed.boundaries;
    r.protectedAreas = ed.protectedAreas;
    return r.canonical();
}

//==============================================================================
// Values, transitions, time handles

// mirrors edit.edit_notes_command
TakeEdits editNotesCommand (const TakeEdits& edits, const std::vector<Note>& notes, const std::vector<NotePins>& given,
                            const std::vector<double>* finalOutTime, double step)
{
    const TakeEdits ed = edits.canonical();
    const Binding bind = bindEdits (notes, ed.notes);
    std::vector<NotePins> changes;                       // (a dict: one entry per note, the later one's values)
    for (const NotePins& c : given)
    {
        if (c.note < 0 || c.note >= (int64_t) notes.size())
            continue;
        const auto same = std::find_if (changes.begin(), changes.end(), [&] (const NotePins& x) { return x.note == c.note; });
        if (same != changes.end())
            *same = c;
        else
            changes.push_back (c);
    }
    std::vector<const NoteEdit*> old (notes.size(), nullptr);
    std::vector<std::unique_ptr<NoteEdit>> now (notes.size());
    std::vector<uint32_t> asked (notes.size(), 0);       // the properties that the command sets
    std::vector<int64_t> order;                          // the notes of 'now' as the Python's dict has them
    for (const auto& [ni, ei] : bind.pairs)
    {
        old[(size_t) ni] = &ed.notes[(size_t) ei];
        now[(size_t) ni] = std::make_unique<NoteEdit> (ed.notes[(size_t) ei]);
        order.push_back (ni);
    }
    const auto before = [&] (int64_t n) { return old[(size_t) n]; };
    const auto after = [&] (int64_t n) -> const NoteEdit* { return now[(size_t) n].get(); };
    for (const NotePins& c : changes)
    {
        const Note& nt = notes[(size_t) c.note];
        NoteEdit e = noteEditOf (ed, notes, bind, c.note).second;
        const EndPins was = endPins (e, nt);
        withPitch (e, nt, c.setBits & ~NoteProp::kTimingPins, c.values, c.clearFlags);
        if (c.setBits & NoteProp::kPitchPins)
            e.set &= ~(uint32_t) NoteProp::macroPitch;   // tuned by hand from now on (F4)
        EndPins to;
        if (c.setBits & NoteProp::onsetOut)
            to.onset = c.values.onsetOut;
        if (c.setBits & NoteProp::endOut)
            to.end = c.values.endOut;
        withEnds (e, nt, was, to);
        std::unique_ptr<NoteEdit>& slot = now[(size_t) c.note];
        if (slot == nullptr)
            order.push_back (c.note);
        slot = std::make_unique<NoteEdit> (std::move (e));
        asked[(size_t) c.note] = c.setBits;
    }
    for (const NotePins& c : changes)
    {
        const int64_t j = c.note + 1;
        if (! (c.setBits & NoteProp::endOut) || (j < (int64_t) notes.size() && (asked[(size_t) j] & NoteProp::onsetOut)))
            continue;
        if (! onsetAfter (after, notes, c.note))
            continue;
        NoteEdit& e = *now[(size_t) j];
        const Note& nt = notes[(size_t) j];
        const EndPins was = endPins (e, nt);
        EndPins to;
        to.onset = c.values.endOut;
        if (cutEnds (e, nt).end && was.end)              // (the border lies on the line from its onset)
            to.end = was.end;
        withEnds (e, nt, was, to);
        dropIdleHandles (e, nt);
    }
    const auto span = [&] (const auto& of, int64_t n)    // the onset and the end that the pins give note n
    {
        const Note& nt = notes[(size_t) n];
        EndPins p = endPins (*of (n), nt);
        if (p.end)
            if (const std::optional<double> next = onsetAfter (of, notes, n))
                p.end = next;
        if (finalOutTime != nullptr && ! finalOutTime->empty())
        {
            const Played plan { *finalOutTime, step };
            if (! p.onset)
                p.onset = plan.at (nt.onset);
            if (! p.end)
                p.end = plan.at (nt.t1);
        }
        return p;
    };
    for (const NotePins& c : changes)
    {
        const Note& nt = notes[(size_t) c.note];
        NoteEdit& e = *now[(size_t) c.note];
        if ((c.setBits & NoteProp::kTimingPins) && old[(size_t) c.note] != nullptr
            && ! old[(size_t) c.note]->timeHandles.empty())
        {
            const EndPins p = span (before, c.note), q = span (after, c.note);
            if (p.onset && p.end && q.onset && q.end && (*p.onset != *q.onset || *p.end != *q.end) && *p.end > *p.onset
                && *q.end > *q.onset)
                for (auto& [t, u] : e.timeHandles)
                    if (nt.t0 < t && t < nt.t1)
                        u = *q.onset + (u - *p.onset) * ((*q.end - *q.onset) / (*p.end - *p.onset));
        }
        dropIdleHandles (e, nt);
    }
    TakeEdits r;
    for (const int64_t n : order)
        r.notes.push_back (std::move (*now[(size_t) n]));
    for (const int64_t ei : bind.orphans())
        r.notes.push_back (ed.notes[(size_t) ei]);
    r.boundaries = ed.boundaries;
    r.protectedAreas = ed.protectedAreas;
    return r.canonical();
}

// mirrors edit.edit_note_command
TakeEdits editNoteCommand (const TakeEdits& edits, const std::vector<Note>& notes, int64_t i, uint32_t setBits,
                           const NoteEdit& values, uint32_t clearFlags, const std::vector<double>* finalOutTime,
                           double step)
{
    return editNotesCommand (edits, notes, { { i, setBits, values, clearFlags } }, finalOutTime, step);
}

// mirrors edit.transition_command
TakeEdits transitionCommand (const TakeEdits& edits, const std::vector<Note>& notes, int64_t i, double kappa)
{
    if (! (0 <= i && i + 1 < (int64_t) notes.size() && notes[(size_t) i].softAfter && notes[(size_t) i + 1].softBefore))
        return edits.canonical();
    NoteEdit v;
    v.transitionIn = kappa;
    return editNoteCommand (edits, notes, i + 1, NoteProp::transitionIn, v);
}

// mirrors edit.time_handle_command
TakeEdits timeHandleCommand (const TakeEdits& edits, const std::vector<Note>& notes, int64_t i, double tIn, double uOut,
                             const std::vector<double>& finalOutTime, const AutomaticLayers& layers)
{
    const TakeEdits ed = edits.canonical();
    if (i < 0 || i >= (int64_t) notes.size() || layers.n == 0 || finalOutTime.size() != layers.n)
        return ed;
    const Note& nt = notes[(size_t) i];
    if (! (nt.t0 < tIn && tIn < nt.t1))
        return ed;
    const Played plan { finalOutTime, layers.step };
    const auto kof = [&] (double t) { return gridPoint (t, layers.step, (int64_t) layers.n - 1); };
    const Binding bind = bindEdits (notes, ed.notes);
    auto [ei, e] = noteEditOf (ed, notes, bind, i);
    EndPins ends = endPins (e, nt);
    std::vector<std::pair<double, double>> hs;
    for (const auto& h : e.timeHandles)
        if (kof (h.first) != kof (tIn) || ! (nt.t0 < h.first && h.first < nt.t1))
            hs.push_back (h);
    hs.emplace_back (tIn, isNaN (uOut) ? plan.at (tIn) : uOut);
    e.timeHandles = std::move (hs);
    if (! ends.onset)
        ends.onset = plan.at (nt.onset);
    if (! ends.end)
        ends.end = plan.at (nt.t1);
    withEnds (e, nt, {}, ends);
    TakeEdits r;                                         // edit._with_edit
    r.notes = without (ed.notes, ei);
    r.notes.push_back (std::move (e));
    r.boundaries = ed.boundaries;
    r.protectedAreas = ed.protectedAreas;
    return r.canonical();
}

//==============================================================================
// 음정 맞춤

// mirrors edit.ghost_at
int64_t ghostAt (const std::vector<GhostNote>& ghosts, double u0, double u1) noexcept
{
    int64_t best = -1;
    double bo = 0.0;
    for (size_t i = 0; i < ghosts.size(); ++i)
    {
        const double ov = pyMin (u1, ghosts[i].u1) - pyMax (u0, ghosts[i].u0);
        if (ov > bo)
        {
            best = (int64_t) i;
            bo = ov;
        }
    }
    return best;
}

// mirrors edit.correct_pitch_command
TakeEdits correctPitchCommand (const TakeEdits& edits, const std::vector<Note>& notes, const AutomaticLayers& layers,
                               const PitchMacro& macro, const std::vector<int64_t>* selection,
                               const std::vector<GhostNote>* ghosts, const std::vector<double>* outTime,
                               const ComposeConfig& cfg, const SegConfig& segCfg)
{
    const TakeEdits ed = edits.canonical();
    if (! layers.consistent() || notes.empty())
        return ed;
    const Binding bind = bindEdits (notes, ed.notes, cfg.bindMinRatio);
    ComposeWorkspace ws;
    const Fields f = fieldsInto (layers, notes, bind, ed, cfg, ws);
    std::vector<double> shiftA;
    automaticShiftInto (layers, f.P, f.D, shiftA);
    Decomposer dec (layers, shiftA.data(), f.P, f.D, notes, ed, bind, cfg, segCfg, nullptr);
    const bool ghostTarget = macro.target == PitchMacro::Target::ghost;
    const bool overTime = macro.target != PitchMacro::Target::semitone && ! macro.hasMask && ! macro.scales.empty();
    std::vector<double> own;
    if ((ghostTarget || overTime) && (outTime == nullptr || outTime->size() != layers.n))
    {
        composeTimingInto (layers, f.T, notes, bind, ed, cfg, ws, own, nullptr, false, nullptr);
        outTime = &own;
    }
    const double cpct = pyMin (pyMax (macro.centrePct, 0.0), 100.0);
    const double rpct = pyMin (pyMax (macro.driftReductionPct, 0.0), 100.0);
    const uint32_t grid = (macro.target == PitchMacro::Target::semitone || ! macro.hasMask) ? 0xFFFu : macro.mask;
    std::vector<int64_t> sel;
    if (selection == nullptr)
    {
        for (size_t i = 0; i < notes.size(); ++i)
            sel.push_back ((int64_t) i);
    }
    else
    {
        sel = *selection;
        std::sort (sel.begin(), sel.end());
        sel.erase (std::unique (sel.begin(), sel.end()), sel.end());
    }
    std::vector<uint8_t> drop (ed.notes.size(), 0);
    std::vector<NoteEdit> fresh;                         // in note order
    for (const int64_t ni : sel)
    {
        if (ni < 0 || ni >= (int64_t) notes.size())
            continue;
        const Note& nt = notes[(size_t) ni];
        const auto [ei, e] = noteEditOf (ed, notes, bind, ni);
        const bool hand = (e.set & NoteProp::kPitchPins) != 0 && ! e.has (NoteProp::macroPitch);
        if (hand && ! macro.includeEdited)
            continue;
        const Decomp* d = dec.note (ni);
        if (d == nullptr)
            continue;
        NoteEdit pins;
        uint32_t bits = 0;
        if (cpct > 0.0)
        {
            const double now = pinnedCentre (e, nt, *d, cfg);
            int64_t g = -1;
            if (ghostTarget && ghosts != nullptr)
            {
                const Played plan { *outTime, layers.step };
                g = ghostAt (*ghosts, plan.at (nt.onset), plan.at (nt.t1));
            }
            uint32_t mask = grid;
            double tuning = macro.tuningCents;
            if (overTime && g < 0)
            {
                const Played plan { *outTime, layers.step };
                const double middle = 0.5 * (plan.at (nt.onset) + plan.at (nt.t1));
                const auto* s = &macro.scales.front();
                for (const auto& x : macro.scales)
                    if (x.u <= middle)
                        s = &x;
                mask = s->mask;
                tuning = s->tuningCents;
            }
            const double T = g >= 0 ? (*ghosts)[(size_t) g].centre : scaleSnap (now, mask, tuning);
            pins.centre = now + (cpct / 100.0) * (T - now);
            bits |= NoteProp::centre;
        }
        if (rpct > 0.0)
        {
            double p0 = 100.0, v0 = 100.0;
            dec.startPercents (ni, &e, p0, v0);
            pins.driftPct = p0 * (1.0 - rpct / 100.0);
            bits |= NoteProp::drift;
        }
        const bool transition = isFinite (macro.transition) && ni > 0 && notes[(size_t) ni - 1].softAfter && nt.softBefore;
        if (bits == 0 && ! transition)
            continue;
        NoteEdit e2 = e;
        if (bits != 0)
            withPitch (e2, nt, bits, pins);
        if (transition)
            pinValue (e2, NoteProp::transitionIn, macro.transition);
        if (bits != 0 && ! hand)
            e2.set |= NoteProp::macroPitch;
        if (ei >= 0)
            drop[(size_t) ei] = 1;
        fresh.push_back (std::move (e2));
    }
    if (fresh.empty())
        return ed;
    TakeEdits r;
    for (size_t j = 0; j < ed.notes.size(); ++j)
        if (! drop[j])
            r.notes.push_back (ed.notes[j]);
    r.notes.insert (r.notes.end(), std::make_move_iterator (fresh.begin()), std::make_move_iterator (fresh.end()));
    r.boundaries = ed.boundaries;
    r.protectedAreas = ed.protectedAreas;
    return r.canonical();
}

} // namespace nazori::edit
