// Renders the real Nazori editor view (the same sources as the plug-in, Source/EditorView.cpp) with a fake model to
// PNG, for both themes and every UI scale, and runs layout and interaction checks on it, so the GUI can be checked
// without a DAW (idea from kanna/plugin/tools/KannaUiShot.cpp).
//
// usage: NazoriUiShot out_prefix [part]
// exit code 0 = every check passed and every PNG was written (and read back)
#include <juce_gui_basics/juce_gui_basics.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <map>
#include <tuple>
#include <iostream>

#include "../Source/EditorView.h"
#include "../Source/NoteEditorView.h"

using namespace juce;
using namespace nazori;
using namespace nazori::ui;

static void say (const String& s) { std::cout << s.toStdString() << std::endl; }

//==============================================================================
/** The note editor's selected event (DESIGN_edit 8.8: UiShot runs the editor on a fake model). A recording (notes in
    input time), the reference's notes, the knobs and the user's pins; build () composes the EditView as the engine's
    layers would, simplified: the automatic layer moves each note's onset / end / centre toward its ghost by the
    strengths (identity when gated or without a reference, strength 0 in a protected area), pins replace values,
    and a note moved by hand makes its unedited neighbours give up room (owner decision 5: the facing neighbour's
    near edge moves, its far edge stays; a legato neighbour on the other side stretches after it). The free room
    of every note comes from the same rule (planner bounds 0.67 .. 1.5 x the recording's length, silence 0.02). */
struct FakeEvent
{
    struct Rec { double t0 = 0.0, t1 = 0.0, leadIn = 0.0, tail = 0.0; float centre = 0.0f; bool softAfter = false; int ghost = -1;
                 double levelDb = 0.0;
                 // the attack speeds the note can meet (the engine's attackRange; [1, 1]: no attack anchor)
                 double attackMin = 0.5, attackMax = 2.0; };
    struct Pin
    {
        uint32_t set = 0;
        double centre = 0.0, drift = 100.0, vibrato = 100.0, onset = 0.0, end = 0.0, ps = 1.0, ts = 1.0;
        // P2: gain, formant, the transition into the note and the attack (speeds), 디테일; time handles as (take time,
        // place in the note's output span 0..1): they move and stretch with the note
        double gain = 0.0, formant = 0.0, transition = 1.0, attack = 1.0, detail = 0.0;
        std::vector<std::pair<double, double>> handles;
    };
    std::vector<Rec> rec;
    std::vector<Pin> pins;
    std::vector<EditGhost> ghosts;
    std::vector<EditArea> areas;
    std::vector<EditOrphan> orphans;
    EditScale scale;                                // F5 (the model keeps one per track: setScale sets every event's)
    uint64_t id = 7;
    int index = 1, count = 5;
    double length = 6.0, songStart = 12.0;
    double pitchAmount = 0.7, timingAmount = 0.8;
    TakeState takeState = TakeState::ok;
    bool noReference = false, ofReference = false;
    EditMode mode = EditMode::editable;

    static constexpr double kMinLen = 0.67, kMaxLen = 1.5;   // the planner's bounds for unedited voiced notes (보통)

    bool timePinned (size_t i) const { return (pins[i].set & (prop::onsetOut | prop::endOut)) != 0; }
    double minGap (size_t i) const
    {
        const auto& a = rec[i];
        const auto& b = rec[i + 1];
        if (a.softAfter)
            return 0.0;
        const double rigid = a.tail + b.leadIn;
        return rigid + 0.02 * jmax (0.0, (b.t0 - a.t1) - rigid);
    }
    bool inArea (size_t i) const
    {
        for (const auto& a : areas)
            if (a.t0 < rec[i].t1 && a.t1 > rec[i].t0)
                return true;
        return false;
    }

    bool matches (const NoteChange& ch) const
    {
        return ch.index >= 0 && ch.index < (int) pins.size() && std::abs (rec[(size_t) ch.index].t0 - ch.t0) <= 1.0e-9;
    }

    /** Protected areas sorted, those that overlap or touch as one (as TakeEdits::canonical leaves them). */
    void joinAreas()
    {
        std::sort (areas.begin(), areas.end(), [] (const EditArea& a, const EditArea& b) { return a.t0 < b.t0; });
        std::vector<EditArea> out;
        for (const auto& a : areas)
            if (! out.empty() && a.t0 <= out.back().t1)
            {
                out.back().t1 = jmax (out.back().t1, a.t1);
                out.back().u1 = jmax (out.back().u1, a.u1);
            }
            else
                out.push_back (a);
        areas = out;
    }

    void apply (const EditCommand& c)
    {
        using K = EditCommand::Kind;
        switch (c.kind)
        {
            case K::notes:
            case K::correctPitch:           // (the macro's pins, made by the editor)
                for (const auto& ch : c.changes)
                {
                    if (! matches (ch))
                        continue;
                    auto& p = pins[(size_t) ch.index];
                    p.set = (p.set | ch.set) & ~ch.reset;
                    if (ch.set & prop::centre)         p.centre = ch.centre;
                    if (ch.set & prop::drift)          p.drift = ch.driftPct;
                    if (ch.set & prop::vibrato)        p.vibrato = ch.vibratoPct;
                    if (ch.set & prop::onsetOut)       p.onset = ch.onsetOut;
                    if (ch.set & prop::endOut)         p.end = ch.endOut;
                    if (ch.set & prop::pitchStrength)  p.ps = ch.pitchStrength;
                    if (ch.set & prop::timingStrength) p.ts = ch.timingStrength;
                    if (ch.set & prop::gain)           p.gain = ch.gainDb;
                    if (ch.set & prop::formant)        p.formant = ch.formantCents;
                    if (ch.set & prop::transitionIn)   p.transition = ch.transitionIn;
                    if (ch.set & prop::attack)         p.attack = ch.attack;
                    if (ch.set & prop::detail)         p.detail = ch.detail;
                    // the macro's flag (proto edit_note_command / reset_note): a pitch pin set by hand clears it, and
                    // it goes with the last pitch pin
                    if (c.kind == K::notes && (ch.set & (prop::centre | prop::drift | prop::vibrato)) != 0)
                        p.set &= ~prop::macroPitch;
                    if ((p.set & (prop::centre | prop::drift | prop::vibrato)) == 0)
                        p.set &= ~prop::macroPitch;
                    // a time pin holds both edges (a move pins the end as well)
                    if ((p.set & prop::onsetOut) && ! (p.set & prop::endOut)) { p.set |= prop::endOut; p.end = ch.endOut; }
                    if ((p.set & prop::endOut) && ! (p.set & prop::onsetOut)) { p.set |= prop::onsetOut; p.onset = ch.onsetOut; }
                    if (ch.reset & (prop::onsetOut | prop::endOut))
                        p.handles.clear();          // a timing reset takes the time handles too
                }
                break;
            case K::timeHandle:
            {
                const auto now = build();
                for (const auto& ch : c.changes)
                {
                    if (! matches (ch))
                        continue;
                    const auto& n = now->notes[(size_t) ch.index];
                    auto& pin = pins[(size_t) ch.index];
                    auto& h = pin.handles;
                    h.clear();
                    for (const auto& x : ch.timeHandles)
                        h.push_back ({ x.first, (x.second - n.u0) / jmax (1.0e-9, n.u1 - n.u0) });
                    // the note's ends pinned where they play (proto time_handle_command)
                    if (ch.set & prop::onsetOut) { pin.set |= prop::onsetOut; pin.onset = ch.onsetOut; }
                    if (ch.set & prop::endOut)   { pin.set |= prop::endOut; pin.end = ch.endOut; }
                }
                break;
            }
            case K::setScale: scale = c.scale; break;
            case K::split:
            {
                const auto i = (size_t) c.changes[0].index;
                auto right = rec[i];
                rec[i].t1 = right.t0 = c.time;
                rec[i].tail = right.leadIn = 0.0;
                rec[i].softAfter = true;
                rec.insert (rec.begin() + (long) i + 1, right);
                pins[i].set &= ~(prop::onsetOut | prop::endOut);
                pins[i].handles.clear();
                pins.insert (pins.begin() + (long) i + 1, Pin {});
                break;
            }
            case K::merge:
            {
                const auto i = (size_t) c.changes[0].index;
                rec[i].t1 = rec[i + 1].t1;
                rec[i].tail = rec[i + 1].tail;
                rec[i].softAfter = rec[i + 1].softAfter;
                rec.erase (rec.begin() + (long) i + 1);
                pins.erase (pins.begin() + (long) i + 1);
                pins[i].set &= ~(prop::onsetOut | prop::endOut);
                pins[i].handles.clear();
                break;
            }
            case K::separation: rec[(size_t) c.changes[0].index].softAfter = c.soft; break;
            case K::protect:
                areas.push_back ({ c.t0, c.t1, c.u0, c.u1 });
                joinAreas();
                break;
            case K::resizeArea:
                if (c.area >= 0 && c.area < (int) areas.size())
                    areas[(size_t) c.area] = { c.t0, c.t1, c.u0, c.u1 };
                joinAreas();
                break;
            case K::unprotect:  if (c.area >= 0 && c.area < (int) areas.size()) areas.erase (areas.begin() + c.area); break;
            case K::resetEvent:
            case K::resetTrack:
                for (auto& p : pins) p = {};
                areas.clear();
                break;
            case K::clearOrphans: orphans.clear(); break;
            case K::resetBoundaries:
            case K::none: break;
        }
    }

    std::shared_ptr<EditView> build() const
    {
        auto e = std::make_shared<EditView>();
        e->eventId = id;
        e->eventIndex = index;
        e->eventCount = count;
        e->length = length;
        e->songStart = songStart;
        e->mode = mode;
        e->takeState = takeState;
        e->noReference = noReference;
        e->ofReference = ofReference;
        const bool alone = noReference || ofReference;
        e->ghosts = alone ? std::vector<EditGhost>() : ghosts;
        e->protectedAreas = areas;
        e->orphans = orphans;
        e->scale = scale;
        const size_t n = rec.size();
        e->notes.resize (n);
        const bool automatic = takeState == TakeState::ok && ! alone;
        for (size_t i = 0; i < n; ++i)
        {
            const auto& r = rec[i];
            const auto& p = pins[i];
            auto& en = e->notes[i];
            en.t0 = r.t0;
            en.t1 = r.t1;
            en.leadIn = r.leadIn;
            en.tail = r.tail;
            en.originalCentre = r.centre;
            en.softAfter = r.softAfter;
            en.softBefore = i > 0 && rec[i - 1].softAfter;
            const bool off = ! automatic || inArea (i) || r.ghost < 0;
            const double ps = off ? 0.0 : (p.set & prop::pitchStrength) ? p.ps : pitchAmount;
            const double ts = off ? 0.0 : (p.set & prop::timingStrength) ? p.ts : timingAmount;
            const auto* g = r.ghost >= 0 && ! alone ? &ghosts[(size_t) r.ghost] : nullptr;
            en.autoCentre = r.centre + ps * ((g != nullptr ? g->centre : (double) r.centre) - r.centre);
            en.autoU0 = r.t0 + ts * ((g != nullptr ? g->u0 : r.t0) - r.t0);
            en.autoU1 = r.t1 + ts * ((g != nullptr ? g->u1 : r.t1) - r.t1);
            en.pinned = p.set;
            en.centre = (p.set & prop::centre) ? p.centre : en.autoCentre;
            en.driftStartPct = 100.0 * (1.0 - 0.8 * ps);
            en.vibratoStartPct = 100.0;
            en.driftPct = (p.set & prop::drift) ? p.drift : en.driftStartPct;
            en.vibratoPct = (p.set & prop::vibrato) ? p.vibrato : 100.0;
            en.pitchStrength = (p.set & prop::pitchStrength) ? p.ps : pitchAmount;
            en.timingStrength = (p.set & prop::timingStrength) ? p.ts : timingAmount;
            // P2
            en.levelDb = r.levelDb;
            en.muted = (p.set & prop::mute) != 0;
            en.gainDb = (p.set & prop::gain) ? p.gain : 0.0;
            en.formantCents = (p.set & prop::formant) ? p.formant : 0.0;
            en.transitionIn = (p.set & prop::transitionIn) ? p.transition : 1.0;
            en.attack = (p.set & prop::attack) ? p.attack : 1.0;
            en.detail = (p.set & prop::detail) ? p.detail : 0.0;
            en.attackMin = r.attackMin;            // (EditView fills them where cheap, as the shell does)
            en.attackMax = r.attackMax;
        }
        for (size_t i = 0; i + 1 < n; ++i)         // a legato boundary is one point
            if (rec[i].softAfter)
                e->notes[i + 1].autoU0 = e->notes[i].autoU1;
        for (auto& en : e->notes)
        {
            en.u0 = en.autoU0;
            en.u1 = en.autoU1;
        }
        auto placeHandles = [&]
        {
            for (size_t i = 0; i < n; ++i)
            {
                auto& en = e->notes[i];
                en.timeHandles.clear();
                for (const auto& h : pins[i].handles)
                    en.timeHandles.push_back ({ h.first, en.u0 + h.second * (en.u1 - en.u0) });
            }
        };
        // pins, then their unedited neighbours make room (decision 5)
        for (size_t i = 0; i < n; ++i)
            if (timePinned (i))
            {
                e->notes[i].u0 = pins[i].onset;
                e->notes[i].u1 = pins[i].end;
            }
        for (size_t i = 0; i < n; ++i)
        {
            if (! timePinned (i))
                continue;
            const auto& pn = e->notes[i];
            if (i + 1 < n && ! timePinned (i + 1))
            {
                auto& r = e->notes[i + 1];
                r.u0 = rec[i].softAfter ? pn.u1 : jmax (r.u0, pn.u1 + minGap (i));
                r.u0 = jmin (r.u0, r.u1 - 0.01);
            }
            if (i > 0 && ! timePinned (i - 1))
            {
                auto& l = e->notes[i - 1];
                l.u1 = rec[i - 1].softAfter ? pn.u0 : jmin (l.u1, pn.u0 - minGap (i - 1));
                l.u1 = jmax (l.u1, l.u0 + 0.01);
            }
        }
        // free room of every note (the same rule)
        for (size_t i = 0; i < n; ++i)
        {
            auto& en = e->notes[i];
            auto len = [&] (size_t k) { return e->notes[k].u1 - e->notes[k].u0; };
            auto recLen = [&] (size_t k) { return rec[k].t1 - rec[k].t0; };
            if (i + 1 < n)
            {
                const bool rp = timePinned (i + 1);
                en.endFree = rec[i].softAfter ? en.u1 : jmax (en.u1, e->notes[i + 1].u0 - minGap (i));
                en.endMax = en.endFree + (rp ? 0.0 : jmax (0.0, len (i + 1) - kMinLen * recLen (i + 1)));
                en.endMaxWhy = rp ? RoomLimit::neighbourPinned : RoomLimit::neighbourFull;
                if (rec[i].softAfter)
                {
                    en.endMin = rp ? en.u1 : en.u1 - jmax (0.0, kMaxLen * recLen (i + 1) - len (i + 1));
                    en.endMinWhy = rp ? RoomLimit::neighbourPinned : RoomLimit::neighbourFull;
                }
            }
            else
            {
                en.endFree = en.endMax = length + 0.5;
                en.endMaxWhy = RoomLimit::none;
            }
            if (i > 0)
            {
                const bool lp = timePinned (i - 1);
                en.onsetFree = rec[i - 1].softAfter ? en.u0 : jmin (en.u0, e->notes[i - 1].u1 + minGap (i - 1));
                en.onsetMin = en.onsetFree - (lp ? 0.0 : jmax (0.0, len (i - 1) - kMinLen * recLen (i - 1)));
                en.onsetMinWhy = lp ? RoomLimit::neighbourPinned : RoomLimit::neighbourFull;
                if (rec[i - 1].softAfter)
                {
                    en.onsetMax = lp ? en.u0 : en.u0 + jmax (0.0, kMaxLen * recLen (i - 1) - len (i - 1));
                    en.onsetMaxWhy = lp ? RoomLimit::neighbourPinned : RoomLimit::neighbourFull;
                }
            }
            else
            {
                en.onsetFree = en.onsetMin = -0.5;
                en.onsetMinWhy = RoomLimit::none;
            }
        }
        placeHandles();
        // curves in output time: each note's content mapped into its output span (through its time handles)
        auto& cv = e->curves;
        cv.start = 0.0;
        cv.step = 0.005;
        const auto points = (size_t) (length / cv.step) + 1;
        const float nan = std::numeric_limits<float>::quiet_NaN();
        cv.reference.assign (points, nan);
        cv.original.assign (points, nan);
        cv.corrected.assign (points, nan);
        cv.offset.assign (points, nan);
        cv.confidence.assign (points, 0.0f);
        for (const auto& g : e->ghosts)
            for (size_t k = (size_t) std::ceil (g.u0 / cv.step); k < points && (double) k * cv.step <= g.u1; ++k)
                cv.reference[k] = (float) (g.centre + 15.0 * std::sin (2.0 * MathConstants<double>::pi * 5.2 * (double) k * cv.step));
        for (size_t i = 0; i < n; ++i)
        {
            const auto& en = e->notes[i];
            const auto& p = pins[i];
            const double driftF = (p.set & prop::drift) ? p.drift / 100.0 : en.driftStartPct / 100.0;
            const double vibF = (p.set & prop::vibrato) ? p.vibrato / 100.0 : 1.0;
            const auto* g = rec[i].ghost >= 0 && ! alone ? &ghosts[(size_t) rec[i].ghost] : nullptr;
            // the output -> take mapping inside the note: linear, through its time handles (F6)
            std::vector<std::pair<double, double>> warp { { en.u0, en.t0 } };
            for (const auto& h : en.timeHandles)
                warp.push_back ({ h.second, h.first });
            warp.push_back ({ en.u1, en.t1 });
            const double attackF = (p.set & prop::attack) ? p.attack : 1.0;
            // a pinned transition (F3): a glide from the legato predecessor's centre, 60 ms at 100 %
            const double glide = (p.set & prop::transitionIn) && en.softBefore && i > 0 ? 0.06 / jmax (0.25, p.transition) : 0.0;
            const double glideFrom = glide > 0.0 ? e->notes[i - 1].centre - en.centre : 0.0;
            for (size_t k = (size_t) std::ceil (jmax (0.0, en.u0) / cv.step); k < points && (double) k * cv.step <= en.u1; ++k)
            {
                const double u = (double) k * cv.step;
                size_t seg = 0;
                while (seg + 2 < warp.size() && u > warp[seg + 1].first)
                    ++seg;
                const double x = (u - warp[seg].first) / jmax (1.0e-9, warp[seg + 1].first - warp[seg].first);
                const double tIn = warp[seg].second + x * (warp[seg + 1].second - warp[seg].second);
                const double vib = 28.0 * std::sin (2.0 * MathConstants<double>::pi * 5.6 * tIn);
                const double drift = 22.0 * std::sin (2.0 * MathConstants<double>::pi * 0.9 * tIn + (double) i);
                const double scoop = -45.0 * std::exp (-(tIn - en.t0) / 0.04);
                const double scoopNow = -45.0 * std::exp (-(tIn - en.t0) * attackF / 0.04);
                double glideNow = 0.0;
                if (glide > 0.0)
                {
                    const double w = jlimit (0.0, 1.0, (u - en.u0) / glide);
                    glideNow = glideFrom * (1.0 - w * w * (3.0 - 2.0 * w));
                }
                // 디테일 (F7): the reference's vibrato in place of the note's own, by the amount
                const double detailF = (p.set & prop::detail) && g != nullptr ? p.detail : 0.0;
                const double refVib = 15.0 * std::sin (2.0 * MathConstants<double>::pi * 5.2 * u);
                cv.original[k] = (float) (en.originalCentre + drift + vib + scoop);
                cv.corrected[k] = (float) (en.centre + driftF * drift + (1.0 - detailF) * vibF * vib + detailF * refVib + scoopNow + glideNow);
                if (g != nullptr)
                {
                    cv.offset[k] = (float) ((g->u0 - en.u0) * (1.0 - x) + (g->u1 - en.u1) * x);
                    cv.confidence[k] = 0.9f;
                }
                else
                    cv.confidence[k] = 0.3f;
            }
        }
        return e;
    }
};

/** The event of the main note-editor scene: eight notes in four legato pairs sung 40-80 ms off and 10-40 cents off
    the reference's, an ad-lib note past the reference, knobs at 70 % / 80 %; four notes edited by hand. */
static FakeEvent sampleEvent()
{
    FakeEvent ev;
    const double g[][3] = { { 0.30, 0.82, 6900 }, { 0.82, 1.35, 7100 }, { 1.60, 2.12, 7300 }, { 2.12, 2.75, 7400 },
                            { 3.00, 3.42, 7600 }, { 3.42, 3.95, 7400 }, { 4.20, 4.72, 7300 }, { 4.72, 5.60, 7100 } };
    for (const auto& x : g)
        ev.ghosts.push_back ({ x[0], x[1], (float) x[2] });
    //                         t0    t1    leadIn tail  centre  legato ghost
    const FakeEvent::Rec r[] = { { 0.36, 0.86, 0.05, 0.00, 6922.0f, true, 0 },  { 0.86, 1.31, 0.00, 0.05, 7065.0f, false, 1 },
                                 { 1.68, 2.16, 0.04, 0.00, 7314.0f, true, 2 },  { 2.16, 2.70, 0.00, 0.03, 7382.0f, false, 3 },
                                 { 3.07, 3.47, 0.06, 0.00, 7631.0f, true, 4 },  { 3.47, 3.89, 0.00, 0.04, 7388.0f, false, 5 },
                                 { 4.25, 4.69, 0.03, 0.00, 7326.0f, true, 6 },  { 4.69, 5.52, 0.00, 0.06, 7072.0f, false, 7 },
                                 { 5.76, 5.95, 0.04, 0.03, 7038.0f, false, -1 } };
    for (const auto& x : r)
        ev.rec.push_back (x);
    ev.pins.resize (ev.rec.size());
    ev.pins[1].set = prop::centre;                                  // pitch pinned on the semitone
    ev.pins[1].centre = 7100.0;
    ev.pins[3].set = prop::onsetOut | prop::endOut;                 // moved 30 ms later by hand
    ev.pins[3].onset = 2.16 + 0.8 * (2.12 - 2.16) + 0.03;
    ev.pins[3].end = 2.70 + 0.8 * (2.75 - 2.70) + 0.03;
    ev.pins[4].set = prop::vibrato | prop::drift;                   // vibrato 140 %, drift flat
    ev.pins[4].vibrato = 140.0;
    ev.pins[4].drift = 0.0;
    ev.pins[6].set = prop::pitchStrength;                           // pitch strength 50 %
    ev.pins[6].ps = 0.5;
    return ev;
}

/** Every text a scene holds (labels, buttons, hints, tooltips), looked through at each picture: UTF-8 that was taken for
    Latin-1 leaves its bytes as letters, a lead byte with its trailing ones (" · " becomes " Â· "). */
struct SeenTexts
{
    int texts = 0;
    StringArray garbled;

    void add (const String& t)
    {
        ++texts;
        juce_wchar last = 0;
        for (auto p = t.getCharPointer(); ! p.isEmpty();)
        {
            const auto ch = p.getAndAdvance();
            if (last >= 0xc2 && last <= 0xf4 && ch >= 0x80 && ch <= 0xbf)
            {
                garbled.addIfNotAlreadyThere (t);
                return;
            }
            last = ch;
        }
    }
    void look (Component& c)
    {
        if (auto* l = dynamic_cast<Label*> (&c))
            add (l->getText());
        if (auto* b = dynamic_cast<Button*> (&c))
            add (b->getButtonText());
        if (auto* tip = dynamic_cast<TooltipClient*> (&c))
            add (tip->getTooltip());
        if (c.getProperties().contains ("hint"))
            add (c.getProperties()["hint"].toString());
        for (auto* child : c.getChildren())
            look (*child);
    }
};
static SeenTexts seenTexts;

static Image snapshot (Component& c)
{
    seenTexts.look (c);
    return c.createComponentSnapshot (c.getLocalBounds(), true, 1.0f);
}

/** How long the note view needs to paint itself, in ms: the quickest of five paints (another program, or a shared machine that stops for a
    moment, can only make one longer), and the longest of them for the report. */
static std::pair<double, double> paintTimes (Component& frame, const NoteEditorView& canvas)
{
    std::pair<double, double> ms { 1.0e9, 0.0 };
    for (int k = 0; k < 5; ++k)
    {
        (void) snapshot (frame);
        ms = { jmin (ms.first, (double) canvas.lastPaint().ms), jmax (ms.second, (double) canvas.lastPaint().ms) };
    }
    return ms;
}

static bool savePng (Component& c, const File& f, String& error)
{
    const auto img = snapshot (c);
    f.deleteFile();
    {
        FileOutputStream os (f);
        if (! os.openedOk()) { error = "cannot open the file"; return false; }
        PNGImageFormat png;
        if (! png.writeImageToStream (img, os)) { error = "PNG encoder"; return false; }
        os.flush();
    }
    const auto back = ImageFileFormat::loadFrom (f);
    if (back.getWidth() != img.getWidth() || back.getHeight() != img.getHeight())
    {
        error = "the file does not read back";
        return false;
    }
    return true;
}

//==============================================================================
/** The editor model a document controller would be, in memory: applies the same role rule (one reference). */
struct FakeModel : EditorActions
{
    void setTrackRole (int i, Role r) override
    {
        ++roleCalls;
        lastRoleTrack = i;
        lastRole = r;
        for (int k = 0; k < (int) state.tracks.size(); ++k)
        {
            auto& t = state.tracks[(size_t) k];
            if (r == Role::reference)
                t.role = k == i ? Role::reference : Role::target;
            else if (k == i)
                t.role = Role::target;
            t.automatic = false;
        }
        state.hasReference = false;
        for (const auto& t : state.tracks)
            state.hasReference = state.hasReference || t.role == Role::reference;
    }
    struct MixCall { int track; TrackMix mix; String what; int gesture; };
    std::vector<MixCall> mixes;
    void setTrackMix (int i, const TrackMix& m, const String& what, int gesture) override
    {
        mixes.push_back ({ i, m, what, gesture });
        state.tracks[(size_t) i].mix = m;
    }
    std::vector<std::pair<std::vector<SongKey>, String>> keyCalls;
    int finds = 0;
    void setSongKeys (const std::vector<SongKey>& k, const String& what) override { keyCalls.push_back ({ k, what }); }
    void findSongKeys() override { ++finds; }
    void setParams (const Params& p) override { ++paramCalls; state.params = p; }
    void changeParams (const Params& p, const String& what, int gesture) override { setParams (p); changes.push_back ({ what, gesture }); }
    std::vector<std::pair<String, int>> changes;
    void setCompare (bool b) override { ++compareCalls; state.compare = b; }
    void selectTrack (int i) override { ++selectCalls; state.selectedTrack = i; }

    // the host's transport
    bool playKnown = false, playing = false;
    double playAt = 0.0;
    std::vector<double> seeks;
    int starts = 0, stops = 0;
    bool playPosition (double& s, bool& p) override { s = playAt; p = playing; return playKnown; }
    bool setPlayPosition (double s) override { seeks.push_back (s); playAt = s; return true; }
    bool setPlaying (bool b) override { ++(b ? starts : stops); playing = b; return true; }

    /** The selected track's events: the edited one (ev) and the others (the track view, P2 F8). */
    struct Snapshot { FakeEvent ev; std::vector<FakeEvent> others; };
    Snapshot snap() const { return { ev, others }; }
    void restore (const Snapshot& s) { ev = s.ev; others = s.others; }
    FakeEvent* eventById (Snapshot& s, uint64_t id)
    {
        if (id == 0 || id == s.ev.id)
            return &s.ev;
        for (auto& o : s.others)
            if (o.id == id)
                return &o;
        return nullptr;
    }
    /** A command on the events (each note change on its own event: the track view's commands carry them). */
    void applyTo (Snapshot& s, const EditCommand& c)
    {
        using K = EditCommand::Kind;
        if (c.kind == K::setScale)
        {
            s.ev.scale = c.scale;                       // one scale per track
            for (auto& o : s.others)
                o.scale = c.scale;
            return;
        }
        if (c.kind == K::notes || c.kind == K::correctPitch || c.kind == K::timeHandle)
        {
            std::vector<uint64_t> ids;
            for (const auto& ch : c.changes)
            {
                const uint64_t id = ch.eventId != 0 ? ch.eventId : c.eventId;
                if (std::find (ids.begin(), ids.end(), id) == ids.end())
                    ids.push_back (id);
            }
            for (auto id : ids)
                if (auto* e = eventById (s, id))
                {
                    auto part = c;
                    part.changes.clear();
                    for (const auto& ch : c.changes)
                        if ((ch.eventId != 0 ? ch.eventId : c.eventId) == id)
                            part.changes.push_back (ch);
                    e->apply (part);
                }
            return;
        }
        if (auto* e = eventById (s, c.eventId))
            e->apply (c);
    }

    // the note editor: commands change the fake event, previews are composed at once (the worker of 10.2 returning)
    void applyEdit (const EditCommand& c) override
    {
        ++applyCalls;
        lastApplied = c;
        applied.push_back (c);
        if (! editing || readOnlyModel)             // (no answer: a test gives it itself)
            return;
        if (answerUnchanged)
        {
            if (onAnswer)
                onAnswer (EditAnswer::unchanged);
            return;
        }
        history.push_back (snap());
        labels.push_back (c.label);
        redoStack.clear();
        redoLabels.clear();
        auto now = snap();
        applyTo (now, c);
        restore (now);
        ++revision;
        if (onAnswer)
            onAnswer (EditAnswer::applied);
        publishCommit();
    }
    void previewEdit (const EditCommand& c) override
    {
        ++previewCalls;
        lastPreview = c;
        previewSerials.push_back (c.serial);
        if (! editing)
            return;
        if (c.kind == EditCommand::Kind::none)
        {
            ++dropCalls;
            publish();
            return;
        }
        auto tmp = snap();
        applyTo (tmp, c);
        publish (&tmp, c.serial);
    }
    void undo() override
    {
        ++undoCalls;
        if (history.empty())
            return;
        redoStack.push_back (snap());
        redoLabels.push_back (labels.back());
        restore (history.back());
        history.pop_back();
        labels.pop_back();
        ++revision;
        publishCommit();
    }
    void redo() override
    {
        ++redoCalls;
        if (redoStack.empty())
            return;
        history.push_back (snap());
        labels.push_back (redoLabels.back());
        restore (redoStack.back());
        redoStack.pop_back();
        redoLabels.pop_back();
        ++revision;
        publish();
    }
    /** 기준에서 찾기 (F5): the keys of the reference's notes as proto edit.py suggest_key finds them (the notes' lengths
        per pitch class against Temperley's major / minor key profiles, Pearson; the tuning as the lengths' circular
        mean of the centres modulo 100 c); the best three. At once, or when answerSuggestion () is called
        (suggestDeferred). */
    void suggestScale() override
    {
        ++suggestCalls;
        if (suggestDeferred)
            suggesting = true;
        else
            findKey();
        publish();
    }
    void answerSuggestion()
    {
        suggesting = false;
        findKey();
        publish();
    }
    void findKey()
    {
        static const double major[] = { 0.748, 0.060, 0.488, 0.082, 0.670, 0.460, 0.096, 0.715, 0.104, 0.366, 0.057, 0.400 };
        static const double minor[] = { 0.712, 0.084, 0.474, 0.618, 0.049, 0.460, 0.105, 0.747, 0.404, 0.067, 0.133, 0.330 };
        double s = 0.0, c = 0.0, total = 0.0;
        for (const auto& g : ev.ghosts)
        {
            const double w = g.u1 - g.u0;
            const double a = 2.0 * MathConstants<double>::pi / 100.0 * (g.centre - 100.0 * std::floor (g.centre / 100.0));
            s += w * std::sin (a);
            c += w * std::cos (a);
            total += w;
        }
        const double tuning = std::hypot (s, c) <= 1.0e-9 * total ? 0.0 : 100.0 * std::atan2 (s, c) / (2.0 * MathConstants<double>::pi);
        double hist[12] = {};
        for (const auto& g : ev.ghosts)
            hist[(((int) std::floor ((g.centre - tuning) / 100.0 + 0.5) % 12) + 12) % 12] += g.u1 - g.u0;
        auto pearson = [&] (const double* prof, int key)
        {
            double mh = 0.0, mp = 0.0;
            for (int k = 0; k < 12; ++k) { mh += hist[k] / 12.0; mp += prof[k] / 12.0; }
            double sxy = 0.0, sxx = 0.0, syy = 0.0;
            for (int k = 0; k < 12; ++k)
            {
                const double x = hist[k] - mh, y = prof[((k - key) % 12 + 12) % 12] - mp;
                sxy += x * y; sxx += x * x; syy += y * y;
            }
            return sxx > 0.0 && syy > 0.0 ? sxy / std::sqrt (sxx * syy) : 0.0;
        };
        struct Row { double r; int key, mode; };
        std::vector<Row> rows;
        for (int mode = 0; mode < 2; ++mode)
            for (int key = 0; key < 12; ++key)
                rows.push_back ({ pearson (mode == 0 ? major : minor, key), key, mode });
        std::sort (rows.begin(), rows.end(), [] (const Row& a, const Row& b)
                   { return a.r != b.r ? a.r > b.r : a.key != b.key ? a.key < b.key : a.mode < b.mode; });
        suggestions.clear();
        for (size_t i = 0; i < 3 && i < rows.size() && total > 0.0; ++i)
        {
            ui::KeySuggestion k;
            k.scale.type = rows[i].mode == 0 ? EditScale::Type::major : EditScale::Type::naturalMinor;
            k.scale.key = rows[i].key;
            k.scale.tuningCents = tuning;
            k.score = rows[i].r;
            suggestions.push_back (k);
        }
    }
    void setTrackView (bool b) override
    {
        ++trackViewCalls;
        trackViewOn = b;
        publish();
    }
    void setCompareMode (int m) override { ++compareModeCalls; lastCompareMode = m; state.compareMode = m; state.compare = m == 0; }
    void stepEvent (int d) override { ++stepCalls; lastStep = d; }
    /** The room of a note on request (a long take: EditView left it out): the fake's own rule, as build () fills it. */
    bool noteRoom (int note, EditNote& out) override
    {
        ++roomCalls;
        if (! roomsKnown || ! editing)
            return false;
        const auto full = ev.build();
        if (note < 0 || note >= (int) full->notes.size())
            return false;
        const auto& n = full->notes[(size_t) note];
        out.onsetMin = n.onsetMin;
        out.onsetFree = n.onsetFree;
        out.onsetMax = n.onsetMax;
        out.endMin = n.endMin;
        out.endFree = n.endFree;
        out.endMax = n.endMax;
        out.onsetMinWhy = n.onsetMinWhy;
        out.onsetMaxWhy = n.onsetMaxWhy;
        out.endMinWhy = n.endMinWhy;
        out.endMaxWhy = n.endMaxWhy;
        return true;
    }
    /** The attack speeds a note can reach, on request (EditView left them out). */
    bool attackRange (int note, EditNote& out) override
    {
        ++attackCalls;
        if (! editing || note < 0 || note >= (int) ev.rec.size())
            return false;
        out.attackMin = ev.rec[(size_t) note].attackMin;
        out.attackMax = ev.rec[(size_t) note].attackMax;
        return true;
    }
    /** A view of a long take: no note carries its room (the editor asks noteRoom). */
    static void dropRooms (EditView& v)
    {
        for (auto& n : v.notes)
        {
            const EditNote blank;
            n.onsetMin = blank.onsetMin;
            n.onsetFree = blank.onsetFree;
            n.onsetMax = blank.onsetMax;
            n.endMin = blank.endMin;
            n.endFree = blank.endFree;
            n.endMax = blank.endMax;
            n.onsetMinWhy = n.onsetMaxWhy = n.endMinWhy = n.endMaxWhy = RoomLimit::none;
        }
    }

    /** The committed edits changed: their view, or (holdBack: the render takes its time) the notes as they were, marked
        pending, with how far the edits put each of them from there. */
    void publishCommit()
    {
        if (! holdBack)
        {
            publish();
            return;
        }
        auto now = snap();
        auto late = [&] (std::shared_ptr<const EditView>& shown)
        {
            const auto next = eventById (now, shown->eventId)->build();
            auto v = std::make_shared<EditView> (*shown);
            v->pending = true;
            for (size_t i = 0; i < v->notes.size(); ++i)
            {
                v->notes[i].aheadCents = next->notes[i].centre - v->notes[i].centre;
                v->notes[i].aheadOnset = next->notes[i].u0 - v->notes[i].u0;
                v->notes[i].aheadEnd = next->notes[i].u1 - v->notes[i].u1;
            }
            shown = v;
        };
        late (state.edit);
        for (auto& e : state.trackEdits)
            late (e);
    }
    /** The fake event as the view's EditView (from 'from' when previewing); the track's events too in the track view. */
    void publish (const Snapshot* from = nullptr, uint32_t previewSerial = 0)
    {
        if (! editing)
        {
            state.edit = nullptr;
            state.trackEdits.clear();
            return;
        }
        const auto all = from != nullptr ? *from : snap();
        auto finish = [&] (EditView& v)
        {
            v.revision = revision;
            v.previewSerial = previewSerial;
            v.pending = previewSerial != 0;                 // (as the model says it: this is not what is committed)
            v.suggestions = suggestions;
            v.suggesting = suggesting;
        };
        auto v = all.ev.build();
        finish (*v);
        if (decorate)
            decorate (*v);
        state.edit = v;
        state.trackEdits.clear();
        if (trackViewOn)
        {
            std::vector<const FakeEvent*> order { &all.ev };
            for (const auto& o : all.others)
                order.push_back (&o);
            std::sort (order.begin(), order.end(), [] (const FakeEvent* a, const FakeEvent* b) { return a->songStart < b->songStart; });
            for (const auto* e : order)
            {
                if (e == &all.ev)
                {
                    state.trackEdits.push_back (v);
                    continue;
                }
                auto o = e->build();
                finish (*o);
                state.trackEdits.push_back (o);
            }
        }
        state.canUndo = ! history.empty();
        state.canRedo = ! redoStack.empty();
        state.undoLabel = labels.empty() ? String() : labels.back();
        state.redoLabel = redoLabels.empty() ? String() : redoLabels.back();
        int edited = 0;
        for (const auto& p : ev.pins)
            edited += p.set != 0 ? 1 : 0;
        for (const auto& o : others)
            for (const auto& p : o.pins)
                edited += p.set != 0 ? 1 : 0;
        if (state.selectedTrack >= 0 && state.selectedTrack < (int) state.tracks.size())
            state.tracks[(size_t) state.selectedTrack].editedNotes = edited;
    }
    void startEditing (const FakeEvent& e, std::vector<FakeEvent> otherEvents = {})
    {
        editing = true;
        ev = e;
        others = std::move (otherEvents);
        trackViewOn = false;
        suggestions.clear();
        suggesting = false;
        history.clear();
        redoStack.clear();
        labels.clear();
        redoLabels.clear();
        publish();
    }
    void stopEditing()
    {
        editing = false;
        decorate = nullptr;
        others.clear();
        trackViewOn = false;
        state.trackEdits.clear();
        state.edit = nullptr;
        state.canUndo = state.canRedo = false;
        for (auto& t : state.tracks)
            t.editedNotes = 0;
    }

    ViewState state;
    int roleCalls = 0, paramCalls = 0, compareCalls = 0, selectCalls = 0, lastRoleTrack = -1;
    Role lastRole = Role::automatic;
    // note editor
    FakeEvent ev;
    std::vector<FakeEvent> others;                      // the track's other events (the track view)
    bool answerUnchanged = false;       // every commit asks for what is there already
    bool editing = false, readOnlyModel = false;
    bool holdBack = false;                              // a commit's view comes only with publish () (publishCommit)
    std::function<void (EditAnswer)> onAnswer;          // the answer to a commit, as the adapter passes it to the note view
    std::function<void (EditView&)> decorate;           // a scene's extra state (banner flags, mode ...)
    std::vector<Snapshot> history, redoStack;
    std::vector<EditCommand> applied;                   // every committed command, in order
    std::vector<ui::KeySuggestion> suggestions;
    bool suggesting = false, suggestDeferred = false, trackViewOn = false;
    int suggestCalls = 0, trackViewCalls = 0, attackCalls = 0;
    std::vector<String> labels, redoLabels;
    uint64_t revision = 1;
    EditCommand lastApplied, lastPreview;
    int applyCalls = 0, previewCalls = 0, dropCalls = 0, undoCalls = 0, redoCalls = 0, compareModeCalls = 0,
        stepCalls = 0, lastCompareMode = -1, lastStep = 0;
    int roomCalls = 0;
    bool roomsKnown = true;
    std::vector<uint32_t> previewSerials;               // every preview's serial (drops too), in order
};

static std::shared_ptr<Curves> makeCurves (double seconds)
{
    auto c = std::make_shared<Curves>();
    c->step = 0.01;
    const auto n = (size_t) (seconds / c->step);
    const float nan = std::numeric_limits<float>::quiet_NaN();
    c->reference.resize (n);
    c->target.resize (n);
    c->corrected.resize (n);
    c->displacement.resize (n);
    c->confidence.resize (n);
    const float notes[] = { 6000.0f, 6200.0f, 6400.0f, 6500.0f, 6700.0f, 6500.0f, 6400.0f, 6200.0f };
    for (size_t k = 0; k < n; ++k)
    {
        const double t = (double) k * c->step;
        const double inNote = std::fmod (t, 1.5);
        const int note = (int) (t / 1.5) % 8;
        const bool voiced = inNote > 0.15 && inNote < 1.35;
        const float vib = (float) (30.0 * std::sin (2.0 * MathConstants<double>::pi * 5.5 * t));
        const float drift = (float) (40.0 * std::sin (0.7 * t + note));
        c->reference[k] = voiced ? notes[note] : nan;
        c->target[k] = voiced && inNote > 0.2 ? notes[note] + drift + vib : nan;
        c->corrected[k] = voiced && inNote > 0.2 ? notes[note] + vib * 0.9f : nan;
        c->displacement[k] = (float) (0.03 * std::sin (0.9 * t));
        c->confidence[k] = voiced ? 0.9f : 0.0f;
    }
    return c;
}

/** Curves as the real engine makes them (analysis, alignment, plan and render: the corrected curve and the applied
    displacement are the plan's): a synthetic sung reference (eight notes with vibrato) and a target with its own
    vibrato, note-centre drift, onsets 40-90 ms early or late and one phrase sung to other notes (low confidence),
    through nazori::correct () with the default parameters. */
static std::shared_ptr<const Curves> engineCurves (String& info)
{
    const double sr = 44100.0, seconds = 12.0;
    const auto n = (size_t) (sr * seconds);
    std::vector<float> ref (n, 0.0f), tgt (n, 0.0f);
    const double notes[] = { 57.0, 59.0, 61.0, 62.0, 64.0, 62.0, 61.0, 59.0 };
    const double onsetShift[] = { 0.06, -0.04, 0.08, -0.07, 0.05, -0.09, 0.04, 0.07 };
    auto sing = [&] (std::vector<float>& x, double shiftSign, bool isTarget)
    {
        double ph = 0.0;
        for (size_t i = 0; i < n; ++i)
        {
            const double t = (double) i / sr;
            const int k = juce::jlimit (0, 7, (int) (t / 1.5));
            const double t0 = 1.5 * k + 0.15 + (isTarget ? onsetShift[k] * shiftSign : 0.0);
            const double t1 = 1.5 * k + 1.35 + (isTarget ? onsetShift[(k + 3) % 8] * shiftSign : 0.0);
            double midi = notes[k];
            if (isTarget)
                midi += (k == 5 ? 3.0 : 0.3 * std::sin (0.7 * t + k));     // phrase 6: other notes
            const double vib = (isTarget ? 0.25 : 0.35) * std::sin (2.0 * MathConstants<double>::pi * (isTarget ? 6.1 : 5.4) * t);
            const double f = 440.0 * std::pow (2.0, (midi + vib - 69.0) / 12.0);
            ph += 2.0 * MathConstants<double>::pi * f / sr;
            double env = 0.0;
            if (t > t0 && t < t1)
                env = jmin (1.0, (t - t0) / 0.03, (t1 - t) / 0.05);
            double v = 0.0;
            for (int h = 1; h <= 12; ++h)
                v += std::sin (h * ph) / (double) (h * h > 4 ? h : 2);
            x[i] = (float) (0.25 * env * v);
        }
    };
    sing (ref, 0.0, false);
    sing (tgt, 1.0, true);
    const float* rp[1] = { ref.data() };
    const float* tp[1] = { tgt.data() };
    Job job;
    job.reference = { rp, 1, (int64_t) n, sr };
    job.target = { tp, 1, (int64_t) n, sr };
    JobResult r;
    const Status st = correct (job, r);
    info = String (toString (st)) + ", " + String ((int) r.curves.size()) + " points, alignment "
           + (r.alignment.reason.empty() ? String ("matched") : String (r.alignment.reason)) + ", state "
           + toString (r.state) + ", plan " + (r.plan.isIdentity() ? "identity" : "corrects");
    if (st != Status::ok)
        return nullptr;
    return std::make_shared<const Curves> (std::move (r.curves));
}

static String engineCurvesInfo;
static std::shared_ptr<const Curves> sampleCurves()
{
    static const std::shared_ptr<const Curves> c = engineCurves (engineCurvesInfo);
    return c != nullptr ? c : makeCurves (12.0);
}

static ViewState sampleState()
{
    ViewState s;
    s.araBound = true;
    TrackView lead, d1, d2;
    lead.name = "Lead Vocal";
    lead.colour = Colour (0xff3a7bd5);
    lead.hasColour = true;
    lead.role = Role::reference;
    lead.automatic = true;
    lead.numRegions = 3;
    d1.name = "Double L";
    d1.colour = Colour (0xffe0457b);
    d1.hasColour = true;
    d1.role = Role::target;
    d1.state = TrackState::done;
    d1.progress = 1.0f;
    d1.numRegions = 3;
    d1.doneRegions = 3;
    d1.matchedShare = 0.94f;
    d2.name = ko (u8"더블 오른쪽 (아주 긴 트랙 이름이 잘리는지 보기)");
    d2.role = Role::target;
    d2.state = TrackState::analysing;
    d2.progress = 0.42f;
    d2.numRegions = 2;
    s.tracks = { lead, d1, d2 };
    s.selectedTrack = 1;
    s.hasReference = true;
    s.engineIsStub = false;
    s.curves = sampleCurves();
    return s;
}

static void collect (Component& c, Array<Component*>& out)
{
    for (auto* ch : c.getChildren())
    {
        out.add (ch);
        collect (*ch, out);
    }
}

/** A text in lines of at most 'width' px, broken between its words. */
static StringArray wrapped (const String& text, const Font& font, float width)
{
    StringArray lines;
    String line;
    for (const auto& word : StringArray::fromTokens (text, " ", {}))
    {
        const auto longer = line.isEmpty() ? word : line + " " + word;
        if (line.isNotEmpty() && GlyphArrangement::getStringWidth (font, longer) > width)
        {
            lines.add (line);
            line = word;
        }
        else
            line = longer;
    }
    if (line.isNotEmpty())
        lines.add (line);
    return lines;
}

/** The hint bar has room for the whole text (in as many lines as it is high). */
static bool fitsBar (MainView& view, const String& text)
{
    const auto font = view.hintLabel.getLookAndFeel().getLabelFont (view.hintLabel);
    const auto lines = wrapped (text, font, (float) view.hintLabel.getWidth());
    for (const auto& line : lines)
        if (GlyphArrangement::getStringWidth (font, line) > (float) view.hintLabel.getWidth() + 0.5f)
            return false;
    return lines.size() <= jmax (1, (int) ((float) view.hintLabel.getHeight() / font.getHeight()));
}

/** Problems in the layout of 'view': parts outside, overlapping parts, text that does not fit, text below the
    minimum size. In the view's logical coordinates. */
static StringArray layoutProblems (Component& view, const std::vector<std::pair<String, Component*>>& parts, int& checkedTexts)
{
    StringArray problems;
    const auto area = view.getLocalBounds();
    for (const auto& [name, c] : parts)
        if (c->isVisible() && ! area.contains (c->getBounds()))
            problems.add (name + " outside the view " + c->getBounds().toString());
    for (size_t i = 0; i < parts.size(); ++i)
        for (size_t j = i + 1; j < parts.size(); ++j)
            if (parts[i].second->isVisible() && parts[j].second->isVisible()
                && parts[i].second->getBounds().intersects (parts[j].second->getBounds()))
                problems.add (parts[i].first + " overlaps " + parts[j].first);

    // every text: its own width inside its box, never smaller than the minimum font, siblings never overlapping
    Array<Component*> all;
    collect (view, all);
    checkedTexts = 0;
    for (auto* c : all)
    {
        if (! c->isShowing() && ! c->isVisible())
            continue;
        if (auto* l = dynamic_cast<Label*> (c))
        {
            if (l->getText().isEmpty() || l->getProperties().getWithDefault ("userText", false))
                continue;
            const auto font = l->getLookAndFeel().getLabelFont (*l);
            if (font.getHeight() < kMinFontHeight - 0.01f)
                problems.add ("\"" + l->getText().substring (0, 20) + "\" font " + String (font.getHeight(), 1));
            StringArray lines;
            lines.addLines (l->getText());
            for (const auto& line : lines)
                if (GlyphArrangement::getStringWidth (font, line) > (float) l->getWidth() + 0.5f && ! l->getText().contains ("\n"))
                    problems.add ("\"" + line.substring (0, 24) + "\" does not fit (" + String (GlyphArrangement::getStringWidth (font, line), 0)
                                  + " > " + String (l->getWidth()) + ")");
            ++checkedTexts;
        }
        else if (auto* b = dynamic_cast<TextButton*> (c))
        {
            const auto font = b->getLookAndFeel().getTextButtonFont (*b, b->getHeight());
            if (GlyphArrangement::getStringWidth (font, b->getButtonText()) > (float) b->getWidth() - 6.0f)
                problems.add ("button \"" + b->getButtonText() + "\" does not fit");
            ++checkedTexts;
        }
        else if (auto* bar = dynamic_cast<ShareBar*> (c); bar != nullptr && bar->isVisible())
        {
            float w = 0.0f;                     // (its name at the left, its value at the right, a little between them)
            for (const auto& t : bar->texts())
                w += GlyphArrangement::getStringWidth (frameFont (ShareBar::kTextEm), t) + (w > 0.0f ? 6.0f : 0.0f);
            if (w > (float) bar->getWidth() - 12.0f)
                problems.add ("bar \"" + bar->texts().front() + "\" does not fit (" + String (w, 0) + " > " + String (bar->getWidth() - 12) + ")");
            if (bar->getHeight() < 18)
                problems.add ("bar \"" + bar->texts().front() + "\" is " + String (bar->getHeight()) + " px high");
            ++checkedTexts;
        }
    }
    // siblings inside the track rows, the knobs and the choices must not overlap either (a part marked "overlay", the
    // note editor's modal panels and their shade, covers the others by design)
    auto overlay = [] (const Component* k) { return (bool) k->getProperties().getWithDefault ("overlay", false); };
    for (auto* c : all)
    {
        auto kids = c->getChildren();
        for (int i = 0; i < kids.size(); ++i)
            for (int j = i + 1; j < kids.size(); ++j)
                if (kids[i]->isVisible() && kids[j]->isVisible() && kids[i]->getBounds().intersects (kids[j]->getBounds())
                    && ! overlay (kids[i]) && ! overlay (kids[j])
                    && dynamic_cast<Viewport*> (c) == nullptr && dynamic_cast<ScrollBar*> (kids[i]) == nullptr
                    && dynamic_cast<ScrollBar*> (kids[j]) == nullptr && c != &view)
                    problems.add ("inside " + c->getComponentID() + String (typeid (*c).name()) + ": children overlap");
    }
    return problems;
}

//==============================================================================
// the note editor (DESIGN_edit.md 8, 11.3): every state on the fake model, gestures through the gesture API, keys,
// the inspector, the compare control, at the sizes and scales of the rest of the suite

using CheckFn = std::function<void (const String&, bool, const String&)>;

/** The note view's painted texts: each at its own width inside its box, inside the view, not on top of another. */
static StringArray canvasTextProblems (const NoteEditorView& canvas)
{
    StringArray out;
    const auto& st = canvas.lastPaint();
    const auto area = canvas.getLocalBounds().toFloat().expanded (0.5f);
    for (size_t i = 0; i < st.texts.size(); ++i)
    {
        const auto& t = st.texts[i];
        if (t.width > t.box.getWidth() + 0.5f)
            out.add ("note view text \"" + t.text + "\" does not fit (" + String (t.width, 1) + " > " + String (t.box.getWidth(), 1) + ")");
        if (! area.contains (t.box))
            out.add ("note view text \"" + t.text + "\" outside the view");
        for (size_t j = i + 1; j < st.texts.size(); ++j)
            if (t.box.intersects (st.texts[j].box))
                out.add ("note view texts overlap: \"" + t.text + "\" / \"" + st.texts[j].text + "\"");
    }
    return out;
}

// a drag of eight steps that all come at the same moment: with the real clock the view would begin to scroll by itself near an edge on a slow
// machine, and the drag would go further than asked (the checks of that scrolling have a clock of their own)
static void dragAtOnce (NoteEditorView& canvas, Point<float> a, Point<float> b, ModifierKeys mods, bool finish)
{
    const auto clock = std::exchange (canvas.clock, [now = canvas.clock()] { return now; });
    canvas.beginGesture (a, mods);
    for (int s = 1; s <= 8; ++s)
        canvas.dragGesture (a + (b - a) * ((float) s / 8.0f), mods);
    if (finish)
        canvas.endGesture (b, mods);
    canvas.clock = clock;
}

static void noteEditorTests (const String& prefix, Component& frame, MainView& view, FakeModel& model,
                             const std::function<void (int, int, float)>& applySize, const std::function<void()>& settle,
                             const CheckFn& checkFn, bool editing, bool states)
{
    say ("note editor");
    auto check = [&] (const String& what, bool ok, const String& detail = {}) { checkFn (what, ok, detail); };
    auto click = [&] (Button& b) { b.triggerClick(); settle(); };
    SharedResourcePointer<ThemeManager> theme;
    auto& panel = view.getNotePanel();
    auto& canvas = panel.canvas;
    auto& insp = panel.inspector;
    auto refresh = [&] { view.setState (model.state); settle(); };
    auto begin = [&] (const FakeEvent& e)
    {
        model.startEditing (e);
        refresh();
        canvas.fitEvent();
        refresh();
    };
    // what the hint bar shows while the mouse is on the note view (the PNGs of drags show it)
    auto showCanvasHint = [&] { view.hintLabel.setText (view.hintFor (&canvas), dontSendNotification); };
    auto png = [&] (const String& name, bool withCanvasHint = false)
    {
        // a synthetic click leaves its button pressed until it has been painted once and its 100 ms timer has run
        // (JUCE's flash; offscreen nothing paints in between): one paint, the wait, then the picture (with the
        // drag's hint if asked)
        (void) snapshot (frame);
        MessageManager::getInstance()->runDispatchLoopUntil (150);
        if (withCanvasHint)
            showCanvasHint();
        String err;
        check ("wrote " + name + ".png", savePng (frame, File (prefix + "_" + name + ".png"), err), err);
    };
    // everything laid out: the main view's parts, the editor's parts, every text, the note view's painted texts
    auto problemsNow = [&] () -> StringArray
    {
        int texts = 0;
        auto p = layoutProblems (view, view.layoutParts(), texts);
        p.addArray (layoutProblems (panel, panel.layoutParts(), texts));
        (void) snapshot (frame);
        if (canvas.isShowing())         // (a hidden note view is not painted: its last texts are old)
            p.addArray (canvasTextProblems (canvas));
        return p;
    };
    auto checkLayoutNow = [&] (const String& what)
    {
        const auto p = problemsNow();
        for (int k = 0; k < jmin (6, p.size()); ++k)
            say ("      " + p[k]);
        check (what + ": nothing outside, overlapping or cut off (the note view's texts too)", p.isEmpty(),
               String (p.size()) + " problems");
    };
    const std::tuple<int, int, float> sizes[] = { { kMinWidth, kMinHeight, 1.0f }, { 1000, 380, 1.0f }, { kMinWidth, 560, 1.0f },
                                                  { kDefaultWidth, kDefaultHeight, 0.75f }, { kDefaultWidth, kDefaultHeight, 1.0f },
                                                  { kDefaultWidth, kDefaultHeight, 2.0f }, { 1600, 1000, 1.0f }, { 2400, 1300, 1.0f } };
    auto checkSizes = [&] (const String& what)
    {
        int bad = 0;
        String first;
        for (auto [w, h, sc] : sizes)
        {
            applySize (w, h, sc);
            refresh();
            const auto p = problemsNow();
            if (! p.isEmpty() && first.isEmpty())
                first = String (w) + "x" + String (h) + " " + String (roundToInt (sc * 100.0f)) + "%: " + p[0];
            bad += p.size();
        }
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
        refresh();
        check (what + ": laid out at 8 sizes / scales without clipping or overlap", bad == 0, first);
    };
    auto fitsHintBar = [&] (const String& s) { return fitsBar (view, s); };
    auto gesture = [&] (Point<float> a, Point<float> b, ModifierKeys mods, bool finish = true) { dragAtOnce (canvas, a, b, mods, finish); };
    auto clickNote = [&] (int i, ModifierKeys mods = {})
    {
        const auto c = canvas.noteBox (i).getCentre();
        canvas.beginGesture (c, mods);
        canvas.endGesture (c, mods);
    };
    auto shown = [&] () -> const EditView& { return *canvas.shownEdit(); };
    const ModifierKeys none, alt (ModifierKeys::altModifier), shift (ModifierKeys::shiftModifier),
                       ctrl (ModifierKeys::commandModifier);

    //------------------------------------------------------------------ the main scene: notes, ghosts, pins, a selection
    theme->setTheme (ThemeId::Sakura);
    model.state = sampleState();
    model.state.params.pitchAmount = 0.7;
    model.state.params.timingAmount = 0.8;
    model.state.params.link = false;
    model.startEditing (sampleEvent());
    applySize (kDefaultWidth, kDefaultHeight, 1.0f);
    refresh();
    if (editing)
    {
    check ("note editor: shown in the curve view's place for the selected event, the 3-way compare and undo / redo in the header",
           view.showsNoteEditor() && panel.isVisible() && ! view.curveView.isVisible() && view.compareChoice.isVisible()
               && ! view.compareButton.isVisible() && view.undoButton.isVisible() && view.redoButton.isVisible()
               && view.trackList.isNarrow() && view.trackList.foldButton.isVisible());
    clickNote (2);
    refresh();
    (void) snapshot (frame);
    {
        const auto& st = canvas.lastPaint();
        const auto& e = shown();
        check ("main scene: every note (9) and ghost (8) drawn, the reference / original / final curves drawn",
               st.notes == (int) e.notes.size() && e.notes.size() == 9 && st.ghosts == 8 && st.correctedColumns > 100
                   && st.originalColumns > 100 && st.referenceColumns > 100,
               String (st.notes) + " notes, " + String (st.ghosts) + " ghosts, columns " + String (st.correctedColumns) + " / "
                   + String (st.originalColumns) + " / " + String (st.referenceColumns));
        check ("main scene: the selected note has its 2 px outline, the pinned properties their badges (5 badges: pitch, "
               "timing, drift + vibrato, strength)",
               canvas.getSelection() == std::vector<int> { 2 } && st.selected == 1 && st.badges == 5
                   && st.badgeKinds == (prop::centre | prop::onsetOut | prop::endOut | prop::drift | prop::vibrato | prop::pitchStrength),
               String (st.selected) + " outlines, " + String (st.badges) + " badges, kinds " + String::toHexString ((int) st.badgeKinds));
        check ("main scene: the note names of the lanes and the ruler's song-time labels drawn",
               std::any_of (st.texts.begin(), st.texts.end(), [] (const NoteEditorView::DrawnText& t) { return t.text == "C5" || t.text == "C6"; })
                   && std::any_of (st.texts.begin(), st.texts.end(), [] (const NoteEditorView::DrawnText& t) { return t.text.startsWith ("0:1"); }),
               String ((int) st.texts.size()) + " texts");
        const auto [quickest, longest] = paintTimes (frame, canvas);
        check ("main scene: paint time at 1040 x 640 (budget 8 ms with 300 notes, DESIGN_edit 10.2)", quickest < 50.0,
               "quickest of 5: " + String (quickest, 2) + " ms, longest " + String (longest, 2) + " ms");
        check ("main scene: the status line names the track's edits (Double L 4음 편집)",
               view.statusLabel.getText().contains (ko (u8"4음 편집")), view.statusLabel.getText());
        check ("main scene: the narrow track row shows the short status with the edit count", view.trackList.rows[1]->statusLabel.getText()
                   == ko (u8"완료 · 편집 4"), view.trackList.rows[1]->statusLabel.getText());
    }
    checkLayoutNow ("main scene 1040x640");
    png ("note_sakura_100");
    // hit testing
    {
        const auto b = canvas.noteBox (2);
        const auto body = canvas.hitAt (b.getCentre());
        const auto front = canvas.hitAt ({ b.getX() + 2.0f, b.getCentreY() });
        const auto back = canvas.hitAt ({ b.getRight() - 2.0f, b.getCentreY() });
        const auto plot = canvas.plotArea();
        const auto emptySpot = canvas.hitAt ({ plot.getX() + 4.0f, plot.getY() + 4.0f });
        check ("hit test: a note's middle -> body, its edges -> front / back (select tool), empty space -> nothing",
               body.part == NoteEditorView::Part::body && body.note == 2 && front.part == NoteEditorView::Part::front && front.note == 2
                   && back.part == NoteEditorView::Part::back && back.note == 2 && emptySpot.part == NoteEditorView::Part::none);
        canvas.setTool (EditTool::split);
        const auto b0 = canvas.noteBox (0), b1 = canvas.noteBox (1);
        const auto sep = canvas.hitAt ({ b0.getRight(), 0.5f * (b0.getCentreY() + b1.getCentreY()) });
        const auto splitBody = canvas.hitAt (b.getCentre());
        check ("hit test, split tool: the legato boundary of notes 1 / 2 -> separation, a note's middle -> body",
               sep.part == NoteEditorView::Part::separation && sep.note == 0 && splitBody.part == NoteEditorView::Part::body);
        canvas.setTool (EditTool::pitch);
        check ("hit test, pitch tool: no edges (a note's edge is its body)",
               canvas.hitAt ({ b.getX() + 2.0f, b.getCentreY() }).part == NoteEditorView::Part::body);
        canvas.setTool (EditTool::select);
    }

    //------------------------------------------------------------------ both themes and every scale
    for (auto themeId : { ThemeId::Sakura, ThemeId::Dark })
    {
        theme->setTheme (themeId);
        for (float sc : kScales)
        {
            applySize (kDefaultWidth, kDefaultHeight, sc);
            refresh();
            const String name = "note_" + String (themeName (themeId)).toLowerCase() + "_" + String (roundToInt (sc * 100.0f));
            png (name);
            checkLayoutNow (name);
        }
    }
    theme->setTheme (ThemeId::Sakura);
    applySize (kDefaultWidth, kDefaultHeight, 1.0f);
    refresh();
    checkSizes ("main scene");

    //------------------------------------------------------------------ pitch drags in each snap mode
    {
        const int k = 5;                    // D5 -4¢ (automatic, no pin), ghost D5
        const auto start = shown().notes[k];
        const double c0 = start.centre;
        const auto from = canvas.noteBox (k).getCentre();
        const auto to = from - Point<float> (0.0f, 100.0f);
        const double delta = 100.0 / canvas.laneHeight() * 100.0;
        struct Case { int mode; const char* name; ModifierKeys mods; };
        const Case cases[] = { { 0, "semitone", none }, { 0, "semitone_alt", alt }, { 1, "relative", none }, { 3, "free", none } };
        for (const auto& cs : cases)
        {
            begin (sampleEvent());
            click (*panel.snapChoice.buttons[cs.mode]);
            const int previewsBefore = model.previewCalls, appliedBefore = model.applyCalls;
            gesture (from, to, cs.mods, false);
            (void) snapshot (frame);
            const bool local = canvas.shownEdit() != model.state.edit.get();
            refresh();                                        // the composed preview arrives
            const bool composed = canvas.shownEdit() == model.state.edit.get() && model.state.edit->previewSerial != 0;
            canvas.endGesture (to, cs.mods);
            refresh();
            const auto cmd = model.lastApplied;
            {
                // the picture: the same mode, a drag of about two semitones (the note stays on screen)
                begin (sampleEvent());
                const auto picTo = from - Point<float> (0.0f, 2.35f * canvas.laneHeight());
                gesture (from, picTo, cs.mods, false);
                refresh();
                png ("note_drag_" + String (cs.name), true);
                checkLayoutNow ("note_drag_" + String (cs.name) + " (as pictured)");
                canvas.cancelGesture();
                refresh();
            }
            const double got = cmd.changes.empty() ? 0.0 : cmd.changes[0].centre;
            bool ok = model.applyCalls == appliedBefore + 1 && model.previewCalls > previewsBefore && cmd.kind == EditCommand::Kind::notes
                      && cmd.changes.size() == 1 && cmd.changes[0].index == k && cmd.changes[0].set == prop::centre && local && composed;
            String expect;
            if (cs.mode == 0 && cs.mods.isAltDown())
            {
                ok = ok && got == (double) roundToInt (c0 + delta);
                expect = "1-cent value " + String (roundToInt (c0 + delta));
            }
            else if (cs.mode == 0)
            {
                ok = ok && std::fmod (got, 100.0) == 0.0 && got == 100.0 * roundToInt ((c0 + delta) / 100.0);
                expect = "whole semitone " + String (100 * roundToInt ((c0 + delta) / 100.0));
            }
            else if (cs.mode == 1)
            {
                ok = ok && std::abs (std::fmod (got - c0, 100.0)) < 1.0e-9 && got != c0;
                expect = "whole semitones from " + String (c0, 1) + ", the cents kept";
            }
            else
            {
                ok = ok && got == (double) roundToInt (c0 + delta);
                expect = "1-cent value " + String (roundToInt (c0 + delta));
            }
            check ("pitch drag 100 px up, " + String (cs.name) + ": " + expect + "; previews while dragging (local first, then the "
                   "composed result), one applied command",
                   ok, "centre " + String (got, 2) + ", delta " + String (delta, 1) + ", local " + String ((int) local) + ", composed " + String ((int) composed));
        }
        // 기준 음: onto the ghost's centre near it; a note without a ghost falls back to semitones
        begin (sampleEvent());
        click (*panel.snapChoice.buttons[2]);
        const double ghostC = 7400.0;
        const float dy = (float) ((ghostC + 30.0 - c0) / 100.0 * canvas.laneHeight());
        gesture (from, from - Point<float> (0.0f, dy), none, false);
        refresh();
        png ("note_drag_reference", true);
        canvas.endGesture (from - Point<float> (0.0f, dy), none);
        refresh();
        const double onGhost = model.lastApplied.changes.empty() ? 0.0 : model.lastApplied.changes[0].centre;
        const auto adlib = canvas.noteBox (8).getCentre();
        const double adlibC = shown().notes[8].centre;
        gesture (adlib, adlib - Point<float> (0.0f, 2.3f * canvas.laneHeight()), none);
        refresh();
        const double fallback = model.lastApplied.changes.empty() ? 0.0 : model.lastApplied.changes[0].centre;
        check (ko (u8"pitch drag, 기준 음: lands on the ghost's centre (D5 = 7400), a note without a ghost on a semitone"),
               onGhost == ghostC && std::fmod (fallback, 100.0) == 0.0 && fallback != adlibC,
               String (onGhost, 1) + " / " + String (fallback, 1));
        click (*panel.snapChoice.buttons[0]);
        // the limit: +-1200 cents from the recording's centre
        begin (sampleEvent());
        canvas.zoomPitch (0.2, canvas.plotArea().getCentreY());
        const auto f2 = canvas.noteBox (k).getCentre();
        gesture (f2, f2 - Point<float> (0.0f, 30.0f * canvas.laneHeight()), alt, false);
        const bool clampedNow = canvas.wasClamped() && canvas.getFeedback().contains ("1200");
        const auto limitHint = canvas.getFeedback();
        canvas.endGesture (f2 - Point<float> (0.0f, 30.0f * canvas.laneHeight()), alt);
        refresh();
        check ("pitch drag 30 semitones up: clamped at the recording's centre + 1200 cents, the hint says why and fits",
               clampedNow && model.lastApplied.changes.size() == 1
                   && std::abs (model.lastApplied.changes[0].centre - (start.originalCentre + 1200.0)) < 1.0e-6 && fitsHintBar (limitHint),
               limitHint);
        canvas.fitEvent();
    }

    //------------------------------------------------------------------ double-click snaps
    {
        begin (sampleEvent());
        const int k = 6;                    // pitch strength 50 %: off the semitone
        const double c0 = shown().notes[k].centre;
        canvas.beginGesture (canvas.noteBox (k).getCentre(), none, 2);
        refresh();
        const double snapped = model.lastApplied.changes.empty() ? 0.0 : model.lastApplied.changes[0].centre;
        click (*panel.snapChoice.buttons[2]);
        canvas.beginGesture (canvas.noteBox (0).getCentre(), none, 2);
        refresh();
        const double toGhost = model.lastApplied.changes.empty() ? 0.0 : model.lastApplied.changes[0].centre;
        click (*panel.snapChoice.buttons[0]);
        check (ko (u8"double-click: 반음 snaps the centre to the nearest semitone, 기준 음 onto the ghost (A4 = 6900)"),
               snapped == 100.0 * roundToInt (c0 / 100.0) && toGhost == 6900.0, String (c0, 1) + " -> " + String (snapped, 1) + ", "
                   + String (toGhost, 1));
    }

    //------------------------------------------------------------------ time drags: the neighbours make room (decision 5)
    {
        begin (sampleEvent());
        canvas.setTool (EditTool::time);
        const int k = 8;                    // the ad-lib note: a gap before it, note 8 unedited
        const auto n8 = shown().notes[k];
        const auto n7 = shown().notes[k - 1];
        const double freeRoom = n8.u0 - n8.onsetFree, fullRoom = n8.u0 - n8.onsetMin;
        check ("free room of the ad-lib note: the gap absorbs " + String (freeRoom * 1000.0, 0) + " ms, then the previous note can "
               "give up " + String ((fullRoom - freeRoom) * 1000.0, 0) + " ms (its far edge stays)",
               freeRoom > 0.03 && fullRoom > freeRoom + 0.1 && n8.onsetMinWhy == RoomLimit::neighbourFull, {});
        const auto from = canvas.noteBox (k).getCentre();
        const double move = freeRoom + 0.12;            // past the free room, inside the neighbour's
        const auto to = from - Point<float> ((float) (move * canvas.pixelsPerSecond()), 0.0f);
        const auto before = model.state.edit;           // the event before the drag
        gesture (from, to, alt, false);                 // Alt: no snapping to a ghost onset
        (void) snapshot (frame);
        const auto& st = canvas.lastPaint();
        const auto spans = canvas.neighbourSpans (*before, { { k, n8.u0 - move, n8.u1 - move } });
        const bool neighbourShown = st.neighbourPreviews == 1 && st.roomBar && ! canvas.wasClamped();
        const bool farEdgeStays = spans.size() == 1 && spans[0].note == k - 1 && std::abs (spans[0].u0 - n7.u0) < 1.0e-9
                                  && std::abs (spans[0].u1 - (n7.u1 - (move - freeRoom))) < 2.0e-3;
        const auto localNeighbour = canvas.shownEdit()->notes[(size_t) k - 1];
        refresh();
        const auto composedNeighbour = model.state.edit->notes[(size_t) k - 1];
        png ("note_time_room", true);
        checkLayoutNow ("note_time_room (as pictured)");
        const auto roomHintNow = canvas.getFeedback();
        canvas.endGesture (to, alt);
        refresh();
        const auto& cmd = model.lastApplied;
        check ("time drag past the free room: the previous note's new span is previewed (near edge moves, far edge stays), the room "
               "bar is drawn, no clamp; the composed result agrees with the local preview",
               neighbourShown && farEdgeStays && std::abs (localNeighbour.u1 - composedNeighbour.u1) < 2.0e-3
                   && std::abs (localNeighbour.u0 - composedNeighbour.u0) < 1.0e-9,
               String (st.neighbourPreviews) + " neighbour previews, neighbour " + String (localNeighbour.u0, 3) + " .. "
                   + String (localNeighbour.u1, 3) + " (composed " + String (composedNeighbour.u1, 3) + ")");
        check ("time drag in the neighbour's room: the hint bar says the neighbour gives way, and fits",
               roomHintNow.contains (ko (u8"옆 음이 자리를")) && fitsHintBar (roomHintNow), roomHintNow);
        check ("time drag: one command pins the note's onset and end at the moved output span",
               cmd.changes.size() == 1 && cmd.changes[0].set == (prop::onsetOut | prop::endOut)
                   && std::abs (cmd.changes[0].onsetOut - (n8.u0 - move)) < 2.0e-3 && std::abs ((cmd.changes[0].endOut - cmd.changes[0].onsetOut) - (n8.u1 - n8.u0)) < 1.0e-9,
               String (cmd.changes.empty() ? 0.0 : cmd.changes[0].onsetOut, 4) + ", hint: " + roomHintNow);
        {
            // which notes give way, by the composition's rules (DESIGN_edit 7.4): A | B split C, a gap, D
            EditView e;
            const double spans4[4][2] = { { 0.0, 0.4 }, { 0.4, 0.7 }, { 0.7, 1.0 }, { 1.3, 1.6 } };
            for (const auto& s : spans4)
            {
                EditNote x;
                x.t0 = x.u0 = s[0];
                x.t1 = x.u1 = s[1];
                x.onsetFree = s[0];
                x.endFree = s[1];
                e.notes.push_back (x);
            }
            e.notes[2].splitBefore = true;
            e.notes[3].onsetFree = 1.1;                 // (the gap gives 0.2 s)
            auto say = [&canvas] (const EditView& v, std::vector<NoteEditorView::Span> moved)
            {
                String s;
                for (const auto& x : canvas.neighbourSpans (v, moved))
                    s << (s.isEmpty() ? "" : " ") << x.note << ":" << String (x.u0, 3) << "-" << String (x.u1, 3);
                return s;
            };
            const auto later = say (e, { { 0, 0.0, 0.46 } }), away = say (e, { { 0, 0.0, 0.34 } }), before = say (e, { { 3, 1.04, 1.34 } }),
                       free = say (e, { { 3, 1.2, 1.5 } });
            auto p = e;
            p.notes[2].pinned = prop::onsetOut | prop::endOut;
            const auto partPlaced = say (p, { { 0, 0.0, 0.46 } });
            p = e;
            p.notes[1].timeHandles = { { 0.5, 0.52 } };
            const auto touching = say (p, { { 0, 0.0, 0.46 } }) + " / " + say (p, { { 0, 0.0, 0.34 } }) + " / " + say (p, { { 2, 0.75, 1.0 } });
            p = e;
            p.notes[2].pinned = prop::onsetOut;
            const auto apart = say (p, { { 3, 1.04, 1.34 } });
            check ("the notes that give way in a drag: the parts of a split note go as one, up to a placed part; of a placed note that touches "
                   "only the shared separation goes along; one across a gap keeps its place",
                   later == "1:0.460-0.730 2:0.730-1.000" && away == "1:0.340-0.670 2:0.670-1.000" && before == "1:0.400-0.670 2:0.670-0.940"
                       && free.isEmpty() && partPlaced == "1:0.460-0.700" && touching == "1:0.460-0.700 / 1:0.340-0.700 / 1:0.400-0.750"
                       && apart.isEmpty(),
                   later + " | " + away + " | " + before + " | " + partPlaced + " | " + touching + " | '" + apart + "'");
        }
        // saturated: past the neighbour's stretch limit -> clamped, the hint says the neighbour cannot shrink further
        begin (sampleEvent());
        const auto far = from - Point<float> ((float) ((fullRoom + 0.25) * canvas.pixelsPerSecond()), 0.0f);
        gesture (from, far, alt, false);
        const auto satHint = canvas.getFeedback();
        const bool satClamped = canvas.wasClamped();
        canvas.endGesture (far, alt);
        refresh();
        check ("time drag past the neighbour's limit: clamped at the room's end (true saturation), the hint says the neighbour "
               "cannot shrink further, it fits the hint bar",
               satClamped && std::abs (model.lastApplied.changes[0].onsetOut - n8.onsetMin) < 1.0e-9 && satHint.contains (ko (u8"줄이거나"))
                   && fitsHintBar (satHint),
               satHint);
        // a pinned neighbour is never moved: clamped at the free room
        auto pinned = sampleEvent();
        pinned.pins[7].set = prop::onsetOut | prop::endOut;
        pinned.pins[7].onset = n7.u0;
        pinned.pins[7].end = n7.u1;
        begin (pinned);
        const auto p8 = shown().notes[k];
        gesture (from, to, alt, false);
        (void) snapshot (frame);
        const auto pinHint = canvas.getFeedback();
        const bool pinClamped = canvas.wasClamped() && canvas.lastPaint().clampMark && canvas.lastPaint().neighbourPreviews == 0;
        png ("note_time_clamp", true);
        checkLayoutNow ("note_time_clamp (as pictured)");
        canvas.endGesture (to, alt);
        refresh();
        check ("time drag toward a pinned neighbour: clamped where the gap ends (the neighbour is not moved), the clamp is marked, "
               "the hint says the neighbour is fixed and fits",
               pinClamped && p8.onsetMinWhy == RoomLimit::neighbourPinned && std::abs (p8.onsetMin - p8.onsetFree) < 1.0e-12
                   && std::abs (model.lastApplied.changes[0].onsetOut - p8.onsetFree) < 1.0e-9 && pinHint.contains (ko (u8"고정"))
                   && fitsHintBar (pinHint),
               pinHint);
        // the room ends at a protected area or a note with its own timing strength (the engine's 'held')
        {
            model.decorate = [k] (EditView& v)
            {
                auto& n = v.notes[k];
                n.onsetMin = n.onsetFree = n.frontMin = n.u0 - 0.02;
                n.onsetMinWhy = n.frontMinWhy = RoomLimit::held;
            };
            begin (sampleEvent());
            const auto h8 = shown().notes[k];
            gesture (from, to, alt, false);
            (void) snapshot (frame);
            const auto heldHint = canvas.getFeedback();
            const bool heldClamped = canvas.wasClamped();
            canvas.endGesture (to, alt);
            model.decorate = nullptr;
            refresh();
            check ("time drag toward a protected area: clamped where it would begin to give way, the hint says so and fits",
                   heldClamped && std::abs (model.lastApplied.changes[0].onsetOut - (h8.u0 - 0.02)) < 1.0e-9
                       && heldHint.contains (ko (u8"보호 구간")) && fitsHintBar (heldHint),
                   heldHint + " | " + String (model.lastApplied.changes[0].onsetOut - h8.u0, 4));
        }
        // a time drag snaps to the ghost's onset within 30 ms (without Alt): a note 60 ms late (timing knob 0 %)
        auto late = sampleEvent();
        late.timingAmount = 0.0;
        begin (late);
        const int j = 0;
        const auto nj = shown().notes[(size_t) j];
        const double ghostOnset = 0.30;
        const auto fj = canvas.noteBox (j).getCentre();
        gesture (fj, fj + Point<float> ((float) ((ghostOnset - nj.u0 + 0.012) * canvas.pixelsPerSecond()), 0.0f), none);
        refresh();
        check ("time drag of a note 60 ms late, ending 12 ms after the ghost's onset: snapped onto it",
               nj.u0 - ghostOnset > 0.05 && model.lastApplied.changes.size() == 1
                   && std::abs (model.lastApplied.changes[0].onsetOut - ghostOnset) < 1.0e-9,
               String (nj.u0, 4) + " -> " + String (model.lastApplied.changes.empty() ? 0.0 : model.lastApplied.changes[0].onsetOut, 4));
        // stretch: the back edge, limited to 2 x the recording's length
        begin (sampleEvent());
        canvas.setTool (EditTool::select);
        const auto bb = canvas.noteBox (8);
        gesture ({ bb.getRight() - 2.0f, bb.getCentreY() }, { bb.getRight() + 300.0f, bb.getCentreY() }, alt);
        refresh();
        const auto& sc = model.lastApplied.changes;
        check ("back-edge drag of the ad-lib note: the onset stays, the end stops at 2 x the recording's length, the hint says so",
               sc.size() == 1 && std::abs (sc[0].onsetOut - n8.u0) < 1.0e-12
                   && std::abs (sc[0].endOut - (n8.u0 + 2.0 * (n8.t1 - n8.t0))) < 1.0e-9 && canvas.getFeedback().contains (ko (u8"2배")),
               canvas.getFeedback());
        // the select tool decides by the first direction: horizontal = time
        begin (sampleEvent());
        const auto f5 = canvas.noteBox (5).getCentre();
        gesture (f5, f5 + Point<float> (14.0f, 1.0f), alt);
        refresh();
        check ("select tool: a mostly horizontal drag moves time, not pitch",
               model.lastApplied.changes.size() == 1 && model.lastApplied.changes[0].set == (prop::onsetOut | prop::endOut));
    }

    //------------------------------------------------------------------ a drag that ends where it started: no step
    {
        begin (sampleEvent());
        const int applied = model.applyCalls, drops = model.dropCalls;
        const auto c = canvas.noteBox (5).getCentre();
        canvas.setTool (EditTool::pitch);
        canvas.beginGesture (c, none);
        canvas.dragGesture (c - Point<float> (0.0f, 60.0f), alt);
        canvas.dragGesture (c, alt);
        canvas.endGesture (c, alt);
        refresh();
        const bool back = model.applyCalls == applied && model.dropCalls == drops + 1;
        canvas.beginGesture (c, none);
        canvas.dragGesture (c - Point<float> (0.0f, 60.0f), alt);
        canvas.keyCommand (KeyPress (KeyPress::escapeKey));
        refresh();
        check ("a drag back to its start sends no command and drops the preview; Esc during a drag cancels it the same way",
               back && model.applyCalls == applied && model.dropCalls == drops + 2 && ! canvas.isDragging());
        canvas.setTool (EditTool::select);
    }

    //------------------------------------------------------------------ drift / vibrato: drags and double-click 자동 <-> 0 %
    {
        begin (sampleEvent());
        canvas.setTool (EditTool::vibrato);
        const auto c = canvas.noteBox (2).getCentre();
        gesture (c, c - Point<float> (0.0f, 40.0f), none, false);
        refresh();
        png ("note_vibrato_drag", true);
        checkLayoutNow ("note_vibrato_drag (as pictured)");
        canvas.endGesture (c - Point<float> (0.0f, 40.0f), none);
        refresh();
        const auto vib = model.lastApplied;
        canvas.beginGesture (canvas.noteBox (2).getCentre(), none, 2);
        refresh();
        const auto toAuto = model.lastApplied;
        canvas.setTool (EditTool::drift);
        canvas.beginGesture (canvas.noteBox (5).getCentre(), none, 2);
        refresh();
        const auto toZero = model.lastApplied;
        gesture (canvas.noteBox (5).getCentre(), canvas.noteBox (5).getCentre() - Point<float> (0.0f, 400.0f), none);
        refresh();
        const auto top = model.lastApplied;
        check ("vibrato drag 40 px up: 100 % -> 140 %; double-click on a set value -> 자동; drift double-click on 자동 -> 0 %; "
               "dragged far up: 200 % (the limit)",
               vib.changes.size() == 1 && vib.changes[0].set == prop::vibrato && vib.changes[0].vibratoPct == 140.0
                   && toAuto.changes.size() == 1 && toAuto.changes[0].reset == prop::vibrato && toZero.changes.size() == 1
                   && toZero.changes[0].set == prop::drift && toZero.changes[0].driftPct == 0.0 && top.changes[0].driftPct == 200.0,
               String (vib.changes.empty() ? -1.0 : vib.changes[0].vibratoPct) + ", " + String (top.changes.empty() ? -1.0 : top.changes[0].driftPct));
        canvas.setTool (EditTool::select);
    }

    //------------------------------------------------------------------ split, merge, separation
    {
        begin (sampleEvent());
        canvas.setTool (EditTool::split);
        const auto b = canvas.noteBox (8);
        canvas.beginGesture ({ b.getX() + b.getWidth() * 0.55f, b.getCentreY() }, none);
        canvas.endGesture ({ b.getX() + b.getWidth() * 0.55f, b.getCentreY() }, none);
        refresh();
        const auto split = model.lastApplied;
        const auto n = model.state.edit->notes.size();
        const auto e0 = model.state.edit;                       // held: later refreshes replace the model's view
        canvas.beginGesture ({ b.getX() + 2.0f, b.getCentreY() }, none);
        canvas.endGesture ({ b.getX() + 2.0f, b.getCentreY() }, none);
        const auto tooClose = canvas.getFeedback();
        const auto b0 = canvas.noteBox (0), b1 = canvas.noteBox (1);
        const Point<float> sep (b0.getRight(), 0.5f * (b0.getCentreY() + b1.getCentreY()));
        canvas.beginGesture (sep, alt);
        canvas.endGesture (sep, alt);
        refresh();
        const auto separation = model.lastApplied;
        const auto b2 = canvas.noteBox (2), b3 = canvas.noteBox (3);
        canvas.beginGesture ({ b2.getRight(), 0.5f * (b2.getCentreY() + b3.getCentreY()) }, none, 2);
        refresh();
        const auto merge = model.lastApplied;
        check ("split tool: a click inside a note splits it there (input time inside its span), one too near its end is refused "
               "with a hint; Alt-click on a legato boundary makes it hard; double-click on a boundary merges",
               split.kind == EditCommand::Kind::split && n == 10 && split.time > e0->notes[8].t0 && split.time < e0->notes[9].t1
                   && tooClose.contains ("60 ms") && separation.kind == EditCommand::Kind::separation && ! separation.soft
                   && merge.kind == EditCommand::Kind::merge && merge.changes.size() == 2 && merge.changes[0].index == 2,
               String ((int) n) + " notes; " + tooClose);
        canvas.setTool (EditTool::select);
    }

    //------------------------------------------------------------------ protected areas
    {
        begin (sampleEvent());
        canvas.setTool (EditTool::protect);
        const auto plot = canvas.plotArea();
        const float x0 = canvas.xForTime (4.85), x1 = canvas.xForTime (5.30);
        gesture ({ x0, plot.getY() + 20.0f }, { x1, plot.getY() + 60.0f }, none);
        refresh();
        const auto made = model.lastApplied;
        (void) snapshot (frame);
        const bool drawn = canvas.lastPaint().areas == 1;
        png ("note_protect");
        const auto edge = canvas.hitAt ({ canvas.xForTime (model.state.edit->protectedAreas[0].u1), plot.getY() + 30.0f });
        gesture ({ canvas.xForTime (model.state.edit->protectedAreas[0].u1), plot.getY() + 30.0f },
                 { canvas.xForTime (5.45), plot.getY() + 30.0f }, none);
        refresh();
        const auto resized = model.lastApplied;
        const float mid = canvas.xForTime (0.5 * (model.state.edit->protectedAreas[0].u0 + model.state.edit->protectedAreas[0].u1));
        canvas.beginGesture ({ mid, plot.getY() + 30.0f }, none);
        canvas.endGesture ({ mid, plot.getY() + 30.0f }, none);
        const bool selectedArea = canvas.getSelectedArea() == 0;
        canvas.keyCommand (KeyPress (KeyPress::deleteKey));
        refresh();
        const auto removed = model.lastApplied;
        check ("protect tool: a drag makes a protected area (drawn hatched), its edge drags resize it, Delete removes the selected one",
               made.kind == EditCommand::Kind::protect && std::abs (made.u0 - 4.85) < 0.01 && std::abs (made.u1 - 5.30) < 0.01 && drawn
                   && edge.part == NoteEditorView::Part::areaEnd && resized.kind == EditCommand::Kind::resizeArea
                   && std::abs (resized.u1 - 5.45) < 0.01 && selectedArea && removed.kind == EditCommand::Kind::unprotect
                   && model.state.edit->protectedAreas.empty(),
               String (made.u0, 3) + " .. " + String (made.u1, 3) + ", resized to " + String (resized.u1, 3));
        canvas.setTool (EditTool::select);
    }

    //------------------------------------------------------------------ rubber band, Ctrl / Shift clicks
    {
        begin (sampleEvent());
        const auto plot = canvas.plotArea();
        const float x0 = canvas.xForTime (1.5), x1 = canvas.xForTime (3.2);
        gesture ({ x0, plot.getY() + 2.0f }, { x1, plot.getBottom() - 2.0f }, none);
        const auto band = canvas.getSelection();
        clickNote (8, ctrl);
        const auto withCtrl = canvas.getSelection();
        clickNote (0);
        clickNote (3, shift);
        const auto range = canvas.getSelection();
        check ("rubber band selects the notes it touches; Ctrl+click adds one; Shift+click selects the range",
               band == std::vector<int> { 2, 3, 4 } && withCtrl == std::vector<int> { 2, 3, 4, 8 } && range == std::vector<int> { 0, 1, 2, 3 },
               String (band.size()) + " / " + String (withCtrl.size()) + " / " + String (range.size()));
    }

    //------------------------------------------------------------------ keys (8.5)
    {
        begin (sampleEvent());
        clickNote (5);
        struct K { int key; EditTool tool; };
        const K tools[] = { { 'p', EditTool::pitch }, { 'd', EditTool::drift }, { 'm', EditTool::vibrato }, { 't', EditTool::time },
                            { 's', EditTool::split }, { 'r', EditTool::protect }, { 'v', EditTool::select } };
        bool toolsOk = true;
        for (const auto& k : tools)
            toolsOk = toolsOk && canvas.keyCommand (KeyPress (k.key)) && canvas.getTool() == k.tool
                      && panel.toolButtons[(int) k.tool]->getToggleState();
        const bool spaceFree = ! canvas.keyCommand (KeyPress (KeyPress::spaceKey)) && ! canvas.keyCommand (KeyPress ('q'))
                               && ! canvas.keyCommand (KeyPress (KeyPress::F5Key));
        const int u = model.undoCalls, rd = model.redoCalls;
        canvas.keyCommand (KeyPress ('z', ModifierKeys::commandModifier, 0));
        canvas.keyCommand (KeyPress ('z', ModifierKeys (ModifierKeys::commandModifier | ModifierKeys::shiftModifier), 0));
        canvas.keyCommand (KeyPress ('y', ModifierKeys::commandModifier, 0));
        const bool undoKeys = model.undoCalls == u + 1 && model.redoCalls == rd + 2;
        canvas.keyCommand (KeyPress ('1'));
        const int m1 = model.lastCompareMode;
        canvas.keyCommand (KeyPress ('2'));
        const int m2 = model.lastCompareMode;
        canvas.keyCommand (KeyPress ('3'));
        const int m3 = model.lastCompareMode;
        check ("keys: V P D M T S R pick the tools (and the toolbar follows); Space, Q and F5 are not used (the host gets them); "
               "Ctrl+Z undo, Ctrl+Shift+Z / Ctrl+Y redo; 1 / 2 / 3 compare 원본 / 자동 / 최종",
               toolsOk && spaceFree && undoKeys && m1 == 0 && m2 == 1 && m3 == 2);
        refresh();
        clickNote (5);
        const double c5 = shown().notes[5].centre;
        canvas.keyCommand (KeyPress (KeyPress::upKey));
        refresh();
        const double up = model.lastApplied.changes[0].centre;
        canvas.keyCommand (KeyPress (KeyPress::downKey, ModifierKeys::altModifier, 0));
        refresh();
        const double altDown = model.lastApplied.changes[0].centre;
        const double u5 = shown().notes[5].u0;
        canvas.keyCommand (KeyPress (KeyPress::leftKey));
        refresh();
        const double left = model.lastApplied.changes[0].onsetOut;
        const bool a = canvas.keyCommand (KeyPress ('a', ModifierKeys::commandModifier, 0));
        const auto all = canvas.getSelection().size();
        canvas.keyCommand (KeyPress (KeyPress::escapeKey));
        const bool cleared = canvas.getSelection().empty();
        const bool escUnused = ! canvas.keyCommand (KeyPress (KeyPress::escapeKey));
        clickNote (1);
        canvas.keyCommand (KeyPress (KeyPress::deleteKey));
        refresh();
        const auto del = model.lastApplied;
        check ("keys: up = +1 semitone, Alt+down = -1 cent, left = -10 ms (clamped to the room); Ctrl+A all notes, Esc deselects (a "
               "second Esc is not used), Delete resets the selection to automatic",
               up == c5 + 100.0 && altDown == up - 1.0 && std::abs (left - (u5 - 0.010)) < 1.0e-9 && a && all == 9 && cleared && escUnused
                   && del.changes.size() == 1 && del.changes[0].reset == prop::editable,
               String (up, 1) + " / " + String (altDown, 1) + " / " + String (left, 4));
        // the real key path: the component's keyPressed is the gesture API's keyCommand
        const bool viaComponent = canvas.keyPressed (KeyPress ('t')) && canvas.getTool() == EditTool::time
                                  && ! canvas.keyPressed (KeyPress (KeyPress::spaceKey));
        canvas.setTool (EditTool::select);
        check ("keys through the component (keyPressed): the same; Space returned to the host", viaComponent);
        check ("the note view takes keyboard focus on a click", canvas.getWantsKeyboardFocus());
    }

    //------------------------------------------------------------------ what the hint bar says over each part of the view
    {
        auto far = sampleEvent();
        far.rec[5].centre = 7000.0f;           // sung a major third under its ghost (D5): the ghost shows on its own
        begin (far);
        auto hintAt = [&] (Point<float> p) { return canvas.hoverHintAt (p); };
        const auto onNote = hintAt (canvas.noteBox (4).getCentre());
        const auto plot = canvas.plotArea();
        const auto& g0 = model.state.edit->ghosts[5];
        const auto ghostSpot = Point<float> (canvas.xForTime (0.5 * (g0.u0 + g0.u1)), canvas.yForCents (g0.centre));
        const auto onGhost = canvas.hitAt (ghostSpot).note < 0 ? hintAt (ghostSpot) : String();
        const auto onStrip = hintAt (canvas.stripArea().getCentre());
        const auto onRuler = hintAt (canvas.rulerArea().getCentre());
        const auto onLanes = hintAt ({ plot.getX() + 3.0f, plot.getY() + 3.0f });
        bool fits = true;
        for (const auto& h : { onNote, onGhost, onStrip, onRuler })
            fits = fits && fitsHintBar (h);
        check ("hover hints: a note (its pitch, the recording's, what the colours mean), a ghost (the reference's note), the "
               "박자 띠, the ruler; nothing over empty lanes; all fit the hint bar",
               onNote.contains (pitchText (shown().notes[4].centre)) && onNote.contains (ko (u8"회색")) && onGhost.contains (ko (u8"기준 음"))
                   && onStrip.contains (ko (u8"박자 띠")) && onRuler.contains (ko (u8"휠")) && onLanes.isEmpty() && fits,
               onNote + " | " + onGhost);
        (void) snapshot (frame);
        const auto& texts = canvas.lastPaint().texts;
        check ("the 박자 띠 is labelled in the gutter", std::any_of (texts.begin(), texts.end(),
               [] (const NoteEditorView::DrawnText& t) { return t.text == ko (u8"박자"); }));
        // wheel: Ctrl = zoom time, Alt = zoom pitch, Shift = scroll time, plain = scroll pitch; H fits, Z zooms to the selection
        auto src = Desktop::getInstance().getMainMouseSource();
        auto wheel = [&] (ModifierKeys mods, float dy)
        {
            const auto c = canvas.plotArea().getCentre();
            MouseWheelDetails w;
            w.deltaX = 0.0f;
            w.deltaY = dy;
            w.isReversed = false;
            w.isSmooth = false;
            w.isInertial = false;
            const Time t (Time::currentTimeMillis());
            canvas.mouseWheelMove (MouseEvent (src, c, mods, MouseInputSource::defaultPressure, MouseInputSource::defaultOrientation,
                                               MouseInputSource::defaultRotation, MouseInputSource::defaultTiltX,
                                               MouseInputSource::defaultTiltY, &canvas, &canvas, t, c, t, 1, false), w);
        };
        const double pps = canvas.pixelsPerSecond(), lane = canvas.laneHeight(), top = canvas.topCents(), start = canvas.viewStart();
        wheel (ctrl, 0.25f);
        const bool zoomed = canvas.pixelsPerSecond() > pps * 1.2;
        wheel (shift, -0.25f);
        const bool scrolled = canvas.viewStart() > start;
        wheel (none, 0.25f);
        const bool pitchScrolled = canvas.topCents() > top;
        wheel (alt, 0.25f);
        const bool pitchZoomed = canvas.laneHeight() > lane;
        canvas.keyCommand (KeyPress ('h'));
        const bool fitAgain = std::abs (canvas.pixelsPerSecond() - pps) < 1.0e-6 && std::abs (canvas.laneHeight() - lane) < 1.0e-4f;
        clickNote (4);
        canvas.keyCommand (KeyPress ('z'));
        const auto box = canvas.noteBox (4);
        const bool zoomSel = canvas.pixelsPerSecond() > pps * 3.0 && canvas.plotArea().contains (box);
        canvas.keyCommand (KeyPress ('h'));
        check ("wheel: Ctrl zooms time, Shift scrolls time, plain scrolls pitch, Alt zooms pitch; H fits the event again; Z zooms "
               "to the selected note (it stays in view)",
               zoomed && scrolled && pitchScrolled && pitchZoomed && fitAgain && zoomSel);
        // the time tool's double-click: the note's onset onto its ghost's onset
        auto late = sampleEvent();
        late.timingAmount = 0.0;
        begin (late);
        canvas.setTool (EditTool::time);
        canvas.beginGesture (canvas.noteBox (0).getCentre(), none, 2);
        refresh();
        canvas.setTool (EditTool::select);
        check ("time tool, double-click: the note's onset onto its ghost's onset (0.30 s), its length kept",
               model.lastApplied.changes.size() == 1 && std::abs (model.lastApplied.changes[0].onsetOut - 0.30) < 1.0e-9
                   && std::abs ((model.lastApplied.changes[0].endOut - model.lastApplied.changes[0].onsetOut) - (0.86 - 0.36)) < 1.0e-9,
               String (model.lastApplied.changes.empty() ? 0.0 : model.lastApplied.changes[0].onsetOut, 4));
    }

    //------------------------------------------------------------------ the mouse path: real mouse events reach the gesture API
    {
        begin (sampleEvent());
        auto src = Desktop::getInstance().getMainMouseSource();
        int64 clock = Time::currentTimeMillis();
        auto ev = [&] (Point<float> pos, Point<float> down, ModifierKeys mods, int clicks, bool dragged)
        {
            const Time t (++clock);
            return MouseEvent (src, pos, mods.withFlags (ModifierKeys::leftButtonModifier), MouseInputSource::defaultPressure,
                               MouseInputSource::defaultOrientation, MouseInputSource::defaultRotation, MouseInputSource::defaultTiltX,
                               MouseInputSource::defaultTiltY, &canvas, &canvas, t, down, t, clicks, dragged);
        };
        canvas.setTool (EditTool::pitch);
        const auto a = canvas.noteBox (3).getCentre(), b = a - Point<float> (0.0f, 3.0f * canvas.laneHeight());
        const int before = model.applyCalls;
        canvas.mouseDown (ev (a, a, none, 1, false));
        for (int s = 1; s <= 6; ++s)
            canvas.mouseDrag (ev (a + (b - a) * ((float) s / 6.0f), a, none, 1, true));
        canvas.mouseUp (ev (b, a, none, 1, true));
        refresh();
        check ("mouse events: a drag with the pitch tool sends one pitch command (+3 semitones)",
               model.applyCalls == before + 1 && model.lastApplied.changes.size() == 1
                   && std::abs (model.lastApplied.changes[0].centre - 100.0 * roundToInt ((sampleEvent().build()->notes[3].centre + 300.0) / 100.0)) < 1.0e-9,
               String (model.lastApplied.changes.empty() ? 0.0 : model.lastApplied.changes[0].centre, 1));
        canvas.setTool (EditTool::select);
    }

    //------------------------------------------------------------------ the inspector (8.4)
    {
        begin (sampleEvent());
        clickNote (4);
        refresh();
        check ("inspector, one note (vibrato 140 %, drift 0 %): its values, 원래 / 자동 under the pitch, ↺ only where edited",
               panel.inspectorTitle.getText() == ko (u8"1음 선택") && insp.vibratoValue.getText() == "140 %" && insp.driftValue.getText() == "0 %"
                   && insp.pitchValue.getText() == pitchText (shown().notes[4].centre) && insp.originalLabel.getText() == ko (u8"원래 ") + pitchText (7631.0)
                   && insp.timingValue.getText() == "0 ms" && insp.lengthValue.getText() == "100 %" && insp.pitchStrengthValue.getText() == ko (u8"자동")
                   && insp.vibratoReset.isEnabled() && ! insp.pitchReset.isEnabled(),
               insp.pitchValue.getText() + " | " + insp.originalLabel.getText() + " | " + insp.autoLabel.getText() + " | "
                   + insp.vibratoValue.getText() + " | " + insp.timingValue.getText());
        png ("note_inspector");
        checkLayoutNow ("inspector, one note");
        {
            // at the default size every row and button of the inspector shows without scrolling
            auto inView = [&] (Component& c) { return panel.inspectorView.getViewArea().contains (c.getBounds()); };
            check ("inspector at 1040x640: every value and button visible without scrolling",
                   inView (insp.timingStrengthValue) && inView (insp.resetButton) && inView (insp.matchButton) && inView (insp.offButton),
                   panel.inspectorView.getViewArea().toString() + " / " + insp.offButton.getBounds().toString());
        }
        clickNote (3);
        clickNote (5, shift);
        refresh();
        check ("inspector, three notes: mixed values show —, equal ones their value",
               panel.inspectorTitle.getText() == ko (u8"3음 선택") && insp.pitchValue.getText() == ko (u8"—")
                   && insp.vibratoValue.getText() == ko (u8"—") && insp.pitchStrengthValue.getText() == ko (u8"자동"),
               insp.pitchValue.getText() + " | " + insp.vibratoValue.getText());
        png ("note_inspector_multi");
        // typed values
        clickNote (0);
        refresh();
        auto type = [&] (ValueField& f, const String& text)
        {
            // what a user does: double-click (the editor opens), type, Return / click elsewhere (the editor closes)
            f.showEditor();
            if (auto* ed = f.getCurrentTextEditor())
                ed->setText (text, false);
            f.hideEditor (false);
            settle();
            refresh();
        };
        type (insp.pitchValue, "A4 +3");
        const double typedAbs = model.lastApplied.changes[0].centre;
        type (insp.pitchValue, "+2");
        const double typedRel = model.lastApplied.changes[0].centre;
        type (insp.pitchValue, "-30c");
        const double typedCents = model.lastApplied.changes[0].centre;
        type (insp.pitchValue, "a#4+12");
        const double typedNoSpace = model.lastApplied.changes[0].centre;
        type (insp.pitchValue, "Bb4 -5");
        const double typedFlat = model.lastApplied.changes[0].centre;
        type (insp.vibratoValue, "60");
        const auto vib = model.lastApplied.changes[0];
        type (insp.timingValue, "+25");
        const auto tim = model.lastApplied.changes[0];
        const auto n0 = shown().notes[0];
        check ("inspector typing: A4 +3 = 6903, +2 = two semitones up, -30c = 30 cents down, a#4+12 = 7012, Bb4 -5 = 6995, "
               "vibrato 60 %, 박자 +25 ms from the automatic onset",
               typedAbs == 6903.0 && typedRel == 7103.0 && typedCents == 7073.0 && typedNoSpace == 7012.0 && typedFlat == 6995.0
                   && vib.set == prop::vibrato && vib.vibratoPct == 60.0
                   && tim.set == (prop::onsetOut | prop::endOut) && std::abs (tim.onsetOut - (n0.autoU0 + 0.025)) < 1.0e-9,
               String (typedAbs, 1) + " / " + String (typedRel, 1) + " / " + String (typedCents, 1) + " / " + String (tim.onsetOut, 4));
        // drags on a value: previews, then one command
        const int previews = model.previewCalls, applies = model.applyCalls;
        insp.pitchStrengthValue.onDrag (-40.0f, false);
        insp.pitchStrengthValue.onDrag (-50.0f, false);
        const bool previewed = model.previewCalls == previews + 2 && canvas.isDragging();
        insp.pitchStrengthValue.onDragEnd();
        refresh();
        const auto ps = model.lastApplied.changes[0];
        check ("inspector drag on 음정 강도 (연동 off): previews while dragging, one command at the end: 70 % - 50 = 20 %",
               previewed && model.applyCalls == applies + 1 && ps.set == prop::pitchStrength && std::abs (ps.pitchStrength - 0.2) < 1.0e-9,
               String (ps.pitchStrength, 3));
        click (insp.linkButton);
        insp.timingStrengthValue.onDrag (20.0f, false);
        insp.timingStrengthValue.onDragEnd();
        refresh();
        const auto linked = model.lastApplied.changes[0];
        click (insp.linkButton);
        check ("inspector 연동 on: a strength drag moves both strengths by the same amount",
               linked.set == (prop::pitchStrength | prop::timingStrength) && std::abs (linked.pitchStrength - 0.4) < 1.0e-9
                   && std::abs (linked.timingStrength - 1.0) < 1.0e-9,
               String (linked.pitchStrength, 3) + " / " + String (linked.timingStrength, 3));
        click (insp.matchButton);
        refresh();
        const auto match = model.lastApplied.changes[0];
        click (insp.offButton);
        refresh();
        const auto offC = model.lastApplied.changes[0];
        click (insp.vibratoReset);
        refresh();
        const auto rowReset = model.lastApplied.changes[0];
        click (insp.resetButton);
        refresh();
        const auto all = model.lastApplied.changes[0];
        check (ko (u8"inspector buttons: [기준에 맞추기] strengths 100 %, [보정 끄기] 0 %, ↺ of 비브라토 resets only it, "
                   "[자동으로 되돌리기] every property"),
               match.set == (prop::pitchStrength | prop::timingStrength) && match.pitchStrength == 1.0 && match.timingStrength == 1.0
                   && offC.pitchStrength == 0.0 && offC.timingStrength == 0.0 && rowReset.reset == prop::vibrato && rowReset.set == 0
                   && all.reset == prop::editable);
        {
            const auto menu = insp.createResetMenu();
            int items = 0;
            for (PopupMenu::MenuItemIterator it (menu); it.next();)
                items += it.getItem().itemID > 0 ? 1 : 0;
            insp.resetMenuChosen (6);
            const auto boundaries = model.lastApplied;
            insp.resetMenuChosen (10);
            const auto event = model.lastApplied;
            insp.resetMenuChosen (11);
            const auto track = model.lastApplied;
            refresh();
            check (ko (u8"inspector menu 종류별로 되돌리기: 6 kinds + 이 이벤트 / 이 트랙; 나눔·합침, event and track resets"),
                   items == 8 && boundaries.kind == EditCommand::Kind::resetBoundaries && event.kind == EditCommand::Kind::resetEvent
                       && track.kind == EditCommand::Kind::resetTrack,
                   String (items) + " items");
        }
        // hints of the inspector and the toolbar fit the hint bar
        bool hintsFit = true;
        String longHint;
        Array<Component*> all2;
        std::function<void (Component&)> walk = [&] (Component& c) { for (auto* ch : c.getChildren()) { all2.add (ch); walk (*ch); } };
        walk (panel);
        for (auto* c : all2)
            if (c->getProperties().contains ("hint") && ! fitsHintBar (view.hintFor (c)))
            {
                hintsFit = false;
                longHint = view.hintFor (c);
            }
        check ("every hint of the note editor fits the hint bar at 100 %", hintsFit, longHint);
    }

    //------------------------------------------------------------------ compare 원본 / 자동 / 최종 (8.6), undo / redo, events
    {
        begin (sampleEvent());
        const char* names[] = { "note_compare_original", "note_compare_auto", "note_compare_final" };
        bool ok = true;
        String texts;
        for (int m = 0; m < 3; ++m)
        {
            model.decorate = [m] (EditView& e) { e.automaticPending = m == 1; };
            model.publish();
            click (*view.compareChoice.buttons[m]);
            refresh();
            ok = ok && model.lastCompareMode == m && view.compareChoice.getSelected() == m;
            texts << view.statusLabel.getText() << " | ";
            png (names[m]);
        }
        check ("compare buttons send 0 / 1 / 2; the status line says 원본 재생 중 / 자동 보정만 (준비 중) / nothing",
               ok && texts.contains (ko (u8"원본 재생 중 ·")) && texts.contains (ko (u8"자동 보정만 (준비 중)")),
               texts);
        model.decorate = nullptr;
        model.publish();
        refresh();
        const bool startDisabled = ! view.undoButton.isEnabled() && ! view.redoButton.isEnabled();
        clickNote (5);
        canvas.keyCommand (KeyPress (KeyPress::upKey));
        refresh();
        const bool afterEdit = view.undoButton.isEnabled() && ! view.redoButton.isEnabled()
                               && view.hintFor (&view.undoButton).contains (ko (u8"음높이"));
        click (view.undoButton);
        refresh();
        const bool afterUndo = ! view.undoButton.isEnabled() && view.redoButton.isEnabled();
        click (view.redoButton);
        refresh();
        check ("undo / redo buttons: disabled with no history, enabled after an edit (the hint names it), redo after undo",
               startDisabled && afterEdit && afterUndo && view.undoButton.isEnabled() && model.undoCalls > 0 && model.redoCalls > 0);
        // events: 이전 / 다음
        click (panel.prevButton);
        click (panel.nextButton);
        const bool steps = model.stepCalls >= 2 && model.lastStep == 1 && panel.eventLabel.getText() == "2/5";
        auto first = sampleEvent();
        first.index = 0;
        begin (first);
        const bool firstDisabled = ! panel.prevButton.isEnabled() && panel.nextButton.isEnabled() && panel.eventLabel.getText() == "1/5";
        check ("이전 / 다음: send -1 / +1, the event's place shows (2/5), 이전 disabled on the first event", steps && firstDisabled,
               panel.eventLabel.getText());
    }

    }   // editing

    //------------------------------------------------------------------ states and messages (8.7), each at 8 sizes
    if (states)
    {
    struct Scene
    {
        const char* png;
        std::function<void (FakeEvent&)> event;
        std::function<void (EditView&)> view;
        const char* banner;
        bool editable;
        std::function<void (ViewState&)> tracks;        // the track rows as the model would show them in that state
    };
    const Scene scenes[] = {
        { "note_gated", [] (FakeEvent& e) { e.takeState = TakeState::referenceMismatch; }, nullptr,
          u8"기준과 맞지 않아 자동 보정 안 함 · 수동 편집만 적용", true,
          [] (ViewState& s) { s.tracks[1].gatedRegions = 1; s.tracks[1].doneRegions = 1; s.tracks[1].takeState = TakeState::referenceMismatch;
                              s.tracks[1].matchedShare = 0.31f; } },
        { "note_manual_only", [] (FakeEvent& e) { e.noReference = true; }, nullptr, u8"기준 없음 · 수동 편집만", true },
        { "note_shared", nullptr, [] (EditView& v) { v.shared = true; }, u8"공유 이벤트: 편집이 복사본에도 적용됩니다", true },
        { "note_orphans", [] (FakeEvent& e)
          {
              e.orphans = { { 1.02, 1.30, 7071.0f, prop::centre }, { 2.40, 2.66, 7380.0f, prop::onsetOut | prop::endOut },
                            { 4.95, 5.20, 7090.0f, prop::gain | prop::formant | prop::transitionIn | prop::attack | prop::detail } };
          }, nullptr, u8"편집 3개를 이 이벤트의 음에 다시 붙이지 못했습니다", true },
        { "note_apply_failed", nullptr, [] (EditView& v) { v.applyFailed = true; }, u8"편집 반영 실패 · 다시 시도 중", true },
        { "note_unreadable", nullptr, [] (EditView& v) { v.editsUnreadable = true; }, u8"편집 기록을 읽지 못했습니다", true },
        { "note_lost", nullptr, [] (EditView& v) { v.headLostSeconds = 0.12f; }, u8"앞 0.12초 잘림", true },
        { "note_far_off", nullptr, [] (EditView& v) { v.offBySeconds = -1.02f; v.headLostSeconds = 0.12f; }, u8"기준보다 1.02초 늦음 — 이벤트를 그만큼 앞으로 옮기세요", true,
          [] (ViewState& s) { s.tracks[1].offBySeconds = -1.02f; s.tracks[1].offRegions = 2; s.tracks[1].headLostSeconds = 0.12f; } },
        { "note_readonly", [] (FakeEvent& e) { e.mode = EditMode::readOnly; }, nullptr, u8"읽기 전용", false },
        { "note_reference", [] (FakeEvent& e) { e.ofReference = true; }, nullptr, u8"기준 트랙 — 여기서 고친 음을 다른 트랙이 따라갑니다", true,
          [] (ViewState& s) { s.tracks[0].editedNotes = 4; } },
        { "note_analysing", [] (FakeEvent& e) { e.mode = EditMode::analysing; e.rec.clear(); e.pins.clear(); e.ghosts.clear(); },
          [] (EditView& v) { v.progress = 0.42f; }, u8"분석 중 42%", false,
          [] (ViewState& s) { s.tracks[1].state = TrackState::analysing; s.tracks[1].progress = 0.42f; } },
        { "note_waiting", [] (FakeEvent& e) { e.mode = EditMode::analysing; e.rec.clear(); e.pins.clear(); e.ghosts.clear(); },
          [] (EditView& v) { v.message = ko (u8"오디오 대기 중"); }, u8"오디오 대기 중 — 분석이 끝나면", false,
          [] (ViewState& s) { s.tracks[1].state = TrackState::waiting; } },
        { "note_error", [] (FakeEvent& e) { e.mode = EditMode::unavailable; e.rec.clear(); e.pins.clear(); e.ghosts.clear(); },
          [] (EditView& v) { v.message = ko (u8"오류 — 오디오를 읽지 못해 편집할 수 없습니다"); }, u8"오디오를 읽지 못해", false,
          [] (ViewState& s) { s.tracks[1].state = TrackState::readError; } },
        { "note_empty", [] (FakeEvent& e) { e.rec.clear(); e.pins.clear(); }, nullptr, nullptr, true } };
    const auto plainTracks = sampleState().tracks;
    for (const auto& sc : scenes)
    {
        auto e = sampleEvent();
        if (sc.event)
            sc.event (e);
        auto setup = [&]
        {
            model.decorate = sc.view;
            model.state.tracks = plainTracks;
            model.state.selectedTrack = String (sc.png) == "note_reference" ? 0 : 1;
            model.startEditing (e);
            if (sc.tracks)
                sc.tracks (model.state);
            applySize (kDefaultWidth, kDefaultHeight, 1.0f);
            refresh();
            canvas.fitEvent();
            if (! e.rec.empty())
                clickNote (2);
            refresh();
        };
        setup();
        (void) snapshot (frame);
        const auto bannerText = panel.bannerLabel.isVisible() ? panel.bannerLabel.getText() : String();
        const String want = sc.banner != nullptr ? ko (sc.banner) : String();
        const bool bannerOk = want.isEmpty() ? bannerText.isEmpty() : bannerText.contains (want);
        const auto bannerHint = view.hintFor (&panel.bannerLabel);
        // an edit attempt: allowed where editable, refused with the reason elsewhere
        const int applies = model.applyCalls;
        if (! e.rec.empty())
        {
            canvas.setTool (EditTool::select);
            const auto c = canvas.noteBox (2).getCentre();
            gesture (c, c - Point<float> (0.0f, 40.0f), none);
            refresh();
        }
        const bool edited = model.applyCalls > applies;
        const bool editOk = e.rec.empty() || (sc.editable ? edited : ! edited && canvas.getFeedback().isNotEmpty());
        const auto& st = canvas.lastPaint();
        String extra;
        bool extraOk = true;
        const String name (sc.png);
        if (name == "note_gated")
            extraOk = insp.gatedNote.isVisible() && st.ghosts == 8;
        else if (name == "note_manual_only" || name == "note_reference")
            extraOk = st.ghosts == 0 && insp.gatedNote.isVisible() && insp.gatedNote.getText() == (name == "note_reference"
                          ? ko (u8"기준 트랙: 강도 효과 없음") : ko (u8"기준 없음: 강도 효과 없음")) && fitsHintBar (view.hintFor (&insp.gatedNote));
        else if (name == "note_orphans")
        {
            const auto menu = panel.createOrphanMenu();
            int items = 0;
            String lastEdit;
            for (PopupMenu::MenuItemIterator it (menu); it.next();)
            {
                items += it.getItem().itemID != 0 ? 1 : 0;
                if (it.getItem().itemID >= 100)
                    lastEdit = it.getItem().text;
            }
            panel.orphanMenuChosen (1);
            extraOk = panel.bannerButton.isVisible() && items == 4 && model.lastApplied.kind == EditCommand::Kind::clearOrphans
                      && lastEdit.endsWith (ko (u8": 볼륨, 포먼트, 전환 속도, 어택, 디테일"));
            extra = String (items) + " menu items, " + lastEdit;
        }
        else if (name == "note_readonly" || name == "note_analysing" || name == "note_waiting" || name == "note_error")
        {
            extraOk = ! panel.toolButtons[(int) EditTool::pitch]->isEnabled() && panel.toolButtons[(int) EditTool::select]->isEnabled();
            if (name == "note_analysing" || name == "note_error")
                extraOk = extraOk && st.emptyText;
        }
        else if (name == "note_empty")
            extraOk = st.emptyText && st.notes == 0;
        check (String (sc.png) + ": the banner says \"" + want + "\"" + (want.isNotEmpty() ? ", its hint explains it and fits" : String())
                   + (sc.editable ? ", edits still apply" : ", edits are refused with the reason"),
               bannerOk && editOk && extraOk && (want.isEmpty() || (bannerHint != MainView::defaultHint() && fitsHintBar (bannerHint))),
               bannerText + " | " + bannerHint + " | " + extra);
        // the state's own PNG with the edit undone (a clean picture of the state), checked as pictured
        setup();
        png (sc.png);
        checkLayoutNow (String (sc.png) + " (as pictured)");
        checkSizes (sc.png);
    }
    model.decorate = nullptr;
    model.state.tracks = plainTracks;
    model.state.selectedTrack = 1;

    //------------------------------------------------------------------ notes that were not corrected (EditNote::autoWeight)
    {
        model.decorate = [] (EditView& v)
        {
            v.notes[2].autoWeight = 0.0;
            v.notes[2].autoLeftCents = -38.0;
            v.notes[4].autoWeight = 0.0;
            v.notes[4].autoLeftCents = 21.0;
            v.notes[1].autoWeight = 0.0;            // nothing to hear
            v.notes[1].autoLeftCents = 6.0;
        };
        begin (sampleEvent());
        clickNote (2);
        refresh();
        const auto one = insp.gatedNote.isVisible() ? insp.gatedNote.getText() : String();
        const auto hover = canvas.hoverHintAt (canvas.noteBox (2).getCentre());
        const auto plainHover = canvas.hoverHintAt (canvas.noteBox (1).getCentre());
        png ("note_doubtful");
        checkLayoutNow ("a doubtful note");
        checkSizes ("a doubtful note");
        const auto shown = canvas.shownEdit()->notes[2];
        click (insp.matchButton);
        refresh();
        const auto matched = model.lastApplied.changes[0];
        check (ko (u8"[기준에 맞추기] on such a note gives it the reference's pitch, besides the strengths"),
               matched.index == 2 && matched.set == (prop::pitchStrength | prop::timingStrength | prop::centre) && matched.pitchStrength == 1.0
                   && std::abs (matched.centre - (shown.autoCentre - 38.0)) < 1.0e-6 && fitsHintBar (view.hintFor (&insp.matchButton)),
               String (matched.centre) + " | " + view.hintFor (&insp.matchButton));
        begin (sampleEvent());
        clickNote (1);
        refresh();
        const bool quiet = ! insp.gatedNote.isVisible();
        canvas.setSelection ({ 1, 2, 4 });
        refresh();
        const auto more = insp.gatedNote.isVisible() ? insp.gatedNote.getText() : String();
        canvas.setSelection ({ 2 });
        insp.pitchValue.onTyped ("+1");             // set by hand: the notice goes
        refresh();
        const bool gone = ! insp.gatedNote.isVisible() && ! canvas.hoverHintAt (canvas.noteBox (2).getCentre()).contains (ko (u8"소리가 적어"));
        check (ko (u8"a note that was not corrected says so in the inspector and under the mouse, with what to do; not one with nothing to hear, nor one set by hand"),
               one == ko (u8"기준 소리 적음: 보정 안 함") && hover.contains (ko (u8"음정을 그대로 두었습니다")) && hover.contains (ko (u8"[기준에 맞추기]")) && fitsHintBar (hover)
                   && ! plainHover.contains (ko (u8"소리가 적어")) && quiet && more == ko (u8"기준 소리 적은 2음: 보정 안 함") && fitsHintBar (view.hintFor (&insp.gatedNote)) && gone,
               one + " | " + more + " | " + hover + " | " + String ((int) quiet) + String ((int) gone));
        model.decorate = nullptr;
    }

    //------------------------------------------------------------------ the compact layout (height < 440)
    {
        model.startEditing (sampleEvent());
        for (auto [w, h] : { std::pair<int, int> { kMinWidth, kMinHeight }, { 1000, 380 } })
        {
            applySize (w, h, 1.0f);
            refresh();
            clickNote (4);
            refresh();
            const auto hint = view.hintFor (&canvas);
            check ("compact " + String (w) + "x" + String (h) + ": toolbar in one row, the snap choice as a menu, the inspector hidden "
                   "(the selection's values in the hint bar, fitting), the knob row as before",
                   panel.isCompact() && ! panel.inspectorView.isVisible() && panel.snapMenuButton.isVisible() && ! panel.snapChoice.isVisible()
                       && panel.toolButtons[0]->getY() == panel.prevButton.getY() && view.timingKnob.isVisible() && ! view.maxShiftKnob.isVisible()
                       && hint.contains ("140 %") && fitsHintBar (hint) && canvas.getHeight() >= 60,
                   hint + " | note view " + String (canvas.getHeight()) + " px");
            checkLayoutNow ("compact " + String (w) + "x" + String (h));
            if (w == kMinWidth)
                png ("note_compact");
        }
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
        refresh();
    }

    //------------------------------------------------------------------ folding: the track list widens, the inspector hides
    {
        begin (sampleEvent());
        clickNote (2);
        click (view.trackList.foldButton);
        click (panel.inspectorFold);
        refresh();
        const bool wide = ! view.trackList.isNarrow() && view.trackList.rows[1]->refButton.isVisible() && ! panel.inspectorView.isVisible();
        png ("note_folds");
        checkLayoutNow ("track list wide, inspector hidden");
        checkSizes ("track list wide, inspector hidden");
        click (view.trackList.foldButton);
        click (panel.inspectorFold);
        refresh();
        check ("folds: « widens the track list (role buttons back), » hides the inspector; both back again",
               wide && view.trackList.isNarrow() && ! view.trackList.rows[1]->refButton.isVisible() && panel.inspectorView.isVisible());
    }

    //------------------------------------------------------------------ the editor closed: the curve view as before
    {
        begin (sampleEvent());
        click (panel.closeButton);
        refresh();
        const bool classic = ! view.showsNoteEditor() && ! panel.isVisible() && view.curveView.isVisible() && view.compareButton.isVisible()
                             && ! view.compareChoice.isVisible() && view.openEditorButton.isVisible() && ! view.trackList.isNarrow()
                             && view.trackList.rows[1]->refButton.isVisible() && ! view.trackList.foldButton.isVisible();
        png ("note_closed");
        checkLayoutNow ("editor closed");
        click (view.openEditorButton);
        refresh();
        check ("× closes the note editor: the track list and curve view come back as before, with [음 편집] to reopen it",
               classic && view.showsNoteEditor() && panel.isVisible());
        model.stopEditing();
        refresh();
        check ("no event selected: the classic layout, no [음 편집] button",
               ! view.showsNoteEditor() && view.curveView.isVisible() && ! view.openEditorButton.isVisible());
    }

    //------------------------------------------------------------------ 300 notes on screen: paint time (10.2: 8 ms)
    {
        FakeEvent big;
        big.id = 99;                        // another event: the view fits it
        big.length = 60.0;
        for (int i = 0; i < 300; ++i)
        {
            const double t = 0.1 + 0.2 * i;
            big.rec.push_back ({ t, t + 0.15, 0.0, 0.0, (float) (6000 + 100 * ((i * 7) % 15)), false, -1 });
            big.ghosts.push_back ({ t, t + 0.16, (float) (6000 + 100 * ((i * 7) % 15)) });
        }
        for (size_t i = 0; i < big.rec.size(); ++i)
            big.rec[i].ghost = (int) i;
        big.pins.resize (big.rec.size());
        begin (big);
        const auto [quickest, longest] = paintTimes (frame, canvas);
       #if JUCE_MAC
        const double budget = 60.0;     // (seen on a virtual Mac that runs other tests beside it, the Intel half translated: 7 to 33 ms; a stroked curve took 300)
       #else
        const double budget = 8.0;
       #endif
        check ("300 notes and 300 ghosts visible at 1040 x 640: all drawn; paint time (budget " + String (budget, 0) + " ms, DESIGN_edit 10.2)",
               canvas.lastPaint().notes == 300 && canvas.lastPaint().ghosts == 300 && quickest < budget,
               String (canvas.lastPaint().notes) + " notes, " + String (canvas.lastPaint().ghosts) + " ghosts, quickest of 5: "
                   + String (quickest, 2) + " ms, longest " + String (longest, 2) + " ms; the last: lanes " + String (canvas.lastPaint().lanesMs, 2) + ", notes " + String (canvas.lastPaint().notesMs, 2) + ", curves "
                   + String (canvas.lastPaint().curvesMs, 2) + ", outlines " + String (canvas.lastPaint().outlinesMs, 2) + " of " + String (canvas.lastPaint().ms, 2) + " ms");
        model.stopEditing();
        refresh();
    }

    //------------------------------------------------------------------ a curve drawn as bars (a Mac) is the stroked line
    {
        Path sung;
        for (int k = 0; k < 560; ++k)
        {
            const float t = (float) k, x = 20.5f + t;
            float y = k < 140 ? 40.0f + 0.03f * t : k < 280 ? 70.0f - 0.45f * (t - 140.0f) + 5.0f * std::sin (t * 0.30f) : k < 420 ? 20.0f + 0.45f * (t - 280.0f) : 60.0f + 14.0f * std::sin (t * 0.9f);
            if (k == 0 || k == 150)
                sung.startNewSubPath (x, y);
            else if (k > 150 || k < 140)
                sung.lineTo (x, y);
            if (k >= 480)
                sung.lineTo (x, y + 6.0f);          // (highest and lowest point of a column)
        }
        String said;
        bool same = true;
        for (float scale : { 1.0f, 1.5f, 2.0f })
        {
            Image img[2], both (Image::ARGB, roundToInt (600.0f * scale), roundToInt (200.0f * scale), true, SoftwareImageType());
            for (int k = 0; k < 2; ++k)
            {
                img[k] = Image (Image::ARGB, roundToInt (600.0f * scale), roundToInt (100.0f * scale), true, SoftwareImageType());
                Graphics g (img[k]);
                g.fillAll (Colours::black);
                g.addTransform (AffineTransform::scale (scale));
                g.setColour (Colours::white);
                strokeCurve (g, sung, 1.9f, k == 1);
            }
            {
                Graphics g (both);
                g.drawImageAt (img[0], 0, 0);
                g.drawImageAt (img[1], 0, roundToInt (100.0f * scale));
            }
            double ink[2] = { 0.0, 0.0 };
            int astray = 0;
            auto light = [&] (int k, int x, int y) { return img[k].getPixelAt (jlimit (0, img[k].getWidth() - 1, x), jlimit (0, img[k].getHeight() - 1, y)).getBrightness(); };
            for (int y = 0; y < img[0].getHeight(); ++y)
                for (int x = 0; x < img[0].getWidth(); ++x)
                    for (int k = 0; k < 2; ++k)
                    {
                        const float v = light (k, x, y);
                        ink[k] += v;
                        if (v < 0.5f)
                            continue;
                        float near = 0.0f;
                        for (int dy = -1; dy <= 1; ++dy)
                            for (int dx = -1; dx <= 1; ++dx)
                                near = jmax (near, light (1 - k, x + dx, y + dy));
                        astray += near < 0.35f ? 1 : 0;
                    }
            const double ratio = ink[1] / ink[0];
            same = same && astray < 10 && ratio > 0.9 && ratio < 1.12;      // (a round end more or less)
            said << String (scale, 1) << "x: " << String (100.0 * ratio, 1) << " % of the ink, " << astray << " pixels astray; ";
            FileOutputStream out { File (prefix + "_curve_bars_" + String (roundToInt (100.0f * scale)) + ".png") };
            if (out.openedOk() && out.setPosition (0) && out.truncate().wasOk())
                PNGImageFormat().writeImageToStream (both, out);
        }
        check ("a curve drawn as bars, as on a Mac: the stroked line, as thick, nothing beside it", same, said);
    }

    //================================================================== phase E2: the glue's pure parts, the refinements
    say ("note editor, phase E2 (glue and refinements)");
    model.decorate = nullptr;
    model.state = sampleState();
    model.state.params.pitchAmount = 0.7;
    model.state.params.timingAmount = 0.8;
    model.state.params.link = false;
    applySize (kDefaultWidth, kDefaultHeight, 1.0f);

    //------------------------------------------------------------------ the free-room mapping (ui::setNoteRoom)
    {
        auto near = [] (double a, double b) { return std::abs (a - b) < 1.0e-12; };
        EditNote n;
        n.u0 = 2.0;
        n.u1 = 2.5;
        const bool blank = ! hasNoteRoom (n) && ! hasEdgeRoom (n);
        NoteRoom r;
        r.onset = 2.0;
        r.end = 2.5;
        r.ownEarliest = 1.9;
        r.ownLatest = 2.05;
        r.releasedEarliest = 1.7;
        r.releasedLatest = 2.2;
        r.hasPrevious = r.hasNext = true;
        r.nextPinned = true;
        r.earliestWhy = RoomKind::neighbourFull;
        r.latestWhy = RoomKind::neighbourPinned;
        r.onsetEarliest = 1.75;
        r.onsetEarliestWhy = RoomKind::neighbourFull;
        r.onsetLatest = 2.2;
        r.onsetLatestWhy = RoomKind::stretch;
        r.endEarliest = 2.3;
        r.endEarliestWhy = RoomKind::neighbourFull;
        r.endLatest = 2.6;
        r.endLatestWhy = RoomKind::neighbourPinned;
        setNoteRoom (n, r);
        const bool whole = near (n.onsetFree, 1.9) && near (n.onsetMin, 1.7) && near (n.endFree, 2.55) && near (n.endMax, 2.7)
                           && n.onsetMinWhy == RoomLimit::neighbourFull && n.endMaxWhy == RoomLimit::neighbourPinned;
        const bool trailing = n.onsetMax == 1.0e9 && n.onsetMaxWhy == RoomLimit::none
                              && near (n.endMin, 2.3) && n.endMinWhy == RoomLimit::neighbourFull;
        const bool edges = near (n.frontMin, 1.75) && near (n.frontMax, 2.2) && near (n.backMin, 2.3) && near (n.backMax, 2.6)
                           && n.frontMinWhy == RoomLimit::neighbourFull && n.frontMaxWhy == RoomLimit::stretch
                           && n.backMinWhy == RoomLimit::neighbourFull && n.backMaxWhy == RoomLimit::neighbourPinned;
        check ("free-room mapping (NoteRoom -> EditNote): onsetFree / onsetMin = own / released earliest, endFree / endMax = own / "
               "released latest + the length, why from the engine; a block's trailing sides from the stretch limits where a "
               "neighbour ends them (not where the note's own stretch does); the stretch limits (front / back) as they are",
               blank && whole && trailing && edges && hasNoteRoom (n) && hasEdgeRoom (n),
               String (n.onsetMin, 3) + " " + String (n.onsetFree, 3) + " " + String (n.endFree, 3) + " " + String (n.endMax, 3) + " | "
                   + String (n.onsetMax) + " " + String (n.endMin, 3));
        // values out of order are ordered around the note, NaN is no limit, no neighbour is RoomLimit::none
        EditNote m;
        m.u0 = 1.0;
        m.u1 = 1.4;
        NoteRoom q;
        q.onset = 1.0;
        q.end = 1.4;
        q.ownEarliest = 1.05;                           // after the onset
        q.releasedEarliest = 1.02;
        q.ownLatest = std::numeric_limits<double>::quiet_NaN();
        q.releasedLatest = 0.0;
        q.onsetEarliest = std::numeric_limits<double>::quiet_NaN();
        q.onsetLatest = 0.5;                            // before the onset
        q.onsetLatestWhy = RoomKind::neighbourPinned;
        q.endEarliest = 2.0;                            // after the end
        q.endLatest = std::numeric_limits<double>::infinity();
        setNoteRoom (m, q);
        const double inf = std::numeric_limits<double>::infinity();
        check ("free-room mapping: limits on the wrong side of the note are clamped to it, NaN means no limit, an edge "
               "without a neighbour says none",
               m.onsetFree == 1.0 && m.onsetMin == 1.0 && m.endFree == inf && m.endMax == inf && m.onsetMax == 1.0
                   && m.onsetMaxWhy == RoomLimit::neighbourPinned && m.endMin == 1.4 && m.frontMin == -inf && m.backMin == 1.4
                   && m.backMax == inf && m.onsetMinWhy == RoomLimit::none && m.endMaxWhy == RoomLimit::none && hasNoteRoom (m),
               String (m.onsetFree) + " " + String (m.onsetMin) + " " + String (m.onsetMax) + " " + String (m.endMin));
    }

    //------------------------------------------------------------------ the free room asked on request (long takes)
    {
        begin (sampleEvent());
        canvas.setTool (EditTool::time);
        const int k = 8;                                // the ad-lib note: a gap before it, the previous note unedited
        const auto filled = shown().notes[k];
        const auto from = canvas.noteBox (k).getCentre();
        const double fullRoom = filled.u0 - filled.onsetMin;
        const auto far = from - Point<float> ((float) ((fullRoom + 0.25) * canvas.pixelsPerSecond()), 0.0f);
        int asks = canvas.roomRequests();
        gesture (from, far, alt);
        refresh();
        const double withRoom = model.lastApplied.changes.empty() ? 0.0 : model.lastApplied.changes[0].onsetOut;
        const bool noAsk = canvas.roomRequests() == asks;
        // the same event without the rooms (EditView leaves them out on long takes)
        model.decorate = FakeModel::dropRooms;
        begin (sampleEvent());
        canvas.setTool (EditTool::time);
        const bool dropped = ! hasNoteRoom (shown().notes[k]);
        asks = canvas.roomRequests();
        const int calls = model.roomCalls;
        canvas.beginGesture (from, alt);
        for (int s = 1; s <= 8; ++s)
            canvas.dragGesture (from + (far - from) * ((float) s / 8.0f), alt);
        const auto hint = canvas.getFeedback();
        const int asked = canvas.roomRequests() - asks;
        canvas.endGesture (far, alt);
        refresh();
        const double onRequest = model.lastApplied.changes.empty() ? 0.0 : model.lastApplied.changes[0].onsetOut;
        check ("free room on request: an event without the notes' room (a long take) has the dragged note's room asked once per "
               "drag (EditorActions::noteRoom), and the drag clamps exactly as with the room in the event (not asked then)",
               noAsk && dropped && asked == 1 && model.roomCalls == calls + 1 && onRequest == withRoom && hint.contains (ko (u8"줄이거나")),
               String (asked) + " asked, " + String (withRoom, 4) + " / " + String (onRequest, 4) + ", " + hint);
        // what is asked: the ends of each run of consecutive notes, once per state of the event
        canvas.setSelection ({ 2, 3, 4, 7 });
        asks = canvas.roomRequests();
        canvas.prepareRooms (canvas.getSelection());
        const int runEnds = canvas.roomRequests() - asks;
        canvas.prepareRooms (canvas.getSelection());
        const bool kept = canvas.roomRequests() - asks == runEnds;
        // keys: the arrow asks too (and clamps with the answer)
        clickNote (k);
        asks = canvas.roomRequests();
        canvas.keyCommand (KeyPress (KeyPress::leftKey));
        const bool keyAsked = canvas.roomRequests() > asks;
        refresh();
        // many runs at once: at most kMaxRoomRequests asked (each costs the model a few ms)
        FakeEvent many;
        many.id = 77;
        many.length = 30.0;
        for (int i = 0; i < 60; ++i)
        {
            const double t = 0.1 + 0.45 * i;
            many.rec.push_back ({ t, t + 0.3, 0.0, 0.0, (float) (6000 + 100 * (i % 12)), false, -1 });
        }
        many.pins.resize (many.rec.size());
        begin (many);
        std::vector<int> every;
        for (int i = 0; i < 60; i += 2)
            every.push_back (i);
        asks = canvas.roomRequests();
        canvas.prepareRooms (every);
        const int capped = canvas.roomRequests() - asks;
        check ("free room on request: the first and last note of each run are asked (2..4 and 7: 3 notes), kept until the "
               "event changes; the arrow keys ask before they move; 30 single notes at once: " + String (NoteEditorView::kMaxRoomRequests)
                   + " asked (the limit)",
               runEnds == 3 && kept && keyAsked && capped == NoteEditorView::kMaxRoomRequests,
               String (runEnds) + " asked, " + String (capped) + " of 30");
        // a model that does not know the room: the editor's own limits only (+-1 s from the automatic onset)
        model.roomsKnown = false;
        begin (sampleEvent());
        canvas.setTool (EditTool::time);
        const auto n8 = shown().notes[k];
        const auto farther = from - Point<float> ((float) (1.6 * canvas.pixelsPerSecond()), 0.0f);
        gesture (from, farther, alt, false);
        const auto secondHint = canvas.getFeedback();
        canvas.endGesture (farther, alt);
        refresh();
        check ("free room unknown (the model answers false): the drag is clamped by the editor's own +-1 s rule only, the hint "
               "says so",
               ! model.lastApplied.changes.empty() && std::abs (model.lastApplied.changes[0].onsetOut - (n8.autoU0 - 1.0)) < 1.0e-9
                   && secondHint.contains (ko (u8"1초")),
               secondHint);
        model.roomsKnown = true;
        // the engine's stretch limits replace the editor's own 0.5 - 2 x where the event has them
        model.decorate = [] (EditView& v)
        {
            auto& e8 = v.notes[8];
            e8.frontMin = e8.u1 - 2.5 * (e8.t1 - e8.t0);    // looser than the editor's own 2 x
            e8.frontMax = e8.u0 + 0.05;
            e8.backMin = e8.u1 - 0.05;
            e8.backMax = e8.u0 + 1.2 * (e8.t1 - e8.t0);     // tighter
            e8.frontMinWhy = e8.backMaxWhy = RoomLimit::stretch;
            e8.frontMaxWhy = e8.backMinWhy = RoomLimit::neighbourFull;
        };
        begin (sampleEvent());
        canvas.setTool (EditTool::select);
        const auto e8 = shown().notes[8];
        const auto box = canvas.noteBox (8);
        gesture ({ box.getX() + 2.0f, box.getCentreY() }, { box.getX() - 260.0f, box.getCentreY() }, alt, false);
        const auto frontHint = canvas.getFeedback();
        canvas.endGesture ({ box.getX() - 260.0f, box.getCentreY() }, alt);
        refresh();
        const double frontTo = model.lastApplied.changes.empty() ? 0.0 : model.lastApplied.changes[0].onsetOut;
        begin (sampleEvent());
        const auto box2 = canvas.noteBox (8);
        gesture ({ box2.getRight() - 2.0f, box2.getCentreY() }, { box2.getRight() + 260.0f, box2.getCentreY() }, alt, false);
        const auto backHint = canvas.getFeedback();
        canvas.endGesture ({ box2.getRight() + 260.0f, box2.getCentreY() }, alt);
        refresh();
        const double backTo = model.lastApplied.changes.empty() ? 0.0 : model.lastApplied.changes[0].endOut;
        check ("stretch limits from the engine (front / back): the front edge stops at the engine's limit (past the editor's own "
               "2 x), the back edge at its tighter one; the hint names the note's own stretch",
               std::abs (frontTo - jmax (e8.frontMin, e8.autoU0 - 1.0)) < 1.0e-9 && std::abs (backTo - e8.backMax) < 1.0e-9
                   && frontHint.contains ("0.5") && backHint.contains ("0.5"),
               String (frontTo, 4) + " / " + String (backTo, 4) + " | " + frontHint);
        model.decorate = nullptr;
    }

    //------------------------------------------------------------------ serials: a drag's commit ends its preview, drops
    {
        begin (sampleEvent());
        canvas.setTool (EditTool::pitch);
        const auto c = canvas.noteBox (5).getCentre();
        model.previewSerials.clear();
        gesture (c, c - Point<float> (0.0f, 2.2f * canvas.laneHeight()), alt);
        refresh();
        const auto previewsSent = model.previewSerials;
        const uint32_t committed = model.lastApplied.serial;
        bool rising = ! previewsSent.empty();
        for (size_t i = 1; i < previewsSent.size(); ++i)
            rising = rising && previewsSent[i] > previewsSent[i - 1];
        // back where it started: the drop has a serial of its own, newer than the preview it drops
        begin (sampleEvent());
        canvas.setTool (EditTool::pitch);
        canvas.beginGesture (c, none);
        canvas.dragGesture (c - Point<float> (0.0f, 60.0f), alt);
        const uint32_t moved = model.lastPreview.serial;
        canvas.dragGesture (c, alt);
        const bool dropNewer = model.lastPreview.kind == EditCommand::Kind::none && model.lastPreview.serial > moved;
        canvas.endGesture (c, alt);
        // Esc: the same
        canvas.beginGesture (c, none);
        canvas.dragGesture (c - Point<float> (0.0f, 60.0f), alt);
        const uint32_t moved2 = model.lastPreview.serial;
        canvas.keyCommand (KeyPress (KeyPress::escapeKey));
        const bool escNewer = model.lastPreview.kind == EditCommand::Kind::none && model.lastPreview.serial > moved2;
        refresh();
        // a command without a preview (a key) gets a new serial
        clickNote (5);
        canvas.keyCommand (KeyPress (KeyPress::upKey));
        const bool keyNew = model.lastApplied.serial > moved2;
        refresh();
        canvas.setTool (EditTool::select);
        check ("serials: previews rise, the commit of a drag carries its newest preview's serial (the model ends that preview "
               "with it), a drop (drag back to its start, Esc) gets a newer serial than the preview it drops, a key its own",
               rising && committed == previewsSent.back() && committed != 0 && dropNewer && escNewer && keyNew,
               String ((int) previewsSent.size()) + " previews, last " + String ((int) (previewsSent.empty() ? 0 : previewsSent.back()))
                   + ", committed " + String ((int) committed));
    }

    //------------------------------------------------------------------ the adapter's preview throttle (100 ms)
    {
        PreviewThrottle t (100.0);
        EditCommand a, b, c, drop;
        a.kind = b.kind = c.kind = EditCommand::Kind::notes;
        a.serial = 1;
        b.serial = 2;
        c.serial = 3;
        drop.serial = 4;
        EditCommand out;
        const bool first = t.offer (a, 0.0);
        const bool early = ! t.offer (b, 30.0) && ! t.offer (c, 60.0);
        const bool notYet = ! t.due (80.0, out) && std::abs (t.wait (80.0) - 20.0) < 1.0e-9;
        const bool newest = t.due (100.0, out) && out.serial == 3 && ! t.hasWaiting();
        const bool spaced = ! t.offer (b, 150.0) && std::abs (t.wait (150.0) - 50.0) < 1.0e-9;
        const bool dropNow = t.offer (drop, 160.0) && ! t.hasWaiting() && ! t.due (300.0, out);
        const bool afterDrop = ! t.offer (a, 170.0);
        EditCommand taken;
        const bool takeNow = t.take (taken) && taken.serial == 1 && ! t.hasWaiting() && ! t.take (taken);
        t.offer (c, 180.0);
        t.clear();                                      // a commit
        const bool commitClears = ! t.hasWaiting() && ! t.due (400.0, out) && t.wait (400.0) < 0.0;
        const bool later = t.offer (b, 400.0);
        check ("preview throttle (the adapter sends the controller at most one preview per 100 ms): the first goes at once, "
               "the next ones within 100 ms wait and the newest of them goes when its time comes; a drop goes at once and "
               "discards the waiting one, as a commit does; a commit can take the waiting one first (to send it before itself)",
               first && early && notYet && newest && spaced && dropNow && afterDrop && takeNow && commitClears && later);
    }

    //------------------------------------------------------------------ the model's answer to a commit
    {
        begin (sampleEvent());
        model.readOnlyModel = true;                     // it takes nothing: no newer revision comes
        canvas.setTool (EditTool::pitch);
        const auto c = canvas.noteBox (5).getCentre();
        gesture (c, c - Point<float> (0.0f, 2.2f * canvas.laneHeight()), alt);
        refresh();
        const bool waiting = canvas.shownEdit() != model.state.edit.get();
        canvas.commitAnswered (EditAnswer::applied);
        refresh();
        const bool stillWaiting = canvas.shownEdit() != model.state.edit.get();
        canvas.commitAnswered (EditAnswer::refused);
        const auto said = canvas.getFeedback();
        const bool dropped = canvas.shownEdit() == model.state.edit.get() && said.contains (ko (u8"반영하지")) && fitsHintBar (said);
        model.readOnlyModel = false;
        canvas.setTool (EditTool::select);
        check ("commit answer: the local preview stays until the model's next revision (accepted: also past 1.5 s); refused, it "
               "is dropped at once and the hint says so",
               waiting && stillWaiting && dropped, said);
    }

    //------------------------------------------------------------------ auto-scroll while dragging past an edge
    {
        double now = 1000.0;
        canvas.clock = [&now] { return now; };
        auto step = [&] (Point<float> p, ModifierKeys m) { now += 40.0; canvas.dragGesture (p, m); };
        // pitch: past the top edge the view scrolls up; the note keeps following the pointer
        begin (sampleEvent());
        canvas.setTool (EditTool::pitch);
        const int k = 4;                                // E5, the highest note
        const double c0 = shown().notes[k].centre;
        const auto from = canvas.noteBox (k).getCentre();
        auto plot = canvas.plotArea();
        const double top0 = canvas.topCents(), startC = canvas.centsForY (from.y);
        const Point<float> past (from.x, plot.getY() - 10.0f), inside (from.x, plot.getY() + 6.0f);
        canvas.beginGesture (from, none);
        for (int s = 1; s <= 4; ++s)
            step (from + (past - from) * ((float) s / 4.0f), none);
        float scrolledUp = 0.0f;
        for (int s = 0; s < 2; ++s)
        {
            step (past, none);
            scrolledUp += -canvas.lastAutoScroll().y;
        }
        const double topPast = canvas.topCents();
        for (int s = 0; s < 2; ++s)
            step (inside, none);                        // back inside the edge's margin: it keeps scrolling (slower)
        const bool insideScrolls = canvas.topCents() > topPast;
        const double topNow = canvas.topCents();
        const Point<float> settled (from.x, plot.getY() + 24.0f);  // out of the margin: it stops, the note shows whole
        step (settled, none);
        const bool stops = canvas.topCents() == topNow;
        refresh();
        png ("note_autoscroll", true);
        checkLayoutNow ("note_autoscroll (as pictured)");
        const double topAtRelease = canvas.topCents(), underPointer = canvas.centsForY (settled.y);
        canvas.endGesture (settled, none);
        const bool releaseStill = canvas.topCents() == topAtRelease;
        refresh();
        const double applied = model.lastApplied.changes.empty() ? 0.0 : model.lastApplied.changes[0].centre;
        const double expected = 100.0 * roundToInt ((c0 + (underPointer - startC)) / 100.0);
        check ("auto-scroll, pitch: dragged past the top edge the view scrolls up (time-based steps), also inside the edge's "
               "margin, and stops out of it; the release does not scroll; the note lands where the pointer is (whole semitones)",
               topNow > top0 + 300.0 && scrolledUp > 20.0f && insideScrolls && stops && releaseStill && std::abs (applied - expected) < 1.0e-6
                   && applied > c0 + 300.0 && applied < shown().notes[k].originalCentre + 1200.0,
               "top " + String (top0, 0) + " -> " + String (topNow, 0) + " cents, applied " + String (applied, 1) + " (pointer "
                   + String (expected, 1) + ")");
        // at a limit (an octave above the recording) the view stops scrolling: nothing more there is reachable
        begin (sampleEvent());
        canvas.setTool (EditTool::pitch);
        plot = canvas.plotArea();
        const auto f4 = canvas.noteBox (k).getCentre();
        const Point<float> high (f4.x, plot.getY() - 40.0f);
        canvas.beginGesture (f4, alt);
        for (int s = 1; s <= 4; ++s)
            step (f4 + (high - f4) * ((float) s / 4.0f), alt);
        double lastTop = canvas.topCents();
        int still = 0, steps = 0;
        for (; steps < 60 && still < 2; ++steps)
        {
            step (high, alt);
            still = canvas.topCents() == lastTop ? still + 1 : 0;
            lastTop = canvas.topCents();
        }
        const bool limitStops = still >= 2 && canvas.wasClamped() && steps < 60;
        canvas.cancelGesture();
        // a protected area drawn past the right edge: the view scrolls later, the area's end follows the pointer
        begin (sampleEvent());
        canvas.zoomTime (2.0, canvas.plotArea().getCentreX());
        canvas.setTool (EditTool::protect);
        plot = canvas.plotArea();
        const double view0 = canvas.viewStart(), rightEdge0 = canvas.timeForX (plot.getRight());
        const Point<float> areaFrom (plot.getCentreX(), plot.getY() + 40.0f), right (plot.getRight() + 24.0f, plot.getY() + 40.0f);
        canvas.beginGesture (areaFrom, none);
        for (int s = 1; s <= 4; ++s)
            step (areaFrom + (right - areaFrom) * ((float) s / 4.0f), none);
        for (int s = 0; s < 8; ++s)
            step (right, none);
        const double viewNow = canvas.viewStart(), pointerU = canvas.timeForX (right.x);
        canvas.endGesture (right, none);
        refresh();
        const auto& areaCmd = model.lastApplied;
        const bool timeOk = viewNow > view0 + 0.2 && areaCmd.kind == EditCommand::Kind::protect && areaCmd.u1 > rightEdge0 + 0.2
                            && std::abs (areaCmd.u1 - jmin (shown().length, pointerU)) < 1.0e-6;
        // drift: a value drag, never a scroll
        begin (sampleEvent());
        canvas.setTool (EditTool::drift);
        const double top1 = canvas.topCents();
        const auto f2 = canvas.noteBox (2).getCentre();
        canvas.beginGesture (f2, none);
        for (int s = 1; s <= 10; ++s)
            step ({ f2.x, canvas.plotArea().getY() - 40.0f }, none);
        const bool driftStill = canvas.topCents() == top1;
        canvas.cancelGesture();
        // the rubber band past the bottom edge: scrolls down
        begin (sampleEvent());
        canvas.setTool (EditTool::select);
        plot = canvas.plotArea();
        const double top2 = canvas.topCents();
        const Point<float> bandFrom (canvas.xForTime (1.5), plot.getY() + 30.0f), bandTo (canvas.xForTime (3.2), plot.getBottom() + 30.0f);
        canvas.beginGesture (bandFrom, none);
        for (int s = 1; s <= 10; ++s)
            step (bandFrom + (bandTo - bandFrom) * jmin (1.0f, (float) s / 4.0f), none);
        const bool bandScrolled = canvas.topCents() < top2;
        canvas.endGesture (bandTo, none);
        // a drag that begins inside an edge's margin scrolls only past the edge itself
        begin (sampleEvent());
        canvas.zoomTime (2.0, canvas.plotArea().getCentreX());
        canvas.setTool (EditTool::time);
        plot = canvas.plotArea();
        const auto f6 = canvas.noteBox (6).getCentre();
        canvas.scrollTime ((double) (f6.x - (plot.getRight() - 8.0f)) / canvas.pixelsPerSecond());
        const auto g6 = canvas.noteBox (6).getCentre();
        const double view1 = canvas.viewStart();
        canvas.beginGesture (g6, alt);
        step (g6 + Point<float> (5.0f, 0.0f), alt);
        step (g6 + Point<float> (6.0f, 0.0f), alt);
        step (g6 + Point<float> (6.5f, 0.0f), alt);
        const bool marginStill = canvas.viewStart() == view1 && g6.x > plot.getRight() - NoteEditorView::kAutoScrollEdge
                                 && g6.x < plot.getRight();
        step (g6 + Point<float> (40.0f, 0.0f), alt);
        step (g6 + Point<float> (40.0f, 0.0f), alt);
        const bool pastEdge = canvas.viewStart() > view1;
        canvas.cancelGesture();
        canvas.clock = [] { return Time::getMillisecondCounterHiRes(); };
        canvas.setTool (EditTool::select);
        check ("auto-scroll, other drags: a pitch drag held at its limit (+1200 cents) stops scrolling; a protected area drawn "
               "past the right edge scrolls later (its end follows the pointer); a drift drag never scrolls; the rubber band "
               "scrolls; a time drag that begins inside an edge's margin scrolls only once it passes the edge itself",
               limitStops && timeOk && driftStill && bandScrolled && marginStill && pastEdge,
               String (viewNow - view0, 3) + " s later, drift still " + String ((int) driftStill) + ", band "
                   + String ((int) bandScrolled) + ", margin " + String ((int) marginStill) + " / " + String ((int) pastEdge)
                   + ", limit " + String ((int) limitStops) + " after " + String (steps) + " steps");
    }

    //------------------------------------------------------------------ mouse cursors per tool
    {
        auto withArea = sampleEvent();
        withArea.areas = { { 4.80, 5.30, 4.80, 5.30 } };
        begin (withArea);
        using MC = MouseCursor;
        auto is = [&] (Point<float> p, MC::StandardCursorType t) { return canvas.cursorAt (p) == MC (t); };
        const auto b2 = canvas.noteBox (2);
        const Point<float> body = b2.getCentre(), edge (b2.getX() + 2.0f, b2.getCentreY());
        const auto plot = canvas.plotArea();
        const Point<float> emptySpot (plot.getX() + 4.0f, plot.getY() + 4.0f);
        const auto b0 = canvas.noteBox (0), b1 = canvas.noteBox (1);
        const Point<float> sep (b0.getRight(), 0.5f * (b0.getCentreY() + b1.getCentreY()));
        const Point<float> areaMid (canvas.xForTime (5.05), plot.getY() + 6.0f), areaEdge (canvas.xForTime (4.80), plot.getY() + 6.0f);
        StringArray wrong;
        auto expect = [&] (EditTool t, Point<float> p, MC::StandardCursorType c, const char* what)
        {
            canvas.setTool (t);
            if (! is (p, c))
                wrong.add (toolName (t) + " " + what);
        };
        expect (EditTool::select, body, MC::DraggingHandCursor, "body");
        expect (EditTool::select, edge, MC::LeftRightResizeCursor, "edge");
        expect (EditTool::select, emptySpot, MC::NormalCursor, "empty");
        expect (EditTool::pitch, body, MC::UpDownResizeCursor, "body");
        expect (EditTool::pitch, edge, MC::UpDownResizeCursor, "edge");
        expect (EditTool::drift, body, MC::UpDownResizeCursor, "body");
        expect (EditTool::vibrato, body, MC::UpDownResizeCursor, "body");
        expect (EditTool::time, body, MC::LeftRightResizeCursor, "body");
        expect (EditTool::time, edge, MC::LeftRightResizeCursor, "edge");
        expect (EditTool::split, body, MC::IBeamCursor, "body");
        expect (EditTool::split, sep, MC::PointingHandCursor, "separation");
        expect (EditTool::protect, emptySpot, MC::CrosshairCursor, "empty");
        expect (EditTool::protect, areaMid, MC::PointingHandCursor, "area");
        expect (EditTool::protect, areaEdge, MC::LeftRightResizeCursor, "area edge");
        // during a drag: the drag's cursor wherever the pointer is
        canvas.setTool (EditTool::pitch);
        canvas.beginGesture (body, none);
        canvas.dragGesture (body - Point<float> (0.0f, 30.0f), none);
        if (! is (emptySpot, MC::UpDownResizeCursor))
            wrong.add ("pitch drag over empty space");
        canvas.cancelGesture();
        canvas.setTool (EditTool::select);
        canvas.beginGesture (emptySpot, none);
        canvas.dragGesture (emptySpot + Point<float> (40.0f, 40.0f), none);
        if (! is (body, MC::CrosshairCursor))
            wrong.add ("rubber band over a note");
        canvas.endGesture (emptySpot + Point<float> (40.0f, 40.0f), none);
        // an event that cannot be edited: no editing cursors (a note can still be selected)
        auto ro = sampleEvent();
        ro.mode = EditMode::readOnly;
        begin (ro);
        canvas.setTool (EditTool::pitch);
        if (! is (canvas.noteBox (2).getCentre(), MC::PointingHandCursor) || ! is (emptySpot, MC::NormalCursor))
            wrong.add ("read-only");
        canvas.setTool (EditTool::select);
        check ("mouse cursors: per tool and part (resize arrows where a drag changes pitch / time / an edge, the I-beam where the "
               "split tool cuts, a hand on separations and protected areas, a crosshair where a new area is drawn); a drag keeps "
               "its cursor; an event that cannot be edited shows no editing cursor",
               wrong.isEmpty(), wrong.joinIntoString (", "));
    }

    //------------------------------------------------------------------ keyboard focus (DESIGN_edit 8.5)
    {
        begin (sampleEvent());
        clickNote (3);
        refresh();
        Array<Component*> all;
        collect (view, all);
        StringArray wanting, grabbing;
        int parts = 0;
        for (auto* c : all)
        {
            if (c == &canvas || c == &view.historyKeys)     // (historyKeys: after a change made with the mouse)
                continue;
            if (c->getWantsKeyboardFocus())
                wanting.add (String (typeid (*c).name()).fromLastOccurrenceOf (" ", false, false));
            if (dynamic_cast<Button*> (c) != nullptr || dynamic_cast<Viewport*> (c) != nullptr || dynamic_cast<Label*> (c) != nullptr)
            {
                ++parts;
                if (c->getMouseClickGrabsKeyboardFocus())
                    grabbing.add (String (typeid (*c).name()).fromLastOccurrenceOf (" ", false, false));
            }
        }
        check ("keyboard focus: the note view is the one part of the window that takes it (it grabs it on a click); " + String (parts)
                   + " buttons, viewports and labels neither take it nor move it on a click, nor do the main view, the editor "
                     "panel and the inspector (also after the inspector refreshed its fields)",
               wanting.isEmpty() && grabbing.isEmpty() && canvas.getWantsKeyboardFocus() && canvas.getMouseClickGrabsKeyboardFocus()
                   && ! view.getMouseClickGrabsKeyboardFocus() && ! panel.getMouseClickGrabsKeyboardFocus()
                   && ! insp.getMouseClickGrabsKeyboardFocus(),
               wanting.joinIntoString (", ") + " | " + grabbing.joinIntoString (", "));
        const bool plainUsed = canvas.keyCommand (KeyPress ('p')) && canvas.getTool() == EditTool::pitch;
        const bool modifiedFree = ! canvas.keyCommand (KeyPress ('v', ModifierKeys::shiftModifier, 0))
                                  && ! canvas.keyCommand (KeyPress ('t', ModifierKeys::altModifier, 0))
                                  && ! canvas.keyCommand (KeyPress ('r', ModifierKeys::commandModifier, 0))
                                  && ! canvas.keyCommand (KeyPress ('2', ModifierKeys::shiftModifier, 0))
                                  && ! canvas.keyCommand (KeyPress (KeyPress::spaceKey, ModifierKeys::shiftModifier, 0))
                                  && ! canvas.keyCommand (KeyPress (KeyPress::spaceKey, ModifierKeys::commandModifier, 0))
                                  && ! canvas.keyCommand (KeyPress (KeyPress::numberPad1))
                                  && ! canvas.keyCommand (KeyPress (KeyPress::returnKey))
                                  && canvas.getTool() == EditTool::pitch;
        canvas.setTool (EditTool::select);
        check ("keys: plain letters pick tools; with Shift / Alt / Ctrl, the number pad, Return and Space (also with modifiers) "
               "the note view uses nothing, so Studio One gets them", plainUsed && modifiedFree);
    }

    //------------------------------------------------------------------ the inspector at heights 440 - 640 px
    {
        struct Size { int w, h; bool gated; bool fits; };
        const Size sizes2[] = { { kDefaultWidth, kDefaultHeight, false, true }, { kDefaultWidth, kDefaultHeight, true, true },
                                { 900, 620, false, true }, { kMinWidth, 560, false, true }, { kMinWidth, 560, true, true },
                                { 1040, 520, true, true }, { 1040, 510, true, true }, { 1040, 500, false, true },
                                { 900, 490, false, true },
                                { 1040, 460, false, false }, { kMinWidth, 441, true, false } };
        StringArray bad;
        for (const auto& sz : sizes2)
        {
            auto e = sampleEvent();
            if (sz.gated)
                e.takeState = TakeState::referenceMismatch;
            model.startEditing (e);
            applySize (sz.w, sz.h, 1.0f);
            refresh();
            canvas.fitEvent();
            clickNote (4);
            refresh();
            auto inView = [&] (Component& c) { return panel.inspectorView.getViewArea().contains (c.getBounds()); };
            const bool all = inView (insp.pitchValue) && inView (insp.autoLabel) && inView (insp.timingStrengthValue)
                             && inView (insp.linkButton) && inView (insp.resetButton) && inView (insp.matchButton) && inView (insp.offButton)
                             && (! sz.gated || inView (insp.gatedNote));
            const bool rows = sz.h < kEditorBothRowsHeight ? view.isShowingOneControlRow() && view.rowToggle.isVisible()
                                                           : ! view.isShowingOneControlRow() && view.maxShiftKnob.isVisible();
            const auto p = problemsNow();
            const String key = String (sz.w) + "x" + String (sz.h) + (sz.gated ? " gated" : "");
            if (! panel.isInspectorShown())
                bad.add (key + ": inspector hidden");
            else if (sz.fits && ! all)
                bad.add (key + ": scrolls (" + (insp.isDense() ? "dense" : "normal") + ")");
            if (! rows)
                bad.add (key + ": control rows");
            if (! p.isEmpty())
                bad.add (key + ": " + p[0]);
            if (sz.w == kMinWidth && sz.h == 560 && ! sz.gated)
                png ("note_inspector_560");
            if (sz.w == 1040 && sz.h == 520)
                png ("note_inspector_520_gated");
        }
        {
            // the longest 원래 / 자동 texts (a sharp note, -49 cents, at octave 10 would be the same width): one line?
            const auto f = uiFont (15.0f);
            const float wide = GlyphArrangement::getStringWidth (f, ko (u8"원래 ") + pitchText (6151.0)) + 12.0f
                               + GlyphArrangement::getStringWidth (f, ko (u8"자동 ") + pitchText (6151.0));
            say ("      the longest original + automatic line of the dense inspector: " + String (wide, 1) + " px of "
                 + String (insp.getWidth() - 12) + " (D4 -49 cents)");
        }
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
        refresh();
        check ("inspector at window heights 440 - 640: below 640 the editor has one row of knobs (the toggle switches it), the "
               "inspector its dense form where the normal one is too tall; every value and button shows without scrolling "
               "down to 490 px (510 px for a gated event), laid out without clipping or overlap; below that it scrolls",
               bad.isEmpty(), bad.joinIntoString (" | "));
    }

    //------------------------------------------------------------------ rows: a gated track with edits, a manual-only track
    {
        model.stopEditing();
        auto s = sampleState();
        s.tracks[1].gatedRegions = 1;
        s.tracks[1].doneRegions = 1;
        s.tracks[1].takeState = TakeState::referenceMismatch;
        s.tracks[1].matchedShare = 0.31f;
        s.tracks[1].editedNotes = 4;
        s.tracks[2].state = TrackState::noReference;
        s.tracks[2].manualOnly = true;
        s.tracks[2].editedNotes = 0;
        model.state = s;
        refresh();
        const auto& r1 = *view.trackList.rows[1];
        const auto& r2 = *view.trackList.rows[2];
        const auto wideGated = r1.statusLabel.getText(), wideManual = r2.statusLabel.getText();
        const auto gatedHint = view.hintFor (view.trackList.rows[1]), manualHint = view.hintFor (view.trackList.rows[2]);
        const auto status = view.statusLabel.getText(), statusHint = view.hintFor (&view.statusLabel);
        bool hintsFit = fitsHintBar (manualOnlyHint());
        for (auto st : { TakeState::referenceMismatch, TakeState::referenceNotCovering, TakeState::targetTooShort, TakeState::targetSilent,
                         TakeState::midMixSilent, TakeState::referenceSilent, TakeState::referenceTooNoisy })
            hintsFit = hintsFit && fitsHintBar (takeStateManualHint (st));
        check ("rows: a gated track with manual edits says \"" + takeStateManualText (TakeState::referenceMismatch) + "\" (not "
               "원본 그대로), the status line and both hints too; a manual-only target \"기준 없음 · 수동 편집만\"; every such "
               "hint fits",
               (wideGated == takeStateManualText (TakeState::referenceMismatch) || wideGated == takeStateManualShortText (TakeState::referenceMismatch))
                   && wideManual == ko (u8"기준 없음 · 수동 편집만")
                   && gatedHint == takeStateManualHint (TakeState::referenceMismatch) && manualHint == manualOnlyHint()
                   && (status.contains (takeStateManualText (TakeState::referenceMismatch))
                       || status.contains (takeStateManualShortText (TakeState::referenceMismatch)))
                   && statusHint == takeStateManualHint (TakeState::referenceMismatch) && hintsFit && ! status.contains (ko (u8"원본 그대로")),
               wideGated + " | " + wideManual + " | " + status);
        int bad = 0;
        String first;
        for (auto [w, h, sc] : sizes)
        {
            applySize (w, h, sc);
            refresh();
            int texts = 0;
            const auto p = layoutProblems (view, view.layoutParts(), texts);
            if (! p.isEmpty() && first.isEmpty())
                first = String (w) + "x" + String (h) + ": " + p[0];
            bad += p.size();
        }
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
        refresh();
        png ("note_rows_manual");
        // next to the note editor: the narrow rows
        model.startEditing (sampleEvent());
        model.state.tracks = s.tracks;
        model.state.tracks[2].editedNotes = 3;
        refresh();
        const auto narrowGated = view.trackList.rows[1]->statusLabel.getText(), narrowManual = view.trackList.rows[2]->statusLabel.getText();
        {
            // one bar for the track's mix: it keeps the proportions of the three
            auto& r = *view.trackList.rows[1];
            const bool one = r.allMix.isVisible() && ! r.pitchMix.isVisible() && ! view.trackList.rows[0]->allMix.isVisible();
            const auto full = r.allMix.texts();
            model.state.tracks[1].mix = { 1.0, 0.5, 0.0 };
            refresh();
            const auto apart = r.allMix.texts();
            const bool barFits = problemsNow().isEmpty();
            r.allMix.onDragStart();
            r.allMix.setValue (0.3, sendNotificationSync);
            r.allMix.setValue (0.6, sendNotificationSync);
            r.allMix.onDragEnd();
            refresh();
            const auto m = model.state.tracks[1].mix;
            r.allMix.onDragStart();
            r.allMix.setValue (0.0, sendNotificationSync);
            r.allMix.setValue (1.0, sendNotificationSync);
            r.allMix.onDragEnd();
            refresh();
            const auto back = model.state.tracks[1].mix;
            // a double-click: 100 % of all three, one step (whatever the largest of them was)
            const size_t calls = model.mixes.size();
            auto middle = r.allMix.getLocalBounds().toFloat().getCentre();
            const Time now = Time::getCurrentTime();
            const MouseEvent twice (Desktop::getInstance().getMainMouseSource(), middle, ModifierKeys (ModifierKeys::leftButtonModifier),
                                    MouseInputSource::defaultPressure, MouseInputSource::defaultOrientation, MouseInputSource::defaultRotation,
                                    MouseInputSource::defaultTiltX, MouseInputSource::defaultTiltY, &r.allMix, &r.allMix, now, middle, now, 2, false);
            r.allMix.mouseDoubleClick (twice);
            refresh();
            const auto reset = model.state.tracks[1].mix;
            check (ko (u8"a double-click on a narrow row's bar at 100·50·0: 음정, 박자 and 레벨 at 100 %, one step"),
                   reset.sameMix ({ 1.0, 1.0, 1.0 }) && model.mixes.size() == calls + 1 && r.allMix.texts() == full,
                   String (reset.pitch, 2) + " " + String (reset.timing, 2) + " " + String (reset.level, 2) + " | " + String ((int) (model.mixes.size() - calls)));
            model.mixes.pop_back();
            check (ko (u8"a narrow row has one bar (믹스 100 %); with three different shares it names them (100·50·0), a drag to 60 % scales them (60·30·0), "
                       "through 0 and back they are as they were"),
                   one && full == std::vector<String> { ko (u8"믹스"), "100 %" } && apart == std::vector<String> { ko (u8"100·50·0") } && barFits
                       && m.sameMix ({ 0.6, 0.3, 0.0 }) && back.sameMix ({ 1.0, 0.5, 0.0 }) && model.mixes.back().what == ko (u8"트랙 믹스"),
                   apart.front() + " | " + String (m.pitch, 2) + " " + String (m.timing, 2) + " " + String (m.level, 2) + " | " + String (back.pitch, 2) + " " + String (back.timing, 2));
            model.mixes.clear();
        }
        // the hint of a narrow row names the whole state and the share, in readable letters
        model.state.tracks = sampleState().tracks;
        refresh();
        auto* doneRow = view.trackList.rows[1];
        const auto narrowHint = view.hintFor (doneRow);
        check ("a narrow row's hint: the track, its whole state, the share and what a click does", model.state.tracks[1].state == TrackState::done
                   && narrowHint == model.state.tracks[1].name + ": " + stateText (model.state.tracks[1]) + ko (u8" · ")
                                        + shareText (model.state.tracks[1].matchedShare) + ko (u8" — 누르면 이 트랙의 이벤트를 편집합니다"), narrowHint);
        model.state.tracks = s.tracks;
        model.state.tracks[2].editedNotes = 3;
        refresh();
        check ("rows: laid out at 8 sizes / scales without clipping; narrow next to the editor: \"수동 편집 4\" (gated with edits), "
               "\"수동 편집 3\" (manual-only with edits)",
               bad == 0 && narrowGated == ko (u8"수동 편집 4") && narrowManual == ko (u8"수동 편집 3"),
               first + " | " + narrowGated + " | " + narrowManual);
        model.stopEditing();
        model.state = sampleState();
        refresh();
    }
    }   // states
    model.state = sampleState();
    refresh();
}

//==============================================================================
/** The P2 scene's event (DESIGN_edit 2.3): the main scene's notes with their loudness (F9) and P2 pins: the transition
    into note 1 at 50 %, 디테일 60 % on note 2, -6 dB on note 5, formant +300 c and attack 200 % on note 6, note 7
    muted, one time handle in note 0 (its take at 0.62 s played 62 % into the note). */
static FakeEvent p2Event()
{
    auto ev = sampleEvent();
    const double levels[] = { -1.0, -4.0, 0.0, -7.0, -2.0, -12.0, -3.0, -5.0, -20.0 };
    for (size_t i = 0; i < ev.rec.size(); ++i)
        ev.rec[i].levelDb = levels[i];
    ev.pins[1].set |= prop::transitionIn;
    ev.pins[1].transition = 0.5;
    ev.pins[2].set |= prop::detail;
    ev.pins[2].detail = 0.6;
    ev.pins[5].set |= prop::gain;
    ev.pins[5].gain = -6.0;
    ev.pins[6].set |= prop::formant | prop::attack;
    ev.pins[6].formant = 300.0;
    ev.pins[6].attack = 2.0;
    ev.pins[7].set |= prop::mute;
    ev.pins[0].handles = { { 0.62, 0.62 } };
    ev.rec[1].attackMin = 0.7;                      // the attack speeds note 1 can meet: 70 - 160 %
    ev.rec[1].attackMax = 1.6;
    ev.rec[8].attackMin = ev.rec[8].attackMax = 1.0;   // the short ad-lib note takes no attack anchor
    ev.rec[7].attackMin = std::numeric_limits<double>::infinity();   // note 7: computed, no speed placed as asked
    ev.rec[7].attackMax = -std::numeric_limits<double>::infinity();
    return ev;
}

/** The model's key suggestions as text (the log). */
static String suggestionsText (const std::vector<ui::KeySuggestion>& v)
{
    StringArray out;
    for (const auto& k : v)
        out.add (scaleName (k.scale) + " " + String (k.score, 3));
    return out.joinIntoString (", ");
}

/** Another event of the same track (the track view, F8): the sample's first notes moved by 'cents', no edits. */
static FakeEvent otherEvent (uint64_t id, int index, double songStart, double length, double cents, size_t notes)
{
    auto ev = sampleEvent();
    ev.id = id;
    ev.index = index;
    ev.count = 3;
    ev.songStart = songStart;
    ev.length = length;
    ev.rec.resize (notes);
    ev.rec.back().softAfter = false;
    ev.pins.assign (notes, {});
    std::vector<int> keep (ev.ghosts.size(), -1);
    std::vector<EditGhost> ghosts;
    for (size_t g = 0; g < ev.ghosts.size(); ++g)
        if (ev.ghosts[g].u1 <= length)
        {
            keep[g] = (int) ghosts.size();
            ghosts.push_back (ev.ghosts[g]);
            ghosts.back().centre += cents;
        }
    ev.ghosts = ghosts;
    for (auto& r : ev.rec)
    {
        r.centre += (float) cents;
        r.ghost = r.ghost >= 0 ? keep[(size_t) r.ghost] : -1;
    }
    return ev;
}

/** P2 (DESIGN_edit 2.3 F1 - F9, 8.2 / 8.4): every tool, field, panel and the track view on the fake model, which takes
    every P2 feature (ViewState::features); the plug-in reports none until E4, so the P2 parts stay hidden there. */
static void noteEditorP2Tests (const String& prefix, Component& frame, MainView& view, FakeModel& model,
                               const std::function<void (int, int, float)>& applySize, const std::function<void()>& settle,
                               const CheckFn& checkFn)
{
    say ("note editor, P2 (on the fake model: gain, formant, transitions, 음정 맞춤, scale, time handles, 디테일, track view)");
    auto check = [&] (const String& what, bool ok, const String& detail = {}) { checkFn (what, ok, detail); };
    auto click = [&] (Button& b) { b.triggerClick(); settle(); };
    SharedResourcePointer<ThemeManager> theme;
    auto& panel = view.getNotePanel();
    auto& canvas = panel.canvas;
    auto& insp = panel.inspector;
    auto refresh = [&] { view.setState (model.state); settle(); };
    auto png = [&] (const String& name)
    {
        (void) snapshot (frame);
        MessageManager::getInstance()->runDispatchLoopUntil (150);
        String err;
        check ("wrote " + name + ".png", savePng (frame, File (prefix + "_" + name + ".png"), err), err);
    };
    auto problemsNow = [&] () -> StringArray
    {
        int texts = 0;
        auto p = layoutProblems (view, view.layoutParts(), texts);
        p.addArray (layoutProblems (panel, panel.layoutParts(), texts));
        (void) snapshot (frame);
        if (canvas.isShowing())
            p.addArray (canvasTextProblems (canvas));
        return p;
    };
    auto checkLayoutNow = [&] (const String& what)
    {
        const auto p = problemsNow();
        for (int k = 0; k < jmin (6, p.size()); ++k)
            say ("      " + p[k]);
        check (what + ": nothing outside, overlapping or cut off (the note view's texts too)", p.isEmpty(),
               String (p.size()) + " problems");
    };
    const std::tuple<int, int, float> sizes[] = { { kMinWidth, kMinHeight, 1.0f }, { 1000, 380, 1.0f }, { kMinWidth, 560, 1.0f },
                                                  { kDefaultWidth, kDefaultHeight, 0.75f }, { kDefaultWidth, kDefaultHeight, 1.0f },
                                                  { kDefaultWidth, kDefaultHeight, 2.0f }, { 1600, 1000, 1.0f }, { 2400, 1300, 1.0f } };
    auto gesture = [&] (Point<float> a, Point<float> b, ModifierKeys mods, bool finish = true) { dragAtOnce (canvas, a, b, mods, finish); };
    auto clickNote = [&] (int i, ModifierKeys mods = {})
    {
        const auto c = canvas.noteBox (i).getCentre();
        canvas.beginGesture (c, mods);
        canvas.endGesture (c, mods);
    };
    auto shown = [&] () -> const EditView& { return *canvas.shownEdit(); };
    auto type = [&] (ValueField& f, const String& text)
    {
        f.showEditor();
        if (auto* ed = f.getCurrentTextEditor())
            ed->setText (text, false);
        f.hideEditor (false);
        settle();
        refresh();
    };
    auto menuIds = [] (const PopupMenu& m)
    {
        std::vector<int> ids;
        for (PopupMenu::MenuItemIterator it (m, true); it.next();)
            if (it.getItem().itemID > 0)
                ids.push_back (it.getItem().itemID);
        return ids;
    };
    auto has = [] (const std::vector<int>& v, int x) { return std::find (v.begin(), v.end(), x) != v.end(); };
    const ModifierKeys none, ctrl (ModifierKeys::commandModifier);
    auto p2State = []
    {
        auto s = sampleState();
        s.params.pitchAmount = 0.7;
        s.params.timingAmount = 0.8;
        s.params.link = false;
        s.features = feature::all;
        return s;
    };
    auto beginP2 = [&] (const FakeEvent& e, std::vector<FakeEvent> others = {})
    {
        panel.setTrackView (false);
        model.state = p2State();
        model.startEditing (e, std::move (others));
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
        refresh();
        canvas.setTool (EditTool::select);
        canvas.setSnap (SnapMode::semitone);
        canvas.fitEvent();
        refresh();
    };
    // every P2 part on the toolbar or in its 더 보기 menu (empty: all reachable)
    auto unreachable = [&] () -> String
    {
        const auto ids = menuIds (panel.createToolMenu());
        StringArray miss;
        for (auto t : { EditTool::gain, EditTool::formant })
            if (! panel.toolButtons[(int) t]->isVisible() && ! has (ids, NoteEditorPanel::kMenuToolBase + (int) t))
                miss.add (toolName (t));
        if (! panel.scaleButton.isVisible() && ! has (ids, NoteEditorPanel::kMenuScale))
            miss.add ("scale");
        if (! panel.macroButton.isVisible() && ! has (ids, NoteEditorPanel::kMenuMacro))
            miss.add ("macro");
        if (! panel.trackViewButton.isVisible() && ! has (ids, NoteEditorPanel::kMenuTrackView))
            miss.add ("track view");
        if (! ids.empty() && ! panel.toolMoreButton.isVisible())
            miss.add ("the 더 보기 button");
        if (! panel.snapChoice.isVisible() && ! panel.snapMenuButton.isVisible())
            miss.add ("snap");
        if (panel.snapChoice.isVisible() && ! panel.snapChoice.buttons[(int) SnapMode::scale]->isVisible())
            miss.add ("the scale snap");
        return miss.joinIntoString (", ");
    };
    auto visibleP2 = [&]
    {
        StringArray v;
        for (auto [name, c] : std::initializer_list<std::pair<const char*, Component*>> {
                 { "volume", panel.toolButtons[(int) EditTool::gain] }, { "formant", panel.toolButtons[(int) EditTool::formant] },
                 { "scale", &panel.scaleButton }, { "view", &panel.trackViewButton }, { "macro", &panel.macroButton },
                 { "more", &panel.toolMoreButton }, { "snap menu", &panel.snapMenuButton }, { "page", &panel.inspectorPage } })
            if (c->isVisible())
                v.add (name);
        return v.joinIntoString (" ");
    };

    //------------------------------------------------------------------ gated: the plug-in today (no P2 feature)
    theme->setTheme (ThemeId::Sakura);
    {
        model.state = sampleState();
        model.startEditing (p2Event());
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
        refresh();
        canvas.fitEvent();
        refresh();
        clickNote (2);
        refresh();
        bool hidden = true;
        for (auto* c : std::initializer_list<Component*> { panel.toolButtons[(int) EditTool::gain], panel.toolButtons[(int) EditTool::formant],
                                                          &panel.toolMoreButton, &panel.scaleButton, &panel.trackViewButton, &panel.macroButton,
                                                          &panel.inspectorPage, panel.snapChoice.buttons[(int) SnapMode::scale] })
            hidden = hidden && ! c->isVisible();
        const bool keys = ! canvas.keyCommand (KeyPress ('g')) && ! canvas.keyCommand (KeyPress ('f')) && canvas.getTool() == EditTool::select;
        const auto resetIds = menuIds (insp.createResetMenu());
        canvas.setTool (EditTool::gain);            // (no button or key offers it: as if it were picked)
        const int applies = model.applyCalls;
        const auto c2 = canvas.noteBox (2).getCentre();
        gesture (c2, c2.translated (0.0f, -40.0f), none);
        const bool refused = model.applyCalls == applies && canvas.getFeedback() == NoteEditorView::featureRefusal();
        canvas.setTool (EditTool::select);
        refresh();
        check ("P2 gated (ViewState::features 0, the plug-in until E4): no P2 part shows, G / F go to the host, the reset menu "
               "keeps its 8 kinds, a P2 tool is refused with the reason",
               hidden && keys && resetIds.size() == 8 && refused,
               visibleP2() + " | menu " + String ((int) resetIds.size()) + " | " + canvas.getFeedback());
        checkLayoutNow ("P2 gated 1040x640");
    }

    //------------------------------------------------------------------ the P2 scene: the parts, F9, the badges
    beginP2 (p2Event());
    clickNote (2);
    refresh();
    {
        const bool all = panel.toolButtons[(int) EditTool::gain]->isVisible() && panel.toolButtons[(int) EditTool::formant]->isVisible()
                         && panel.snapChoice.isVisible() && panel.snapChoice.buttons[(int) SnapMode::scale]->isVisible()
                         && panel.scaleButton.isVisible() && panel.trackViewButton.isVisible() && panel.macroButton.isVisible()
                         && panel.inspectorPage.isVisible() && ! panel.toolMoreButton.isVisible();
        check ("P2 toolbar at 1040 x 640: 볼륨 and 포먼트 beside the tools, 맞춤 with 스케일, the scale button, [트랙 보기], "
               "음정 맞춤, the inspector's 기본 | 고급 (nothing in a 더 보기 menu)",
               all, visibleP2());
        (void) snapshot (frame);
        const auto& st = canvas.lastPaint();
        const float h2 = canvas.noteBox (2).getHeight(), h8 = canvas.noteBox (8).getHeight(), h5 = canvas.noteBox (5).getHeight();
        check ("F9 blob height by loudness (display only): the loudest note full height, -20 dB 60 %, -12 dB with -6 dB of gain "
               "64 % (1 + dB / 50, at least 40 %)",
               std::abs (h8 / h2 - 0.6f) < 0.03f && std::abs (h5 / h2 - 0.64f) < 0.03f && st.minBlobHeight < st.maxBlobHeight,
               String (h2, 1) + " / " + String (h8, 1) + " / " + String (h5, 1));
        const uint32_t p2Bits = prop::gain | prop::mute | prop::formant | prop::transitionIn | prop::attack | prop::detail;
        check ("P2 marks: badges for 볼륨, 음소거, 포먼트, 전환, 어택, 디테일 on their notes; the muted note an outline only; the "
               "time handle, the formant bar and the pinned transition's mark drawn",
               (st.badgeKinds & p2Bits) == p2Bits && st.muted == 1 && st.handles == 1 && st.formantMarks == 1 && st.transitionMarks >= 1,
               String::toHexString ((int) st.badgeKinds) + ", muted " + String (st.muted) + ", handles " + String (st.handles)
                   + ", formant " + String (st.formantMarks) + ", transitions " + String (st.transitionMarks));
        checkLayoutNow ("P2 scene 1040x640");
        png ("note_p2_sakura_100");
        theme->setTheme (ThemeId::Dark);
        refresh();
        checkLayoutNow ("P2 scene 1040x640 dark");
        png ("note_p2_dark_100");
        theme->setTheme (ThemeId::Sakura);
        refresh();
    }
    {
        // every size and scale, both themes: nothing clipped, every P2 part reachable
        StringArray bad;
        for (auto th : { ThemeId::Sakura, ThemeId::Dark })
        {
            theme->setTheme (th);
            for (auto [w, h, sc] : sizes)
            {
                applySize (w, h, sc);
                refresh();
                const auto p = problemsNow();
                const auto miss = unreachable();
                const String key = String (themeName (th)) + " " + String (w) + "x" + String (h) + " " + String (roundToInt (sc * 100.0f)) + "%";
                if (! p.isEmpty())
                    bad.add (key + ": " + p[0]);
                if (miss.isNotEmpty())
                    bad.add (key + ": unreachable " + miss);
                if (w == kMinWidth && h == kMinHeight && th == ThemeId::Sakura)
                {
                    png ("note_p2_compact");
                    const auto ids = menuIds (panel.createToolMenu());
                    check ("P2 compact (900 x 330): one row; 볼륨, 포먼트, 스케일, 음정 맞춤 and 트랙 보기 in the 더 보기 menu",
                           panel.isCompact() && panel.toolMoreButton.isVisible() && ids.size() == 5
                               && has (ids, NoteEditorPanel::kMenuToolBase + (int) EditTool::gain) && has (ids, NoteEditorPanel::kMenuScale)
                               && has (ids, NoteEditorPanel::kMenuMacro) && has (ids, NoteEditorPanel::kMenuTrackView),
                           visibleP2() + " | " + String ((int) ids.size()) + " items");
                }
            }
        }
        theme->setTheme (ThemeId::Sakura);
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
        refresh();
        check ("P2 laid out at 8 sizes / scales in both themes without clipping or overlap; every P2 part on the toolbar or in "
               "the 더 보기 menu", bad.isEmpty(), bad.joinIntoString (" | "));
    }

    //------------------------------------------------------------------ F1 볼륨 (G)
    {
        beginP2 (p2Event());
        const bool key = canvas.keyCommand (KeyPress ('g')) && canvas.getTool() == EditTool::gain;
        refresh();
        const bool button = panel.toolButtons[(int) EditTool::gain]->getToggleState();
        const auto c2 = canvas.noteBox (2).getCentre();
        gesture (c2, c2.translated (0.0f, -50.0f), none, false);
        const double previewDb = shown().notes[2].gainDb;
        const auto said = canvas.getFeedback();
        canvas.endGesture (c2.translated (0.0f, -50.0f), none);
        refresh();
        const auto up = model.lastApplied;
        check ("F1 볼륨 tool (G): an upward drag of 50 px = +10 dB (0.2 dB per px), shown while dragging, one command",
               key && button && std::abs (previewDb - 10.0) < 1.0e-9 && said.contains ("+10.0 dB") && up.kind == EditCommand::Kind::notes
                   && up.changes.size() == 1 && up.changes[0].set == prop::gain && up.changes[0].gainDb == 10.0
                   && shown().notes[2].gainDb == 10.0,
               String (previewDb, 2) + " | " + said + " | " + String (up.changes.empty() ? -99.0 : up.changes[0].gainDb, 2));
        png ("note_p2_gain");
        const auto c2b = canvas.noteBox (2).getCentre();
        gesture (c2b, c2b.translated (0.0f, -30.0f), none, false);
        const auto limit = canvas.getFeedback();
        canvas.endGesture (c2b.translated (0.0f, -30.0f), none);
        refresh();
        const double top = model.lastApplied.changes[0].gainDb;
        canvas.beginGesture (canvas.noteBox (2).getCentre(), none, 2);
        refresh();
        const auto mute = model.lastApplied;
        (void) snapshot (frame);
        const int mutedDrawn = canvas.lastPaint().muted;
        canvas.beginGesture (canvas.noteBox (2).getCentre(), none, 2);
        refresh();
        const auto unmute = model.lastApplied;
        check ("F1: the drag stops at +12 dB and says so; a double-click mutes (drawn as an outline), another unmutes",
               top == 12.0 && limit.contains ("+12") && mute.changes.size() == 1 && mute.changes[0].set == prop::mute
                   && mutedDrawn == 2 && unmute.changes[0].reset == prop::mute && ! shown().notes[2].muted,
               String (top, 1) + " | " + limit + " | muted drawn " + String (mutedDrawn));
        canvas.setTool (EditTool::select);
    }

    //------------------------------------------------------------------ F2 포먼트 (F)
    {
        const bool key = canvas.keyCommand (KeyPress ('f')) && canvas.getTool() == EditTool::formant;
        const auto c3 = canvas.noteBox (3).getCentre();
        gesture (c3, c3.translated (0.0f, -100.0f), none);
        refresh();
        const auto up = model.lastApplied;
        const auto c3b = canvas.noteBox (3).getCentre();
        gesture (c3b, c3b.translated (0.0f, 460.0f), none, false);
        const auto limit = canvas.getFeedback();
        canvas.endGesture (c3b.translated (0.0f, 460.0f), none);
        refresh();
        const auto down = model.lastApplied;
        canvas.beginGesture (canvas.noteBox (3).getCentre(), none, 2);
        refresh();
        const auto reset = model.lastApplied;
        check ("F2 포먼트 tool (F): 100 px up = +200 cents (2 c per px), the drag stops at -700 c and says so, a double-click resets",
               key && up.changes[0].set == prop::formant && up.changes[0].formantCents == 200.0 && down.changes[0].formantCents == -700.0
                   && limit.contains ("700") && reset.changes[0].reset == prop::formant && (shown().notes[3].pinned & prop::formant) == 0,
               String (up.changes[0].formantCents, 0) + " | " + String (down.changes[0].formantCents, 0) + " | " + limit);
        canvas.setTool (EditTool::select);
    }

    //------------------------------------------------------------------ F3 transition speed
    {
        beginP2 (p2Event());
        canvas.keyCommand (KeyPress ('p'));
        refresh();
        const auto b2 = canvas.noteBox (2);                 // note 2 -> 3: legato, no pin yet
        const Point<float> grip (b2.getRight() - 3.0f, b2.getCentreY());
        const auto hit = canvas.hitAt (grip);
        const auto hitMiddle = canvas.hitAt (b2.getCentre());
        gesture (grip, grip.translated (0.0f, -80.0f), none, false);
        const auto said = canvas.getFeedback();
        canvas.endGesture (grip.translated (0.0f, -80.0f), none);
        refresh();
        const auto fast = model.lastApplied;
        const bool selectedAfter = canvas.getSelection() == std::vector<int> { 3 };
        (void) snapshot (frame);
        const int marks = canvas.lastPaint().transitionMarks;
        png ("note_p2_transition");
        gesture (grip, grip.translated (0.0f, 160.0f), none, false);     // 200 % -> 50 %
        const auto saidSlow = canvas.getFeedback();
        canvas.endGesture (grip.translated (0.0f, 160.0f), none);
        refresh();
        gesture (grip, grip.translated (0.0f, 400.0f), none);
        refresh();
        const auto slow = model.lastApplied;
        canvas.beginGesture (grip, none, 2);
        refresh();
        const auto reset = model.lastApplied;
        check ("F3 transition speed (the pitch tool on the rear of a note before a legato one, DESIGN_edit 8.2): 80 px up = "
               "200 % for the note after the boundary (selected), down to 25 %, a double-click resets it; each legato boundary "
               "marked while the pitch tool is on; below 100 % the hint bar says how fast it really gets (50 % -> about 59 %)",
               hit.part == NoteEditorView::Part::transition && hit.note == 2 && hitMiddle.part == NoteEditorView::Part::body
                   && fast.changes.size() == 1 && fast.changes[0].index == 3 && fast.changes[0].set == prop::transitionIn
                   && fast.changes[0].transitionIn == 2.0 && said.contains ("200 %") && selectedAfter && slow.changes[0].transitionIn == 0.25
                   && saidSlow.contains (ko (u8"실제로는 약 59 %")) && reset.changes[0].reset == prop::transitionIn && marks >= 4,
               String ((int) hit.part) + " | " + said + " | " + saidSlow + " | " + String (fast.changes.empty() ? 0.0 : fast.changes[0].transitionIn, 2)
                   + " | " + String (slow.changes.empty() ? 0.0 : slow.changes[0].transitionIn, 2) + " | marks " + String (marks));
        canvas.setTool (EditTool::select);
    }
    {
        // the marks themselves: what the user sees is what he grabs, also beside both blobs (a step wider than a blob)
        using Part = NoteEditorView::Part;
        beginP2 (p2Event());
        canvas.setTool (EditTool::pitch);
        refresh();
        const int n = (int) shown().notes.size();
        auto count = [&] (int& soft, int& onMark, int& bodies, int& wide)
        {
            soft = onMark = bodies = 0;
            wide = -1;
            for (int i = 0; i < n; ++i)
            {
                const auto box = canvas.noteBox (i);
                const auto c = canvas.hitAt (box.getCentre());
                bodies += c.part == Part::body && c.note == i ? 1 : 0;
                if (! shown().notes[(size_t) i].softAfter || i + 1 >= n)
                    continue;
                ++soft;
                const auto m = canvas.transitionMark (i);
                const auto h = canvas.hitAt (m);
                onMark += h.part == Part::transition && h.note == i ? 1 : 0;
                if (wide < 0 && (shown().notes[(size_t) i + 1].pinned & prop::transitionIn) == 0      // (no speed set yet)
                    && ! box.expanded (0.0f, 2.0f).contains (m) && ! canvas.noteBox (i + 1).expanded (0.0f, 2.0f).contains (m))
                    wide = i;
            }
        };
        int soft = 0, onMark = 0, bodies = 0, wide = -1;
        count (soft, onMark, bodies, wide);
        bool dragged = false, resets = false, tells = false;
        String saidWide;
        if (wide >= 0)
        {
            const auto m = canvas.transitionMark (wide);
            tells = canvas.cursorAt (m) == MouseCursor (MouseCursor::UpDownResizeCursor)
                    && canvas.hoverHintAt (m).startsWith (ko (u8"전환"))
                    && canvas.hitAt (m.translated (5.0f, -3.0f)).part == Part::transition
                    && canvas.hitAt (m.translated (12.0f, 0.0f)).part != Part::transition;
            gesture (m, m.translated (0.0f, -80.0f), none, false);
            saidWide = canvas.getFeedback();
            canvas.endGesture (m.translated (0.0f, -80.0f), none);
            refresh();
            const auto fast = model.lastApplied;
            dragged = fast.changes.size() == 1 && fast.changes[0].index == wide + 1 && fast.changes[0].set == prop::transitionIn
                      && fast.changes[0].transitionIn == 2.0;
            canvas.beginGesture (canvas.transitionMark (wide), none, 2);
            refresh();
            const auto reset = model.lastApplied;
            resets = reset.changes.size() == 1 && reset.changes[0].index == wide + 1 && reset.changes[0].reset == prop::transitionIn;
        }
        // with the selection tool a mark is no handle; far zoomed out (blobs a few pixels wide) every blob keeps its body
        canvas.setTool (EditTool::select);
        const bool otherTool = wide >= 0 && canvas.hitAt (canvas.transitionMark (wide)).part != Part::transition;
        canvas.setTool (EditTool::pitch);
        for (int k = 0; k < 6; ++k)
            canvas.zoomTime (0.5, canvas.plotArea().getCentreX());
        refresh();
        int soft2 = 0, onMark2 = 0, bodies2 = 0, wide2 = -1;
        count (soft2, onMark2, bodies2, wide2);
        float narrow = 1.0e6f;
        for (int i = 0; i < n; ++i)
            narrow = jmin (narrow, canvas.noteBox (i).getWidth());
        canvas.fitEvent();
        // the model does not take transitions: no marks, nothing to grab in their place
        model.state.features = feature::all & ~feature::transition;
        refresh();
        (void) snapshot (frame);
        const bool gated = canvas.lastPaint().transitionMarks == 0
                           && (wide < 0 || canvas.hitAt (canvas.transitionMark (wide)).part == Part::none);
        model.state.features = feature::all;
        refresh();
        check ("F3 marks: every mark between legato notes is grabbed where it is drawn, also beside both blobs (a wide step): the "
               "cursor and the hint say so, 80 px up = 200 % for the note after it, a double-click resets it; the blobs keep "
               "their bodies, zoomed far out too; only with the pitch tool, and only if the model takes transitions",
               soft >= 4 && onMark == soft && bodies == n && wide >= 0 && tells && dragged && resets && otherTool && bodies2 == n && gated,
               String (onMark) + " of " + String (soft) + " marks, bodies " + String (bodies) + " of " + String (n) + ", wide step after note "
                   + String (wide) + " | " + saidWide + " | " + (tells ? "" : "cursor / hint! ") + (dragged ? "" : "drag! ")
                   + (resets ? "" : "reset! ") + (otherTool ? "" : "other tool! ") + (gated ? "" : "gated! ") + "zoomed out: narrowest blob "
                   + String (narrow, 1) + " px, bodies " + String (bodies2));
        canvas.setTool (EditTool::select);
    }

    //------------------------------------------------------------------ F6 time handles
    {
        beginP2 (p2Event());
        canvas.keyCommand (KeyPress ('t'));
        refresh();
        const auto b4 = canvas.noteBox (4);
        const double b4u0 = shown().notes[4].u0, b4u1 = shown().notes[4].u1;
        const Point<float> at (b4.getX() + b4.getWidth() * 0.5f, b4.getCentreY());
        canvas.beginGesture (at, ctrl);
        canvas.endGesture (at, ctrl);
        refresh();
        const auto added = model.lastApplied;
        const auto& n4 = shown().notes[4];
        const bool one = n4.timeHandles.size() == 1;
        const double takeAt = one ? n4.timeHandles[0].first : 0.0, outAt = one ? n4.timeHandles[0].second : 0.0;
        const auto hx = canvas.xForTime (outAt);
        const auto hit = canvas.hitAt ({ hx, b4.getCentreY() });
        const auto hitHead = canvas.hitAt ({ hx + 2.0f, canvas.noteBox (4).getBottom() + 5.0f });      // its head, under the blob
        const auto hitBelow = canvas.hitAt ({ hx, canvas.noteBox (4).getBottom() + 12.0f });
        gesture ({ hx, b4.getCentreY() }, { hx + 8.0f, b4.getCentreY() }, none);
        refresh();
        const auto moved = model.lastApplied;
        const auto& m4 = shown().notes[4];
        const bool movedOk = moved.kind == EditCommand::Kind::timeHandle && m4.timeHandles.size() == 1
                             && std::abs (m4.timeHandles[0].first - takeAt) < 1.0e-9
                             && std::abs (m4.timeHandles[0].second - (outAt + 8.0 / canvas.pixelsPerSecond())) < 1.0e-6;
        png ("note_p2_handles");
        // far: each side stays within 0.5 - 2 x of its recorded length
        const auto hx2 = canvas.xForTime (m4.timeHandles[0].second);
        gesture ({ hx2, b4.getCentreY() }, { hx2 + 400.0f, b4.getCentreY() }, none, false);
        const auto limit = canvas.getFeedback();
        canvas.endGesture ({ hx2 + 400.0f, b4.getCentreY() }, none);
        refresh();
        const auto& c4 = shown().notes[4];
        const double h = c4.timeHandles.empty() ? 0.0 : c4.timeHandles[0].second;
        const double ratioBefore = (h - c4.u0) / (c4.timeHandles.empty() ? 1.0 : c4.timeHandles[0].first - c4.t0);
        const double ratioAfter = (c4.u1 - h) / (c4.timeHandles.empty() ? 1.0 : c4.t1 - c4.timeHandles[0].first);
        canvas.beginGesture ({ canvas.xForTime (h), b4.getCentreY() }, none, 2);
        refresh();
        const auto removed = model.lastApplied;
        check ("F6 time handles (박자 tool): Ctrl+click adds one where clicked (timing there unchanged) and pins the note's ends "
               "where they play (proto time_handle_command), dragging it (its line or its head under the blob) moves its output time (its take time stays), the parts "
               "beside it stay within 0.5 - 2 x and it says so, a double-click removes it",
               added.kind == EditCommand::Kind::timeHandle && one && hit.part == NoteEditorView::Part::handle
                   && hitHead.part == NoteEditorView::Part::handle && hitBelow.part == NoteEditorView::Part::none && movedOk
                   && (added.changes[0].set & (prop::onsetOut | prop::endOut)) == (prop::onsetOut | prop::endOut)
                   && std::abs (added.changes[0].onsetOut - b4u0) < 1.0e-9 && std::abs (added.changes[0].endOut - b4u1) < 1.0e-9
                   && limit.isNotEmpty() && ratioBefore <= 2.0 + 1.0e-6 && ratioAfter >= 0.5 - 1.0e-6
                   && removed.kind == EditCommand::Kind::timeHandle && removed.changes.size() == 1 && removed.changes[0].timeHandles.empty()
                   && shown().notes[4].timeHandles.empty(),
               "take " + String (takeAt, 3) + " out " + String (outAt, 3) + " | " + limit + " | ratios " + String (ratioBefore, 2) + " / "
                   + String (ratioAfter, 2));
        canvas.setTool (EditTool::select);
    }

    //------------------------------------------------------------------ the inspector's 고급 page (F1 / F2 / F3 / F6 / F7)
    {
        beginP2 (p2Event());
        clickNote (1);
        refresh();
        click (*panel.inspectorPage.buttons[1]);
        refresh();
        const bool page = insp.getPage() == 1 && insp.gainValue.isVisible() && insp.detailValue.isVisible() && insp.muteButton.isVisible()
                          && ! insp.pitchValue.isVisible() && ! insp.linkButton.isVisible() && insp.resetButton.isVisible();
        const auto t1 = insp.transitionValue.getText();
        const auto reach1 = insp.transitionReach.isVisible() ? insp.transitionReach.getText() : String ("(hidden)");
        const auto attackReach1 = insp.attackReach.getText();
        png ("note_p2_inspector");
        type (insp.gainValue, "-75");
        const auto gain = model.lastApplied.changes[0];
        type (insp.formantValue, "+150");
        const auto formant = model.lastApplied.changes[0];
        type (insp.transitionValue, "300");
        const auto transition = model.lastApplied.changes[0];
        type (insp.attackValue, "50");
        const auto attack = model.lastApplied.changes[0];
        type (insp.detailValue, "40");
        const auto detail = model.lastApplied.changes[0];
        click (insp.muteButton);
        refresh();
        const auto mute = model.lastApplied.changes[0];
        const bool reachGone = ! insp.transitionReach.isVisible();             // 300 %: as asked
        type (insp.attackValue, "300");
        const auto attackTop = model.lastApplied.changes[0];
        type (insp.attackValue, "50");
        const auto texts = insp.gainValue.getText() + " | " + insp.formantValue.getText() + " | " + insp.transitionValue.getText() + " | "
                           + insp.attackValue.getText() + " | " + insp.detailValue.getText();
        check ("inspector 고급 page: 볼륨 typed -75 -> -60 dB, 포먼트 +150 c, 전환 속도 300 %, 디테일 40 %, [음소거]; 어택 "
               "within what the note can reach (70 - 160 %: typed 50 -> 70 %, 300 -> 160 %), shown under it; a transition "
               "below 100 % says how fast it really gets (50 % -> about 59 %); the 기본 rows hidden, the reset row on both "
               "pages",
               page && t1 == "50 %" && reach1 == ko (u8"실제로는 약 59 %") && attackReach1 == ko (u8"가능 70 ~ 160 %") && reachGone
                   && gain.set == prop::gain && gain.gainDb == -60.0 && formant.formantCents == 150.0
                   && transition.set == prop::transitionIn && transition.transitionIn == 3.0 && attack.attack == 0.7
                   && attackTop.attack == 1.6 && detail.set == prop::detail && std::abs (detail.detail - 0.4) < 1.0e-9
                   && mute.set == prop::mute && insp.muteButton.getToggleState()
                   && texts == "-60.0 dB | " + centsText (150.0) + " | 300 % | 70 % | 40 %",
               t1 + " | " + reach1 + " | " + attackReach1 + " | " + texts + " | " + String (attackTop.attack, 2));
        checkLayoutNow ("inspector 고급 page 1040x640");
        // a value drag on the page: previews, then one command
        const int previews = model.previewCalls, applies = model.applyCalls;
        insp.attackValue.onDrag (80.0f, false);
        insp.attackValue.onDragEnd();
        refresh();
        const auto dragged = model.lastApplied.changes[0];
        const int dragPreviews = model.previewCalls - previews, dragApplies = model.applyCalls - applies;
        // a note without a legato predecessor: no transition into it
        clickNote (0);
        refresh();
        const bool noTransition = insp.transitionValue.getText() == ko (u8"—") && ! insp.transitionValue.isEnabled();
        // a note that takes no attack anchor (the model's reach [1, 1]): it says so, the field is off
        clickNote (8);
        refresh();
        bool noAttack = insp.attackReach.getText() == ko (u8"어택을 바꿀 수 없는 음") && ! insp.attackValue.isEnabled();
        // an empty range (computed, nothing reachable: +inf / -inf): 범위 없음, the field off
        clickNote (7);
        refresh();
        noAttack = noAttack && insp.attackReach.getText() == ko (u8"범위 없음") && ! insp.attackValue.isEnabled();
        // a long take: EditView without the reach; the inspector asks the model for the notes it shows
        model.decorate = [] (EditView& v) { for (auto& n : v.notes) n.attackMin = n.attackMax = std::numeric_limits<double>::quiet_NaN(); };
        model.publish();
        refresh();
        const int asked = model.attackCalls;
        clickNote (1);
        refresh();
        const bool onRequest = model.attackCalls > asked && insp.attackReach.getText() == ko (u8"가능 70 ~ 160 %");
        model.decorate = nullptr;
        model.publish();
        refresh();
        // the reset row: every property of the note, the pinned P2 ones too; the menu has the P2 kinds
        clickNote (1);
        refresh();
        click (insp.resetButton);
        refresh();
        const auto all = model.lastApplied.changes[0];
        const auto ids = menuIds (insp.createResetMenu());
        clickNote (6);
        refresh();
        insp.resetMenuChosen (21);
        const auto formantOnly = model.lastApplied.changes[0];
        insp.resetMenuChosen (20);
        const auto gainOnly = model.lastApplied;
        check ("inspector 고급: a drag on 어택 (80 px up = 2 x: 70 -> 140 %) previews then commits; a note after a hard boundary "
               "shows 전환 속도 \"—\" (disabled); a note without an attack anchor says so and one with an empty range says "
               "\"범위 없음\" (field off); where EditView has no reach the inspector asks the model (EditorActions::attackRange); "
               "[자동으로 되돌리기] takes the P2 pins too; the menu has 볼륨·음소거 / 포먼트 / 전환 / 어택 / 디테일 / 시간 손잡이 "
               "(14 items) and each resets only its kind",
               dragPreviews > 0 && dragApplies == 1 && dragged.set == prop::attack
                   && std::abs (dragged.attack - 1.4) < 1.0e-9 && noTransition && noAttack && onRequest
                   && all.reset == (prop::editable | prop::gain | prop::mute | prop::formant | prop::transitionIn | prop::attack | prop::detail)
                   && ids.size() == 14 && formantOnly.reset == prop::formant && formantOnly.set == 0,
               String (dragged.attack, 2) + " | " + String::toHexString ((int) all.reset) + " | " + String ((int) ids.size()) + " | "
 + String ((int) gainOnly.changes.size()) + " | previews " + String (dragPreviews) + " applies "
                   + String (dragApplies) + " | noTransition " + String ((int) noTransition) + " ("
                   + insp.transitionValue.getText() + ") | formant reset " + String::toHexString ((int) formantOnly.reset) + "/"
                   + String::toHexString ((int) formantOnly.set) + " | noAttack " + String ((int) noAttack) + " onRequest "
                   + String ((int) onRequest) + " (" + insp.attackReach.getText() + ")");
        click (*panel.inspectorPage.buttons[0]);
        refresh();
    }

    //------------------------------------------------------------------ F4 음정 맞춤
    {
        beginP2 (p2Event());
        canvas.setSelection ({ 0, 1, 2, 3 });
        refresh();
        auto& mp = panel.macroPanel;
        const auto before = model.state.edit;               // (the model then shows the macro's preview composed)
        const auto& e0 = *before;
        click (panel.macroButton);
        refresh();
        const bool open = mp.isVisible() && canvas.isModal() && mp.scopeChoice.getSelected() == 0;
        png ("note_p2_macro");                              // (its defaults: 100 %, 0 %, 반음, the selection)
        // 100 %: every unedited selected note onto its semitone; note 1 (its pitch tuned by hand) left alone
        const auto& pv = shown();
        bool onSemitone = true;
        for (int i : { 0, 2, 3 })
            onSemitone = onSemitone && std::abs (std::fmod (pv.notes[(size_t) i].centre, 100.0)) < 1.0e-6;
        const bool pinnedKept = pv.notes[1].centre == e0.notes[1].centre;
        const int changed = mp.changedNotes();
        // half way, drift halved, the edited note included
        ui::PitchMacro m;
        m.centrePct = 50.0;
        m.driftReductionPct = 50.0;
        m.includeEdited = true;
        mp.setMacro (m);
        const auto half = canvas.pitchMacroCommand (m);
        bool halfOk = half.changes.size() == 4;
        for (const auto& ch : half.changes)
        {
            const auto& n = e0.notes[(size_t) ch.index];
            const double target = 100.0 * std::round (n.centre / 100.0);
            const double drift0 = (n.pinned & prop::drift) != 0 ? n.driftPct : n.driftStartPct;
            // the flag on the notes the macro tunes, not on the one tuned by hand (note 1: it stays so)
            const bool flag = (ch.set & prop::macroPitch) != 0;
            halfOk = halfOk && std::abs (ch.centre - std::round ((n.centre + 0.5 * (target - n.centre)) * 100.0) / 100.0) < 1.0e-6
                     && ch.driftPct == (double) roundToInt (drift0 * 0.5) && (ch.set & (prop::centre | prop::drift)) == (prop::centre | prop::drift)
                     && flag == (ch.index != 1);
        }
        // the target 기준 음: each note's ghost
        m.centrePct = 100.0;
        m.driftReductionPct = 0.0;
        m.target = ui::PitchMacro::Target::ghost;
        mp.setMacro (m);
        const auto ref = canvas.pitchMacroCommand (m);
        bool refOk = ! ref.changes.empty();
        for (const auto& ch : ref.changes)
            refOk = refOk && std::any_of (e0.ghosts.begin(), e0.ghosts.end(), [&] (const EditGhost& g) { return g.centre == ch.centre; });
        // keys while it is open: the view's keys do nothing, Space still goes to the host; a click on the notes does nothing
        const bool keys = canvas.keyCommand (KeyPress ('p')) && canvas.getTool() == EditTool::select
                          && ! canvas.keyCommand (KeyPress (KeyPress::spaceKey));
        const auto selBefore = canvas.getSelection();
        canvas.beginGesture (canvas.noteBox (6).getCentre(), none);
        canvas.endGesture (canvas.noteBox (6).getCentre(), none);
        const bool blocked = canvas.getSelection() == selBefore;
        checkLayoutNow ("음정 맞춤 open 1040x640");
        const int labels = (int) model.labels.size(), applies = model.applyCalls;
        click (mp.applyButton);
        refresh();
        const auto applied = model.lastApplied;
        const bool oneStep = model.applyCalls == applies + 1 && (int) model.labels.size() == labels + 1
                             && applied.kind == EditCommand::Kind::correctPitch && applied.macro.target == ui::PitchMacro::Target::ghost
                             && ! mp.isVisible() && ! canvas.isModal();
        // the macro's notes carry its flag (they do not count as tuned by hand); a pitch set by hand clears it
        const bool flagged = (model.ev.pins[0].set & prop::macroPitch) != 0 && (model.ev.pins[2].set & prop::macroPitch) != 0
                             && (model.ev.pins[1].set & prop::macroPitch) == 0;
        check ("F4 음정 맞춤: opens over the notes (the selection; the view takes no clicks or editing keys, Space still goes to "
               "the host); 100 % puts every unedited note on its semitone and leaves the hand-tuned one; 50 % / 흔들림 50 % "
               "with the edited note: half way, drift halved; 기준 음: each note's ghost; [적용] = one undo step; the notes it "
               "tuned carry the macroPitch flag (8192), the hand-tuned one not",
               open && onSemitone && pinnedKept && changed == 3 && halfOk && refOk && keys && blocked && oneStep && flagged,
               "changed " + String (changed) + ", half " + String ((int) half.changes.size()) + ", ref " + String ((int) ref.changes.size())
                   + " | open " + String ((int) open) + " semitone " + String ((int) onSemitone) + " kept " + String ((int) pinnedKept)
                   + " halfOk " + String ((int) halfOk) + " refOk " + String ((int) refOk) + " keys " + String ((int) keys) + " blocked "
                   + String ((int) blocked) + " oneStep " + String ((int) oneStep) + " flagged " + String ((int) flagged) + " (applies "
                   + String (model.applyCalls - applies) + " labels " + String ((int) model.labels.size() - labels) + " kind "
                   + String ((int) applied.kind) + " target " + String ((int) applied.macro.target) + " visible "
                   + String ((int) mp.isVisible()) + " modal " + String ((int) canvas.isModal()) + ")");
        // [취소] and Esc: nothing applied, the preview gone
        canvas.setSelection ({});
        refresh();
        click (panel.macroButton);
        refresh();
        const bool allNotes = mp.scopeChoice.getSelected() == 1 && ! mp.scopeChoice.buttons[0]->isEnabled() && mp.changedNotes() > 0;
        const int applies2 = model.applyCalls;
        click (mp.cancelButton);
        refresh();
        const bool cancelled = model.applyCalls == applies2 && ! mp.isVisible() && canvas.shownEdit() == model.state.edit.get();
        click (panel.macroButton);
        refresh();
        canvas.keyCommand (KeyPress (KeyPress::escapeKey));
        refresh();
        const bool escaped = model.applyCalls == applies2 && ! mp.isVisible() && ! canvas.isModal();
        check ("F4: with nothing selected it covers every note; [취소] and Esc apply nothing and drop the preview",
               allNotes && cancelled && escaped);
        // the low window: the wide form
        applySize (kMinWidth, kMinHeight, 1.0f);
        refresh();
        panel.toolMenuChosen (NoteEditorPanel::kMenuMacro);
        refresh();
        const bool wide = mp.isVisible() && mp.isWide() && mp.getHeight() == mp.wideHeight() && mp.getWidth() == mp.wideWidth()
                          && panel.getLocalBounds().contains (mp.getBounds()) && panel.shade.isVisible();
        checkLayoutNow ("음정 맞춤 open 900x330");
        png ("note_p2_macro_compact");
        check ("F4 in the compact layout (from the 더 보기 menu): its wide, low form over the toolbar and the note view, the "
               "rest of the editor shaded", wide, mp.getBounds().toString() + " in " + panel.getLocalBounds().toString());
        click (mp.cancelButton);
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
        refresh();
    }

    //------------------------------------------------------------------ F5 key / scale
    {
        beginP2 (p2Event());
        auto& sc = panel.scaleChooser;
        click (panel.scaleButton);
        refresh();
        const bool open = sc.isVisible() && canvas.isModal();
        click (*sc.keyButtons[9]);                          // A (major by default)
        (void) snapshot (frame);
        const auto stA = canvas.lastPaint();
        const bool preview = canvas.gridScale() == EditScale { EditScale::Type::major, 9 } && stA.scaleLanes > 0 && stA.offScaleLanes > 0;
        // 기준에서 찾기: asked; the best three offered with their scores, the first chosen, another a click away
        model.suggestDeferred = true;
        click (sc.suggestButton);
        refresh();
        const bool asking = model.suggestCalls == 1 && sc.suggestionLabel.getText().contains (ko (u8"찾는 중"))
                            && ! sc.suggestionButtons[0]->isVisible() && ! sc.suggestButton.isEnabled();
        model.answerSuggestion();
        refresh();
        const auto sugs = model.suggestions;
        const auto sug = sugs.empty() ? EditScale() : sugs[0].scale;
        bool everyGhost = sug.isSet();
        for (const auto& g : model.ev.ghosts)
            everyGhost = everyGhost && sug.contains (roundToInt (g.centre / 100.0));
        bool offered = sugs.size() == 3 && sugs[0].score >= sugs[1].score && sugs[1].score >= sugs[2].score;
        for (int i = 0; i < 3 && offered; ++i)
            offered = sc.suggestionButtons[i]->isVisible() && sc.suggestionButtons[i]->getButtonText().startsWith (scaleName (sugs[(size_t) i].scale))
                      && sc.suggestionButtons[i]->getButtonText().endsWith (String (sugs[(size_t) i].score, 2))
                      && sc.suggestionButtons[i]->getToggleState() == (i == 0);
        const bool firstChosen = sc.getScale() == sug && ! sc.suggestionLabel.isVisible();
        click (*sc.suggestionButtons[1]);
        const bool second = sugs.size() > 1 && sc.getScale() == sugs[1].scale && sc.suggestionButtons[1]->getToggleState()
                            && ! sc.suggestionButtons[0]->getToggleState() && canvas.gridScale() == sugs[1].scale;
        click (*sc.suggestionButtons[0]);
        const bool used = sc.getScale() == sug && offered && firstChosen && second;
        checkLayoutNow ("scale chooser open 1040x640");
        png ("note_p2_scale");
        click (sc.applyButton);
        refresh();
        const auto applied = model.lastApplied;
        const bool set = applied.kind == EditCommand::Kind::setScale && applied.scale == sug && shown().scale == sug && ! sc.isVisible()
                         && panel.scaleButton.getButtonText() == ko (u8"스케일: ") + scaleName (sug);
        check ("F5 scale chooser: the grid previews the choice (lanes off the scale shaded), 기준에서 찾기 asks the model "
               "(\"찾는 중\" until it answers), offers its best three keys with their scores (owner decision 2026-12-23) with "
               "the first chosen and another a click away; the first holds every ghost note; [적용] sets it (one step), the "
               "button names it",
               open && preview && asking && everyGhost && used && set,
               (sugs.size() == 3 ? suggestionsText (sugs) : String ((int) sugs.size()) + " suggestions") + " | offered "
                   + String ((int) offered) + " first " + String ((int) firstChosen) + " second " + String ((int) second) + " | "
                   + panel.scaleButton.getButtonText());
        // the scale snap: a drag lands on the scale's notes; a double-click onto the nearest one
        click (*panel.snapChoice.buttons[(int) SnapMode::scale]);
        canvas.keyCommand (KeyPress ('p'));
        const auto c4 = canvas.noteBox (4).getCentre();
        bool onScale = true;
        for (float dy : { -30.0f, -55.0f, 40.0f })
        {
            gesture (c4, c4.translated (0.0f, dy), none);
            refresh();
            const double cents = model.lastApplied.changes[0].centre;
            onScale = onScale && std::abs (std::fmod (cents, 100.0)) < 1.0e-6 && sug.contains (roundToInt (cents / 100.0));
            canvas.keyCommand (KeyPress ('z', ModifierKeys::commandModifier, 0));
            refresh();
        }
        canvas.setTool (EditTool::select);
        canvas.beginGesture (canvas.noteBox (8).getCentre(), none, 2);
        refresh();
        const double dbl = model.lastApplied.changes[0].centre;
        check ("F5 맞춤 '스케일': pitch drags land on the scale's notes, a double-click snaps to the nearest one",
               onScale && sug.contains (roundToInt (dbl / 100.0)) && std::abs (std::fmod (dbl, 100.0)) < 1.0e-6, String (dbl, 1));
        // a custom scale: the degrees chosen one by one, the tonic always in; [취소] keeps the event's
        click (panel.scaleButton);
        sc.typeMenuChosen ((int) EditScale::Type::custom);
        const auto before = sc.getScale().degrees();
        click (*sc.degreeButtons[1]);
        click (*sc.degreeButtons[0]);
        const auto after = sc.getScale().degrees();
        const bool custom = sc.getScale().type == EditScale::Type::custom && after == (before ^ 2u) && (after & 1u) != 0
                            && sc.degreeButtons[1]->isVisible();
        checkLayoutNow ("scale chooser custom 1040x640");
        png ("note_p2_scale_custom");
        const int applies = model.applyCalls;
        click (sc.cancelButton);
        refresh();
        check ("F5 사용자 지정: each degree toggles (the tonic stays), [취소] keeps the event's scale and the grid shows it again",
               custom && model.applyCalls == applies && shown().scale == sug && canvas.gridScale() == sug,
               String::toHexString ((int) before) + " -> " + String::toHexString ((int) after));
        // the compact layout: the wide form
        applySize (kMinWidth, kMinHeight, 1.0f);
        refresh();
        panel.toolMenuChosen (NoteEditorPanel::kMenuScale);
        refresh();
        const bool wide = sc.isVisible() && sc.isWide() && panel.getLocalBounds().contains (sc.getBounds()) && panel.shade.isVisible();
        checkLayoutNow ("scale chooser open 900x330");
        png ("note_p2_scale_compact");
        check ("F5 in the compact layout (from the 더 보기 menu): its wide, low form over the toolbar and the note view", wide,
               sc.getBounds().toString() + " in " + panel.getLocalBounds().toString());
        click (sc.cancelButton);
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
        refresh();
        model.suggestDeferred = false;
    }

    //------------------------------------------------------------------ F8 the track view
    {
        auto middle = p2Event();
        middle.count = 3;
        middle.index = 1;
        beginP2 (middle, { otherEvent (6, 0, 4.0, 4.5, -200.0, 5), otherEvent (8, 2, 20.0, 5.0, 300.0, 6) });
        const int calls = model.trackViewCalls;
        click (panel.trackViewButton);
        refresh();
        const auto& tv = shown();
        int notes = 0;
        for (const auto& e : model.state.trackEdits)
            notes += (int) e->notes.size();
        (void) snapshot (frame);
        const auto& st = canvas.lastPaint();
        const bool merged = panel.isTrackView() && model.trackViewCalls == calls + 1 && model.state.trackEdits.size() == 3
                            && (int) tv.notes.size() == notes && tv.eventSpans.size() == 3 && st.eventBorders == 3
                            && std::abs (tv.songStart - 4.0) < 1.0e-9 && std::abs (tv.eventSpans[1].first - 8.0) < 1.0e-9
                            && std::abs (tv.length - 21.0) < 1.0e-9;
        bool sorted = true;
        for (size_t i = 1; i < tv.notes.size(); ++i)
            sorted = sorted && tv.notes[i].t0 > tv.notes[i - 1].t0 && tv.notes[i].u0 > tv.notes[i - 1].u0;
        check ("F8 track view: [트랙 보기] asks the model for the track's events and shows them on the song timeline (3 events, "
               "every note, the gaps shaded, the edges drawn, ruler from the first event's start)",
               merged && sorted, String ((int) tv.notes.size()) + " notes, " + String ((int) tv.eventSpans.size()) + " events, borders "
                                     + String (st.eventBorders) + ", length " + String (tv.length, 2));
        checkLayoutNow ("track view 1040x640");
        png ("note_p2_track");
        // editing: a pitch drag on a note of the last event goes to that event (its own index and identity)
        canvas.keyCommand (KeyPress ('p'));
        const int k = (int) tv.notes.size() - 2;            // the last event's second-to-last note
        const auto ck = canvas.noteBox (k).getCentre();
        gesture (ck, ck.translated (0.0f, -2.0f * canvas.laneHeight()), none);
        refresh();
        const auto pitch = model.lastApplied;
        const auto& ev8 = model.others[1];
        const bool pitchOk = pitch.changes.size() == 1 && pitch.changes[0].eventId == 8 && pitch.changes[0].index == 4
                             && std::abs (pitch.changes[0].t0 - ev8.rec[4].t0) < 1.0e-9 && (ev8.pins[4].set & prop::centre) != 0
                             && model.ev.pins[4].set == p2Event().pins[4].set;
        // a time move of the last event's note 1 (merged 15; Alt: no snap): its output time comes back in the event's own
        // time (16 s earlier), the merged view shows it at the song's
        canvas.keyCommand (KeyPress ('t'));
        const int m15 = (int) shown().notes.size() - 5;    // (tv is gone: every new state of the model is a new view)
        const auto c1 = canvas.noteBox (m15).getCentre();
        const double u0Before = shown().notes[(size_t) m15].u0;
        const int applies0 = model.applyCalls;
        gesture (c1, c1.translated (6.0f, 0.0f), ModifierKeys (ModifierKeys::altModifier), false);
        const auto timeSaid = canvas.getFeedback();
        canvas.endGesture (c1.translated (6.0f, 0.0f), ModifierKeys (ModifierKeys::altModifier));
        const int timeApplies = model.applyCalls - applies0;
        refresh();
        const auto time = model.lastApplied;
        const double moveBy = 6.0 / canvas.pixelsPerSecond();
        const bool timeOk = time.changes.size() == 1 && time.changes[0].eventId == 8 && time.changes[0].index == 1
                            && std::abs (time.changes[0].onsetOut + 16.0 - (u0Before + moveBy)) < 1.0e-6
                            && std::abs (model.others[1].pins[1].onset - time.changes[0].onsetOut) < 1.0e-9
                            && std::abs (shown().notes[(size_t) m15].u0 - (u0Before + moveBy)) < 1.0e-6;
        // the selection stays on the moved note; undo goes back
        const bool kept = canvas.getSelection() == std::vector<int> { m15 };
        canvas.keyCommand (KeyPress ('z', ModifierKeys::commandModifier, 0));
        refresh();
        const bool undone = (model.others[1].pins[1].set & prop::onsetOut) == 0;
        check ("F8 editing in the track view: a pitch drag on the last event's note goes to that event (its index, its identity), "
               "a time move of another of its notes comes back in that event's own time (16 s before the song's), the "
               "selection stays, undo works",
               pitchOk && timeOk && kept && undone,
               String (pitch.changes.empty() ? 0 : (int) pitch.changes[0].eventId) + " / " + String (pitch.changes.empty() ? -1 : pitch.changes[0].index)
                   + " | " + String (time.changes.empty() ? 0 : (int) time.changes[0].eventId) + " / "
                   + String (time.changes.empty() ? 0.0 : time.changes[0].onsetOut, 3) + " | pitch " + String ((int) pitchOk) + " time "
                   + String ((int) timeOk) + " kept " + String ((int) kept) + " undone " + String ((int) undone) + " | u0 "
                   + String (u0Before, 3) + " + " + String (moveBy, 3) + " | " + timeSaid + " | applies " + String (timeApplies));
        canvas.setTool (EditTool::select);
        // back to the event: its own view again
        click (panel.trackViewButton);
        refresh();
        check ("F8: [트랙 보기] off goes back to the event's own view (the model stops sending the track's events)",
               ! panel.isTrackView() && model.state.trackEdits.empty() && shown().eventId == middle.id && shown().eventSpans.empty());
    }

    //------------------------------------------------------------------ the P2 panels at every size, both themes
    {
        StringArray bad;
        int macroWide = 0, scaleWide = 0, pages = 0;
        for (auto th : { ThemeId::Sakura, ThemeId::Dark })
        {
            theme->setTheme (th);
            for (auto [w, h, sc] : sizes)
            {
                beginP2 (p2Event());
                applySize (w, h, sc);
                refresh();
                const String key = String (themeName (th)) + " " + String (w) + "x" + String (h) + " " + String (roundToInt (sc * 100.0f)) + "%";
                clickNote (1);
                refresh();
                if (panel.inspectorPage.isVisible())
                {
                    click (*panel.inspectorPage.buttons[1]);
                    refresh();
                    ++pages;
                    if (const auto pr = problemsNow(); ! pr.isEmpty())
                        bad.add (key + " 고급 page: " + pr[0]);
                    click (*panel.inspectorPage.buttons[0]);
                    refresh();
                }
                const bool picture = th == ThemeId::Dark && w == kDefaultWidth && h == kDefaultHeight && sc == 1.0f;
                if (picture)
                {
                    canvas.setSelection ({ 0, 1, 2, 3 });
                    refresh();
                }
                panel.openPitchMacro();
                panel.macroPanel.setMacro ({});         // (its defaults: it keeps the last choices otherwise)
                refresh();
                macroWide += panel.macroPanel.isWide() ? 1 : 0;
                if (const auto pr = problemsNow(); ! pr.isEmpty())
                    bad.add (key + " 음정 맞춤: " + pr[0]);
                if (! panel.macroPanel.isVisible() || ! panel.getLocalBounds().contains (panel.macroPanel.getBounds()))
                    bad.add (key + " 음정 맞춤 outside the editor " + panel.macroPanel.getBounds().toString());
                if (picture)
                    png ("note_p2_macro_dark");
                panel.macroPanel.close (false);
                panel.openScaleChooser();
                if (picture)
                {
                    click (panel.scaleChooser.suggestButton);   // (the model answers at once: three keys, the first chosen)
                    refresh();
                    png ("note_p2_scale_dark");
                }
                panel.scaleChooser.typeMenuChosen ((int) EditScale::Type::custom);     // (its tallest form)
                refresh();
                scaleWide += panel.scaleChooser.isWide() ? 1 : 0;
                if (const auto pr = problemsNow(); ! pr.isEmpty())
                    bad.add (key + " scale chooser: " + pr[0]);
                if (! panel.scaleChooser.isVisible() || ! panel.getLocalBounds().contains (panel.scaleChooser.getBounds()))
                    bad.add (key + " scale chooser outside the editor " + panel.scaleChooser.getBounds().toString());
                panel.scaleChooser.close (false);
                refresh();
            }
        }
        theme->setTheme (ThemeId::Sakura);
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
        refresh();
        check ("P2 panels at 8 sizes / scales in both themes: the inspector's 고급 page, 음정 맞춤 and the scale chooser (its "
               "custom form) laid out without clipping or overlap, inside the editor (tall over the note view, wide and low "
               "where it is short)",
               bad.isEmpty() && macroWide > 0 && macroWide < 16 && scaleWide > 0 && scaleWide < 16 && pages > 0,
               String (pages) + " 고급 pages, wide 음정 맞춤 " + String (macroWide) + " / 16, wide scale " + String (scaleWide)
                   + " / 16" + (bad.isEmpty() ? String() : " | " + bad.joinIntoString (" | ")));
    }

    // back to the plain scene for whatever comes next
    model.stopEditing();
    model.state = sampleState();
    theme->setTheme (ThemeId::Sakura);
    applySize (kDefaultWidth, kDefaultHeight, 1.0f);
    refresh();
}

/** The note editor in use (quality round 2026-12-23: each of these was wrong while the checks above passed): values typed
    while the window's state keeps coming, keys faster than the renders, clicks that slip, switches over several notes,
    transitions that cannot be changed, times that did not come out as asked, notes that arrive after the window opened,
    the track view's resets, and that the hint bar really shows what the editor has to say. */
static void noteEditorUseTests (const String& prefix, Component& frame, MainView& view, FakeModel& model,
                                const std::function<void (int, int, float)>& applySize, const std::function<void()>& settle,
                                const CheckFn& checkFn)
{
    say ("note editor in use");
    auto check = [&] (const String& what, bool ok, const String& detail = {}) { checkFn (what, ok, detail); };
    auto click = [&] (Button& b) { b.triggerClick(); settle(); };
    auto& panel = view.getNotePanel();
    auto& canvas = panel.canvas;
    auto& insp = panel.inspector;
    auto refresh = [&] { view.setState (model.state); settle(); };
    auto begin = [&] (const FakeEvent& e, std::vector<FakeEvent> others = {})
    {
        panel.setTrackView (false);
        model.decorate = nullptr;
        model.state = sampleState();
        model.state.params.pitchAmount = 0.7;
        model.state.params.timingAmount = 0.8;
        model.state.params.link = false;
        model.state.features = feature::all;
        model.startEditing (e, std::move (others));
        refresh();
        canvas.setTool (EditTool::select);
        canvas.setSnap (SnapMode::semitone);
        canvas.setSelection ({});
        canvas.fitEvent();
        refresh();
    };
    auto clickNote = [&] (int i, ModifierKeys mods = {})
    {
        const auto c = canvas.noteBox (i).getCentre();
        canvas.beginGesture (c, mods);
        canvas.endGesture (c, mods);
        refresh();
    };
    auto type = [&] (ValueField& f, const String& text)
    {
        f.showEditor();
        if (auto* ed = f.getCurrentTextEditor())
            ed->setText (text, false);
        f.hideEditor (false);
        settle();
        refresh();
    };
    auto key = [&] (int code, ModifierKeys mods = {}) { canvas.keyCommand (KeyPress (code, mods, 0)); view.setState (model.state); };
    auto shown = [&] () -> const EditView& { return *canvas.shownEdit(); };
    auto change = [&] { return model.lastApplied.changes.empty() ? NoteChange() : model.lastApplied.changes[0]; };
    // what the hint bar shows now, wherever the mouse is
    auto hintBar = [&] { view.runTimerNow(); return view.hintLabel.getText(); };
    auto fitsHintBar = [&] (const String& s) { return fitsBar (view, s); };
    auto png = [&] (const String& name)
    {
        (void) snapshot (frame);
        MessageManager::getInstance()->runDispatchLoopUntil (150);
        String err;
        check ("wrote " + name + ".png", savePng (frame, File (prefix + "_" + name + ".png"), err), err);
    };
    const ModifierKeys none, ctrl (ModifierKeys::commandModifier);
    applySize (kDefaultWidth, kDefaultHeight, 1.0f);

    //------------------------------------------------------------------ typing while the state comes in (every 66 ms)
    {
        begin (p2Event());
        clickNote (1);
        StringArray closed;
        auto typeSlowly = [&] (ValueField& f, const String& name, const String& text)
        {
            f.showEditor();
            for (int n = 1; n <= text.length(); ++n)
            {
                if (auto* ed = f.getCurrentTextEditor())
                    ed->setText (text.substring (0, n), false);
                model.publish();
                refresh();
                refresh();
                if (auto* ed = f.getCurrentTextEditor(); ed == nullptr || ed->getText() != text.substring (0, n))
                    closed.add (name);
            }
            f.hideEditor (false);
            refresh();
        };
        const double c1 = shown().notes[1].centre;
        const int applies = model.applyCalls;
        typeSlowly (insp.pitchValue, "pitch", "+1");
        const bool pitch = model.applyCalls == applies + 1 && std::abs (change().centre - (c1 + 100.0)) < 1.0e-6;
        typeSlowly (insp.timingValue, "timing", "15");
        typeSlowly (insp.lengthValue, "length", "95");
        typeSlowly (insp.driftValue, "drift", "40");
        typeSlowly (insp.vibratoValue, "vibrato", "60");
        typeSlowly (insp.pitchStrengthValue, "pitch strength", "50");
        typeSlowly (insp.timingStrengthValue, "timing strength", "50");
        click (*panel.inspectorPage.buttons[1]);
        refresh();
        typeSlowly (insp.gainValue, "gain", "-3");
        typeSlowly (insp.formantValue, "formant", "50");
        typeSlowly (insp.transitionValue, "transition", "200");
        typeSlowly (insp.attackValue, "attack", "90");
        typeSlowly (insp.detailValue, "detail", "30");
        click (*panel.inspectorPage.buttons[0]);
        refresh();
        check ("typing at normal speed: every value field (12) stays open with its text while the window's state comes in; +1 = one "
               "semitone up, each field one command", closed.isEmpty() && pitch && model.applyCalls == applies + 12,
               (closed.isEmpty() ? String ("none closed") : "closed: " + closed.joinIntoString (", ")) + "; " + String (c1, 1) + " -> "
                   + String (change().centre, 1) + ", " + String (model.applyCalls - applies) + " commands");
    }

    //------------------------------------------------------------------ typed texts that are no value, values past their limit
    {
        begin (sampleEvent());
        clickNote (0);
        const int applies = model.applyCalls;
        StringArray silent;
        struct Case { ValueField* field; const char* text; const char* says; };
        for (const auto& c : { Case { &insp.pitchValue, "H4", u8"음 이름을 읽지 못해" }, Case { &insp.pitchValue, u8"라4", u8"음 이름을 읽지 못해" },
                               Case { &insp.pitchValue, "A", u8"음 이름을 읽지 못해" }, Case { &insp.pitchValue, "4", u8"음 이름을 읽지 못해" },
                               Case { &insp.vibratoValue, u8"많이", u8"숫자를 읽지 못해" }, Case { &insp.timingValue, "ms", u8"숫자를 읽지 못해" } })
        {
            canvas.showNotice ({});
            type (*c.field, ko (c.text));
            if (const auto said = hintBar(); ! said.contains (ko (c.says)) || ! fitsHintBar (said))
                silent.add (ko (c.text) + " -> \"" + said + "\"");
        }
        const bool nothingSent = model.applyCalls == applies;
        type (insp.pitchValue, "C8");                       // three octaves up: an octave above the recording is the limit
        const auto said = hintBar();
        const bool stopped = std::abs (change().centre - (shown().notes[0].originalCentre + 1200.0)) < 1.0e-6 && said.contains ("1200");
        type (insp.pitchValue, "C-1");
        const bool low = std::abs (change().centre - (shown().notes[0].originalCentre - 1200.0)) < 1.0e-6;
        type (insp.pitchValue, "A4");
        const bool over = hintBar() != said && change().centre == 6900.0;
        check (ko (u8"typed texts that are no value (H4, 라4, A, 4; 많이, ms) change nothing and the hint bar says so; a pitch past an octave "
                   "(C8, C-1) stops there and says why; the next value that fits clears it"),
               silent.isEmpty() && nothingSent && stopped && low && over && fitsHintBar (said),
               silent.joinIntoString (" | ") + " | " + String (model.applyCalls - applies) + " commands | " + said);
    }

    //------------------------------------------------------------------ the resets of 박자 and 길이 are each their own
    {
        auto e = sampleEvent();
        begin (e);
        const auto n8 = shown().notes[8];
        const double len = n8.autoU1 - n8.autoU0;
        e.pins[8].set = prop::onsetOut | prop::endOut;      // moved 40 ms later and 60 ms longer
        e.pins[8].onset = n8.autoU0 + 0.04;
        e.pins[8].end = n8.autoU1 + 0.10;
        begin (e);
        clickNote (8);
        click (insp.lengthReset);
        refresh();
        const auto length = change();
        const bool kept = length.set == (prop::onsetOut | prop::endOut) && std::abs (length.onsetOut - (n8.autoU0 + 0.04)) < 1.0e-6
                          && std::abs (length.endOut - length.onsetOut - len) < 1.0e-6;
        click (insp.timingReset);
        refresh();
        const auto both = change();
        begin (e);
        clickNote (8);
        click (insp.timingReset);
        refresh();
        const auto place = change();
        check (ko (u8"↺ of 길이 gives the note its automatic length where it is, ↺ of 박자 its automatic place with its length; once "
                   "neither is changed both ends are automatic again"),
               kept && both.set == 0 && both.reset == (prop::onsetOut | prop::endOut) && std::abs (place.onsetOut - n8.autoU0) < 1.0e-6
                   && std::abs (place.endOut - place.onsetOut - (len + 0.06)) < 1.0e-6,
               "onset " + String ((length.onsetOut - n8.autoU0) * 1000.0, 1) + " ms, length " + String ((length.endOut - length.onsetOut - len) * 1000.0, 1)
                   + " ms | " + String ((place.onsetOut - n8.autoU0) * 1000.0, 1) + " ms, " + String ((place.endOut - place.onsetOut - len) * 1000.0, 1) + " ms");
    }

    //------------------------------------------------------------------ a click that slips
    {
        begin (p2Event());
        StringArray wrong;
        auto slip = [&] (EditTool t, Point<float> by)
        {
            canvas.setTool (t);
            const int applies = model.applyCalls;
            const auto c = canvas.noteBox (6).getCentre();
            canvas.beginGesture (c, none);
            canvas.dragGesture (c + by * 0.5f, none);
            canvas.dragGesture (c + by, none);
            canvas.endGesture (c + by, none);
            refresh();
            return model.applyCalls - applies;
        };
        for (auto t : { EditTool::pitch, EditTool::drift, EditTool::vibrato, EditTool::gain, EditTool::formant })
            if (slip (t, { 8.0f, 2.0f }) != 0 || slip (t, { 0.0f, -3.0f }) != 0 || slip (t, { 1.0f, -9.0f }) != 1)
                wrong.add (toolName (t));
        if (slip (EditTool::time, { 2.0f, 8.0f }) != 0 || slip (EditTool::time, { 3.0f, 0.0f }) != 0 || slip (EditTool::time, { 9.0f, 1.0f }) != 1)
            wrong.add (toolName (EditTool::time));
        canvas.setTool (EditTool::select);
        check (ko (u8"a click whose hand slips 8 px across what the tool changes (sideways with 음높이, up with 박자) or 3 px along it "
                   "changes nothing; 9 px along it is a drag"), wrong.isEmpty(), wrong.joinIntoString (", "));
    }

    //------------------------------------------------------------------ a double-click where a single click acts
    {
        begin (sampleEvent());
        canvas.setTool (EditTool::split);
        const int applies = model.applyCalls, notes = (int) shown().notes.size();
        const auto c = canvas.noteBox (8).getCentre();
        auto press = [&] (Point<float> at, int clicks)
        {
            canvas.beginGesture (at, none, clicks);
            canvas.endGesture (at, none);
            refresh();
        };
        press (c, 1);
        press (c, 2);
        const int split = (int) shown().notes.size(), once = model.applyCalls - applies;
        press (c, 1);                                       // (on the new boundary: a press of its own, then the second click)
        press (c, 2);
        const int merged = (int) shown().notes.size();
        canvas.setTool (EditTool::select);
        check (ko (u8"나누기: a double-click inside a note splits it once (one step to undo); a double-click on the boundary merges the two"),
               split == notes + 1 && once == 1 && merged == notes && model.applyCalls - applies == 2,
               String (notes) + " -> " + String (split) + " (" + String (once) + " edit) -> " + String (merged) + " notes");
    }

    //------------------------------------------------------------------ keys faster than the renders
    {
        begin (sampleEvent());
        clickNote (8);
        const auto n8 = shown().notes[8];
        const int applies = model.applyCalls;
        model.holdBack = true;                              // (a held key repeats every 33 ms, a render takes 0.1 s and more)
        for (int k = 0; k < 10; ++k)
            key (KeyPress::upKey);
        const double up = change().centre;
        for (int k = 0; k < 10; ++k)
            key (KeyPress::rightKey);
        const double later = change().onsetOut;
        for (int k = 0; k < 5; ++k)
            key (KeyPress::upKey);
        const double top = change().centre;                 // (1200 cents above the recording: the limit)
        key (KeyPress::downKey);
        const double down = change().centre;
        const int sent = model.applyCalls - applies;
        model.holdBack = false;
        model.publish();
        refresh();
        const bool arrived = std::abs (shown().notes[8].centre - down) < 1.0e-6 && std::abs (shown().notes[8].u0 - later) < 1.0e-6;
        key (KeyPress::downKey);
        refresh();
        const bool goesOn = std::abs (change().centre - (down - 100.0)) < 1.0e-6;
        // another event before the last key's render came: its keys start from its own note
        model.holdBack = true;
        key (KeyPress::upKey);
        model.holdBack = false;
        auto other = otherEvent (6, 0, 4.0, 4.5, -200.0, 5);
        begin (other);
        clickNote (4);
        const double c4 = shown().notes[4].centre;
        key (KeyPress::upKey);
        const bool own = std::abs (change().centre - (c4 + 100.0)) < 1.0e-6;
        refresh();
        // a key right after another edit of the note goes on from what that edit asked for
        begin (sampleEvent());
        clickNote (8);
        const auto was = shown().notes[8];
        key (KeyPress::upKey);
        refresh();
        model.holdBack = true;
        canvas.setTool (EditTool::pitch);
        const auto from = canvas.noteBox (8).getCentre();
        canvas.beginGesture (from, none);
        canvas.dragGesture (from.translated (0.0f, 3.0f * canvas.laneHeight()), none);
        canvas.endGesture (from.translated (0.0f, 3.0f * canvas.laneHeight()), none);
        refresh();
        const double dragged = change().centre;
        key (KeyPress::upKey);
        const bool afterDrag = dragged < was.centre - 150.0 && std::abs (change().centre - (dragged + 100.0)) < 1.0e-6;
        type (insp.lengthValue, "80");
        const double asked = change().endOut - change().onsetOut;
        key (KeyPress::rightKey);
        const bool afterLength = std::abs (change().endOut - change().onsetOut - asked) < 1.0e-9
                                 && std::abs (asked - 0.8 * (was.autoU1 - was.autoU0)) < 1.0e-6
                                 && std::abs (change().onsetOut - (was.u0 + 0.01)) < 1.0e-6;
        key (KeyPress::upKey);
        key ('Z', ctrl);
        key ('Z', ctrl);                                    // (the up and the right key's step taken back, the length stays)
        key (KeyPress::upKey);
        const bool afterUndo = std::abs (change().centre - (dragged + 200.0)) < 1.0e-6;
        key (KeyPress::leftKey);
        const bool undone = std::abs (change().onsetOut - (was.u0 - 0.01)) < 1.0e-6 && std::abs (change().endOut - change().onsetOut - asked) < 1.0e-9;
        model.holdBack = false;
        canvas.setTool (EditTool::select);
        check ("an arrow key right after a drag, a typed length or an undo goes on from there", afterDrag && afterLength && afterUndo && undone,
               String (was.centre, 1) + " -> " + String (dragged, 1) + " -> " + String (dragged + 100.0, 1) + " cents: " + String ((int) afterDrag)
                   + "; length " + String (asked, 3) + " s of " + String (was.autoU1 - was.autoU0, 3) + ", then " + String (change().endOut - change().onsetOut, 3)
                   + " s; after the undo: " + String ((int) afterUndo) + String ((int) undone));
        // the track view, notes of two events: the new views come one by one, each when its own render is there
        begin (sampleEvent(), { otherEvent (8, 2, 19.0, 5.0, 300.0, 6) });
        click (panel.trackViewButton);
        refresh();
        const int second = (int) shown().notes.size() - 3;
        const double a0 = shown().notes[8].centre, b0 = shown().notes[(size_t) second].centre;
        canvas.setSelection ({ 8, second });
        model.holdBack = true;
        key (KeyPress::upKey);
        const auto late = model.state.trackEdits[1];
        model.publish();
        model.state.trackEdits[1] = late;
        refresh();
        key (KeyPress::upKey);
        double a2 = 0.0, b2 = 0.0;
        for (const auto& ch : model.lastApplied.changes)
            (ch.eventId == 8 ? b2 : a2) = ch.centre;
        model.holdBack = false;
        model.publish();
        refresh();
        check ("arrow keys on notes of two events of the track view, the first event's new view already here: both notes are at two steps",
               std::abs (a2 - a0 - 200.0) < 1.0e-6 && std::abs (b2 - b0 - 200.0) < 1.0e-6,
               String (a2 - a0, 1) + ", " + String (b2 - b0, 1) + " cents");
        click (panel.trackViewButton);
        refresh();
        check ("arrow keys faster than the renders: ten ups = ten semitones, ten rights = 100 ms, up to the limit and one down again; "
               "the view agrees when it comes and the next key goes on from there; another event's keys start from its own note",
               std::abs (up - (n8.centre + 1000.0)) < 1.0e-6 && std::abs (later - (n8.u0 + 0.1)) < 1.0e-6 && sent == 26
                   && std::abs (top - jmin (n8.centre + 1500.0, n8.originalCentre + 1200.0)) < 1.0e-6 && std::abs (down - (top - 100.0)) < 1.0e-6
                   && arrived && goesOn && own,
               String (up - n8.centre, 1) + " cents, " + String ((later - n8.u0) * 1000.0, 1) + " ms, limit " + String (top - n8.originalCentre, 1)
                   + ", " + String (sent) + " commands, arrived " + String ((int) arrived) + " goes on " + String ((int) goesOn) + " own " + String ((int) own));
    }

    //------------------------------------------------------------------ switches: the clicked note decides for the selection
    {
        auto e = p2Event();                                 // note 7 muted, note 4: vibrato 140 %, drift 0 %
        StringArray wrong;
        auto twice = [&] (EditTool t, uint32_t bit, std::vector<int> sel, int clicked, bool expectOn)
        {
            begin (e);
            canvas.setTool (t);
            canvas.setSelection (sel);
            canvas.beginGesture (canvas.noteBox (clicked).getCentre(), none, 2);
            refresh();
            int right = 0;
            for (int i : sel)
                right += ((shown().notes[(size_t) i].pinned & bit) != 0) == expectOn ? 1 : 0;
            if (right != (int) sel.size() || model.lastApplied.changes.empty())
                wrong.add (toolName (t) + " on note " + String (clicked) + ": " + String (right) + " of " + String ((int) sel.size()));
        };
        twice (EditTool::gain, prop::mute, { 5, 6, 7 }, 5, true);
        twice (EditTool::gain, prop::mute, { 5, 6, 7 }, 7, false);
        twice (EditTool::drift, prop::drift, { 3, 4, 5 }, 3, true);
        twice (EditTool::drift, prop::drift, { 3, 4, 5 }, 4, false);
        twice (EditTool::vibrato, prop::vibrato, { 3, 4, 5 }, 5, true);
        twice (EditTool::vibrato, prop::vibrato, { 3, 4, 5 }, 4, false);
        canvas.setTool (EditTool::select);
        check (ko (u8"double-click on one of several selected notes (음소거, 흔들림, 비브라토): all of them go the way of the clicked note"),
               wrong.isEmpty(), wrong.joinIntoString (", "));
    }

    //------------------------------------------------------------------ transitions that cannot be changed (EditNote::transitionWorks)
    {
        const auto lock = [] (EditView& v) { v.notes[1].transitionWorks = false; };         // the join of notes 0 and 1
        begin (sampleEvent());
        model.decorate = lock;
        model.publish();
        refresh();
        canvas.setTool (EditTool::pitch);
        (void) snapshot (frame);
        const auto st = canvas.lastPaint();
        const auto m = canvas.transitionMark (0);
        const auto box = canvas.noteBox (0);
        const bool parts = canvas.hitAt (m).part == NoteEditorView::Part::transition
                           && canvas.hitAt ({ box.getRight() - 3.0f, box.getCentreY() }).part == NoteEditorView::Part::body
                           && canvas.cursorAt (m) != MouseCursor (MouseCursor::UpDownResizeCursor)
                           && canvas.cursorAt (canvas.transitionMark (2)) == MouseCursor (MouseCursor::UpDownResizeCursor);
        const auto hover = canvas.hoverHintAt (m);
        const int applies = model.applyCalls, previews = model.previewCalls;
        canvas.beginGesture (m, none);
        for (int s = 1; s <= 4; ++s)
            canvas.dragGesture (m.translated (0.0f, -20.0f * (float) s), none);
        const auto dragSays = canvas.getFeedback();
        canvas.endGesture (m.translated (0.0f, -80.0f), none);
        canvas.beginGesture (m, none, 2);
        const auto doubleSays = canvas.getFeedback();
        refresh();
        const bool nothing = model.applyCalls == applies && model.previewCalls == previews && canvas.getSelection() == std::vector<int> { 1 };
        click (*panel.inspectorPage.buttons[1]);
        refresh();
        const bool field = insp.transitionValue.getText() == ko (u8"—") && ! insp.transitionValue.isEnabled() && insp.transitionReach.isVisible()
                           && insp.transitionReach.getText() == ko (u8"전환을 바꿀 수 없는 음") && view.hintFor (&insp.transitionValue) == hover
                           && ! insp.transitionReset.isEnabled();
        png ("note_transition_locked");
        int texts = 0;
        auto problems = layoutProblems (panel, panel.layoutParts(), texts);
        // with one that can be changed: only that one is
        canvas.setSelection ({ 1, 3 });
        refresh();
        const bool some = insp.transitionValue.isEnabled() && insp.transitionReach.getText() == ko (u8"일부 음만 바꿀 수 있음");
        problems.addArray (layoutProblems (panel, panel.layoutParts(), texts));
        type (insp.transitionValue, "200");
        int changed = 0;
        for (const auto& ch : model.lastApplied.changes)
            changed += ch.set != 0 ? ch.index : 0;
        // a speed set earlier (the join worked then) can still be taken back
        begin (p2Event());                                  // (the transition into note 1 at 50 %)
        model.decorate = lock;
        model.publish();
        refresh();
        clickNote (1);
        const auto pinnedText = insp.transitionValue.getText();
        const bool back = pinnedText == "50 %" && ! insp.transitionValue.isEnabled() && insp.transitionReset.isEnabled();
        click (insp.transitionReset);
        refresh();
        const auto reset = change();
        click (*panel.inspectorPage.buttons[0]);
        canvas.setTool (EditTool::select);
        model.decorate = nullptr;
        check (ko (u8"a transition whose speed cannot be changed: its mark is crossed (the others not), pointing at it, dragging and a "
                   "double-click say why and change nothing; the note's edge there is its body; the value shows — and is off; of two "
                   "notes only the one that can be changed is; a speed set earlier can be taken back"),
               st.lockedTransitions == 1 && st.transitionMarks >= 4 && parts && hover.contains (ko (u8"바꿀 수 없습니다")) && dragSays == hover
                   && doubleSays == hover && fitsHintBar (hover) && nothing && field && some && changed == 3 && back
                   && reset.reset == prop::transitionIn && problems.isEmpty(),
               String (st.lockedTransitions) + " of " + String (st.transitionMarks) + " crossed | " + hover + " | parts " + String ((int) parts) + " nothing "
                   + String ((int) nothing) + " field " + String ((int) field) + " some " + String ((int) some) + " changed " + String (changed)
                   + " back " + String ((int) back) + " (" + pinnedText + ", reset " + String::toHexString ((int) reset.reset) + ")"
                   + (problems.isEmpty() ? String() : " | " + problems[0]));
    }

    //------------------------------------------------------------------ asked times the notes did not reach; the hint bar says it
    {
        double now = 5000.0;
        canvas.clock = [&now] { return now; };
        begin (sampleEvent());
        clickNote (3);
        type (insp.lengthValue, "130");
        const auto reached = hintBar();
        model.decorate = [] (EditView& v) { v.notes[3].lengthMissed = true; };  // (the neighbour gave less room than asked)
        type (insp.lengthValue, "120");
        const auto length = hintBar();
        now += NoteEditorView::kNoticeMs - 1.0;
        const auto still = hintBar();
        now += 2.0;
        const auto gone = hintBar();
        model.decorate = [] (EditView& v) { v.notes[3].placeMissed = true; };
        type (insp.timingValue, "30");
        const auto place = hintBar();
        // what else a commit asked for and did not get: said once, with the commit that brought it
        auto said = [&] (const char* value, std::function<void (EditView&)> f) { model.decorate = std::move (f); type (insp.vibratoValue, value); return hintBar(); };
        const auto cents = said ("70", [] (EditView& v) { v.notes[3].centreMissed = 12.4; });
        const auto centsAgain = said ("71", [] (EditView& v) { v.notes[3].centreMissed = 12.4; });
        const auto area = said ("72", [] (EditView& v) { v.areaMissed = true; });
        const auto areaAgain = said ("73", [] (EditView& v) { v.areaMissed = true; });
        const auto strength = said ("74", [] (EditView& v) { v.notes[2].strengthMissed = true; });
        check ("an edit that leaves a note off its pitch, a protected area or a note's own timing strength not kept: the hint bar says it "
               "with that edit, not again with the next one, and the texts fit",
               cents.contains (ko (u8"고른 음정에서 12센트")) && ! centsAgain.contains (ko (u8"센트 벗어났")) && area.contains (ko (u8"보호 구간의 박자"))
                   && areaAgain != area && strength.contains (ko (u8"박자 강도가 그대로")) && fitsHintBar (cents) && fitsHintBar (area) && fitsHintBar (strength),
               cents + " | " + centsAgain + " | " + area + " | " + areaAgain + " | " + strength);
        model.decorate = nullptr;
        type (insp.vibratoValue, "80");
        const auto next = hintBar();
        const auto tooShort = ko (u8"일부 음은 옆 음 때문에 고른 길이가 되지 않았습니다"), notThere = ko (u8"일부 음은 옆 음 때문에 고른 자리까지 가지 못했습니다");
        check ("a length or place that did not come out as asked (more than 10 ms off): the hint bar says it at once, wherever the mouse "
               "is, for 6 s; not when it was reached, and the next edit clears it",
               reached != tooShort && length == tooShort && still == tooShort && gone != tooShort && place == notThere && next != notThere
                   && fitsHintBar (tooShort) && fitsHintBar (notThere),
               reached + " | " + length + " | " + gone + " | " + place + " | " + next);
        // the model's answers: refused is said there too, nothing to change is not
        canvas.commitAnswered (EditAnswer::unchanged);
        const auto silent = hintBar();
        canvas.commitAnswered (EditAnswer::refused);
        const auto refused = hintBar();
        canvas.commitAnswered (EditAnswer::tooNear);
        const auto tooNear = hintBar();
        check ("the model's answer to an edit: refused, the hint bar says so, a split too near to the end of a note with its reason; "
               "nothing to change, it says nothing",
               silent == next && refused.contains (ko (u8"편집을 반영하지 못했습니다")) && fitsHintBar (refused)
                   && tooNear.contains (ko (u8"음 끝에 너무 가까워")) && fitsHintBar (tooNear), silent + " | " + refused + " | " + tooNear);
        now += 1.0e5;
        canvas.clock = [] { return Time::getMillisecondCounterHiRes(); };
    }

    //------------------------------------------------------------------ notes that arrive after the window opened
    {
        const auto low = otherEvent (7, 1, 12.0, 6.0, -2600.0, 9);              // two octaves below the range shown without notes
        auto waiting = low;
        waiting.mode = EditMode::analysing;
        waiting.rec.clear();
        waiting.pins.clear();
        waiting.ghosts.clear();
        auto arrive = [&] (bool scrolled)
        {
            model.stopEditing();
            refresh();
            begin (waiting);
            if (scrolled)
                canvas.scrollPitch (300.0);
            model.ev = low;
            model.ev.mode = EditMode::analysing;        // (its render is still to come: the banner stays, and with it the
            model.publish();                            // view's size, whose change would fit the view as well)
            const double top = canvas.topCents();
            refresh();
            int inView = 0;
            for (int i = 0; i < (int) shown().notes.size(); ++i)
                inView += canvas.plotArea().contains (canvas.noteBox (i)) ? 1 : 0;
            return std::make_pair (inView, canvas.topCents() == top);
        };
        const auto fresh = arrive (false), moved = arrive (true);
        check ("the notes of a low voice that arrive after the window opened are all in view; not when the user has scrolled meanwhile",
               fresh.first == 9 && ! fresh.second && moved.second, String (fresh.first) + " of 9 in view, then " + String (moved.first)
                   + (moved.second ? " (the view stayed)" : " (the view moved)"));
    }

    //------------------------------------------------------------------ an event that goes away under a drag
    {
        begin (sampleEvent());
        canvas.setTool (EditTool::pitch);
        const auto c = canvas.noteBox (5).getCentre();
        canvas.beginGesture (c, none);
        canvas.dragGesture (c.translated (0.0f, -40.0f), none);
        const int drops = model.dropCalls;
        const bool dragging = canvas.isDragging();
        model.ev = otherEvent (6, 0, 4.0, 4.5, -200.0, 5);  // (another event selected in the host)
        model.publish();
        refresh();
        check ("another event selected in the host while a note is dragged: the drag is over and its preview is taken back",
               dragging && ! canvas.isDragging() && model.dropCalls == drops + 1, String (model.dropCalls - drops) + " drops");
        canvas.setTool (EditTool::select);
    }

    //------------------------------------------------------------------ an event of the reference track: edited as any other
    {
        auto ref = sampleEvent();
        ref.ofReference = true;
        for (auto& p : ref.pins)
            p = {};
        begin (ref);
        model.state.selectedTrack = 0;
        refresh();
        (void) snapshot (frame);
        const auto drawn = canvas.lastPaint();
        const auto before = shown().notes[2].centre;
        const auto c = canvas.noteBox (2).getCentre();
        canvas.setTool (EditTool::pitch);
        const auto to = c - Point<float> (0.0f, (float) canvas.laneHeight());
        canvas.beginGesture (c, none);
        for (int k = 1; k <= 4; ++k)
            canvas.dragGesture (c + (to - c) * (0.25f * (float) k), none);
        canvas.endGesture (to, none);
        refresh();
        canvas.setTool (EditTool::select);
        const auto after = shown().notes[2].centre;
        click (panel.scaleButton);
        refresh();
        const bool canAsk = panel.scaleChooser.suggestButton.isEnabled();
        click (panel.scaleButton);
        refresh();
        check ("an event of the reference track: its notes (9), none dotted; a note dragged up a lane is a semitone higher; its key can be asked for",
               drawn.ghosts == 0 && drawn.notes == 9 && std::abs (after - before - 100.0) <= 50.0 && after > before && canAsk,
               String (drawn.notes) + " notes, " + String (drawn.ghosts) + " dotted, " + String (before, 1) + " -> " + String (after, 1));
        model.state.selectedTrack = 1;
        model.decorate = nullptr;
    }

    //------------------------------------------------------------------ the track view: a reset goes to the selected notes' event
    {
        auto middle = p2Event();                            // 12 .. 18 s; the last event begins before it ends (a crossfade)
        middle.count = 3;
        middle.index = 1;
        begin (middle, { otherEvent (6, 0, 4.0, 4.5, -200.0, 5), otherEvent (8, 2, 17.3, 5.0, 300.0, 6) });
        click (panel.trackViewButton);
        refresh();
        const auto& tv = shown();
        const int n = (int) tv.notes.size(), first8 = n - 6;
        int inside = -1;                                    // a note of the middle event within the last one's span
        for (int i = 5; i < first8; ++i)
            if (0.5 * (tv.notes[(size_t) i].u0 + tv.notes[(size_t) i].u1) > tv.eventSpans[2].first)
                inside = i;
        auto resets = [&] (std::vector<int> sel, int item)
        {
            canvas.setSelection (std::move (sel));
            const size_t from = model.applied.size();
            insp.resetMenuChosen (item);
            refresh();
            return std::vector<EditCommand> (model.applied.begin() + (std::ptrdiff_t) from, model.applied.end());
        };
        const auto last = resets ({ first8 + 1 }, 10), two = resets ({ 1, first8 + 2 }, 10), overlap = resets ({ inside }, 10),
                   nothing = resets ({}, 10), cuts = resets ({ first8 + 1, first8 + 2 }, 6);
        auto ids = [] (const std::vector<EditCommand>& v) { String s; for (const auto& c : v) s << (int) c.eventId << " "; return s; };
        const auto& ev8 = model.others[1];
        check (ko (u8"track view: 이 이벤트의 편집 모두 goes to the event of the selected note (two events: each; in a crossfade the "
                   "note's own), with no note selected to the one shown; 나눔·합침 to the notes' event in its own time"),
               inside >= 5 && last.size() == 1 && last[0].eventId == 8 && last[0].kind == EditCommand::Kind::resetEvent && two.size() == 2
                   && two[0].eventId == 6 && two[1].eventId == 8 && overlap.size() == 1 && overlap[0].eventId == 7 && nothing.size() == 1
                   && nothing[0].eventId == 7 && cuts.size() == 1 && cuts[0].kind == EditCommand::Kind::resetBoundaries && cuts[0].eventId == 8
                   && std::abs (cuts[0].t0 - ev8.rec[1].t0) < 1.0e-9 && std::abs (cuts[0].t1 - ev8.rec[2].t1) < 1.0e-9,
               "events " + ids (last) + "| " + ids (two) + "| " + ids (overlap) + "| " + ids (nothing) + "| " + ids (cuts) + "(note "
                   + String (inside) + " in the overlap)");
        click (panel.trackViewButton);
        refresh();
    }

    // back to the plain scene for whatever comes next
    model.stopEditing();
    model.state = sampleState();
    refresh();
}

//==============================================================================
/** Notes that change while the editor is in the middle of something (window hunt W1, W15): an undo during a drag, by a key or from
    another window, notes of another event that arrive, another event shown while a value box, 음정 맞춤 or a menu is open. The selection
    never points past the notes, nothing runs on with old notes, and an edit goes to the note it was made on or nowhere. */
static void noteEditorChangeTests (const String& prefix, Component& frame, MainView& view, FakeModel& model,
                                   const std::function<void (int, int, float)>& applySize, const std::function<void()>& settle,
                                   const CheckFn& checkFn)
{
    juce::ignoreUnused (prefix);
    say ("notes that change under the editor's hands");
    auto check = [&] (const String& what, bool ok, const String& detail = {}) { checkFn (what, ok, detail); };
    auto click = [&] (Button& b) { b.triggerClick(); settle(); };
    auto& panel = view.getNotePanel();
    auto& canvas = panel.canvas;
    auto& insp = panel.inspector;
    auto refresh = [&] { view.setState (model.state); settle(); };
    auto begin = [&] (const FakeEvent& e, std::vector<FakeEvent> others = {})
    {
        canvas.cancelGesture();
        panel.setTrackView (false);
        model.decorate = nullptr;
        model.state = sampleState();
        model.state.params.pitchAmount = 0.7;
        model.state.params.timingAmount = 0.8;
        model.state.params.link = false;
        model.state.features = feature::all;
        model.startEditing (e, std::move (others));
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
        refresh();
        canvas.setTool (EditTool::select);
        canvas.setSnap (SnapMode::semitone);
        canvas.setSelection ({});
        canvas.fitEvent();
        refresh();
    };
    auto shown = [&] () -> const EditView& { return *canvas.shownEdit(); };
    auto split = [&] (int i)
    {
        canvas.setTool (EditTool::split);
        const auto c = canvas.noteBox (i).getCentre();
        canvas.beginGesture (c, {});
        canvas.endGesture (c, {});
        refresh();
        canvas.setTool (EditTool::select);
    };
    auto key = [&] (int code, ModifierKeys mods = {}) { canvas.keyCommand (KeyPress (code, mods, 0)); };
    auto inRange = [&]
    {
        const int n = canvas.shownEdit() != nullptr ? (int) shown().notes.size() : 0;
        for (int i : canvas.getSelection())
            if (i < 0 || i >= n)
                return false;
        return true;
    };
    auto listed = [] (const std::vector<int>& v)
    {
        StringArray s;
        for (int i : v)
            s.add (String (i));
        return "[" + s.joinIntoString (" ") + "]";
    };
    auto change = [&] { return model.lastApplied.changes.empty() ? NoteChange() : model.lastApplied.changes[0]; };
    auto said = [&] { view.runTimerNow(); return view.hintLabel.getText(); };
    const ModifierKeys none, ctrl (ModifierKeys::commandModifier), ctrlShift (ModifierKeys::commandModifier | ModifierKeys::shiftModifier);

    //------------------------------------------------------------------ W1: undo while the mouse button is down
    {
        StringArray bad;
        for (int moved = 0; moved < 2; ++moved)
            for (int ending = 0; ending < 2; ++ending)
            {
                begin (sampleEvent());
                const int before = (int) shown().notes.size();
                split (before - 1);
                const auto c = canvas.noteBox (before).getCentre();
                canvas.beginGesture (c, none);
                if (moved != 0)
                {
                    canvas.dragGesture (c.translated (0.0f, -30.0f), none);
                    refresh();
                }
                key ('Z', ctrl);
                refresh();                                  // (the window's next look at the model)
                const String name = String (moved != 0 ? "dragged" : "held") + (ending == 0 ? ", released" : ", Esc");
                const bool over = ! canvas.isDragging();
                const int applies = model.applyCalls;
                if (ending == 0)
                    canvas.endGesture (c.translated (0.0f, moved != 0 ? -30.0f : 0.0f), none);
                else
                    canvas.cancelGesture();
                refresh();
                if ((int) shown().notes.size() != before || ! inRange() || ! over || model.applyCalls != applies)
                {
                    bad.add (name + ": selection " + listed (canvas.getSelection()) + " of " + String ((int) shown().notes.size()) + " notes"
                             + (over ? "" : ", the drag went on") + (model.applyCalls != applies ? ", an edit was made" : ""));
                    canvas.setSelection ({});               // (the keys below would read past the notes)
                    continue;
                }
                key (KeyPress::deleteKey);
                key (KeyPress::upKey);
                key (KeyPress::rightKey);
                refresh();
                if (! inRange())
                    bad.add (name + ", then keys: selection " + listed (canvas.getSelection()));
            }
        check ("Ctrl+Z of a split while the button is down on its second half ends the drag; the selection stays within the notes, the "
               "release makes no edit and Delete, up and right afterwards are safe", bad.isEmpty(), bad.joinIntoString (" | "));
    }
    {
        // the same for redo (a merge done again), and an undo that leaves the dragged note alone
        begin (sampleEvent());
        split (2);
        split (8);
        key ('Z', ctrl);
        key ('Z', ctrl);
        refresh();
        const auto c = canvas.noteBox (5).getCentre();
        const double t0 = shown().notes[5].t0;
        canvas.beginGesture (c, none);
        canvas.dragGesture (c.translated (0.0f, -30.0f), none);
        key ('Y', ctrl);
        refresh();
        const bool redo = ! canvas.isDragging() && inRange() && canvas.getSelection().size() == 1
                          && std::abs (shown().notes[(size_t) canvas.getSelection()[0]].t0 - t0) < 1.0e-9;
        const auto firstSel = canvas.getSelection();
        canvas.endGesture (c.translated (0.0f, -30.0f), none);
        canvas.beginGesture (canvas.noteBox (6).getCentre(), none);
        canvas.dragGesture (canvas.noteBox (6).getCentre().translated (0.0f, -30.0f), none);
        key ('Z', ctrlShift);
        refresh();
        const bool redo2 = ! canvas.isDragging() && inRange();
        canvas.cancelGesture();
        check ("Ctrl+Y and Ctrl+Shift+Z of a split during a drag end the drag; the selection stays on the note that was dragged (its index is another one)",
               redo && redo2, listed (firstSel) + " / " + listed (canvas.getSelection()) + " of " + String ((int) shown().notes.size()));
    }
    {
        // the undo comes from elsewhere (another window): the note that was dragged is gone, or it is there under another index
        begin (sampleEvent());
        const int before = (int) shown().notes.size();
        split (before - 1);
        auto c = canvas.noteBox (before).getCentre();
        canvas.beginGesture (c, none);
        canvas.dragGesture (c.translated (0.0f, -30.0f), none);
        refresh();
        model.undo();
        refresh();
        const bool gone = ! canvas.isDragging() && inRange();
        const auto selGone = canvas.getSelection();
        int applies = model.applyCalls;
        canvas.dragGesture (c.translated (0.0f, -40.0f), none);
        canvas.endGesture (c.translated (0.0f, -40.0f), none);
        refresh();
        check ("an undo from another window that takes the dragged note away ends the drag: no edit, the selection within the notes",
               gone && model.applyCalls == applies && inRange(), listed (selGone) + " of " + String (before));
        if (! inRange())
            canvas.setSelection ({});

        begin (sampleEvent());
        split (1);
        canvas.setTool (EditTool::pitch);
        const double t0 = shown().notes[5].t0, centre = shown().notes[5].centre;
        c = canvas.noteBox (5).getCentre();
        canvas.beginGesture (c, none);
        canvas.dragGesture (c.translated (0.0f, -1.0f * canvas.laneHeight()), none);
        refresh();
        model.undo();                                       // (the split of note 1: the dragged note is number 4 now)
        refresh();
        const bool goesOn = canvas.isDragging();
        canvas.dragGesture (c.translated (0.0f, -2.0f * canvas.laneHeight()), none);
        refresh();
        const auto selDuring = canvas.getSelection();
        canvas.endGesture (c.translated (0.0f, -2.0f * canvas.laneHeight()), none);
        refresh();
        const auto ch = change();
        check ("an undo from another window that leaves the dragged note there: the drag goes on, its edit goes to that note (its new index), "
               "the selection stays on it",
               goesOn && ch.index == 4 && std::abs (ch.t0 - t0) < 1.0e-9 && (model.ev.pins[4].set & prop::centre) != 0 && ch.centre > centre + 100.0
                   && selDuring == std::vector<int> { 4 } && canvas.getSelection() == std::vector<int> { 4 },
               String (goesOn ? "" : "the drag ended, ") + "note " + String (ch.index) + " at " + String (ch.t0, 3) + " (wanted 4 at " + String (t0, 3)
                   + "), selection " + listed (selDuring) + " / " + listed (canvas.getSelection()));
        if (! inRange())
            canvas.setSelection ({});
        canvas.setTool (EditTool::select);
    }
    {
        // edit keys while a drag runs: they do not run on the notes under it
        begin (sampleEvent());
        split (8);
        canvas.setTool (EditTool::pitch);
        const auto c = canvas.noteBox (3).getCentre();
        canvas.beginGesture (c, none);
        canvas.dragGesture (c.translated (0.0f, -30.0f), none);
        const int applies = model.applyCalls;
        bool used = true;
        for (const auto& k : { KeyPress (KeyPress::deleteKey), KeyPress (KeyPress::upKey), KeyPress (KeyPress::rightKey), KeyPress ('a', ctrl, 0),
                               KeyPress (KeyPress::deleteKey, ctrl, 0) })
            used = canvas.keyCommand (k) && used;
        refresh();
        check ("Delete, the arrows, Ctrl+A and Ctrl+Delete during a drag do nothing (nor do they go on to the host)",
               used && model.applyCalls == applies && canvas.isDragging() && canvas.getSelection() == std::vector<int> { 3 },
               String (model.applyCalls - applies) + " edits, selection " + listed (canvas.getSelection()));
        canvas.cancelGesture();
        refresh();
        // ... a press that has not moved is a click: a key ends it and works
        canvas.beginGesture (c, none);
        key (KeyPress::upKey);
        canvas.endGesture (c, none);
        refresh();
        check ("... but a press that has not moved yet is a click: the key works on the note clicked", model.applyCalls == applies + 1 && change().index == 3,
               String (model.applyCalls - applies) + " edits, note " + String (change().index));
        canvas.setTool (EditTool::select);
    }

    //------------------------------------------------------------------ W15: other events' notes in the track view
    {
        StringArray bad;
        auto middle = p2Event();
        middle.count = 3;
        middle.index = 1;
        for (int own : { 4, 1 })
            for (int what = 0; what < 3; ++what)
            {
                begin (middle, { otherEvent (6, 0, 4.0, 4.5, -200.0, 2), otherEvent (8, 2, 20.0, 5.0, 300.0, 6) });
                panel.setTrackView (true);
                refresh();
                refresh();
                canvas.setTool (what == 1 ? EditTool::time : EditTool::pitch);
                canvas.fitEvent();
                const int k = (int) shown().notes.size() - 6 + own;
                const double t0 = model.others[1].rec[(size_t) own].t0;
                const auto c = canvas.noteBox (k).getCentre();
                const auto by = what == 1 ? Point<float> (3.0f, 0.0f) : Point<float> (0.0f, -1.0f * canvas.laneHeight());
                const ModifierKeys alt (ModifierKeys::altModifier);
                canvas.beginGesture (c, alt);
                canvas.dragGesture (c + by * 1.5f, alt);
                refresh();
                // event 6 is analysed: three more notes; or it comes earlier in the song by then (its start is the view's time 0)
                model.others[0] = otherEvent (6, 0, what == 2 ? 2.0 : 4.0, 4.5, -200.0, 5);
                model.publish();
                refresh();
                const auto now = canvas.noteBox (jmin ((int) shown().notes.size() - 1, k + 3)).getCentre();
                canvas.dragGesture (c + by * 2.0f, alt);
                refresh();
                canvas.endGesture (c + by * 2.0f, alt);
                refresh();
                const auto ch = change();
                const int wanted = (int) shown().notes.size() - 6 + own;
                const auto& pin = model.others[1].pins[(size_t) own];
                const String name = "event 8 note " + String (own) + (what == 1 ? ", time" : what == 2 ? ", event 6 moved" : "");
                if (ch.eventId != 8 || ch.index != own || std::abs (ch.t0 - t0) > 1.0e-6 || pin.set == 0)
                    bad.add (name + ": the edit goes to event " + String ((int) ch.eventId) + ", note " + String (ch.index) + " at " + String (ch.t0, 3)
                             + (pin.set == 0 ? ", nothing edited" : ""));
                if (what == 1 && std::abs (pin.onset - shown().notes[(size_t) wanted].u0 + 16.0) > 1.0e-6)
                    bad.add (name + ": placed at " + String (pin.onset, 3));
                if (canvas.getSelection() != std::vector<int> { wanted })
                    bad.add (name + ": the selection is " + listed (canvas.getSelection()) + ", wanted [" + String (wanted) + "]");
                if (what == 2 && now.getDistanceFrom (c + by * 1.5f) > 12.0f)
                    bad.add (name + ": the note jumped by " + String (now.getDistanceFrom (c + by * 1.5f), 0) + " px");
                if (! inRange())
                    canvas.setSelection ({});
            }
        panel.setTrackView (false);
        canvas.setTool (EditTool::select);
        check ("track view: another event gets more notes (or another start) during a drag of the last event's note: the edit goes to the "
               "dragged note of event 8, the selection stays on it", bad.isEmpty(), bad.joinIntoString (" | "));
    }
    {
        // a drag of a value in the inspector, the same way
        auto middle = p2Event();
        middle.count = 3;
        begin (middle, { otherEvent (6, 0, 4.0, 4.5, -200.0, 2), otherEvent (8, 2, 20.0, 5.0, 300.0, 6) });
        panel.setTrackView (true);
        refresh();
        refresh();
        canvas.setSelection ({ (int) shown().notes.size() - 6 + 2 });
        refresh();
        const double t0 = model.others[1].rec[2].t0;
        insp.centValue.onDrag (12.0f, false);
        refresh();
        model.others[0] = otherEvent (6, 0, 4.0, 4.5, -200.0, 5);
        model.publish();
        refresh();
        insp.centValue.onDrag (20.0f, false);
        refresh();
        insp.centValue.onDragEnd();
        refresh();
        const auto ch = change();
        check ("... and so does the drag of a value in the inspector", ch.eventId == 8 && ch.index == 2 && std::abs (ch.t0 - t0) < 1.0e-6
                   && (model.others[1].pins[2].set & prop::centre) != 0,
               "event " + String ((int) ch.eventId) + ", note " + String (ch.index) + " at " + String (ch.t0, 3));
        if (! inRange())
            canvas.setSelection ({});
        // another track with a copy of the part at the same place: its notes begin at the same times
        begin (sampleEvent());
        panel.setTrackView (true);
        refresh();
        refresh();
        canvas.setSelection ({ 3 });
        auto copy = sampleEvent();
        copy.id = 17;
        model.startEditing (copy);
        model.trackViewOn = true;
        model.publish();
        refresh();
        check ("another track in the track view: its notes are not selected in place of those of the track before, though they begin at the same times",
               canvas.getSelection().empty() && shown().noteEvents[3] == 17, listed (canvas.getSelection()));
        panel.setTrackView (false);
    }
    {
        // protected areas in the track view: an edge dragged over the next area (the model joins areas that overlap)
        auto first = otherEvent (6, 0, 4.0, 4.5, -200.0, 5);
        first.areas = { { 0.4, 0.8, 0.4, 0.8 }, { 1.0, 1.3, 1.0, 1.3 }, { 1.7, 2.1, 1.7, 2.1 } };
        auto last = otherEvent (8, 2, 20.0, 5.0, 300.0, 6);
        last.areas = { { 1.0, 2.0, 1.0, 2.0 } };
        auto middle = p2Event();
        middle.count = 3;
        begin (middle, { first, last });
        panel.setTrackView (true);
        refresh();
        refresh();
        canvas.setTool (EditTool::protect);
        canvas.fitEvent();
        const float y = canvas.plotArea().getCentreY();
        const Point<float> from (canvas.xForTime (1.7), y), to (canvas.xForTime (1.15), y);
        canvas.beginGesture (from, none);
        canvas.dragGesture (from + (to - from) * 0.5f, none);
        refresh();
        canvas.dragGesture (to, none);
        refresh();
        refresh();
        const int applies = model.applyCalls;
        canvas.dragGesture (to.translated (1.0f, 0.0f), none);
        refresh();
        canvas.endGesture (to.translated (1.0f, 0.0f), none);
        refresh();
        const auto& c = model.lastApplied;
        check ("track view: the edge of an event's last protected area dragged over the one before it is taken (not refused, not another event's area)",
               model.applyCalls == applies + 1 && c.kind == EditCommand::Kind::resizeArea && c.eventId == 6 && c.area == 2
                   && model.others[0].areas.size() == 2 && model.others[1].areas.size() == 1 && std::abs (model.others[1].areas[0].t0 - 1.0) < 1.0e-9,
               String (model.applyCalls - applies) + " edits, kind " + String ((int) c.kind) + ", event " + String ((int) c.eventId) + ", area " + String (c.area)
                   + "; areas " + String ((int) model.others[0].areas.size()) + " / " + String ((int) model.others[1].areas.size()));
        canvas.setTool (EditTool::select);
        panel.setTrackView (false);
    }

    {
        // a new protected area is committed and its render still to come: the areas shown are the model's by then, not those of the
        // state before it
        StringArray bad;
        for (int how = 0; how < 3; ++how)
        {
            auto ev = sampleEvent();
            ev.areas = { { 0.4, 0.8, 0.4, 0.8 }, { 3.0, 3.4, 3.0, 3.4 } };
            begin (ev);
            canvas.setTool (EditTool::protect);
            const float y = canvas.plotArea().getCentreY();
            auto at = [&] (double u) { return Point<float> (canvas.xForTime (u), y); };
            auto drag = [&] (double a, double b)
            {
                canvas.beginGesture (at (a), none);
                canvas.dragGesture (at (b), none);
                canvas.endGesture (at (b), none);
                refresh();
            };
            model.holdBack = true;
            if (how < 2)
                drag (1.6, 2.0);                    // beside the others
            else
                drag (1.2, 0.6);                    // into the first: the model joins the two
            if (how == 0)
            {
                canvas.beginGesture (at (3.2), none);
                canvas.endGesture (at (3.2), none);
                key (KeyPress::deleteKey);
            }
            else
                canvas.beginGesture (at (3.2), none, 2);
            model.holdBack = false;
            model.publish();
            refresh();
            String left;
            for (const auto& a : model.ev.areas)
                left << String (a.t0, 2) << "-" << String (a.t1, 2) << " ";
            const bool ok = how < 2 ? model.ev.areas.size() == 2 && std::abs (model.ev.areas[0].t0 - 0.4) < 1.0e-6 && std::abs (model.ev.areas[1].t0 - 1.6) < 0.01
                                    : model.ev.areas.size() == 1 && std::abs (model.ev.areas[0].t0 - 0.4) < 1.0e-6 && std::abs (model.ev.areas[0].t1 - 1.2) < 0.05;
            if (! ok || shown().protectedAreas.size() != model.ev.areas.size())
                bad.add (String (how == 0 ? "Delete" : how == 1 ? "double-click" : "joined, double-click") + ": left " + left);
            canvas.setTool (EditTool::select);
        }
        check ("the last protected area deleted while the render of a new one before it is still to come: that one goes, the others stay",
               bad.isEmpty(), bad.joinIntoString (" | "));
    }
    {
        // Esc, and the next drag before the window heard that the preview is gone
        begin (sampleEvent());
        canvas.setTool (EditTool::pitch);
        const double centre = shown().notes[3].centre;
        const float lane = canvas.laneHeight();
        auto c = canvas.noteBox (3).getCentre();
        canvas.beginGesture (c, none);
        canvas.dragGesture (c.translated (0.0f, -2.0f * lane), none);
        refresh();
        key (KeyPress::escapeKey);
        c = canvas.noteBox (3).getCentre();                 // (still where the dropped drag had it)
        canvas.beginGesture (c, none);
        canvas.dragGesture (c.translated (0.0f, -1.0f * lane), none);
        refresh();
        canvas.dragGesture (c.translated (0.0f, -1.1f * lane), none);
        canvas.endGesture (c.translated (0.0f, -1.1f * lane), none);
        refresh();
        check ("a drag begun right after Esc measures from the note as it is without the dropped drag", change().index == 3
                   && std::abs (change().centre - centre - 100.0) < 60.0, "from " + String (centre, 1) + " to " + String (change().centre, 1));
        canvas.setTool (EditTool::select);
    }

    //------------------------------------------------------------------ the inspector: a value's drag that was ended, an open box
    {
        StringArray bad;
        for (int how = 0; how < 2; ++how)
        {
            begin (sampleEvent());
            split (8);
            canvas.setSelection ({ 9 });
            refresh();
            const int applies = model.applyCalls;
            insp.pitchValue.onDrag (10.0f, false);
            refresh();
            const bool ran = canvas.isDragging();
            if (how == 0)
                key ('Z', ctrl);                            // the split goes, and with it the note
            else
                key (KeyPress::escapeKey);
            refresh();
            insp.pitchValue.onDrag (20.0f, false);          // the button is still held
            refresh();
            const bool still = canvas.isDragging();
            insp.pitchValue.onDragEnd();
            refresh();
            if (! ran || still || model.applyCalls != applies || ! inRange())
                bad.add (String (how == 0 ? "Ctrl+Z" : "Esc") + (still ? ": the drag began again" : "") + ", " + String (model.applyCalls - applies)
                         + " edits, selection " + listed (canvas.getSelection()) + " of " + String ((int) shown().notes.size()));
            if (! inRange())
                canvas.setSelection ({});
            // the next drag works
            canvas.setSelection ({ 2 });
            refresh();
            insp.pitchValue.onDrag (10.0f, false);
            insp.pitchValue.onDragEnd();
            refresh();
            if (model.applyCalls != applies + 1 + (still ? 1 : 0))
                bad.add (String (how == 0 ? "Ctrl+Z" : "Esc") + ": the next drag made " + String (model.applyCalls - applies) + " edits");
        }
        check ("Esc or Ctrl+Z during the drag of a value in the inspector ends it: the rest of the held drag does nothing, the next one works",
               bad.isEmpty(), bad.joinIntoString (" | "));
    }
    {
        // a value box is open when the notes change
        begin (sampleEvent());
        split (1);
        canvas.setSelection ({ 5 });
        refresh();
        const double t0 = shown().notes[5].t0;
        int applies = model.applyCalls;
        insp.centValue.showEditor();
        if (auto* ed = insp.centValue.getCurrentTextEditor())
            ed->setText ("17", false);
        model.undo();
        refresh();
        insp.centValue.hideEditor (false);
        settle();
        refresh();
        const auto ch = change();
        const bool followed = model.applyCalls == applies + 1 && ch.index == 4 && std::abs (ch.t0 - t0) < 1.0e-9;
        // ... or another note is chosen before the box is left (a window without the keyboard: the click does not close it)
        canvas.setSelection ({ 2 });
        refresh();
        applies = model.applyCalls;
        insp.pitchValue.showEditor();
        if (auto* ed = insp.pitchValue.getCurrentTextEditor())
            ed->setText ("C5", false);
        canvas.setSelection ({ 6 });
        refresh();
        insp.pitchValue.hideEditor (false);
        settle();
        refresh();
        const auto ch2 = change();
        const bool own = model.applyCalls == applies + 1 && ch2.index == 2;
        // ... or the note is gone
        split (3);
        canvas.setSelection ({ 4 });
        refresh();
        insp.pitchValue.showEditor();
        if (auto* ed = insp.pitchValue.getCurrentTextEditor())
            ed->setText ("C5", false);
        model.undo();
        refresh();
        canvas.setSelection ({ 1 });
        refresh();
        applies = model.applyCalls;
        insp.pitchValue.hideEditor (false);
        settle();
        refresh();
        check ("a value typed goes to the notes its box was opened for: the split before them undone, another note chosen since, or nowhere once they are gone",
               followed && own && model.applyCalls == applies,
               String (followed ? "" : "undone: note " + String (ch.index) + "; ") + (own ? "" : "chosen since: note " + String (ch2.index) + "; ")
                   + String (model.applyCalls - applies) + " edits with the note gone");
    }

    //------------------------------------------------------------------ 음정 맞춤 and the menus
    {
        begin (sampleEvent());
        canvas.setSelection ({});
        // the pitch of note 7 by hand, then a split of note 0: both can be undone from the header while the panel is open
        canvas.setSelection ({ 7 });
        key (KeyPress::upKey);
        refresh();
        split (0);
        canvas.setSelection ({});
        panel.openPitchMacro();
        ui::PitchMacro m;
        m.selectionOnly = false;
        m.centrePct = 50.0;
        m.includeEdited = true;
        panel.macroPanel.setMacro (m);
        refresh();
        refresh();
        model.undo();                                       // (the split: every index is one less)
        refresh();
        refresh();
        model.undo();                                       // (the step up: note 7 is where it was)
        refresh();
        refresh();
        const bool open = panel.macroPanel.isVisible();
        const auto before = model.ev.build();
        click (panel.macroPanel.applyButton);
        refresh();
        StringArray bad;
        const auto& c = model.lastApplied;
        if (c.kind != EditCommand::Kind::correctPitch)
            bad.add ("nothing applied");
        for (const auto& ch : c.changes)
        {
            if (ch.index < 0 || ch.index >= (int) before->notes.size() || std::abs (before->notes[(size_t) ch.index].t0 - ch.t0) > 1.0e-9)
            {
                bad.add ("note " + String (ch.index) + " at " + String (ch.t0, 3));
                continue;
            }
            const auto& n = before->notes[(size_t) ch.index];
            const double target = 100.0 * std::round (n.centre / 100.0), half = n.centre + 0.5 * (target - n.centre);
            if (std::abs (ch.centre - half) > 0.02)
                bad.add ("note " + String (ch.index) + " to " + String (ch.centre, 2) + ", wanted " + String (half, 2));
        }
        check ("음정 맞춤 open while two steps are undone: its result is made from the notes as they are now",
               open && bad.isEmpty() && (int) c.changes.size() == panel.macroPanel.changedNotes(), String ((int) c.changes.size()) + " notes; " + bad.joinIntoString (", "));
        if (panel.macroPanel.isVisible())
            panel.macroPanel.close (false);
    }
    {
        // the track view: another track is chosen in the list (the panel's shade does not cover it)
        auto middle = p2Event();
        middle.count = 3;
        begin (middle, { otherEvent (6, 0, 4.0, 4.5, -200.0, 5), otherEvent (8, 2, 20.0, 5.0, 300.0, 6) });
        panel.setTrackView (true);
        refresh();
        refresh();
        panel.openPitchMacro();
        refresh();
        const bool opened = panel.macroPanel.isVisible();
        auto other = sampleEvent();
        other.id = 21;
        model.startEditing (other);
        model.trackViewOn = true;
        model.publish();
        refresh();
        refresh();
        check ("음정 맞춤 open in the track view and another event chosen: the panel closes with nothing applied (as in the event view)",
               opened && ! panel.macroPanel.isVisible() && ! canvas.isDragging() && ! canvas.isModal());
        if (panel.macroPanel.isVisible())
            panel.macroPanel.close (false);
        panel.setTrackView (false);
    }
    {
        // a menu is open while another event is shown
        begin (sampleEvent());
        canvas.setSelection ({ 3 });
        refresh();
        (void) insp.createResetMenu();
        auto other = sampleEvent();
        other.id = 21;
        model.ev = other;
        model.publish();
        refresh();
        int applies = model.applyCalls;
        insp.resetMenuChosen (10);                          // 이 이벤트의 편집 모두
        bool kept = model.applyCalls == applies;
        const auto text = said();
        begin (sampleEvent());
        canvas.setSelection ({ 3 });
        refresh();
        (void) insp.createResetMenu();
        model.ev = other;
        model.publish();
        refresh();
        canvas.setSelection ({ 1 });
        refresh();
        applies = model.applyCalls;
        insp.resetMenuChosen (1);                           // 음높이
        kept = kept && model.applyCalls == applies;
        // ... the list of edits that did not fit
        auto torn = sampleEvent();
        torn.orphans = { { 1.0, 1.4, 6900.0, prop::centre } };
        begin (torn);
        (void) panel.createOrphanMenu();
        auto torn2 = torn;
        torn2.id = 22;
        model.ev = torn2;
        model.publish();
        refresh();
        applies = model.applyCalls;
        panel.orphanMenuChosen (1);
        const bool orphans = model.applyCalls == applies && model.ev.orphans.size() == 1;
        // both work on the event they were opened for
        (void) panel.createOrphanMenu();
        panel.orphanMenuChosen (1);
        refresh();
        const bool cleared = model.applyCalls == applies + 1 && model.ev.orphans.empty();
        (void) insp.createResetMenu();
        insp.resetMenuChosen (10);
        check ("종류별로 되돌리기 and [목록], opened for one event and answered when another one is shown, change nothing and say so; answered in time they work",
               kept && orphans && cleared && model.applyCalls == applies + 2 && text.contains (ko (u8"다른 이벤트")),
               String (kept ? "" : "reset another event; ") + (orphans ? "" : "cleared another event's list; ") + text);
    }
    {
        // the menu of the scale's kinds answered after its panel closed: the grid stays the event's
        begin (sampleEvent());
        panel.openScaleChooser();
        refresh();
        panel.scaleChooser.close (false);
        panel.scaleChooser.typeMenuChosen ((int) EditScale::Type::major);
        refresh();
        check ("the kinds of scale chosen after the panel closed leave the grid as it is", ! canvas.gridScale().isSet(), scaleName (canvas.gridScale()));
        canvas.setPreviewScale (nullptr);
    }

    model.stopEditing();
    model.state = sampleState();
    applySize (kDefaultWidth, kDefaultHeight, 1.0f);
    refresh();
}

//==============================================================================
/** What the hands do in the note editor and what it answers (window hunt W2, W3, W5, W6, W10, W12, W14): numbers as people type them,
    the mouse's other buttons, the keys for fine movement, the wheel, a hint on everything, the hint bar after a drag, the ruler's times
    and the colour a track gives its notes. */
static void noteEditorInputTests (const String& prefix, Component& frame, MainView& view, FakeModel& model,
                                  const std::function<void (int, int, float)>& applySize, const std::function<void()>& settle,
                                  const CheckFn& checkFn)
{
    say ("the note editor's input");
    auto check = [&] (const String& what, bool ok, const String& detail = {}) { checkFn (what, ok, detail); };
    auto& panel = view.getNotePanel();
    auto& canvas = panel.canvas;
    auto& insp = panel.inspector;
    SharedResourcePointer<ThemeManager> theme;
    auto refresh = [&] { view.setState (model.state); settle(); };
    auto begin = [&] (const FakeEvent& e, std::vector<FakeEvent> others = {})
    {
        canvas.cancelGesture();
        panel.setTrackView (false);
        model.decorate = nullptr;
        model.state = sampleState();
        model.state.params.pitchAmount = 0.7;
        model.state.params.timingAmount = 0.8;
        model.state.params.link = false;
        model.state.features = feature::all;
        model.startEditing (e, std::move (others));
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
        refresh();
        canvas.setTool (EditTool::select);
        canvas.setSnap (SnapMode::semitone);
        canvas.setSelection ({});
        canvas.fitEvent();
        refresh();
    };
    auto shown = [&] () -> const EditView& { return *canvas.shownEdit(); };
    auto change = [&] { return model.lastApplied.changes.empty() ? NoteChange() : model.lastApplied.changes[0]; };
    auto listed = [] (const std::vector<int>& v)
    {
        StringArray s;
        for (int i : v)
            s.add (String (i));
        return "[" + s.joinIntoString (" ") + "]";
    };
    const ModifierKeys none, shift (ModifierKeys::shiftModifier), ctrl (ModifierKeys::ctrlModifier), cmd (ModifierKeys::commandModifier),
                       alt (ModifierKeys::altModifier);
    const int left = ModifierKeys::leftButtonModifier, right = ModifierKeys::rightButtonModifier, middle = ModifierKeys::middleButtonModifier;
    auto src = Desktop::getInstance().getMainMouseSource();
    int64 clock = Time::currentTimeMillis();
    auto mouse = [&] (Component& c, Point<float> at, Point<float> down, int mods, int clicks = 1, bool dragged = false)
    {
        const Time t (++clock);
        return MouseEvent (src, at, ModifierKeys (mods), MouseInputSource::defaultPressure, MouseInputSource::defaultOrientation,
                           MouseInputSource::defaultRotation, MouseInputSource::defaultTiltX, MouseInputSource::defaultTiltY, &c, &c, t, down, t, clicks, dragged);
    };
    auto asComponent = [] (Component& c) -> Component& { return c; };
    auto wheel = [&] (Component& c, Point<float> at, ModifierKeys mods, float dx, float dy, bool smooth = false)
    {
        MouseWheelDetails w;
        w.deltaX = dx;
        w.deltaY = dy;
        w.isReversed = w.isInertial = false;
        w.isSmooth = smooth;
        c.mouseWheelMove (mouse (c, at, at, mods.getRawFlags(), 0), w);
    };

    //------------------------------------------------------------------ W5: the range of Shift+click after a split before it
    {
        begin (sampleEvent());
        auto click = [&] (int i, ModifierKeys mods = {})
        {
            const auto c = canvas.noteBox (i).getCentre();
            canvas.beginGesture (c, mods);
            canvas.endGesture (c, mods);
            refresh();
        };
        click (4);
        canvas.setTool (EditTool::split);
        click (1);
        canvas.setTool (EditTool::select);
        click (7, shift);
        check ("Shift+click after a split before the note clicked first: the range begins at that note, not at its old place in the row",
               canvas.getSelection() == std::vector<int> { 5, 6, 7 }, listed (canvas.getSelection()));
    }

    //------------------------------------------------------------------ W6: what a drag said is over with the next note
    {
        begin (sampleEvent());
        canvas.setTool (EditTool::pitch);
        auto over = [&] (Point<float> p) { canvas.mouseMove (mouse (canvas, p, p, 0, 0)); return canvas.getFeedback(); };
        const auto from = canvas.noteBox (3).getCentre();
        const auto to = from.translated (0.0f, -2.0f * canvas.laneHeight());
        over (from);
        canvas.beginGesture (from, none);
        canvas.dragGesture (to, none);
        refresh();
        canvas.endGesture (to, none);
        refresh();
        const auto dragged = canvas.getFeedback();
        const auto still = over (to.translated (1.0f, 0.0f));
        const auto other = over (canvas.noteBox (5).getCentre());
        const auto wanted = canvas.hoverHintAt (canvas.noteBox (5).getCentre());
        const auto back = over (canvas.noteBox (3).getCentre());
        check ("the hint bar after a drag: its result while the mouse stays on the note, the next note's own hint over that one",
               dragged.contains (ko (u8"원래보다")) && still == dragged && other == wanted && wanted.isNotEmpty() && back != dragged,
               dragged + " | " + still + " | " + other);
        // a notice of a moment ago is read to its end
        canvas.showNotice (ko (u8"아무것도 바꾸지 않았습니다"));
        over (canvas.noteBox (3).getCentre());
        const auto kept = over (canvas.noteBox (6).getCentre());
        check ("... a notice that has just been said stays, whatever the mouse is over", kept == ko (u8"아무것도 바꾸지 않았습니다"), kept);
        canvas.setTool (EditTool::select);
    }

    //------------------------------------------------------------------ W14: the wheel sideways
    {
        begin (sampleEvent());
        canvas.zoomTime (4.0, canvas.plotArea().getCentreX());
        canvas.scrollTime (1.0);
        const auto at = canvas.plotArea().getCentre();
        StringArray bad;
        auto turn = [&] (const String& what, ModifierKeys mods, float dx, float dy, int time, int pitch, int zoom = 0)
        {
            const double u0 = canvas.viewStart(), c0 = canvas.topCents(), z0 = canvas.pixelsPerSecond();
            wheel (canvas, at, mods, dx, dy);
            const double u = canvas.viewStart() - u0, c = canvas.topCents() - c0, z = canvas.pixelsPerSecond() - z0;
            auto sign = [] (double v) { return v > 1.0e-9 ? 1 : v < -1.0e-9 ? -1 : 0; };
            if ((zoom == 0 && sign (u) != time) || sign (c) != pitch || sign (z) != zoom)
                bad.add (what + ": time " + String (u, 3) + " s, pitch " + String (c, 0) + " cents, zoom " + String (z, 1));
        };
        turn ("sideways to the left", none, 0.2f, 0.0f, -1, 0);
        turn ("sideways to the right", none, -0.2f, 0.0f, 1, 0);
        turn ("slanted, more sideways", none, -0.2f, 0.05f, 1, 0);
        turn ("slanted, more up", none, 0.05f, 0.2f, 0, 1);
        turn ("up", none, 0.0f, 0.2f, 0, 1);
        turn ("Shift, down", shift, 0.0f, -0.2f, 1, 0);
        turn ("Shift, as a Mac sends it", shift, -0.2f, 0.0f, 1, 0);
        turn ("Ctrl, up", cmd, 0.0f, 0.2f, 0, 0, 1);
        check ("the wheel turned or swiped sideways moves the view in time, up and down in pitch; with Shift and Ctrl as before",
               bad.isEmpty(), bad.joinIntoString (" | "));
    }

    //------------------------------------------------------------------ W10: numbers as they are typed
    {
        StringArray bad;
        struct Typed { ValueField* field; const char* text; double want; const char* what; };
        const double nothing = -1.0e9;
        int page = 0;
        const Typed cases[] = {
            // the gain: -60 .. +12 dB
            { &insp.gainValue, u8"-1,5", -1.5, "dB" }, { &insp.gainValue, u8"−6", -6.0, "dB" }, { &insp.gainValue, u8"–5", -5.0, "dB" },
            { &insp.gainValue, u8"—5", -5.0, "dB" }, { &insp.gainValue, u8"－３", -3.0, "dB" }, { &insp.gainValue, u8"＋３．５", 3.5, "dB" },
            { &insp.gainValue, u8"１０", 10.0, "dB" }, { &insp.gainValue, u8"1/3", 1.0, "dB" }, { &insp.gainValue, u8"4:1", 4.0, "dB" },
            { &insp.gainValue, u8"3 4", 3.0, "dB" }, { &insp.gainValue, u8"2~5", 2.0, "dB" }, { &insp.gainValue, u8"0,125", 0.1, "dB" },
            { &insp.gainValue, u8"-1,500", -1.5, "dB" }, { &insp.gainValue, u8"약 2 dB", 2.0, "dB" },
            { &insp.gainValue, u8"-1.5 dB", -1.5, "dB" }, { &insp.gainValue, u8"+3 dB", 3.0, "dB" }, { &insp.gainValue, u8"-6", -6.0, "dB" },
            { &insp.gainValue, u8"- 5", -5.0, "dB" }, { &insp.gainValue, u8".5", 0.5, "dB" }, { &insp.gainValue, u8"-,5", -0.5, "dB" },
            { &insp.gainValue, u8"-", nothing, "dB" }, { &insp.gainValue, u8"dB", nothing, "dB" }, { &insp.gainValue, u8",", nothing, "dB" },
            { &insp.formantValue, u8"+120", 120.0, "c" }, { &insp.formantValue, u8"–50c", -50.0, "c" }, { &insp.formantValue, u8"１２０", 120.0, "c" },
            // the time: +-1000 ms
            { &insp.timingValue, u8"12,5", 12.5, "ms" }, { &insp.timingValue, u8"-1,5", -1.5, "ms" }, { &insp.timingValue, u8"+20 ms", 20.0, "ms" },
            { &insp.timingValue, u8"0,125", 0.125, "ms" }, { &insp.timingValue, u8"–8", -8.0, "ms" }, { &insp.timingValue, u8"15/20", 15.0, "ms" },
            { &insp.lengthValue, u8"97,5 %", 97.5, "%" }, { &insp.lengthValue, u8"９５％", 95.0, "%" }, { &insp.lengthValue, u8"98", 98.0, "%" },
            { &insp.driftValue, u8"62,5", 62.5, "%" }, { &insp.driftValue, u8"100 %", 100.0, "%" }, { &insp.vibratoValue, u8"１２０", 120.0, "%" },
            { &insp.pitchStrengthValue, u8"62,5 %", 62.5, "%" }, { &insp.timingStrengthValue, u8"40", 40.0, "%" }, { &insp.detailValue, u8"37,5", 37.5, "%" },
            { &insp.transitionValue, u8"150", 150.0, "%" },
            // cents: +-1200
            { &insp.centValue, u8"12,5", 12.5, "c" }, { &insp.centValue, u8"−7", -7.0, "c" }, { &insp.centValue, u8"+30", 30.0, "c" },
            { &insp.centValue, u8"20-30", 20.0, "c" }, { &insp.centValue, u8"없음", nothing, "c" },
            // the pitch: a name with cents, semitones, cents
            { &insp.pitchValue, u8"A4 +20", 6920.0, "" }, { &insp.pitchValue, u8"A4 –20", 6880.0, "" }, { &insp.pitchValue, u8"Ａ４　＋２０", 6920.0, "" },
            { &insp.pitchValue, u8"a4 12,5", 6912.5, "" }, { &insp.pitchValue, u8"g♯4", 6800.0, "" }, { &insp.pitchValue, u8"B♭4", 7000.0, "" },
            { &insp.pitchValue, u8"bb4", 7000.0, "" }, { &insp.pitchValue, u8"a#4 -20", 6980.0, "" }, { &insp.pitchValue, u8"A4 5/7", 6905.0, "" },
            { &insp.pitchValue, u8"hello", nothing, "" }, { &insp.pitchValue, u8"12", nothing, "" } };
        for (const auto& c : cases)
        {
            begin (sampleEvent());
            page = c.field == &insp.gainValue || c.field == &insp.formantValue || c.field == &insp.detailValue || c.field == &insp.transitionValue ? 1 : 0;
            insp.setPage (page);
            const int note = c.field == &insp.transitionValue ? 4 : 5;
            int index = note;
            if (c.field == &insp.transitionValue)
                for (index = 1; index < (int) shown().notes.size() && ! (shown().notes[(size_t) index].softBefore && shown().notes[(size_t) index].transitionWorks);)
                    ++index;
            canvas.setSelection ({ index });
            refresh();
            const auto n = shown().notes[(size_t) index];
            const int edits = model.applyCalls;
            model.lastApplied = {};
            c.field->onTyped (ko (c.text));
            const auto ch = change();
            double got = nothing;
            if (model.applyCalls > edits && ! model.lastApplied.changes.empty())
                got = c.field == &insp.gainValue ? ch.gainDb : c.field == &insp.formantValue ? ch.formantCents
                      : c.field == &insp.timingValue ? (ch.onsetOut - n.autoU0) * 1000.0
                      : c.field == &insp.lengthValue ? (ch.endOut - n.u0) / (n.autoU1 - n.autoU0) * 100.0
                      : c.field == &insp.driftValue ? ch.driftPct : c.field == &insp.vibratoValue ? ch.vibratoPct
                      : c.field == &insp.pitchStrengthValue ? ch.pitchStrength * 100.0 : c.field == &insp.timingStrengthValue ? ch.timingStrength * 100.0
                      : c.field == &insp.detailValue ? ch.detail * 100.0 : c.field == &insp.transitionValue ? ch.transitionIn * 100.0
                      : c.field == &insp.centValue ? ch.centre - 100.0 * std::round ((double) n.centre / 100.0) : ch.centre;
            // (a whole number of tenths of a dB, of cents of formant: as they are stored)
            if (std::abs (got - c.want) > 0.02)
                bad.add ("\"" + ko (c.text) + "\" " + (got == nothing ? String ("nothing") : String (got, 3)) + " for " + (c.want == nothing ? String ("nothing") : String (c.want, 3)) + " " + c.what);
        }
        insp.setPage (0);
        check ("typed numbers: decimal commas, every kind of dash, full-width characters; the first number counts, no digits are glued together; "
               "without a number nothing changes", bad.isEmpty(), bad.joinIntoString (" | "));
    }
    {
        // a thousands separator only where a value can reach 1000: the time (+-1000 ms) and cents (+-1200)
        StringArray bad;
        begin (sampleEvent());
        canvas.setSelection ({ 5 });
        refresh();
        const double centre = 100.0 * std::round (shown().notes[5].centre / 100.0);
        auto cents = [&] (const char* text) { model.lastApplied = {}; insp.centValue.onTyped (ko (text)); const double c = change().centre - centre; model.undo(); refresh(); return c; };
        for (const auto& [text, want] : { std::pair<const char*, double> { u8"1,100", 1100.0 }, { u8"1 100", 1100.0 }, { u8"-1,100", -1100.0 }, { u8"1,100.5", 1100.5 },
                                          { u8"0,125", 0.125 }, { u8"1,25", 1.25 }, { u8"1,1000", 1.1 } })
            if (const double got = cents (text); std::abs (got - want) > 0.02)
                bad.add (ko (text) + ": " + String (got, 3));
        check ("a comma with three digits behind it is a thousands separator where the values reach 1000", bad.isEmpty(), bad.joinIntoString (" | "));
    }

    //------------------------------------------------------------------ the mouse: its other buttons, the keys for fine movement, the wheel
    {
        StringArray bad;
        begin (sampleEvent());
        auto& f = insp.centValue;
        const Point<float> p (20.0f, 10.0f);
        auto dragOf = [&] (int button, std::vector<std::pair<float, int>> steps)        // each: how far up from the press, the modifiers
        {
            begin (sampleEvent());
            canvas.setSelection ({ 5 });
            refresh();
            const double was = shown().notes[5].centre;
            const int edits = model.applyCalls;
            f.mouseDown (mouse (f, p, p, button));
            for (const auto& [up, mods] : steps)
            {
                f.mouseDrag (mouse (f, p.translated (0.0f, -up), p, button | mods, 1, true));
                refresh();
            }
            f.mouseUp (mouse (f, p.translated (0.0f, -steps.back().first), p, button, 1, true));
            refresh();
            return model.applyCalls == edits ? 0.0 : change().centre - was;
        };
        auto expect = [&] (const String& what, double got, double want) { if (std::abs (got - want) > 0.6) bad.add (what + ": " + String (got, 1) + " for " + String (want, 1)); };
        expect ("left", dragOf (left, { { 40.0f, 0 } }), 40.0);
        expect ("right", dragOf (right, { { 40.0f, 0 } }), 0.0);
        expect ("middle", dragOf (middle, { { 40.0f, 0 } }), 0.0);
        for (const auto& [name, mods] : { std::pair<const char*, int> { "Shift", ModifierKeys::shiftModifier }, { "Ctrl", ModifierKeys::ctrlModifier }, { "Cmd", ModifierKeys::commandModifier } })
            expect (name, dragOf (left, { { 40.0f, mods } }), 10.0);
        expect ("Shift pressed after 40", dragOf (left, { { 40.0f, 0 }, { 40.0f, ModifierKeys::shiftModifier }, { 60.0f, ModifierKeys::shiftModifier } }), 45.0);
        expect ("Shift let go after 40", dragOf (left, { { 40.0f, ModifierKeys::shiftModifier }, { 40.0f, 0 }, { 60.0f, 0 } }), 30.0);
        check ("a value box is dragged with the left button only; Shift, Ctrl and Cmd are fine movement, and pressing or letting go of one never makes the value jump",
               bad.isEmpty(), bad.joinIntoString (" | "));
    }
    {
        StringArray bad;
        begin (sampleEvent());
        canvas.setSelection ({ 5 });
        refresh();
        auto& f = insp.centValue;
        const Point<float> p (20.0f, 10.0f);
        for (int button : { right, middle })
        {
            asComponent (f).mouseDoubleClick (mouse (f, p, p, button, 2));
            if (f.isBeingEdited())
                bad.add (String (button == right ? "right" : "middle") + " double click opens a box");
            f.hideEditor (true);
        }
        asComponent (f).mouseDoubleClick (mouse (f, p, p, left, 2));
        if (! f.isBeingEdited())
            bad.add ("a left double click opens none");
        f.hideEditor (true);
        // the buttons of the editor and its panels
        struct Pressed : Button::Listener
        {
            void buttonClicked (Button*) override { ++clicks; }
            int clicks = 0;
        };
        int seen = 0;
        std::function<void (Component&)> press = [&] (Component& c)
        {
            for (auto* child : c.getChildren())
                press (*child);
            auto* b = dynamic_cast<Button*> (&c);
            if (b == nullptr || dynamic_cast<ScrollBar*> (c.getParentComponent()) != nullptr)
                return;
            ++seen;
            Pressed pressed;
            const bool on = b->isEnabled(), visible = b->isVisible();
            b->setEnabled (true);
            b->setVisible (true);
            const auto action = std::exchange (b->onClick, nullptr);
            const bool toggles = b->getClickingTogglesState();
            b->setClickingTogglesState (false);
            b->addListener (&pressed);
            const auto at = c.getLocalBounds().getCentre().toFloat();
            for (int button : { right, middle })
            {
                c.mouseDown (mouse (c, at, at, button));
                c.mouseUp (mouse (c, at, at, button));
            }
            const int wrong = pressed.clicks;
            c.mouseDown (mouse (c, at, at, left));
            c.mouseUp (mouse (c, at, at, left));
            if (wrong != 0 || pressed.clicks - wrong != 1)
                bad.add ("[" + b->getButtonText() + "] " + String (wrong) + " / " + String (pressed.clicks - wrong));
            b->removeListener (&pressed);
            b->setClickingTogglesState (toggles);
            b->onClick = action;
            b->setVisible (visible);
            b->setEnabled (on);
        };
        press (panel);
        // the notes themselves
        const auto c = canvas.noteBox (3).getCentre();
        for (int button : { right, middle })
        {
            canvas.mouseDown (mouse (canvas, c, c, button));
            if (canvas.isDragging())
                bad.add (String (button == right ? "right" : "middle") + " button takes hold of a note");
            canvas.cancelGesture();
        }
        check ("the right and the middle button change nothing: no box opens, none of the " + String (seen) + " buttons is pressed, no note is taken",
               bad.isEmpty() && seen > 80, bad.joinIntoString (" | "));
    }
    {
        // the wheel in the middle of a value's drag: the rows would go away under the mouse
        begin (sampleEvent());
        applySize (kDefaultWidth, kCompactBelowHeight, 1.0f);
        canvas.setSelection ({ 5 });
        refresh();
        const auto at = panel.inspectorView.getLocalBounds().getCentre().toFloat();
        panel.inspectorView.setViewPosition (0, 0);
        wheel (panel.inspectorView, at, ModifierKeys (left), 0.0f, -0.5f);
        const int held = panel.inspectorView.getViewPositionY();
        wheel (panel.inspectorView, at, none, 0.0f, -0.5f);
        const int freely = panel.inspectorView.getViewPositionY();
        check ("the wheel does not scroll the inspector while a button is held on a value", held == 0 && freely > 0, String (held) + " / " + String (freely));
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
    }
    {
        // the view moved in the middle of a note's drag (by the wheel, by a key): the release applies what was shown, not another value
        StringArray bad;
        struct Move { const char* name; ModifierKeys mods; float dx, dy; int key; };
        for (const auto& m : { Move { "wheel", none, 0.0f, 0.25f, 0 }, Move { "wheel sideways", none, 0.25f, 0.0f, 0 }, Move { "Shift + wheel", shift, 0.0f, 0.25f, 0 },
                               Move { "Ctrl + wheel", ctrl, 0.0f, 0.25f, 0 }, Move { "Alt + wheel", alt, 0.0f, 0.25f, 0 }, Move { "H", none, 0.0f, 0.0f, 'h' },
                               Move { "Z", none, 0.0f, 0.0f, 'z' } })
            for (auto tool : { EditTool::pitch, EditTool::time })
            {
                begin (sampleEvent());
                canvas.zoomTime (2.0, canvas.noteBox (4).getCentreX());
                canvas.setTool (tool);
                canvas.setSnap (SnapMode::free);
                const auto from = canvas.noteBox (4).getCentre(),
                           to = from + (tool == EditTool::pitch ? Point<float> (0.0f, -1.3f * canvas.laneHeight()) : Point<float> (11.0f, 0.0f));
                canvas.beginGesture (from, {});
                canvas.dragGesture (to, {});
                refresh();
                const double centre = shown().notes[4].centre, onset = shown().notes[4].u0, start = canvas.viewStart(), top = canvas.topCents();
                const int applies = model.applyCalls;
                if (m.key != 0)
                    (void) canvas.keyCommand (KeyPress (m.key));
                else
                    wheel (canvas, to, ModifierKeys (m.mods.getRawFlags() | left), m.dx, m.dy);
                const bool moved = canvas.viewStart() != start || canvas.topCents() != top;
                canvas.endGesture (to, {});
                refresh();
                const double centreAfter = shown().notes[4].centre, onsetAfter = shown().notes[4].u0;
                if (model.applyCalls != applies + 1 || std::abs (centreAfter - centre) > 0.6 || std::abs (onsetAfter - onset) > 0.001)
                    bad.add (String (m.name) + (tool == EditTool::pitch ? ", pitch: " + String (centre, 1) + " shown, " + String (centreAfter, 1) + " applied"
                                                                        : ", time: " + String (onset, 3) + " shown, " + String (onsetAfter, 3) + " applied")
                             + (moved ? " (the view moved)" : ""));
            }
        check ("the wheel and the keys H and Z in the middle of a note's drag: the release applies what was shown", bad.isEmpty(), bad.joinIntoString (" | "));
        canvas.setTool (EditTool::select);
    }
    {
        // a touchpad on the two amounts of 음정 맞춤: many small messages are together as far as one notch
        begin (sampleEvent());
        panel.openPitchMacro();
        settle();
        auto& s = panel.macroPanel.centreSlider;
        const auto at = s.getLocalBounds().getCentre().toFloat();
        for (const bool mac : { false, true })                          // (the small ones as each system sends them)
        {
            const ScopedValueSetter<bool> whose (mouse::FineSlider::macWheel, mac);
            s.setValue (50.0, sendNotificationSync);
            wheel (s, at, none, 0.0f, 0.25f);
            const double notch = s.getValue() - 50.0;
            s.setValue (50.0, sendNotificationSync);
            for (int k = 0; k < 25; ++k)
                wheel (s, at, none, 0.0f, 0.01f, mac);
            const double fine = s.getValue() - 50.0;
            s.setValue (50.0, sendNotificationSync);
            s.mouseDown (mouse (s, at, at, right));
            s.mouseDrag (mouse (s, at.translated (60.0f, 0.0f), at, right, 1, true));
            s.mouseUp (mouse (s, at.translated (60.0f, 0.0f), at, right, 1, true));
            const double byRight = s.getValue() - 50.0;
            check (ko (u8"음정 맞춤") + (mac ? ", a Mac's wheel" : ", a wheel on Windows") + ": 25 small messages go as far as one of their sum, and the right button moves no slider",
                   notch > 0.5 && std::abs (fine - notch) <= 1.01 && byRight == 0.0, String (notch, 1) + " / " + String (fine, 1) + " / " + String (byRight, 1));
        }
        panel.macroPanel.close (false);
        settle();
    }

    //------------------------------------------------------------------ a hint on everything
    {
        StringArray bad;
        int parts = 0;
        auto look = [&] (const String& where)
        {
            settle();
            std::function<void (Component&)> walk = [&] (Component& c)
            {
                if (! c.isVisible())
                    return;
                const bool text = dynamic_cast<Label*> (&c) != nullptr, button = dynamic_cast<Button*> (&c) != nullptr, slider = dynamic_cast<Slider*> (&c) != nullptr;
                if ((text || button || slider) && c.getWidth() > 0 && c.getHeight() > 0)
                {
                    if (auto* l = dynamic_cast<Label*> (&c); l != nullptr && l->getText().isEmpty())
                        return;
                    const auto middleOf = panel.getLocalArea (&c, c.getLocalBounds()).getCentre();
                    auto* under = panel.getComponentAt (middleOf);
                    if (under == nullptr || (under != &c && ! under->isParentOf (&c)))
                        return;                         // (something lies over it)
                    ++parts;
                    auto* told = under;
                    while (told != nullptr && told != &panel && ! told->getProperties().contains ("hint"))
                        told = told->getParentComponent();
                    if (told == nullptr || told == &panel || view.hintFor (told).isEmpty())
                    {
                        const auto name = text ? dynamic_cast<Label*> (&c)->getText() : button ? "[" + dynamic_cast<Button*> (&c)->getButtonText() + "]" : String ("slider");
                        bad.addIfNotAlreadyThere (where + " " + name);
                    }
                    return;
                }
                for (auto* child : c.getChildren())
                    walk (*child);
            };
            walk (panel);
        };
        for (const bool simple : { false, true })
        {
            theme->setView (simple ? ViewMode::simple : ViewMode::full);
            const String in = simple ? "simple" : "full";
            begin (sampleEvent());
            if (simple && ! view.showsNoteEditor())
                view.setNoteEditorOpen (true);
            settle();
            look (in + ", none chosen:");
            canvas.setSelection ({ 5 });
            refresh();
            for (int page = 0; page < 2; ++page)
            {
                insp.setPage (page);
                look (in + ", page " + String (page + 1) + ":");
            }
            insp.setPage (0);
            applySize (kMinWidth, kMinHeight, 1.0f);
            look (in + ", low:");
            applySize (kDefaultWidth, kDefaultHeight, 1.0f);
            panel.openPitchMacro();
            look (in + ko (u8", 음정 맞춤:"));
            panel.macroPanel.close (false);
            panel.openScaleChooser();
            EditScale custom;
            custom.type = EditScale::Type::custom;
            custom.key = 2;
            custom.customDegrees = 0x5ab;
            panel.scaleChooser.setScale (custom);
            look (in + ko (u8", 스케일:"));
            panel.scaleChooser.close (false);
        }
        theme->setView (ViewMode::full);
        settle();
        check ("every control and every caption of the note editor has a hint (" + String (parts) + " looked at)", parts > 150 && bad.isEmpty(),
               bad.joinIntoString (" | "));
    }

    //------------------------------------------------------------------ the keys' names in the hints, as Windows and as a Mac calls them
    {
        // (the ending behind a name depends on its last sound: Alt+reul, but Option+eul)
        const std::pair<const char*, const char*> wrongAfter[] = { { "Alt", u8"을이은과" }, { "Option", u8"를가는와" }, { "Ctrl", u8"를가는와" }, { "Cmd", u8"을이은과" } };
        StringArray bad;
        int named = 0;
        std::function<void (Component&)> walk = [&] (Component& c)
        {
            if (const auto hint = c.getProperties()["hint"].toString(); hint.contains ("Alt") || hint.contains ("Ctrl"))
            {
                ++named;
                for (const bool mac : { false, true })
                    for (const auto& [key, endings] : wrongAfter)
                        for (int i = 0; i < ko (endings).length(); ++i)
                            if (const auto word = key + String::charToString (ko (endings)[i]); keyNames (hint, mac).contains (word))
                                bad.addIfNotAlreadyThere (word + ": " + keyNames (hint, mac));
            }
            for (auto* child : c.getChildren())
                walk (*child);
        };
        walk (view);
        check ("the hints name the keys with the right ending, on Windows and on a Mac (" + String (named) + " hints with a key)", named > 5 && bad.isEmpty(), bad.joinIntoString (" | "));
        const auto close = view.hintFor (&panel.closeButton);
        check (ko (u8"the hint of the note editor's X does not say where [음 편집] is: above in the full view, below in Simple"),
               close.contains (ko (u8"[음 편집]")) && ! close.contains (ko (u8"위의")) && ! close.contains (ko (u8"아래의")), close);
    }

    //------------------------------------------------------------------ W2, W3: the ruler's times
    {
        StringArray bad;
        int labels = 0;
        std::set<String> steps;
        for (double start : { 0.0, 7.0, 12.0, 53.0, 118.3, 3595.0 })
        {
            auto e = sampleEvent();
            e.songStart = start;
            e.length = 8.0;
            begin (e);
            for (double pps : { 60.0, 160.0, 300.0, 400.0, 700.0, 900.0, 1700.0 })
            {
                canvas.zoomTime (pps / canvas.pixelsPerSecond(), canvas.plotArea().getX());
                for (double at = 0.0; at < 8.0; at += 1.0)
                {
                    canvas.scrollTime (at - canvas.viewStart());
                    (void) canvas.createComponentSnapshot (canvas.getLocalBounds(), true, 1.0f);
                    const auto ruler = canvas.rulerArea();
                    double before = -1.0;
                    for (const auto& t : canvas.lastPaint().texts)
                    {
                        if (! ruler.contains (t.box.getCentre()) || ! t.text.containsChar (':'))
                            continue;
                        ++labels;
                        // the time the label says against the one it stands at (its tick is 3 px to the left of it)
                        const auto seconds = t.text.fromFirstOccurrenceOf (":", false, false);
                        const double says = 60.0 * t.text.upToFirstOccurrenceOf (":", false, false).getDoubleValue() + seconds.getDoubleValue();
                        const double is = start + canvas.timeForX (t.box.getX() - 3.0f);
                        if (std::abs (says - is) > 0.0015 + 1.0 / canvas.pixelsPerSecond() || seconds.upToFirstOccurrenceOf (".", false, false).length() != 2
                            || seconds.getDoubleValue() >= 60.0 || (before >= 0.0 && says <= before))
                            bad.addIfNotAlreadyThere (t.text + " at " + String (is, 3));
                        if (before >= 0.0)
                            steps.insert (String (says - before, 2));
                        before = says;
                    }
                }
            }
        }
        check ("the ruler: every label says the time it stands at, two digits of seconds under 60 (" + String (labels) + " labels)",
               labels > 500 && steps.count ("0.25") > 0 && steps.count ("0.05") > 0 && bad.isEmpty(), bad.joinIntoString (" | ").substring (0, 700));
    }

    //------------------------------------------------------------------ W12: the track's colour
    {
        StringArray bad, seen;
        auto luminance = [] (Colour c)
        {
            auto lin = [] (float v) { return v <= 0.04045f ? v / 12.92f : std::pow ((v + 0.055f) / 1.055f, 2.4f); };
            return 0.2126f * lin (c.getFloatRed()) + 0.7152f * lin (c.getFloatGreen()) + 0.0722f * lin (c.getFloatBlue());
        };
        auto ratio = [&] (Colour a, Colour b) { const float x = luminance (a), y = luminance (b); return (jmax (x, y) + 0.05f) / (jmin (x, y) + 0.05f); };
        for (auto id : { ThemeId::Sakura, ThemeId::Dark })
            for (const auto& [name, argb] : { std::pair<const char*, uint32> { "white", 0xffffffff }, { "panel", 0 }, { "yellow", 0xfffff9b0 }, { "black", 0xff000000 },
                                              { "charcoal", 0xff1f232b }, { "grey", 0xff808080 }, { "clear", 0x00000000 }, { "blue", 0xff4060ff }, { "orange", 0xffe08020 } })
            {
                theme->setTheme (id);
                begin (sampleEvent());
                const bool panelColour = String (name) == "panel";
                model.state.tracks[(size_t) model.state.selectedTrack].colour = panelColour ? pal().panel : Colour (argb);
                model.state.tracks[(size_t) model.state.selectedTrack].hasColour = true;
                canvas.setTool (EditTool::select);
                refresh();
                const auto img = snapshot (canvas);
                // the body of a note (its most frequent colour: the curves run through it) against that of the lane under it, and its
                // outline: in every column the strongest of the rows at its lower edge, the middle one of the columns
                const auto box = canvas.noteBox (7);
                auto mostOf = [&] (Rectangle<int> r)
                {
                    std::map<uint32, int> count;
                    for (int y = r.getY(); y < r.getBottom(); ++y)
                        for (int x = r.getX(); x < r.getRight(); ++x)
                            ++count[img.getPixelAt (x, y).getARGB()];
                    return Colour (std::max_element (count.begin(), count.end(), [] (const auto& a, const auto& b) { return a.second < b.second; })->first);
                };
                const auto inside = box.reduced (6.0f, 2.5f).toNearestInt();
                const auto lane = mostOf (inside.withY (roundToInt (box.getBottom()) + 3).withHeight (5));
                const float body = ratio (mostOf (inside), lane);
                std::vector<float> edges;
                for (int x = inside.getX(); x < inside.getRight(); ++x)
                {
                    edges.push_back (1.0f);
                    for (int dy = -1; dy <= 1; ++dy)
                        edges.back() = jmax (edges.back(), ratio (img.getPixelAt (x, roundToInt (box.getBottom()) + dy), lane));
                }
                std::nth_element (edges.begin(), edges.begin() + (int) edges.size() / 2, edges.end());
                const float edge = edges[edges.size() / 2];
                seen.add (String (themeName (id)) + " " + name + " " + String (body, 2) + " / " + String (edge, 2));
                if (body < 1.25f || edge < 2.4f)
                    bad.add (seen[seen.size() - 1]);
                if (panelColour || String (name) == "black" || String (name) == "white")
                    if (prefix.isNotEmpty())
                    {
                        String error;
                        savePng (frame, File (prefix + "_colour_" + String (themeName (id)) + "_" + name + ".png"), error);
                    }
            }
        theme->setTheme (ThemeId::Sakura);
        say ("      body and outline of a note against its lane: " + seen.joinIntoString (", "));
        check ("notes of a track with any colour are seen in both themes: their body and their outline stand out from the lane", bad.isEmpty(), bad.joinIntoString (" | "));
    }

    model.stopEditing();
    model.state = sampleState();
    applySize (kDefaultWidth, kDefaultHeight, 1.0f);
    refresh();
}

//==============================================================================
/** The play position (its line, the ruler, the button), cents, and the keys that take manual edits back. */
static void playAndCentTests (const String& prefix, Component& frame, MainView& view, FakeModel& model,
                              const std::function<void (int, int, float)>& applySize, const std::function<void()>& settle,
                              const CheckFn& checkFn)
{
    say ("play position, cents, taking edits back");
    auto check = [&] (const String& what, bool ok, const String& detail = {}) { checkFn (what, ok, detail); };
    auto click = [&] (Button& b) { b.triggerClick(); settle(); };
    SharedResourcePointer<ThemeManager> theme;
    auto& panel = view.getNotePanel();
    auto& canvas = panel.canvas;
    auto& insp = panel.inspector;
    auto& line = canvas.playhead;
    double ms = 1000.0;
    line.clock = [&ms] { return ms; };
    auto fitsHintBar = [&] (const String& s) { return fitsBar (view, s); };
    auto refresh = [&] { view.setState (model.state); settle(); };
    auto begin = [&] (const FakeEvent& e)
    {
        panel.setTrackView (false);
        model.decorate = nullptr;
        model.holdBack = false;
        model.state = sampleState();
        model.state.params.link = false;
        model.state.features = feature::all;
        model.state.canSeek = true;
        model.state.curvesSongStart = 12.0;
        model.startEditing (e);
        refresh();
        canvas.setTool (EditTool::select);
        canvas.setSnap (SnapMode::semitone);
        canvas.setSelection ({});
        canvas.fitEvent();
        refresh();
    };
    auto png = [&] (const String& name)
    {
        (void) snapshot (frame);
        MessageManager::getInstance()->runDispatchLoopUntil (150);
        String err;
        check ("wrote " + name + ".png", savePng (frame, File (prefix + "_" + name + ".png"), err), err);
    };
    auto problemsNow = [&]
    {
        int texts = 0;
        (void) snapshot (frame);                        // (the note view's texts are those of its last paint)
        auto p = layoutProblems (view, view.layoutParts(), texts);
        p.addArray (layoutProblems (panel, panel.layoutParts(), texts));
        p.addArray (canvasTextProblems (canvas));
        return p;
    };
    auto clickNote = [&] (int i, ModifierKeys mods = {})
    {
        const auto c = canvas.noteBox (i).getCentre();
        canvas.beginGesture (c, mods);
        canvas.endGesture (c, mods);
        refresh();
    };
    auto type = [&] (ValueField& f, const String& text) { f.onTyped (text); refresh(); };
    auto tell = [&] (double song, bool plays, double after = 16.0)       // what the host says, some ms later
    {
        ms += after;
        model.playAt = song;
        model.playing = plays;
        line.update();
    };
    applySize (kDefaultWidth, kDefaultHeight, 1.0f);

    //------------------------------------------------------------------ the line
    begin (sampleEvent());
    const double start = model.state.edit->songStart;
    model.playKnown = false;
    line.update();
    const bool none = ! line.isKnown() && ! line.isInView();
    model.playKnown = true;
    tell (start + 2.5, false);
    const float want = canvas.xForTime (2.5) - (float) line.getX();
    check ("the play line: not there while the host tells nothing, then at the host's position (an event at 12 s of the song)",
           none && line.isInView() && std::abs (line.lineX() - want) < 0.01f, String (line.lineX(), 2) + " / " + String (want, 2));
    {
        // drawn in its own colour over the whole plot and the ruler, and only there
        auto columnDark = [&] (float songTime)
        {
            const auto img = canvas.createComponentSnapshot (canvas.getLocalBounds(), true, 1.0f);
            const int x = roundToInt (canvas.xForTime (songTime));
            int marked = 0, rows = 0;
            for (int y = (int) canvas.plotArea().getY() + 2; y < (int) canvas.plotArea().getBottom() - 2; ++y, ++rows)
            {
                float nearest = 9.0f;
                for (int k = -1; k <= 0; ++k)
                    nearest = jmin (nearest, img.getPixelAt (x + k, y).getPerceivedBrightness());
                marked += nearest < 0.62f ? 1 : 0;
            }
            return (float) marked / (float) jmax (1, rows);
        };
        const float with = columnDark (2.5f);
        tell (start + 5.68, false);
        const float without = columnDark (2.5f);
        check ("the line is drawn over the whole height of the plot, and gone from where it was", with > 0.95f && without < 0.75f,
               String (with, 2) + " with, " + String (without, 2) + " without");
    }
    {
        const int before = line.repaints();
        for (int k = 0; k < 50; ++k)
            tell (start + 5.68, false, 50.0);
        check ("stopped: nothing is painted again", line.repaints() == before, String (line.repaints() - before));
    }
    {
        // the strip painted for a move gives exactly the picture of a whole paint
        int strips = 0, wrong = 0;
        double worst = 0.0, whole = 0.0;
        for (int k = 0; k < 24; ++k)
        {
            tell (start + 0.13 + 0.23 * k, true, 230.0);
            const auto full = canvas.createComponentSnapshot (canvas.getLocalBounds(), true, 1.0f);
            whole = jmax (whole, canvas.lastPaint().ms);
            const Rectangle<int> strip ((int) std::floor (line.lineX()) + line.getX() - 6, line.getY(), 14, line.getHeight());
            Image part (Image::ARGB, canvas.getWidth(), canvas.getHeight(), true);
            {
                Graphics g (part);
                g.reduceClipRegion (strip);
                canvas.paintEntireComponent (g, true);
            }
            worst = jmax (worst, canvas.lastStripMs);
            ++strips;
            const auto r = strip.getIntersection (canvas.getLocalBounds());
            for (int y = r.getY(); y < r.getBottom(); ++y)
                for (int x = r.getX(); x < r.getRight(); ++x)
                {
                    const auto a = full.getPixelAt (x, y), b = part.getPixelAt (x, y);
                    // (CoreGraphics rounds the edge of a shape by what else is painted with it)
                   #if JUCE_MAC
                    constexpr int same = 8;
                   #else
                    constexpr int same = 0;
                   #endif
                    if (jmax (std::abs (a.getRed() - b.getRed()), std::abs (a.getGreen() - b.getGreen()), std::abs (a.getBlue() - b.getBlue()), std::abs (a.getAlpha() - b.getAlpha())) > same)
                    {
                        if (wrong++ < 12)
                            say ("      k=" + String (k) + " x=" + String (x - strip.getX()) + " y=" + String (y) + " " + a.toString() + " / " + b.toString());
                    }
                }
        }
        check ("while playing only a strip is painted, pixel for pixel the whole picture's", strips == 24 && wrong == 0, String (wrong) + " pixels differ");
        say ("      a strip took at most " + String (worst, 2) + " ms, a whole picture " + String (whole, 2) + " ms");
        tell (start + 1.0, false);
    }
    {
        // between two reports of the host the line runs on by itself, and leans to what the host says
        tell (start + 1.0, true);
        tell (start + 1.0, true, 10.0);
        const double on = line.songSeconds();
        for (int k = 1; k <= 60; ++k)
            tell (start + 1.0 + 0.010 * std::floor (k * 1.6), true, 16.0);
        const double off = line.songSeconds() - (start + 1.96);
        check ("playing: it runs on between the host's reports and stays with them", on > start + 1.008 && std::abs (off) < 0.02, String (off * 1000.0, 1) + " ms off");
        tell (start + 4.0, true);
        check ("... a jump of the host is followed at once", std::abs (line.songSeconds() - (start + 4.0)) < 1.0e-9);
        tell (start + 4.0, false);
    }

    //------------------------------------------------------------------ the view goes along (재생 위치 따라가기)
    {
        const float mid = canvas.plotArea().getCentreX();
        canvas.zoomTime (6.0f, mid);
        canvas.scrollTime (-100.0);
        settle();
        const double visible = canvas.timeForX (canvas.plotArea().getRight()) - canvas.viewStart();
        const double from = canvas.viewStart();
        tell (start + 4.0, false);
        const double still = canvas.viewStart();
        tell (start + 4.0, true);
        const double at = canvas.viewStart();
        const bool shows = line.isInView();
        double t = 4.0;
        while (line.isInView() && t < 5.9 && std::abs (canvas.viewStart() - at) < 1.0e-6)
            tell (start + (t += 0.016), true);
        const double paged = canvas.viewStart();
        check ("zoomed in: the view stays while the host is stopped elsewhere, goes to the line when it plays, and turns the page at the edge",
               std::abs (still - from) < 1.0e-6 && at > 3.0 && shows && paged > at + 0.5 * visible && line.isInView(),
               "from " + String (from, 2) + " to " + String (at, 2) + ", " + String (paged, 2));
        tell (start + t, false);
        tell (start + 1.0, true);
        const double back = canvas.viewStart();
        canvas.scrollTime (3.0);                        // the user looks elsewhere while it plays
        const double looked = canvas.viewStart();
        for (int k = 0; k < 20; ++k)
            tell (start + 1.0 + 0.016 * (k + 1), true);
        check ("scrolled away while it plays: the view stays there", back < 1.01 && std::abs (canvas.viewStart() - looked) < 1.0e-6,
               String (looked, 2) + " / " + String (canvas.viewStart(), 2));
        tell (start + 1.0, false);
        // switched off in the settings menu
        view.settingsMenuChosen (5);
        const auto saved = ThemeManager::getSettingsFile().loadFileAsString().fromFirstOccurrenceOf ("followPlayback", false, false).substring (0, 12);
        const bool off = ! theme->getFollowPlayback() && saved.contains ("0");
        const double here = canvas.viewStart();
        tell (start + 0.5, true);
        const bool stayed = std::abs (canvas.viewStart() - here) < 1.0e-6;
        tell (start + 0.5, false);
        view.settingsMenuChosen (5);
        check (ko (u8"재생 위치 따라가기 off: the view stays where it is (saved); on again"), off && stayed && theme->getFollowPlayback());
        canvas.fitEvent();
        settle();
    }

    //------------------------------------------------------------------ the ruler: click, drag, double click
    {
        begin (sampleEvent());
        const float y = canvas.rulerArea().getCentreY();
        clickNote (2);
        model.seeks.clear();
        model.starts = model.stops = 0;
        const int applies = model.applyCalls;
        canvas.beginGesture ({ canvas.xForTime (1.5), y }, {});
        canvas.dragGesture ({ canvas.xForTime (2.0), y }, {});
        canvas.dragGesture ({ canvas.xForTime (3.0), y }, {});
        canvas.endGesture ({ canvas.xForTime (3.0), y }, {});
        const bool seeks = model.seeks.size() == 3 && std::abs (model.seeks[0] - (start + 1.5)) < 0.005
                           && std::abs (model.seeks[2] - (start + 3.0)) < 0.005;
        check ("the ruler: a click moves the host's play position, a drag takes it along; nothing starts, nothing is edited, the selection stays",
               seeks && model.starts == 0 && model.applyCalls == applies && canvas.getSelection().size() == 1,
               String ((int) model.seeks.size()) + " requests");
        canvas.beginGesture ({ canvas.xForTime (4.0), y }, {}, 1);
        canvas.endGesture ({ canvas.xForTime (4.0), y }, {});
        canvas.beginGesture ({ canvas.xForTime (4.0), y }, {}, 2);
        canvas.endGesture ({ canvas.xForTime (4.0), y }, {});
        check ("the ruler: a double click plays from there", std::abs (model.seeks.back() - (start + 4.0)) < 0.005 && model.starts == 1 && model.stops == 0
               && model.applyCalls == applies);
        const auto ruler = canvas.hoverHintAt ({ canvas.xForTime (4.0), y });
        check ("the ruler's hint says so and fits", ruler.contains (ko (u8"거기서부터 재생")) && fitsHintBar (ruler), ruler);
        model.playing = false;
        model.state.canSeek = false;
        refresh();
        const auto n = model.seeks.size();
        canvas.beginGesture ({ canvas.xForTime (1.5), y }, {}, 2);
        canvas.endGesture ({ canvas.xForTime (1.5), y }, {});
        check ("a host that takes no requests: no button, the ruler asks for nothing", model.seeks.size() == n && model.starts == 1 && ! view.playButton.isVisible());
        model.state.canSeek = true;
        refresh();
    }

    //------------------------------------------------------------------ the button
    {
        model.starts = model.stops = 0;
        model.playing = false;
        refresh();
        const auto hintStopped = view.hintFor (&view.playButton);
        const bool triangle = view.playButton.icon == IconButton::Icon::play;
        click (view.playButton);
        const bool started = model.starts == 1 && model.playing;
        refresh();
        const bool square = view.playButton.icon == IconButton::Icon::stop;
        const auto hintPlaying = view.hintFor (&view.playButton);
        click (view.playButton);
        refresh();
        check (ko (u8"▶ asks the host to play, becomes ■ while it plays and stops it; the hints fit"),
               view.playButton.isVisible() && triangle && started && square && model.stops == 1 && ! model.playing && hintStopped != hintPlaying
                   && fitsHintBar (hintStopped) && fitsHintBar (hintPlaying));
        StringArray bad;
        for (auto size : { Point<int> (900, 330), Point<int> (900, 620), Point<int> (999, 640), Point<int> (1000, 640), Point<int> (1040, 640), Point<int> (1500, 900) })
        {
            applySize (size.x, size.y, 1.0f);
            refresh();
            const auto p = problemsNow();
            if (! p.isEmpty() || ! view.playButton.isVisible() || ! view.fineKnob.isVisible())
                bad.add (String (size.x) + "x" + String (size.y) + ": " + p[0]);
        }
        check ("the window at six sizes: the button and the cent knob are there, nothing overlaps or is cut", bad.isEmpty(), bad.joinIntoString ("; "));
        applySize (900, 620, 1.0f);
        refresh();
        png ("play_900x620");
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
        refresh();
        tell (start + 3.3, true);
        clickNote (4);
        png ("play_line");
        theme->setTheme (ThemeId::Dark);
        refresh();
        png ("play_line_dark");
        theme->setTheme (ThemeId::Sakura);
        tell (start + 3.3, false);
    }

    //------------------------------------------------------------------ the curves (the note editor closed)
    {
        model.seeks.clear();
        model.starts = 0;
        click (panel.closeButton);
        refresh();
        auto& cv = view.curveView;
        const auto& c = *model.state.curves;
        const double length = (double) (c.size() - 1) * c.step;
        const float x0 = (float) cv.playhead.getX(), w = (float) cv.playhead.getWidth();
        cv.seekTo (x0 + 0.25f * w, false);
        cv.seekTo (x0 + 0.5f * w, true);
        tell (12.0 + c.start + 0.5 * length, false);
        cv.playhead.update();
        check ("the curves: a click moves the play position, a double click plays from there, the line is there too",
               cv.isVisible() && model.seeks.size() == 2 && std::abs (model.seeks[0] - (12.0 + c.start + 0.25 * length)) < 0.01
                   && std::abs (model.seeks[1] - (12.0 + c.start + 0.5 * length)) < 0.01 && model.starts == 1
                   && std::abs (cv.playhead.lineX() - 0.5f * w) < 1.0f && fitsHintBar (view.hintFor (&cv)),
               String ((int) model.seeks.size()) + " requests, line " + String (cv.playhead.lineX(), 2) + " of " + String (w, 1) + ", " + view.hintFor (&cv));
        png ("play_curves");
        click (view.openEditorButton);
        refresh();
        model.playing = false;
    }

    //------------------------------------------------------------------ cents: the whole correction
    {
        begin (sampleEvent());
        auto& s = view.fineKnob.slider;
        s.setValue (15.0, sendNotificationSync);
        refresh();
        const double up = model.state.params.fineCents;
        const auto text = s.getTextFromValue (15.0), down = s.getTextFromValue (-100.0), zero = s.getTextFromValue (0.0);
        s.setValue (-250.0, sendNotificationSync);
        refresh();
        const double low = model.state.params.fineCents;
        s.mouseDoubleClick (MouseEvent (Desktop::getInstance().getMainMouseSource(), { 10.0f, 10.0f }, ModifierKeys (ModifierKeys::leftButtonModifier),
                                        MouseInputSource::defaultPressure, MouseInputSource::defaultOrientation, MouseInputSource::defaultRotation,
                                        MouseInputSource::defaultTiltX, MouseInputSource::defaultTiltY, &s, &s, Time::getCurrentTime(), { 10.0f, 10.0f },
                                        Time::getCurrentTime(), 2, false));
        refresh();
        check (ko (u8"미세 조율: the knob sets the cents (-100 .. +100), shows them, a double click takes them back; its hint fits"),
               up == 15.0 && low == -100.0 && model.state.params.fineCents == 0.0 && text == "+15 cent" && down == "-100 cent" && zero == "0 cent"
                   && fitsHintBar (view.hintFor (&view.fineKnob.slider)), text + " | " + view.hintFor (&view.fineKnob.slider));
    }

    //------------------------------------------------------------------ the knobs are steps of the history
    {
        begin (sampleEvent());
        model.changes.clear();
        auto& s = view.fineKnob.slider;
        s.onDragStart();
        for (double v : { 3.0, 8.0, 12.0 })
            s.setValue (v, sendNotificationSync);
        s.onDragEnd();
        s.onDragStart();                                // a wheel: a drag per notch, one after the other
        s.setValue (13.0, sendNotificationSync);
        s.onDragEnd();
        auto& d = view.detailKnob.slider;
        d.onDragStart();
        d.setValue (0.4, sendNotificationSync);
        d.onDragEnd();
        s.onDragStart();
        s.setValue (20.0, sendNotificationSync);
        s.onDragEnd();
        click (view.linkButton);
        refresh();
        const auto& c = model.changes;
        check ("the knobs: the values of one drag (and of wheel notches in a row) carry one number, another knob and the next drag another; the switches none; each names what it changed",
               c.size() == 7 && c[0].second != 0 && c[0].second == c[1].second && c[1].second == c[2].second && c[2].second == c[3].second
                   && c[4].second != c[3].second && c[5].second != c[4].second && c[5].second != c[3].second && c[6].second == 0
                   && c[0].first == ko (u8"미세 조율") && c[4].first == ko (u8"디테일") && c[6].first == ko (u8"연동"),
               String ((int) c.size()) + " changes");
    }

    //------------------------------------------------------------------ the docked panel (compact): cents in the toolbar
    {
        applySize (1692, 403, 1.0f);
        begin (sampleEvent());
        auto& box = panel.pitchBox;
        const bool idle = panel.isCompact() && box.isVisible() && ! box.up.isEnabled() && box.cents.getText().isEmpty() && box.name.getText() == ko (u8"센트");
        clickNote (2);
        const double c0 = model.state.edit->notes[2].centre;
        const auto name = box.name.getText(), shown = box.cents.getText();
        const auto p = problemsNow();
        click (box.up);
        refresh();
        const double plus = model.state.edit->notes[2].centre;
        box.cents.onTyped ("-7");
        refresh();
        const double typed = model.state.edit->notes[2].centre;
        const auto after = box.cents.getText();
        box.cents.onDrag (5.0f, false);
        box.cents.onDragEnd();
        refresh();
        const double dragged = model.state.edit->notes[2].centre;
        png ("docked");
        check (ko (u8"the docked panel's toolbar has the note's name and its cents with − and +: nothing selected, a note, typed, dragged"),
               idle && p.isEmpty() && name == pitchText (100.0 * roundToInt (c0 / 100.0)) && shown == centsText (c0 - 100.0 * roundToInt (c0 / 100.0))
                   && std::abs (plus - (c0 + 1.0)) < 0.01 && std::abs (typed - (100.0 * roundToInt (c0 / 100.0) - 7.0)) < 0.01 && after == ko (u8"-7¢")
                   && std::abs (dragged - (typed + 5.0)) < 0.01 && fitsHintBar (view.hintFor (&box.cents)) && fitsHintBar (view.hintFor (&box.up)),
               name + " " + shown + " -> " + after + " " + p[0]);
        canvas.setSelection ({ 1, 2 });
        refresh();
        const bool mixed = box.name.getText() == ko (u8"센트") && box.cents.getText() == ko (u8"—") && box.up.isEnabled();
        StringArray bad;
        for (int w : { 900, 1000, 1100, 1200, 1300, 1692 })
        {
            applySize (w, 403, 1.0f);
            refresh();
            const auto q = problemsNow();
            if (! q.isEmpty())
                bad.add (String (w) + ": " + q[0]);
        }
        applySize (900, 403, 1.0f);
        refresh();
        const bool narrow = ! box.isVisible() && canvas.isVisible();
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
        refresh();
        check ("... several notes; it goes where there is no room for it, and is not there beside the inspector", mixed && bad.isEmpty() && narrow && ! box.isVisible(), bad.joinIntoString ("; "));
    }

    //------------------------------------------------------------------ typing, with real mouse and key events (a window off the screens;
    // on a Mac on them: the system does not find a window under the mouse where there is no screen)
    {
        applySize (1692, 403, 1.0f);
        begin (sampleEvent());
       #if JUCE_MAC
        frame.setTopLeftPosition (0, 40);
       #else
        frame.setTopLeftPosition (-9000, -9000);
       #endif
        frame.addToDesktop (ComponentPeer::windowIsTemporary);
        frame.setVisible (true);
        settle();
        auto* peer = frame.getPeer();
        auto clicks = [&] (Component& c, Point<float> at, int times)
        {
            const auto p = frame.getLocalPoint (&c, at);
            for (int i = 0; i < times; ++i)
                for (int buttons : { (int) ModifierKeys::leftButtonModifier, 0 })
                    peer->handleMouseEvent (MouseInputSource::InputSourceType::mouse, p, ModifierKeys (buttons), 0.0f, 0.0f, Time::currentTimeMillis());
            settle();
        };
        auto key = [&] (int code, juce_wchar c, ModifierKeys m = {}) { const bool used = peer->handleKeyPress (KeyPress (code, m, c)); settle(); return used; };
        auto& box = panel.pitchBox;
        const auto middle = box.cents.getLocalBounds().toFloat().getCentre();
        clicks (canvas, canvas.noteBox (2).getCentre(), 1);
        const bool selected = canvas.getSelection() == std::vector<int> { 2 } && canvas.hasKeyboardFocus (false);
        const double c0 = model.state.edit->notes[2].centre, name = 100.0 * roundToInt (c0 / 100.0);
        clicks (box.cents, middle, 2);
        for (int i = 0; i < 5; ++i)
            refresh();                                                      // (the state comes every 66 ms)
        const bool opened = box.cents.isBeingEdited();
        const int modes = model.lastCompareMode, applies = model.applyCalls;
        const bool typed = key ('-', '-') && key ('2', '2') && key ('5', '5');
        const auto text = box.cents.getText (true);
        const bool nothingYet = model.applyCalls == applies && model.lastCompareMode == modes;
        key (KeyPress::returnKey, 0);
        refresh();
        const double c1 = model.state.edit->notes[2].centre;
        const bool back = ! box.cents.isBeingEdited() && canvas.hasKeyboardFocus (false);
        const bool stays = canvas.keyStateChanged (false), once = ! canvas.keyStateChanged (false);
        key (KeyPress::returnKey, 0);
        const bool plain = ! canvas.keyStateChanged (false);
        check ("the release of the Enter that ended the typing stays in the window (Studio One would take the keyboard with it), once; that of any other Enter does not", stays && once && plain);
        const bool goesOn = key (KeyPress::upKey, 0, ModifierKeys (ModifierKeys::altModifier));
        refresh();
        const double c2 = model.state.edit->notes[2].centre;
        check (ko (u8"typing, with real events: a double click opens the toolbar's 센트, '-', '2', '5' go into it (not to 자동 / a tool / the host), Enter sets the note, and the keys are the notes' again (Alt+↑)"),
               selected && opened && typed && text == "-25" && nothingYet && std::abs (c1 - (name - 25.0)) < 0.01 && back && goesOn && std::abs (c2 - (c1 + 1.0)) < 0.01,
               String ((int) selected) + " " + String ((int) opened) + " " + String ((int) typed) + " " + text + " " + String (c1 - name, 2) + " " + String ((int) back) + " " + String (c2 - c1, 2));
        clicks (box.cents, middle, 2);
        key ('7', '7');
        const int applied = model.applyCalls;
        key (KeyPress::escapeKey, 0);
        const bool cancelled = ! box.cents.isBeingEdited() && model.applyCalls == applied && canvas.hasKeyboardFocus (false) && canvas.getSelection().size() == 1;
        // beside the field: digits are not the host's while the notes have the keys (1 - 3 are 원본 / 자동 / 최종)
        clicks (box, Point<float> (2.0f, 1.0f), 2);
        bool kept = true;
        for (int d = 0; d <= 9; ++d)
            kept = kept && key ('0' + d, (juce_wchar) ('0' + d));
        const bool said = canvas.getFeedback().contains (ko (u8"두 번 클릭")) && fitsHintBar (canvas.getFeedback());
        const bool space = ! key (KeyPress::spaceKey, ' ');
        check ("... Esc takes nothing and gives the keys back; digits typed beside the field stay here (said in the hint bar), Space goes to the host",
               cancelled && kept && said && space && model.applyCalls == applied, String ((int) cancelled) + " " + String ((int) kept) + " " + String ((int) said) + " " + String ((int) space));
        // a knob turned with the keyboard elsewhere (the host's): Ctrl+Z is this window's then, every other key the host's
        Component::unfocusAllComponents();
        const int undos = model.undoCalls;
        const auto k = frame.getLocalPoint (&view.fineKnob.slider, view.fineKnob.slider.getLocalBounds().toFloat().getCentre());
        auto at = [&] (Point<float> p, int buttons) { peer->handleMouseEvent (MouseInputSource::InputSourceType::mouse, p, ModifierKeys (buttons), 0.0f, 0.0f, Time::currentTimeMillis()); };
        at (k, ModifierKeys::leftButtonModifier);
        for (int i = 1; i <= 10; ++i)
            at (k - Point<float> (0.0f, 2.0f * (float) i), ModifierKeys::leftButtonModifier);
        at (k - Point<float> (0.0f, 20.0f), 0);
        settle();
        const bool turned = model.state.params.fineCents != 0.0 && view.historyKeys.hasKeyboardFocus (false);
        const bool host = ! key ('5', '5') && ! key (KeyPress::spaceKey, ' ') && ! key ('S', 's') && ! key (KeyPress::upKey, 0);
        const bool undone = key ('Z', 0, ModifierKeys (ModifierKeys::commandModifier)) && model.undoCalls == undos + 1;
        check ("... after a knob: Ctrl+Z is the window's, the other keys the host's", turned && host && undone,
               String (model.state.params.fineCents, 1) + " " + String ((int) turned) + " " + String ((int) host) + " " + String ((int) undone));
        frame.removeFromDesktop();
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
        refresh();
    }

    //------------------------------------------------------------------ cents: a note
    {
        begin (sampleEvent());
        clickNote (2);
        const double c0 = model.state.edit->notes[2].centre, name = 100.0 * roundToInt (c0 / 100.0);
        const auto shown0 = insp.centValue.getText();
        auto centre = [&] (int i) { return (double) model.state.edit->notes[(size_t) i].centre; };
        type (insp.centValue, "0");
        const double onName = centre (2);
        type (insp.centValue, "-12");
        const double below = centre (2);
        const auto shown1 = insp.centValue.getText(), pitch1 = insp.pitchValue.getText();
        type (insp.centValue, ko (u8"+30¢"));
        const double above = centre (2);
        check (ko (u8"센트: shows how far the note is from its name; typed 0 / -12 / +30¢ sets it"),
               std::abs (onName - name) < 0.01 && std::abs (below - (name - 12.0)) < 0.01 && std::abs (above - (name + 30.0)) < 0.01
                   && shown1 == ko (u8"-12¢") && pitch1.endsWith (ko (u8"-12¢")),
               shown0 + " | " + shown1 + " | " + pitch1);
        click (insp.centUp);
        refresh();
        const double plus = centre (2);
        click (insp.centDown);
        refresh();
        click (insp.centDown);
        refresh();
        const double minus = centre (2);
        canvas.nudgePitch (10.0);                       // (Shift + the button)
        refresh();
        const double ten = centre (2);
        check (ko (u8"[−] [+]: a cent each (Shift: 10)"), std::abs (plus - (above + 1.0)) < 0.01 && std::abs (minus - (above - 1.0)) < 0.01 && std::abs (ten - (minus + 10.0)) < 0.01);
        const int calls = model.applyCalls, prev = model.previewCalls;
        insp.centValue.onDrag (4.0f, false);
        insp.centValue.onDrag (9.0f, false);
        insp.centValue.onDragEnd();
        refresh();
        const double dragged = centre (2);
        insp.centValue.onDrag (20.0f, true);
        insp.centValue.onDragEnd();
        refresh();
        check (ko (u8"센트 dragged: a cent per pixel (Shift: a quarter), previews and one step at the end"),
               std::abs (dragged - (ten + 9.0)) < 0.01 && std::abs (centre (2) - (dragged + 5.0)) < 0.01 && model.applyCalls == calls + 2 && model.previewCalls >= prev + 3,
               String (dragged - ten, 2));
        type (insp.centValue, ko (u8"자동"));
        const bool automatic = (model.state.edit->notes[2].pinned & prop::centre) == 0;
        type (insp.centValue, "abc");
        check (ko (u8"센트: 자동 takes it back, letters are refused with a notice"), automatic && canvas.getFeedback().contains (ko (u8"읽지 못해")), canvas.getFeedback());
        // several notes: each from its own name
        canvas.setSelection ({ 1, 2, 3 });
        refresh();
        const auto several = insp.centValue.getText();
        std::vector<double> names;
        for (int i : { 1, 2, 3 })
            names.push_back (100.0 * roundToInt (centre (i) / 100.0));
        type (insp.centValue, "5");
        bool each = true;
        for (int i : { 1, 2, 3 })
            each = each && std::abs (centre (i) - (names[(size_t) i - 1] + 5.0)) < 0.01;
        check (ko (u8"센트 with several notes: — for different ones, a typed value sets each from its own name"), several == ko (u8"—") && each && insp.centValue.getText() == ko (u8"+5¢"),
               several + " | " + insp.centValue.getText());
        // a slow render: the steps add up, and the field shows where they lead at once
        begin (sampleEvent());
        clickNote (2);
        type (insp.centValue, "0");
        const double base = centre (2);
        model.holdBack = true;
        StringArray seen;
        for (int k = 0; k < 5; ++k)
        {
            click (insp.centUp);
            refresh();
            seen.add (insp.centValue.getText());
        }
        const double old = centre (2);
        model.holdBack = false;
        model.publish();
        refresh();
        check ("five quick steps while the render is on its way: the field counts them at once, all five arrive",
               seen.joinIntoString (" ") == ko (u8"+1¢ +2¢ +3¢ +4¢ +5¢") && old == base && std::abs (centre (2) - (base + 5.0)) < 0.01,
               seen.joinIntoString (" ") + " -> " + String (centre (2) - base, 2));
        check (ko (u8"the snap choices name 센트"), canvas.getSnap() == SnapMode::semitone && panel.snapChoice.buttons[(int) SnapMode::free]->getButtonText() == ko (u8"센트"));
        StringArray long3;
        for (Component* c : { (Component*) &insp.centValue, (Component*) &insp.centUp, (Component*) &insp.centDown, (Component*) &insp.resetButton, (Component*) panel.snapChoice.buttons[3] })
            if (view.hintFor (c).isEmpty() || ! fitsHintBar (view.hintFor (c)))
                long3.add (view.hintFor (c));
        check ("the hints of the new parts are there and fit", long3.isEmpty(), long3.joinIntoString (" | "));
        // the pages: only on 기본
        insp.setPage (1);
        refresh();
        const bool hidden = ! insp.centValue.isVisible() && ! insp.centUp.isVisible();
        insp.setPage (0);
        refresh();
        check (ko (u8"센트 is on the page 기본 only"), hidden && insp.centValue.isVisible());
        png ("cents");
    }

    //------------------------------------------------------------------ taking edits back
    {
        begin (sampleEvent());
        clickNote (2);
        type (insp.centValue, "20");
        clickNote (5);
        type (insp.centValue, "20");
        const auto ctrl = ModifierKeys (ModifierKeys::commandModifier), both = ModifierKeys (ModifierKeys::commandModifier | ModifierKeys::shiftModifier);
        auto edited = [&]
        {
            int n = 0;
            for (const auto& x : model.state.edit->notes)
                n += x.pinned != 0 ? 1 : 0;
            return n;
        };
        const int before = edited();
        canvas.setSelection ({});
        refresh();
        int calls = model.applyCalls;
        const bool plainUsed = canvas.keyCommand (KeyPress (KeyPress::deleteKey));
        const bool nothing = model.applyCalls == calls && canvas.getFeedback().contains (keyNames ("Ctrl+Delete"));
        check ("Delete with no note selected: kept from the host (it would delete the event), changes nothing and names Ctrl+Delete",
               plainUsed && nothing && edited() == before && fitsHintBar (canvas.getFeedback()), canvas.getFeedback());
        const bool used = canvas.keyCommand (KeyPress (KeyPress::deleteKey, ctrl, 0));
        refresh();
        const auto event = model.lastApplied;
        const auto said = canvas.getFeedback();
        const int after = edited();
        check ("Ctrl+Delete: every manual edit of the event is gone, one step; the hint bar says so",
               used && before >= 2 && after == 0 && event.kind == EditCommand::Kind::resetEvent && model.applyCalls == calls + 1
                   && said.contains (ko (u8"모두 지웠습니다")) && fitsHintBar (said), said + " " + String (before) + " -> " + String (after) + ", " + String (model.applyCalls - calls) + " calls");
        canvas.keyCommand (KeyPress ('z', ctrl, 0));
        refresh();
        check ("... and Ctrl+Z brings them all back", edited() == before);
        model.answerUnchanged = true;
        canvas.keyCommand (KeyPress (KeyPress::backspaceKey, ctrl, 0));
        const auto idle = canvas.getFeedback();
        canvas.keyCommand (KeyPress (KeyPress::deleteKey, both, 0));
        const auto idleTrack = canvas.getFeedback();
        model.answerUnchanged = false;
        check ("nothing to take back: it says so", idle.contains (ko (u8"지울 손 편집이 없습니다")) && idleTrack.contains (ko (u8"이 트랙에는")), idle + " | " + idleTrack);
        canvas.keyCommand (KeyPress (KeyPress::deleteKey, both, 0));
        refresh();
        check ("Ctrl+Shift+Delete: the whole track's", model.lastApplied.kind == EditCommand::Kind::resetTrack
               && canvas.getFeedback().contains (ko (u8"이 트랙의 손 편집을 모두 지웠습니다")), canvas.getFeedback());
        // read only: refused with the reason; a panel over the view: nothing
        auto ro = sampleEvent();
        ro.mode = EditMode::readOnly;
        begin (ro);
        calls = model.applyCalls;
        const bool roUsed = canvas.keyCommand (KeyPress (KeyPress::deleteKey, ctrl, 0));
        const auto why = canvas.getFeedback();
        begin (sampleEvent());
        click (panel.macroButton);
        const bool modalUsed = canvas.keyCommand (KeyPress (KeyPress::deleteKey, ctrl, 0));
        canvas.keyCommand (KeyPress (KeyPress::escapeKey));
        check ("not on edits that are read only (it says why), not under an open panel", roUsed && why.isNotEmpty() && modalUsed && model.applyCalls == calls, why);
        String keys;
        const auto menu = insp.createResetMenu();
        for (PopupMenu::MenuItemIterator it (menu); it.next();)
            if (it.getItem().itemID >= 10 && it.getItem().itemID < 20)
                keys << it.getItem().text << "=" << it.getItem().shortcutKeyDescription << "|";
        // the keys while the window's other part has the keyboard (after a knob, a button)
        begin (sampleEvent());
        clickNote (2);
        type (insp.centValue, "20");
        const int undos = model.undoCalls, redos = model.redoCalls;
        const bool z = view.historyKey (KeyPress ('z', ctrl, 0)), sz = view.historyKey (KeyPress ('z', both, 0)), yy = view.historyKey (KeyPress ('y', ctrl, 0));
        const bool counted = model.undoCalls == undos + 1 && model.redoCalls == redos + 2;
        const bool reset = view.historyKey (KeyPress (KeyPress::deleteKey, ctrl, 0)) && model.lastApplied.kind == EditCommand::Kind::resetEvent;
        bool others = false;
        for (const auto& kp : { KeyPress (KeyPress::spaceKey), KeyPress ('v'), KeyPress (KeyPress::deleteKey), KeyPress (KeyPress::upKey), KeyPress ('s', ctrl, 0), KeyPress ('a', ctrl, 0) })
            others = others || view.historyKey (kp);
        click (panel.closeButton);
        refresh();
        const int undos2 = model.undoCalls;
        const bool closedZ = view.historyKey (KeyPress ('z', ctrl, 0)) && model.undoCalls == undos2 + 1, closedDel = ! view.historyKey (KeyPress (KeyPress::deleteKey, ctrl, 0));
        click (view.openEditorButton);
        refresh();
        check ("after a change with the mouse the window has Ctrl+Z, Ctrl+Shift+Z / Ctrl+Y and Ctrl+Delete, also with the note editor closed (undo); every other key goes to the host",
               z && sz && yy && counted && reset && ! others && closedZ && closedDel);
        // Alt, used here: its release is kept from the host (its menu bar would open), once
        clickNote (2);
        const bool plain = canvas.keyStateChanged (false);
        canvas.keyPressed (KeyPress (KeyPress::upKey, ModifierKeys (ModifierKeys::altModifier), 0));
        const bool first = canvas.keyStateChanged (false), second = canvas.keyStateChanged (false);
        canvas.keyPressed (KeyPress (KeyPress::upKey, ModifierKeys (ModifierKeys::altModifier), 0));
        const bool down = canvas.keyStateChanged (true), late = canvas.keyStateChanged (false);
        check ("Alt + an arrow key: the release of Alt stays here, once; no other release does", ! plain && first && ! second && ! down && ! late);
        check ("the reset menu names the keys", keys.contains (keyNames ("=Ctrl+Delete|")) && keys.contains (keyNames ("=Ctrl+Shift+Delete|")), keys);
    }

    //------------------------------------------------------------------ the column in low windows
    for (int h : { 640, 560, 490 })
    {
        applySize (h == 640 ? kDefaultWidth : kMinWidth, h, 1.0f);
        begin (sampleEvent());
        clickNote (4);
        const auto p = problemsNow();
        check ("the inspector at height " + String (h) + ": nothing overlaps or is cut", p.isEmpty(), (insp.isDense() ? "dense" : "normal") + String (" ") + p[0]);
        png ("inspector_" + String (h));
    }
    applySize (kDefaultWidth, kDefaultHeight, 1.0f);
    refresh();
    line.clock = [] { return Time::getMillisecondCounterHiRes(); };
    model.playKnown = false;
    line.update();
}

//==============================================================================
// what the window writes and draws, measured in its pictures: the height of every text, its contrast against what is really
// behind it, texts over each other, under something or cut off, and the lines and bars that carry a value

/** One piece of text as it was drawn: its letters, height and colour, and where its ink is in the picture. */
struct DrawnText
{
    String text;
    float height = 0.0f;                // as uiFont (height) counts it, at a UI scale of 100 %
    bool bold = false, squeezed = false;
    Colour colour;
    Path ink;
    Rectangle<float> box;               // of the ink
    Rectangle<int> clip;                // what the component lets through there
    float contrast = 21.0f;             // against what is behind it (the worst twentieth of its pixels)
    float covered = 0.0f;               // the share of its pixels that something drawn later hides
};

/** The size of a text's letters in em px, what a text program calls its size: the height of the line they stand on is 1.33 times that in
    the font of Windows and 1.2 times in that of a Mac. */
static float emOf (const DrawnText&);

/** The pixel a point lies in (the nearest whole numbers are another one for half of all points: below the lower edge of a part, too). */
static Point<int> pixelAt (Point<float> p) { return { (int) std::floor (p.x), (int) std::floor (p.y) }; }

/** Draws into an image as every window without a graphics card does, and writes down each text; 'withText' false leaves the texts
    out: what is behind them. */
class TextRecorder : public LowLevelGraphicsSoftwareRenderer
{
public:
    TextRecorder (const Image& im, float uiScale, bool drawTexts)
        : LowLevelGraphicsSoftwareRenderer (im), scale (uiScale), withText (drawTexts) { states.emplace_back(); }

    void saveState() override       { states.push_back (states.back()); LowLevelGraphicsSoftwareRenderer::saveState(); }
    void restoreState() override    { if (states.size() > 1) states.pop_back(); LowLevelGraphicsSoftwareRenderer::restoreState(); }
    void setOrigin (Point<int> o) override
    {
        states.back().transform = AffineTransform::translation (o).followedBy (states.back().transform);
        LowLevelGraphicsSoftwareRenderer::setOrigin (o);
    }
    void addTransform (const AffineTransform& t) override
    {
        states.back().transform = t.followedBy (states.back().transform);
        LowLevelGraphicsSoftwareRenderer::addTransform (t);
    }
    void setFill (const FillType& f) override   { states.back().colour = f.colour; LowLevelGraphicsSoftwareRenderer::setFill (f); }
    void setOpacity (float o) override          { states.back().opacity = o; LowLevelGraphicsSoftwareRenderer::setOpacity (o); }
    void drawGlyphs (Span<const uint16_t> glyphs, Span<const Point<float>> positions, const AffineTransform& t) override
    {
        const auto font = getFont();
        const auto face = font.getTypefacePtr();
        const auto toPicture = t.followedBy (states.back().transform);
        const auto local = getClipBounds();
        const auto clip = local.toFloat().transformedBy (states.back().transform).getSmallestIntegerContainer();
        const float points = font.getHeightInPoints();
        DrawnText run;
        float lineY = 0.0f;
        auto finish = [&]
        {
            if (run.text.trim().isNotEmpty())
            {
                run.text = run.text.trim();
                run.box = run.ink.getBounds();
                run.height = font.getHeight() * std::sqrt (std::abs (toPicture.getDeterminant())) / scale;
                run.bold = font.isBold();
                run.squeezed = font.getHorizontalScale() < 0.999f;
                run.colour = states.back().colour.withMultipliedAlpha (states.back().opacity);
                run.clip = clip;
                texts.push_back (run);
            }
            run = {};
        };
        for (size_t i = 0; i < glyphs.size(); ++i)
        {
            if (i > 0 && std::abs (positions[i].y - lineY) > 1.0f)
                finish();                                                               // (the next line)
            lineY = positions[i].y;
            Path outline;
            face->getOutlineForGlyph (glyphs[i], outline);
            // (the renderer puts a line of letters on whole pixels: half a pixel beside them a thin stroke is another colour)
            const float baseline = positions[i].transformedBy (toPicture).y;
            run.ink.addPath (outline, AffineTransform::scale (points * font.getHorizontalScale(), points).translated (positions[i]).followedBy (toPicture)
                                          .translated (0.0f, (float) roundToInt (baseline) - baseline));
            run.text += letter (*face, glyphs[i]);
        }
        finish();
        if (withText)
            LowLevelGraphicsSoftwareRenderer::drawGlyphs (glyphs, positions, t);
    }

    std::vector<DrawnText> texts;

private:
    static String letter (const Typeface& face, uint16_t glyph)
    {
        static std::map<const Typeface*, std::map<uint32_t, juce_wchar>> known;
        auto& letters = known[&face];
        if (letters.empty())
            for (const auto& [from, to] : { std::pair<int, int> { 0x20, 0x17f }, { 0x2010, 0x2300 }, { 0x25a0, 0x2670 }, { 0xac00, 0xd7a3 } })
                for (int c = from; c <= to; ++c)
                    if (const auto g = face.getNominalGlyphForCodepoint ((juce_wchar) c))
                        letters.emplace (*g, (juce_wchar) c);
        const auto it = letters.find (glyph);
        return it == letters.end() ? String ("?") : String::charToString (it->second);
    }

    struct State { AffineTransform transform; Colour colour { Colours::black }; float opacity = 1.0f; };
    std::vector<State> states;
    const float scale;
    const bool withText;
};

/** A component's picture, once as it is and once without its texts, and the texts. */
struct Reading
{
    Image picture, behind;
    std::vector<DrawnText> texts;

    /** The texts whose middle is in 'c' (a part of 'frame'). */
    std::vector<const DrawnText*> in (const Component& frame, const Component& c) const
    {
        const auto area = frame.getLocalArea (&c, c.getLocalBounds()).toFloat();
        std::vector<const DrawnText*> out;
        for (const auto& t : texts)
            if (area.contains (t.box.getCentre()))
                out.push_back (&t);
        return out;
    }
};

static Reading readTexts (Component& frame, float uiScale)
{
    Reading out;
    auto render = [&] (Image& im, bool withText)
    {
        im = Image (Image::ARGB, frame.getWidth(), frame.getHeight(), true, SoftwareImageType());
        TextRecorder recorder (im, uiScale, withText);
        {
            Graphics g (recorder);
            frame.paintEntireComponent (g, true);
        }
        return std::move (recorder.texts);
    };
    out.texts = render (out.picture, true);
    render (out.behind, false);
    const Image::BitmapData with (out.picture, Image::BitmapData::readOnly), without (out.behind, Image::BitmapData::readOnly);
    for (auto& t : out.texts)
    {
        // the letters' own pixels
        const auto area = t.box.getSmallestIntegerContainer().getIntersection (out.picture.getBounds()).getIntersection (t.clip);
        if (area.isEmpty())
            continue;
        Image mask (Image::SingleChannel, area.getWidth(), area.getHeight(), true, SoftwareImageType());
        {
            Graphics g (mask);
            g.setColour (Colours::white);
            g.fillPath (t.ink, AffineTransform::translation (-area.getPosition().toFloat()));
        }
        const Image::BitmapData m (mask, Image::BitmapData::readOnly);
        std::vector<float> ratios;
        int solid = 0, hidden = 0;
        for (int y = 0; y < area.getHeight(); ++y)
            for (int x = 0; x < area.getWidth(); ++x)
            {
                const int cover = *m.getPixelPointer (x, y);
                if (cover < 90)
                    continue;
                const auto b = without.getPixelColour (area.getX() + x, area.getY() + y);
                const auto ideal = b.overlaidWith (t.colour);
                ratios.push_back (contrast (ideal, b));
                if (cover > 215)
                {
                    // hidden: the letter's colour is nowhere next to where the letter is
                    bool there = false;
                    for (int dy = -1; dy <= 1 && ! there; ++dy)
                        for (int dx = -1; dx <= 1 && ! there; ++dx)
                            if (const Point<int> q (area.getX() + x + dx, area.getY() + y + dy); out.picture.getBounds().contains (q))
                            {
                                const auto real = with.getPixelColour (q.x, q.y);
                                auto near = [] (uint8 u, uint8 v) { return std::abs ((int) u - (int) v) <= 80; };
                                there = near (real.getRed(), ideal.getRed()) && near (real.getGreen(), ideal.getGreen()) && near (real.getBlue(), ideal.getBlue());
                            }
                    ++solid;
                    hidden += there ? 0 : 1;
                }
            }
        if (! ratios.empty())
        {
            const auto worst = ratios.begin() + (std::ptrdiff_t) (ratios.size() / 20);
            std::nth_element (ratios.begin(), worst, ratios.end());
            t.contrast = *worst;
        }
        t.covered = solid > 0 ? (float) hidden / (float) solid : 0.0f;
    }
    return out;
}

/** The pixels of 'area' that have this colour (as good as exactly). */
static int pixelsOf (const Image& im, Rectangle<int> area, Colour c)
{
    int n = 0;
    area = area.getIntersection (im.getBounds());
    const Image::BitmapData d (im, Image::BitmapData::readOnly);
    for (int y = area.getY(); y < area.getBottom(); ++y)
        for (int x = area.getX(); x < area.getRight(); ++x)
        {
            const auto p = d.getPixelColour (x, y);
            n += std::abs ((int) p.getRed() - (int) c.getRed()) <= 3 && std::abs ((int) p.getGreen() - (int) c.getGreen()) <= 3
                     && std::abs ((int) p.getBlue() - (int) c.getBlue()) <= 3 ? 1 : 0;
        }
    return n;
}

/** The width of a level line of colour 'c' in the picture's column x, between two rows: how much of the way from the background
    (the first row's colour) to 'c' its pixels are, added up. */
static float lineWidth (const Image& im, int x, int y0, int y1, Colour c)
{
    const auto from = im.getPixelAt (x, y0);
    auto dist = [] (Colour a, Colour b)
    {
        return std::abs (a.getFloatRed() - b.getFloatRed()) + std::abs (a.getFloatGreen() - b.getFloatGreen()) + std::abs (a.getFloatBlue() - b.getFloatBlue());
    };
    float w = 0.0f;
    for (int y = y0; y < y1; ++y)
        w += jlimit (0.0f, 1.0f, dist (im.getPixelAt (x, y), from) / jmax (0.01f, dist (c, from)));
    return w;
}

static void marksTests (const String& prefix, Component& frame, MainView& view, FakeModel& model,
                        const std::function<void (int, int, float)>& applySize, const std::function<void()>& settle, const CheckFn& checkFn)
{
    say ("sizes, contrast and room of everything that is written and drawn");
    ignoreUnused (prefix);
    auto check = [&] (const String& what, bool ok, const String& detail = {}) { checkFn (what, ok, detail); };
    SharedResourcePointer<ThemeManager> theme;
    auto refresh = [&] { view.setState (model.state); settle(); };
    auto& panel = view.getNotePanel();

    // every scene: the curves or the note editor, something heard that is not the result, and all that only the full view shows
    // changed (the longest texts of the header)
    struct Scene { const char* name; bool editor, busy, readOnly; };
    const Scene scenes[] = { { "curves", false, false, false }, { "notes", true, false, false }, { "curves, original heard", false, true, false },
                             { "notes, original heard", true, true, false }, { "notes, read only", true, false, true } };
    auto set = [&] (const Scene& sc)
    {
        model.stopEditing();
        model.state = sampleState();
        model.state.features = feature::all;
        if (sc.editor)
        {
            auto e = sampleEvent();
            e.mode = sc.readOnly ? EditMode::readOnly : EditMode::editable;
            model.startEditing (e);
        }
        auto& p = model.state.params;
        p.timingAmount = 0.8;
        p.pitchAmount = 0.7;
        p.levelAmount = 0.5;
        if (sc.busy)
        {
            p.detail = 0.3;
            p.octave = OctaveMode::keep;
            p.transpose = -12;
            p.fineCents = 35.0;
            p.maxShiftMs = 400.0;
            p.timingTolMs = 40.0;
            p.pitchTolCents = 30.0;
            p.flexibility = Flexibility::wide;
            p.protect = false;
            p.matchMode = MatchMode::unisonOnly;
            model.state.compare = true;
            model.state.compareMode = 0;
            model.state.canSeek = true;                     // (the play button in the header, too)
        }
        view.setNoteEditorOpen (sc.editor);
        refresh();
        if (sc.editor)
        {
            panel.canvas.fitEvent();
            panel.canvas.setSelection ({ 4 });
            settle();
        }
    };

    // ---------------------------------------------------------------- sizes and contrast at 100 %
    for (auto themeId : { ThemeId::Sakura, ThemeId::Dark })
        for (auto mode : { ViewMode::simple, ViewMode::full })
        {
            theme->setTheme (themeId);
            theme->setView (mode);
            const bool simple = mode == ViewMode::simple;
            const String where = String (themeName (themeId)) + ", " + (simple ? ko (u8"간단히") : ko (u8"전체"));
            float smallest = 1000.0f, lowest = 100.0f, lowestOff = 100.0f;
            String smallestText, lowestText, lowestOffText;
            int texts = 0, off = 0;
            StringArray wrong;
            for (const auto& sc : scenes)
            {
                applySize (kDefaultWidth, kDefaultHeight, 1.0f);
                set (sc);
                (void) readTexts (frame, 1.0f);                             // (a part may take its colours when it is painted first)
                const auto r = readTexts (frame, 1.0f);
                for (const auto& t : r.texts)
                {
                    ++texts;
                    if (emOf (t) < smallest) { smallest = emOf (t); smallestText = t.text; }
                    const auto* c = view.getComponentAt (pixelAt (t.box.getCentre()));
                    const bool isOff = c != nullptr && ! c->isEnabled();
                    off += isOff ? 1 : 0;
                    auto& low = isOff ? lowestOff : lowest;
                    if (t.contrast < low) { low = t.contrast; (isOff ? lowestOffText : lowestText) = t.text; }
                    if (t.contrast < (isOff ? 3.0f : 4.5f))
                        wrong.addIfNotAlreadyThere ("\"" + t.text + "\" " + String (t.contrast, 2) + " : 1");
                }
                // which text is what (em px)
                auto atLeast = [&] (Component& c, const String& what, float em, bool bold)
                {
                    const auto found = r.in (frame, c);
                    if (found.empty())
                        wrong.addIfNotAlreadyThere (what + ": no text");
                    for (const auto* t : found)
                        if (emOf (*t) < em - 0.05f || (bold && ! t->bold))
                            wrong.addIfNotAlreadyThere (what + " \"" + t->text + "\" " + String (emOf (*t), 1) + (t->bold ? " bold" : ""));
                };
                auto value = [] (Knob& k) -> Component&
                {
                    for (auto* c : k.slider.getChildren())
                        if (dynamic_cast<Label*> (c) != nullptr)
                            return *c;
                    return k.slider;
                };
                const float name = simple ? 18.0f : 14.0f, number = simple ? 20.0f : 14.0f;
                for (auto* k : { &view.timingKnob, &view.pitchKnob, &view.levelKnob, &view.detailKnob, &view.transposeKnob, &view.fineKnob,
                                 &view.maxShiftKnob, &view.timingTolKnob, &view.pitchTolKnob })
                {
                    if (! k->isVisible())
                        continue;
                    atLeast (k->label, "name", name, simple);
                    atLeast (value (*k), "value", number, simple);
                    if (simple)
                        atLeast (k->caption, "caption", 15.0f, false);
                }
                atLeast (view.linkButton, "name", name, simple);
                atLeast (view.hintLabel, "hint bar", 15.0f, false);
                atLeast (view.viewSwitch.simpleButton, "switch", 14.0f, simple);
                atLeast (view.viewSwitch.fullButton, "switch", 14.0f, simple);
                if (simple)
                {
                    atLeast (view.editButton, "name", name, true);
                    atLeast (view.linkCaption, "caption", 15.0f, false);
                    atLeast (view.editCaption, "caption", 15.0f, false);
                    if (sc.busy)
                        atLeast (view.listenButton, "what is heard", 14.0f, true);
                    if (sc.editor)
                        for (auto* b : { panel.toolButtons[(int) EditTool::select], panel.toolButtons[(int) EditTool::pitch],
                                         panel.toolButtons[(int) EditTool::time], panel.toolButtons[(int) EditTool::split], &panel.toolMoreButton })
                            atLeast (*b, "tool", name, true);
                }
                if (sc.editor)
                    atLeast (panel.canvas, "axis", simple ? 13.0f : 12.5f, false);
            }
            check (where + ": every text is large enough (names, values, captions, axis numbers, hint bar; em px) and stands out from what is behind it "
                           "(4.5 : 1, switched off 3 : 1)",
                   wrong.isEmpty() && texts > 150 && smallest >= (simple ? 13.0f : 12.5f) - 0.05f && off > 0, wrong.joinIntoString (", ").substring (0, 900));
            say ("      MEASURED " + where + ": " + String (texts) + " texts, smallest " + String (smallest, 1) + " em px (\"" + smallestText + "\"), lowest contrast "
                 + String (lowest, 2) + " : 1 (\"" + lowestText + "\"), switched off " + String (lowestOff, 2) + " : 1 (\"" + lowestOffText + "\", " + String (off) + " texts)");
        }

    // ---------------------------------------------------------------- the theme changed while the window is open
    {
        StringArray wrong;
        int texts = 0;
        for (auto from : { ThemeId::Sakura, ThemeId::Dark })
            for (auto mode : { ViewMode::simple, ViewMode::full })
                for (const auto& sc : scenes)
                    for (bool chosen : { true, false })
                    {
                        if (! sc.editor && ! chosen)
                            continue;
                        theme->setTheme (from);
                        theme->setView (mode);
                        set (sc);                                           // (with a chosen note: everything has the first theme's colours)
                        if (! chosen)
                            panel.canvas.setSelection ({});
                        settle();
                        theme->setTheme (from == ThemeId::Sakura ? ThemeId::Dark : ThemeId::Sakura);
                        settle();
                        (void) readTexts (frame, 1.0f);
                        for (const auto& t : readTexts (frame, 1.0f).texts)
                        {
                            ++texts;
                            const auto* c = view.getComponentAt (pixelAt (t.box.getCentre()));
                            if (t.contrast < (c != nullptr && ! c->isEnabled() ? 3.0f : 4.5f))
                                wrong.addIfNotAlreadyThere ("\"" + t.text + "\" " + String (t.contrast, 2) + " : 1 after " + String (themeName (from)));
                        }
                    }
        check ("another theme while the window is open: every text takes its colours, with and without a chosen note", wrong.isEmpty() && texts > 1000,
               String (texts) + " texts" + (wrong.isEmpty() ? String() : ": " + wrong.joinIntoString (", ").substring (0, 700)));
    }

    // ---------------------------------------------------------------- lines, arcs and bars that carry a value
    for (auto themeId : { ThemeId::Sakura, ThemeId::Dark })
    {
        theme->setTheme (themeId);
        const auto& p = pal();
        StringArray wrong, measured;
        auto need = [&] (const String& what, Colour c, Colour behind, int pixels, int atLeast)
        {
            const float r = contrast (behind.overlaidWith (c), behind);
            measured.add (what + " " + String (r, 2));
            if (r < 3.0f || pixels < atLeast)
                wrong.add (what + " " + String (r, 2) + " : 1, " + String (pixels) + " px");
        };
        // three level curves on their own pitches, so that their width can be read off
        auto level = std::make_shared<Curves>();
        level->step = 0.01;
        const size_t n = 400;
        level->reference.assign (n, 6000.0f);
        level->target.assign (n, 6200.0f);
        level->corrected.assign (n, 6400.0f);
        level->displacement.assign (n, 0.10f);
        level->applied.assign (n, -0.10f);
        level->confidence.assign (n, 1.0f);
        for (auto mode : { ViewMode::simple, ViewMode::full })
        {
            theme->setView (mode);
            const String tag = mode == ViewMode::simple ? "" : " (full)";
            applySize (kDefaultWidth, kDefaultHeight, 1.0f);
            set (scenes[0]);
            model.state.curves = level;
            refresh();
            (void) snapshot (frame);
            auto r = readTexts (frame, 1.0f);
            const auto area = frame.getLocalArea (&view.curveView, view.curveView.getLocalBounds()).reduced (4);
            const int x = area.getCentreX();
            struct Line { const char* name; Colour colour; };
            for (const auto& l : { Line { "reference", p.reference }, Line { "original", p.target }, Line { "corrected", p.corrected } })
            {
                // its row: where the column has the colour
                int at = -1;
                const auto upper = area.withTrimmedBottom (area.getHeight() / 4);
                for (int y = upper.getY(); y < upper.getBottom() && at < 0; ++y)
                    if (pixelsOf (r.picture, { x, y, 1, 1 }, l.colour) == 1)
                        at = y;
                const float w = at < 0 ? 0.0f : lineWidth (r.picture, x, at - 5, at + 6, l.colour);
                measured.add (String (l.name) + " " + String (w, 1) + " px");
                if (w < 1.95f)
                    wrong.add (String (l.name) + tag + " is " + String (w, 2) + " px wide");
                need (String (l.name) + tag, l.colour, at < 0 ? l.colour : r.picture.getPixelAt (x, at - 5), at < 0 ? 0 : pixelsOf (r.picture, area, l.colour), 200);
            }
            // the timing strip: its two lines on its darkest shade
            const auto strip = area.withTop (area.getBottom() - area.getHeight() / 5);
            for (const auto& l : { Line { "strip, asked", p.textDim }, Line { "strip, moved", p.corrected } })
            {
                int at = -1;
                for (int y = strip.getY(); y < strip.getBottom() && at < 0; ++y)
                    if (pixelsOf (r.picture, { x, y, 1, 1 }, l.colour) == 1)
                        at = y;
                const float w = at < 0 ? 0.0f : lineWidth (r.picture, x, at - 3, at + 5, l.colour);
                if (w < 1.95f)
                    wrong.add (String (l.name) + tag + " is " + String (w, 2) + " px wide");
                need (String (l.name) + tag, l.colour, at < 0 ? l.colour : r.picture.getPixelAt (x, at - 3), at < 0 ? 0 : pixelsOf (r.picture, strip, l.colour), 200);
            }
            // a knob: the value's arc in its well, the needle on the knob, and the arc against the panel around it
            for (auto* k : { &view.timingKnob, &view.levelKnob })
            {
                const auto dial = frame.getLocalArea (&k->slider, k->isLarge() ? k->slider.dial : k->slider.getLocalBounds().withTrimmedBottom (20));
                const auto face = dial.withSizeKeepingCentre (dial.getHeight() / 2, dial.getHeight() / 2);
                need ("arc in its well" + tag, p.accent, p.well, jmin (pixelsOf (r.picture, dial, p.accent), pixelsOf (r.picture, dial, p.well)), 40);
                need ("arc on the panel" + tag, p.accent, r.picture.getPixelAt (dial.getX() - 1, dial.getY()), pixelsOf (r.picture, dial, p.accent), 40);
                need ("needle" + tag, p.text, p.button, pixelsOf (r.picture, face, p.text), 12);
            }
            // a track's bars: the line where the value is, against the filled side and the empty one; the progress in its well
            auto* row = view.trackList.rows[1];
            model.state.tracks[1].mix.pitch = 0.5;
            refresh();
            r = readTexts (frame, 1.0f);
            const auto bar = frame.getLocalArea (&row->pitchMix, row->pitchMix.getLocalBounds());
            const int mid = bar.getX() + bar.getWidth() / 2;
            need ("bar's line, filled side" + tag, p.accent, r.picture.getPixelAt (mid - 8, bar.getY() + 3), pixelsOf (r.picture, bar, p.accent), 20);
            need ("bar's line, empty side" + tag, p.accent, r.picture.getPixelAt (mid + 8, bar.getY() + 3), pixelsOf (r.picture, bar, p.accent), 20);
            auto done = frame.getLocalArea (row, row->getLocalBounds());
            const auto busy = frame.getLocalArea (view.trackList.rows[2], view.trackList.rows[2]->getLocalBounds());
            need ("progress, done" + tag, p.ok, p.well, pixelsOf (r.picture, done.removeFromBottom (8), p.ok), 100);
            need ("progress, running" + tag, p.busy, p.well, jmin (pixelsOf (r.picture, busy.withTop (busy.getBottom() - 8), p.busy), pixelsOf (r.picture, busy.withTop (busy.getBottom() - 8), p.well)), 60);
        }
        // the note view: the curves and the notes' outlines on both kinds of lane; a host's pale track colour, too
        for (const auto trackColour : { Colour (0xffe0457b), Colour (0xfff7e27a), Colour (0xff20242c) })
        {
            theme->setView (ViewMode::simple);
            set (scenes[1]);
            model.state.tracks[1].colour = trackColour;
            refresh();
            panel.canvas.setSelection ({});
            (void) snapshot (frame);
            const auto r = readTexts (frame, 1.0f);
            const auto area = frame.getLocalArea (&panel.canvas, panel.canvas.getLocalBounds()).reduced (50, 30);
            const auto outline = withContrast (trackColour, p.panel, 3.6f);
            for (const auto lane : { p.panel, p.panel.overlaidWith (p.grid.withAlpha (p.light ? 0.55f : 0.45f)) })
            {
                need ("note's outline", outline, lane, pixelsOf (r.picture, area, outline), 100);
                need ("note view, reference", p.reference, lane, pixelsOf (r.picture, area, p.reference), 100);
                need ("note view, original", p.target, lane, pixelsOf (r.picture, area, p.target), 100);
                need ("note view, corrected", p.corrected, lane, pixelsOf (r.picture, area, p.corrected), 100);
            }
        }
        check (String (themeName (themeId)) + ": curves of 2 px and more; curves, arcs, needles and bars at least 3 : 1 to what they lie on",
               wrong.isEmpty(), wrong.joinIntoString (", ").substring (0, 900));
        say ("      MEASURED " + String (themeName (themeId)) + ": " + measured.joinIntoString (", "));
    }

    // ---------------------------------------------------------------- nothing over each other, under something or cut off
    theme->setTheme (ThemeId::Sakura);
    for (auto mode : { ViewMode::simple, ViewMode::full })
    {
        theme->setView (mode);
        StringArray wrong;
        int texts = 0, pictures = 0;
        for (const auto& sc : scenes)
            for (auto [w, h] : { std::pair<int, int> { kMinWidth, kMinHeight }, { 1902, 402 }, { kMinWidth, 620 }, { kDefaultWidth, kDefaultHeight }, { 1600, 1000 } })
                for (float scale : kScales)
                {
                    if (scale != 1.0f && (w == 1600 || w == 1902))
                        continue;
                    applySize (w, h, scale);
                    set (sc);
                    const auto r = readTexts (frame, scale);
                    ++pictures;
                    const auto at = " (" + String (sc.name) + ", " + String (w) + "x" + String (h) + " at " + String (roundToInt (scale * 100.0f)) + " %)";
                    std::vector<const DrawnText*> looked;
                    const auto list = frame.getLocalArea (&view.trackList.viewport, view.trackList.viewport.getLocalBounds()).toFloat();
                    for (const auto& t : r.texts)
                    {
                        // (a row that is half scrolled out of the list ends there; a name the user gave may end in "...")
                        auto* c = view.getComponentAt (pixelAt (t.box.getCentre() / scale));
                        const TrackRow* row = nullptr;
                        bool scrolled = false;
                        for (const auto* k : view.trackList.rows)
                            if (const auto area = frame.getLocalArea (k, k->getLocalBounds()).toFloat(); area.expanded (1.0f).contains (t.box.getCentre()))
                            {
                                if (! t.clip.toFloat().intersects (area))
                                    continue;                                           // (another part, where the list goes on below)
                                row = k;
                                scrolled = ! list.expanded (1.0f).contains (area);
                            }
                        if (scrolled)
                            continue;
                        ++texts;
                        looked.push_back (&t);
                        if (! t.clip.toFloat().expanded (0.75f).contains (t.box))
                            wrong.addIfNotAlreadyThere ("\"" + t.text + "\" cut off" + at);
                        if (t.squeezed)
                            wrong.addIfNotAlreadyThere ("\"" + t.text + "\" squeezed" + at);
                        if (t.covered > 0.1f && (scale == 1.0f || scale == 2.0f))      // (between the pixels thin letters do not have their full colour)
                            wrong.addIfNotAlreadyThere ("\"" + t.text + "\" under something" + at);
                        if ((t.text.endsWith ("...") || t.text.endsWith (ko (u8"…"))) && ! (c != nullptr && (bool) c->getProperties().getWithDefault ("userText", false)) && row == nullptr)
                            wrong.addIfNotAlreadyThere ("\"" + t.text + "\" shortened" + at);
                    }
                    for (size_t i = 0; i < looked.size(); ++i)
                        for (size_t j = i + 1; j < looked.size(); ++j)
                            if (const auto x = looked[i]->box.getIntersection (looked[j]->box); x.getWidth() > 0.75f && x.getHeight() > 0.75f)
                                wrong.addIfNotAlreadyThere ("\"" + looked[i]->text + "\" over \"" + looked[j]->text + "\"" + at);
                }
        check (String (mode == ViewMode::simple ? "Simple" : "Full") + ": no text over another, under something, cut off, squeezed or shortened, at every UI scale and window size",
               wrong.isEmpty() && texts > 1500, String (texts) + " texts in " + String (pictures) + " pictures" + (wrong.isEmpty() ? String() : ": " + wrong.joinIntoString (", ").substring (0, 900)));
    }
    model.stopEditing();
    model.state = sampleState();
    theme->setView (ViewMode::full);
    applySize (kDefaultWidth, kDefaultHeight, 1.0f);
    refresh();
}

//==============================================================================

/** The note editor's letters and marks (window plan D1), measured on its pictures in em px: the size a text program gives its letters (JUCE's
    font height is that of a line, a third more). Simple: tools 18 bold, the chosen note and the value beside a drag 20 bold, messages 15,
    everything else 13. Full: names, values, buttons and messages 14, everything else 12.5. No text over another, under something or cut
    off, in any window, in any panel of a host, at any UI scale, nor with letters 12 % wider. Marks that say something: 3 : 1. */
static void noteEditorLetterTests (const String& prefix, Component& frame, MainView& view, FakeModel& model,
                                   const std::function<void (int, int, float)>& applySize, const std::function<void()>& settle,
                                   const CheckFn& checkFn)
{
    say ("the note editor's letters and marks");
    auto check = [&] (const String& what, bool ok, const String& detail = {}) { checkFn (what, ok, detail); };
    SharedResourcePointer<ThemeManager> theme;

    // everything the editor can show; in this window or in another one of the same model
    enum Scene { noteChosen, secondPage, nothingChosen, orphaned, readOnly, noReference, pitchDrag, timeDrag, correctPitch, keyPanel, customKey, noNotes,
                 analysing, wholeTrack, manyEvents, numScenes };
    const char* const sceneNames[] = { "a note chosen", "its second page", "nothing chosen", "orphans", "read only", "no reference", "a pitch drag",
                                       "a time drag", "correct pitch", "key", "own key", "no notes", "analysing", "the track", "300 events" };
    auto make = [&] (MainView& v, int scene)
    {
        auto& panel = v.getNotePanel();
        auto& canvas = panel.canvas;
        canvas.cancelGesture();
        if (panel.macroPanel.isVisible())
            panel.macroPanel.close (false);
        if (panel.scaleChooser.isVisible())
            panel.scaleChooser.close (false);
        panel.setTrackView (false);
        panel.setInspectorShown (true);
        model.decorate = nullptr;
        model.state = sampleState();
        model.state.features = feature::all;
        auto e = scene == secondPage ? p2Event() : sampleEvent();
        e.count = scene == manyEvents ? 300 : 3;
        e.index = scene == manyEvents ? 119 : 1;
        e.scale.type = EditScale::Type::naturalMinor;
        e.scale.key = 10;                                       // (a long name on its button)
        if (scene == orphaned)
            e.orphans = { { 1.02, 1.30, 7071.0f, prop::centre }, { 2.40, 2.66, 7380.0f, prop::onsetOut | prop::endOut } };
        if (scene == readOnly)
            e.mode = EditMode::readOnly;
        e.noReference = scene == noReference;
        if (scene == noNotes || scene == analysing)
        {
            e.rec.clear();
            e.pins.clear();
        }
        if (scene == analysing)
        {
            e.mode = EditMode::analysing;
            e.ghosts.clear();
        }
        std::vector<FakeEvent> others;
        if (scene == wholeTrack)
            others = { otherEvent (21, 0, 5.0, 5.0, -200.0, 6), otherEvent (22, 2, 19.5, 5.0, 100.0, 6) };
        model.startEditing (e, others);
        v.setNoteEditorOpen (true);
        v.setState (model.state);
        settle();
        panel.inspector.setPage (scene == secondPage ? 1 : 0);
        panel.inspectorPage.setSelected (panel.inspector.getPage());
        if (scene == wholeTrack)
        {
            panel.setTrackView (true);
            v.setState (model.state);
        }
        canvas.setTool (scene == pitchDrag ? EditTool::pitch : scene == timeDrag ? EditTool::time : EditTool::select);
        canvas.fitEvent();
        canvas.setSelection (e.rec.empty() || scene == nothingChosen ? std::vector<int>() : std::vector<int> { scene == secondPage ? 1 : 4 });
        v.setState (model.state);
        settle();
        if (scene == pitchDrag || scene == timeDrag)
        {
            const auto from = canvas.noteBox (4).getCentre(),
                       by = scene == pitchDrag ? Point<float> (0.0f, -2.2f * canvas.laneHeight()) : Point<float> (18.0f, 0.0f);
            canvas.beginGesture (from, {});
            for (int i = 1; i <= 4; ++i)
                canvas.dragGesture (from + by * (0.25f * (float) i), {});
            v.setState (model.state);
        }
        if (scene == correctPitch)
            panel.openPitchMacro();
        if (scene == keyPanel || scene == customKey)
        {
            panel.openScaleChooser();
            panel.scaleChooser.suggestButton.onClick();
            v.setState (model.state);
            if (scene == customKey)
            {
                EditScale own;
                own.type = EditScale::Type::custom;
                own.key = 10;
                panel.scaleChooser.setScale (own);
            }
        }
        settle();
    };
    // the panel over the notes, where one is open: what lies under it is out of reach (and in its shade)
    auto over = [] (NoteEditorPanel& panel) -> Component*
    {
        return panel.macroPanel.isVisible() ? (Component*) &panel.macroPanel : panel.scaleChooser.isVisible() ? (Component*) &panel.scaleChooser : nullptr;
    };
    /** The texts of the panel over the notes, or all of the editor's (those under the panel are painted, too). */
    auto textsOf = [&] (NoteEditorPanel& panel, const Reading& r)
    {
        auto* top = over (panel);
        if (top == nullptr)
            return r.in (frame, panel);
        Array<Component*> parts;
        collect (*top, parts);
        std::vector<const DrawnText*> out;
        for (const auto* t : r.in (frame, *top))
            for (auto* c : parts)
            {
                auto* l = dynamic_cast<Label*> (c);
                auto* b = dynamic_cast<TextButton*> (c);
                const auto text = l != nullptr ? l->getText() : b != nullptr ? b->getButtonText() : String();
                if (c->isVisible() && text.isNotEmpty() && text.removeCharacters (" ") == t->text.removeCharacters (" ")
                    && frame.getLocalArea (c, c->getLocalBounds()).toFloat().contains (t->box.getCentre()))
                {
                    out.push_back (t);
                    break;
                }
            }
        return out;
    };
    auto problemsOf = [] (NoteEditorPanel& panel, int& texts)
    {
        auto p = layoutProblems (panel, panel.layoutParts(), texts);
        p.addArray (canvasTextProblems (panel.canvas));
        return p;
    };
    /** Whose a text is: what is asked of it. */
    struct Asked { const char* kind; float em; bool bold; };
    auto askedOf = [&] (NoteEditorPanel& panel, const DrawnText& t, bool simple) -> Asked
    {
        const auto at = t.box.getCentre();
        auto in = [&] (const Component& c)
        {
            for (auto* k = &c; k != &panel; k = k->getParentComponent())
                if (! k->isVisible())
                    return false;
            return frame.getLocalArea (&c, c.getLocalBounds()).toFloat().contains (at);
        };
        if (over (panel) != nullptr)
        {
            if (! simple)
                return { "the panels over the notes", 14.0f, false };
            auto &m = panel.macroPanel;
            if (in (m.countLabel) || in (panel.scaleChooser.suggestionLabel))
                return { "messages", 15.0f, false };
            return in (m.centreValue) || in (m.driftValue) ? Asked { "the panels' values", 20.0f, true } : Asked { "the panels' names", 18.0f, true };
        }
        if (in (panel.canvas))
        {
            const auto plot = frame.getLocalArea (&panel.canvas, panel.canvas.plotArea().toNearestInt()).toFloat();
            if (! plot.contains (at))
                return { "scales", simple ? 13.0f : 12.5f, false };
            return t.bold ? Asked { "the value beside a drag", simple ? 20.0f : 14.0f, true } : Asked { "messages", simple ? 15.0f : 14.0f, false };
        }
        if (in (panel.pitchBox))
            return { "the chosen note", simple ? 20.0f : 14.0f, true };
        if (in (panel.eventLabel) || in (panel.bannerLabel))
            return { "messages", simple ? 15.0f : 14.0f, false };
        if (in (panel.inspector))
        {
            auto& i = panel.inspector;
            for (const auto* l : { &i.originalLabel, &i.autoLabel, &i.gatedNote, &i.transitionReach, &i.attackReach })
                if (in (*l))
                    return { "remarks", 12.5f, false };
            return { "the inspector", 14.0f, false };
        }
        return { "buttons", simple ? 18.0f : 14.0f, true };
    };

    //------------------------------------------------------------------ sizes and contrast at 100 %
    for (auto themeId : { ThemeId::Sakura, ThemeId::Dark })
        for (auto mode : { ViewMode::simple, ViewMode::full })
        {
            theme->setTheme (themeId);
            theme->setView (mode);
            const bool simple = mode == ViewMode::simple;
            struct Least { float em = 1000.0f, contrast = 100.0f; String text, faint; };
            std::map<String, Least> least;
            StringArray small, faint;
            int texts = 0;
            for (auto [w, h] : { std::pair<int, int> { kDefaultWidth, kDefaultHeight }, { kMinWidth, kMinHeight }, { kMinWidth, 440 }, { 1902, 402 }, { 1600, 1000 } })
                for (int scene = 0; scene < numScenes; ++scene)
                {
                    applySize (w, h, 1.0f);
                    make (view, scene);
                    auto& panel = view.getNotePanel();
                    (void) readTexts (frame, 1.0f);                     // (a part may take its colours when it is painted first)
                    const auto r = readTexts (frame, 1.0f);
                    for (const auto* t : textsOf (panel, r))
                    {
                        const auto a = askedOf (panel, *t, simple);
                        const auto where = " (" + String (sceneNames[scene]) + ", " + String (w) + "x" + String (h) + ")";
                        const float em = emOf (*t);
                        auto& l = least[a.kind];
                        ++texts;
                        if (em < l.em) { l.em = em; l.text = t->text; }
                        if (em < a.em - 0.05f || (a.bold && ! t->bold))
                            small.addIfNotAlreadyThere (String (a.kind) + " \"" + t->text + "\" " + String (em, 1) + (a.bold && ! t->bold ? " not bold" : "") + where);
                        const auto* c = view.getComponentAt (pixelAt (t->box.getCentre()));
                        const bool off = c != nullptr && ! c->isEnabled();
                        if (! off && t->contrast < l.contrast) { l.contrast = t->contrast; l.faint = t->text; }
                        if (t->contrast < (off ? 3.0f : 4.5f))
                            faint.addIfNotAlreadyThere ("\"" + t->text + "\" " + String (t->contrast, 2) + (off ? " off" : "") + where);
                    }
                }
            const String where = String (themeName (themeId)) + (simple ? ", Simple" : ", Full");
            check (where + ": the note editor's letters are large enough, in em px: "
                       + (simple ? "tools and the names in the panels over the notes 18 bold, the chosen note, the panels' values and the value beside a drag 20 bold, messages 15, everything else 13"
                                 : "names, values, buttons and messages 14, scales and remarks 12.5"),
                   small.isEmpty() && texts > 300, String (small.size()) + " too small of " + String (texts) + ": " + small.joinIntoString ("; ").substring (0, 900));
            check (where + ": every text of the note editor stands out 4.5 : 1, switched off 3 : 1", faint.isEmpty(), faint.joinIntoString ("; ").substring (0, 900));
            String measured;
            for (const auto& [kind, l] : least)
                measured << kind << " " << String (l.em, 1) << " px (\"" << l.text << "\"), " << String (l.contrast, 1) << " : 1 (\"" << l.faint << "\"); ";
            say ("      MEASURED " + where + ", the smallest and the faintest of each kind: " + measured + String (texts) + " texts");
        }
    theme->setTheme (ThemeId::Sakura);

    //------------------------------------------------------------------ nothing over another text, under something or cut off
    for (auto mode : { ViewMode::simple, ViewMode::full })
    {
        theme->setView (mode);
        StringArray wrong;
        int texts = 0;
        for (auto [w, h] : { std::pair<int, int> { kMinWidth, kMinHeight }, { 1902, 402 }, { kMinWidth, 440 }, { kMinWidth, 620 }, { kDefaultWidth, kDefaultHeight }, { 1600, 1000 } })
            for (float scale : kScales)
                for (int scene = 0; scene < numScenes; ++scene)
                {
                    if (scale != 1.0f && (h == 402 || h == 440 || h == 620 || h == 1000))
                        continue;
                    applySize (w, h, scale);
                    make (view, scene);
                    auto& panel = view.getNotePanel();
                    const auto r = readTexts (frame, scale);
                    const auto at = " (" + String (sceneNames[scene]) + ", " + String (w) + "x" + String (h) + " at " + String (roundToInt (scale * 100.0f)) + " %)";
                    std::vector<const DrawnText*> looked;
                    for (const auto* t : textsOf (panel, r))
                    {
                        // (the inspector's rows scroll where its column is low: one that is half out ends there)
                        auto* c = view.getComponentAt (pixelAt (t->box.getCentre() / scale));
                        if (c != nullptr && panel.inspector.isParentOf (c) && ! panel.inspectorView.getViewArea().contains (panel.inspector.getLocalArea (c, c->getLocalBounds())))
                            continue;
                        ++texts;
                        looked.push_back (t);
                        if (! t->clip.toFloat().expanded (0.75f).contains (t->box))
                            wrong.addIfNotAlreadyThere ("\"" + t->text + "\" cut off" + at);
                        if (t->squeezed)
                            wrong.addIfNotAlreadyThere ("\"" + t->text + "\" squeezed" + at);
                        if (t->covered > 0.1f && (scale == 1.0f || scale == 2.0f))
                            wrong.addIfNotAlreadyThere ("\"" + t->text + "\" under something" + at);
                        if (t->text.endsWith ("...") || t->text.endsWith (ko (u8"…")))
                            wrong.addIfNotAlreadyThere ("\"" + t->text + "\" shortened" + at);
                    }
                    for (size_t i = 0; i < looked.size(); ++i)
                        for (size_t j = i + 1; j < looked.size(); ++j)
                            if (const auto x = looked[i]->box.getIntersection (looked[j]->box); x.getWidth() > 0.75f && x.getHeight() > 0.75f)
                                wrong.addIfNotAlreadyThere ("\"" + looked[i]->text + "\" over \"" + looked[j]->text + "\"" + at);
                    int n = 0;
                    if (scale == 1.0f)
                        for (const auto& problem : problemsOf (panel, n))
                            wrong.addIfNotAlreadyThere (problem + at);
                }
        check (String (mode == ViewMode::simple ? "Simple" : "Full") + ": no text of the note editor over another, under something, cut off, squeezed or shortened, in any scene, at every UI scale and window size",
               wrong.isEmpty() && texts > 1000, String (texts) + " texts, " + String (wrong.size()) + " wrong: " + wrong.joinIntoString ("; ").substring (0, 1200));
    }
    applySize (kDefaultWidth, kDefaultHeight, 1.0f);

    //------------------------------------------------------------------ letters 12 % wider (another system's font)
    {
        StringArray wrong, cut;
        int looked = 0, hints = 0;
        setFontStretchForTesting (1.12f);
        {
            Component holder;
            holder.setLookAndFeel (&frame.getLookAndFeel());
            MainView wide (model);
            holder.addAndMakeVisible (wide);
            for (auto mode : { ViewMode::simple, ViewMode::full })
                for (auto [w, h] : { std::pair<int, int> { kMinWidth, kMinHeight }, { kMinWidth, 440 }, { kMinWidth, 620 }, { kDefaultWidth, kDefaultHeight }, { 1902, 402 } })
                    for (int scene = 0; scene < numScenes; ++scene)
                    {
                        theme->setView (mode);
                        holder.setBounds (0, 0, w, h);
                        wide.setBounds (0, 0, w, h);
                        make (wide, scene);
                        (void) snapshot (holder);
                        auto& panel = wide.getNotePanel();
                        int texts = 0;
                        const auto at = " (" + String (mode == ViewMode::simple ? "Simple, " : "Full, ") + sceneNames[scene] + ", " + String (w) + "x" + String (h) + ")";
                        for (const auto& problem : problemsOf (panel, texts))
                            wrong.addIfNotAlreadyThere (problem + at);
                        looked += texts + (int) panel.canvas.lastPaint().texts.size();
                        if (const auto* top = over (panel); top != nullptr && ! panel.getLocalBounds().contains (top->getBounds()))
                            wrong.addIfNotAlreadyThere ("the panel over the notes is larger than the editor" + at);
                        if (mode == ViewMode::full && h >= 440 && ! panel.isInspectorShown())
                            wrong.addIfNotAlreadyThere ("no room for the inspector" + at);
                        if (mode == ViewMode::simple && scene == noteChosen && ! panel.pitchBox.isVisible())
                            wrong.addIfNotAlreadyThere ("no room for the chosen note's cents" + at);
                        // what the hint bar says of each part, of the places in the note view, and of what is dragged there
                        auto bar = [&] (const String& said)
                        {
                            if (said.isNotEmpty() && ! fitsBar (wide, said))
                                cut.addIfNotAlreadyThere (said);
                            hints += said.isNotEmpty() ? 1 : 0;
                        };
                        Array<Component*> all;
                        collect (panel, all);
                        for (auto* c : all)
                            if (c->isVisible())
                                bar (wide.hintFor (c));
                        if (h == kMinHeight && (scene == noteChosen || scene == secondPage || scene == wholeTrack))
                        {
                            auto& canvas = panel.canvas;
                            const auto area = canvas.getLocalBounds().toFloat();
                            for (int tool = 0; tool < kNumEditTools; ++tool)
                            {
                                canvas.setTool ((EditTool) tool);
                                for (int x = 0; x < 60; ++x)
                                    for (int y = 0; y < 16; ++y)
                                        bar (canvas.hoverHintAt ({ area.getWidth() * ((float) x + 0.5f) / 60.0f, area.getHeight() * ((float) y + 0.5f) / 16.0f }));
                                for (int note : { 1, 4, 6 })
                                    for (const auto by : { Point<float> (12.0f, 0.0f), Point<float> (-12.0f, 0.0f), Point<float> (0.0f, 12.0f), Point<float> (0.0f, -12.0f),
                                                           Point<float> (150.0f, 0.0f), Point<float> (-150.0f, 0.0f), Point<float> (0.0f, 400.0f), Point<float> (0.0f, -400.0f) })
                                    {
                                        const auto from = canvas.noteBox (note).getCentre();
                                        canvas.beginGesture (from, {});
                                        canvas.dragGesture (from + by, {});
                                        bar (canvas.getFeedback());
                                        canvas.cancelGesture();
                                    }
                            }
                        }
                    }
            wide.getNotePanel().canvas.cancelGesture();
            holder.setLookAndFeel (nullptr);
        }
        setFontStretchForTesting (1.0f);
        check ("letters 12 % wider: every text of the note editor has its place, nothing over another part, at every size from 900x330, the inspector is there from 900 px on",
               wrong.isEmpty() && looked > 2000, String (looked) + " texts, " + String (wrong.size()) + " wrong: " + wrong.joinIntoString ("; ").substring (0, 1200));
        check ("letters 12 % wider: the hint bar has room for the hint of every part of the note editor, of every place in the note view and for what a drag says",
               cut.isEmpty() && hints > 5000, String (hints) + " hints, " + String (cut.size()) + " too long: " + cut.joinIntoString (" | ").substring (0, 1500));
    }

    //------------------------------------------------------------------ the row of the Simple view in the smallest window
    {
        theme->setView (ViewMode::simple);
        applySize (kMinWidth, kMinHeight, 1.0f);
        make (view, noteChosen);
        auto& panel = view.getNotePanel();
        const bool several = panel.prevButton.isVisible() && panel.eventLabel.isVisible() && panel.nextButton.isVisible();
        const bool note = panel.pitchBox.isVisible() && panel.pitchBox.name.getText().isNotEmpty();
        auto one = sampleEvent();
        one.count = 1;
        one.index = 0;
        model.startEditing (one);
        view.setState (model.state);
        settle();
        panel.canvas.setSelection ({ 4 });
        settle();
        const bool zoom = panel.pitchBox.isVisible() && panel.zoomInButton.isVisible() && panel.zoomOutButton.isVisible() && panel.fitButton.isVisible();
        check ("Simple in 900x330: the chosen note's name and cents are on the row, with the arrows between a track's events, and with the zoom where there is one event",
               several && note && zoom, String ((int) several) + (note ? " note" : " no note") + (zoom ? " zoom" : " no zoom"));
        // the same event once the track has another number of them (one is cut in the host, or put on the track)
        StringArray late;
        for (int count : { 3, 1, 12, 300, 2 })
        {
            auto fresh = std::make_shared<EditView> (*model.state.edit);
            fresh->eventCount = count;
            fresh->eventIndex = count - 1;
            auto s = model.state;
            s.edit = fresh;
            view.setState (s);
            const auto text = panel.eventLabel.getText();
            const bool there = panel.prevButton.isVisible() && panel.eventLabel.isVisible() && panel.nextButton.isVisible();
            const float needs = GlyphArrangement::getStringWidth (panel.eventLabel.getFont(), text);
            if (there != (count > 1) || (there && needs > (float) panel.eventLabel.getWidth()))
                late.add (String (count) + (there ? " there" : " not there") + ", \"" + text + "\" needs " + String (needs, 0) + " of " + String (panel.eventLabel.getWidth()));
        }
        check ("Simple: the arrows and the number of events come and go with the events on the track, and the number has its room", late.isEmpty(), late.joinIntoString ("; "));
        // (the full view in a low window has no inspector: from which width on its row has them)
        theme->setView (ViewMode::full);
        int from = 0;
        for (int w = kMinWidth; w <= 1600 && from == 0; w += 20)
        {
            applySize (w, kMinHeight, 1.0f);
            make (view, noteChosen);
            from = panel.pitchBox.isVisible() ? w : 0;
        }
        say ("      MEASURED Full in a window 330 px high: the chosen note's name and cents are on the row from a width of " + String (from) + " px on");
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
    }

    //------------------------------------------------------------------ marks
    for (auto themeId : { ThemeId::Sakura, ThemeId::Dark })
    {
        theme->setTheme (themeId);
        theme->setView (ViewMode::full);
        applySize (1600, 900, 1.0f);
        auto& panel = view.getNotePanel();
        auto& canvas = panel.canvas;
        StringArray wrong, measured;
        // how much a mark stands out from the most frequent colour of its area: what this share of the area's pixels reaches
        auto stands = [&] (const Image& im, Rectangle<float> inCanvas, float share)
        {
            const auto area = frame.getLocalArea (&canvas, inCanvas.getSmallestIntegerContainer()).getIntersection (im.getBounds());
            std::map<uint32, int> often;
            std::vector<Colour> pixels;
            for (int y = area.getY(); y < area.getBottom(); ++y)
                for (int x = area.getX(); x < area.getRight(); ++x)
                {
                    pixels.push_back (im.getPixelAt (x, y));
                    ++often[pixels.back().getARGB()];
                }
            if (pixels.empty())
                return 0.0f;
            auto most = often.begin();
            for (auto i = often.begin(); i != often.end(); ++i)
                if (i->second > most->second)
                    most = i;
            std::vector<float> ratios;
            for (const auto c : pixels)
                ratios.push_back (contrast (c, Colour (most->first)));
            std::sort (ratios.rbegin(), ratios.rend());
            return ratios[(size_t) jlimit (0, (int) ratios.size() - 1, (int) (share * (float) ratios.size()))];
        };
        auto need = [&] (const String& what, const Image& im, Rectangle<float> inCanvas, float share)
        {
            const float r = stands (im, inCanvas, share);
            measured.add (what + " " + String (r, 2));
            if (r < 3.0f)
                wrong.add (what + " " + String (r, 2) + " : 1");
        };
        auto column = [] (float x, float y0, float y1) { return Rectangle<float> (std::floor (x) - 3.0f, y0, 7.0f, y1 - y0); };

        make (view, nothingChosen);
        {
            const auto im = snapshot (frame);
            const auto ruler = canvas.rulerArea(), strip = canvas.stripArea();
            const double start = canvas.shownEdit()->songStart;
            need ("ruler's tick", im, column (canvas.xForTime (13.0 - start), ruler.getY() + 1.0f, ruler.getY() + 5.0f), 0.1f);
            // the strip's zero line: where the offset's curve is off it
            std::vector<float> line;
            for (float x = strip.getX() + 2.0f; x < strip.getRight() - 6.0f; x += 5.0f)
                line.push_back (stands (im, Rectangle<float> (x, strip.getCentreY() - 1.0f, 4.0f, 4.0f), 0.2f));
            std::nth_element (line.begin(), line.begin() + (std::ptrdiff_t) line.size() / 4, line.end());
            const float zero = line.empty() ? 0.0f : line[line.size() / 4];
            measured.add ("strip's zero line " + String (zero, 2));
            if (zero < 3.0f)
                wrong.add ("strip's zero line " + String (zero, 2) + " : 1");
        }
        make (view, wholeTrack);
        {
            const auto im = snapshot (frame);
            const auto plot = canvas.plotArea();
            const auto spans = canvas.shownEdit()->eventSpans;
            int seen = 0;
            for (const auto& s : spans)
                for (const double u : { s.first, s.second })
                    if (const float x = canvas.xForTime (u); x > plot.getX() + 6.0f && x < plot.getRight() - 6.0f)
                    {
                        // (above and below the notes)
                        need ("event's edge", im, column (x, plot.getY() + 2.0f, plot.getY() + 40.0f), 0.05f);
                        ++seen;
                    }
            if (seen == 0)
                wrong.add ("no event's edge in view");
        }
        // a time drag's guides, and the note it is at
        make (view, timeDrag);
        {
            const auto im = snapshot (frame);
            const auto plot = canvas.plotArea();
            int seen = 0;
            for (const float x : canvas.lastPaint().guides)
                if (x > plot.getX() + 6.0f && x < plot.getRight() - 6.0f)
                {
                    need ("a drag's limit", im, column (x, plot.getY() + 2.0f, plot.getY() + 40.0f), 0.05f);
                    ++seen;
                }
            if (seen == 0)
                wrong.add ("no limits of a drag in view");
        }
        // the marks on notes: a time handle, a formant, a legato joint with the pitch tool, a protected area
        make (view, nothingChosen);
        {
            auto e = p2Event();
            e.areas = { { 2.80, 3.02, 2.80, 3.02 } };
            model.startEditing (e);
            view.setState (model.state);
            settle();
            canvas.fitEvent();
            for (auto tool : { EditTool::select, EditTool::pitch })
            {
                canvas.setTool (tool);
                settle();
                const auto im = snapshot (frame);
                const auto& shown = *canvas.shownEdit();
                const auto plot = canvas.plotArea();
                const String with = tool == EditTool::pitch ? " (pitch tool)" : "";
                if (tool == EditTool::select && ! shown.notes[0].timeHandles.empty())
                {
                    const float x = canvas.xForTime (shown.notes[0].timeHandles[0].second), below = canvas.noteBox (0).getBottom();
                    need ("time handle", im, Rectangle<float> (x - 4.0f, below + 2.0f, 9.0f, 5.0f), 0.1f);
                }
                if (tool == EditTool::select)
                {
                    const auto box = canvas.noteBox (6);
                    const float off = (float) (shown.notes[6].formantCents / range::formantMaxCents) * (box.getHeight() * 0.5f - 1.5f);
                    need ("formant", im, Rectangle<float> (box.getX() + 6.0f, box.getCentreY() - off - 3.0f, 14.0f, 6.0f), 0.1f);
                    const float x = canvas.xForTime (shown.protectedAreas[0].u0);
                    need ("protected area's edge", im, Rectangle<float> (x - 5.0f, plot.getY() + 2.0f, 7.0f, 30.0f), 0.1f);
                }
                else
                {
                    const auto m = canvas.transitionMark (2);
                    need ("legato joint" + with, im, Rectangle<float> (9.0f, 9.0f).withCentre (m), 0.12f);
                }
            }
            // what comes before and after a note's sung part (moved with it, never shifted in pitch), and the line between two of a legato
            for (const auto track : { Colour (0xffe0457b), Colour (0xfff7e27a), Colour (0xff20242c), Colour (0xffffffff) })
            {
                model.state.tracks[1].colour = track;
                view.setState (model.state);
                settle();
                const auto im = snapshot (frame);
                const auto& n = canvas.shownEdit()->notes[4];
                const auto box = canvas.noteBox (4);
                const float x0 = canvas.xForTime (n.u0 - n.leadIn);
                // (hatched: its darkest tenth against its lightest one)
                const auto area = frame.getLocalArea (&canvas, Rectangle<float> (x0, box.getY() + 2.0f, box.getX() - x0 - 1.0f, box.getHeight() - 4.0f).getSmallestIntegerContainer());
                std::vector<Colour> pixels;
                for (int y = area.getY(); y < area.getBottom(); ++y)
                    for (int x = area.getX(); x < area.getRight(); ++x)
                        pixels.push_back (im.getPixelAt (x, y));
                std::sort (pixels.begin(), pixels.end(), [] (Colour a, Colour b) { return contrast (a, Colours::black) < contrast (b, Colours::black); });
                const float hatched = pixels.size() < 20 ? 0.0f : contrast (pixels[pixels.size() / 10], pixels[pixels.size() - 1 - pixels.size() / 10]);
                measured.add ("breath before a note, track " + track.toDisplayString (false) + " " + String (hatched, 2));
                if (hatched < 3.0f)
                    wrong.add ("breath before a note, track " + track.toDisplayString (false) + " " + String (hatched, 2) + " : 1");
            }
        }
        check (String (themeName (themeId)) + ": the note editor's marks stand out 3 : 1 (the ruler's ticks, the strip's zero line, events' edges, a drag's limits, time handles, formants, "
                                              "legato joints, protected areas, the breath before a note)",
               wrong.isEmpty(), wrong.joinIntoString ("; ").substring (0, 1000));
        say ("      MEASURED " + String (themeName (themeId)) + ": " + measured.joinIntoString (", "));
    }

    //------------------------------------------------------------------ pictures
    for (auto themeId : { ThemeId::Sakura, ThemeId::Dark })
        for (auto mode : { ViewMode::simple, ViewMode::full })
            for (int scene : { (int) noteChosen, (int) secondPage, (int) pitchDrag, (int) correctPitch, (int) customKey, (int) wholeTrack })
                for (auto [w, h] : { std::pair<int, int> { kDefaultWidth, kDefaultHeight }, { kMinWidth, kMinHeight } })
                {
                    if (themeId == ThemeId::Dark && scene != noteChosen && scene != customKey)
                        continue;
                    theme->setTheme (themeId);
                    theme->setView (mode);
                    applySize (w, h, 1.0f);
                    make (view, scene);
                    String err;
                    const auto name = "letters_" + String (themeName (themeId)) + (mode == ViewMode::simple ? "_simple_" : "_full_") + String (scene) + "_" + String (w) + "x" + String (h);
                    (void) snapshot (frame);
                    check ("wrote " + name + ".png", savePng (frame, File (prefix + "_" + name + ".png"), err), err);
                }

    make (view, nothingChosen);
    model.stopEditing();
    model.state = sampleState();
    theme->setTheme (ThemeId::Sakura);
    theme->setView (ViewMode::full);
    applySize (kDefaultWidth, kDefaultHeight, 1.0f);
    view.setState (model.state);
    settle();
}

//==============================================================================
// the Simple view (간단히) and the switch in the header

static void simpleTests (const String& prefix, Component& frame, MainView& view, FakeModel& model,
                         const std::function<void (int, int, float)>& applySize, const std::function<void()>& settle, const CheckFn& checkFn)
{
    say ("the Simple view and the switch");
    auto check = [&] (const String& what, bool ok, const String& detail = {}) { checkFn (what, ok, detail); };
    auto click = [&] (Button& b) { b.triggerClick(); settle(); };
    SharedResourcePointer<ThemeManager> theme;
    auto refresh = [&] { view.setState (model.state); settle(); };
    auto& panel = view.getNotePanel();
    auto& canvas = panel.canvas;
    auto fitsHintBar = [&] (const String& s) { return fitsBar (view, s); };
    auto png = [&] (const String& name)
    {
        String err;
        (void) snapshot (frame);
        check ("wrote " + name + ".png", savePng (frame, File (prefix + "_" + name + ".png"), err), err);
    };
    auto fresh = [&] (bool editor)
    {
        model.stopEditing();
        model.state = sampleState();
        model.changes.clear();
        model.mixes.clear();
        model.state.features = feature::all;
        if (editor)
            model.startEditing (sampleEvent());
        view.setNoteEditorOpen (editor);
        refresh();
        if (editor)
            canvas.fitEvent();
    };
    auto problemsNow = [&]
    {
        int texts = 0;
        auto problems = layoutProblems (view, view.layoutParts(), texts);
        if (view.isNoteEditorOpen() && model.state.edit != nullptr)
        {
            (void) snapshot (frame);
            problems.addArray (layoutProblems (panel, panel.layoutParts(), texts));
            problems.addArray (canvasTextProblems (canvas));
        }
        return problems;
    };
    auto valueLabel = [] (Knob& k) -> Label&
    {
        for (auto* c : k.slider.getChildren())
            if (auto* l = dynamic_cast<Label*> (c))
                return *l;
        jassertfalse;
        return k.label;
    };
    const File dir = File (prefix).getParentDirectory();
    const File shared = ThemeManager::getSettingsFile();

    // ---------------------------------------------------------------- what is saved, and what is not
    {
        const auto file = shared.getSiblingFile ("view.settings");
        file.deleteFile();
        ThemeManager::setSettingsFileForTesting (file);
        const auto first = std::make_unique<ThemeManager>()->getView();
        {
            ThemeManager t;
            t.setTheme (ThemeId::Dark);
            t.setScale (1.5f);
            t.setView (ViewMode::full);
        }
        const auto second = std::make_unique<ThemeManager>();
        const bool kept = second->getView() == ViewMode::full && ThemeManager::loadSaved() == ThemeId::Dark && std::abs (second->getScale() - 1.5f) < 0.01f;
        second->setView (ViewMode::simple);
        const auto third = std::make_unique<ThemeManager>();
        check ("nothing saved: Simple; the view is saved next to the theme and the scale and read again (전체, then 간단히)",
               first == ViewMode::simple && kept && third->getView() == ViewMode::simple && ThemeManager::loadSaved() == ThemeId::Dark);

        StringArray broken;
        for (const char* text : { "", "no settings at all", "<PROPERTIES><VALUE name=\"view\" val=\"fu", "<PROPERTIES><VALUE name=\"view\" val=\"both\"/></PROPERTIES>" })
        {
            file.replaceWithText (text);
            ThemeManager t;
            const bool opened = t.getView() == ViewMode::simple;
            t.setView (ViewMode::full);
            if (! opened || std::make_unique<ThemeManager>()->getView() != ViewMode::full)
                broken.add (String (text));
        }
        check ("a damaged settings file, or a word that is no view: Simple, and the next choice is saved again", broken.isEmpty(), broken.joinIntoString (" | "));

        file.replaceWithText ("<PROPERTIES><VALUE name=\"theme\" val=\"Dark\"/></PROPERTIES>");
        file.setReadOnly (true);
        {
            ThemeManager t;
            t.setView (ViewMode::full);
            check ("a settings file that cannot be written: the view changes all the same (it is not remembered)", t.getView() == ViewMode::full);
        }
        file.setReadOnly (false);
        ThemeManager::setSettingsFileForTesting (shared);
    }

    // ---------------------------------------------------------------- the switch
    theme->setTheme (ThemeId::Sakura);          // (the managers above read theirs)
    theme->setView (ViewMode::full);
    applySize (kDefaultWidth, kDefaultHeight, 1.0f);
    fresh (true);
    {
        FakeModel other;
        other.state = sampleState();
        MainView second (other);
        second.setState (other.state);
        const auto place = view.viewSwitch.getBounds(), size = view.getBounds();
        const int params = model.paramCalls, compares = model.compareCalls, roles = model.roleCalls;
        const bool before = ! view.isSimple() && ! second.isSimple() && view.viewSwitch.fullButton.getToggleState();
        click (view.viewSwitch.simpleButton);
        const bool simple = view.isSimple() && second.isSimple() && view.viewSwitch.simpleButton.getToggleState() && ! view.viewSwitch.fullButton.getToggleState();
        const auto placeInSimple = view.viewSwitch.getBounds();
        const bool openStays = view.isNoteEditorOpen();
        click (second.viewSwitch.fullButton);
        check ("one click changes the view, in every open window at once; the switch stays where it is, left of the gear, and so does the window's size",
               before && simple && ! view.isSimple() && ! second.isSimple() && place == placeInSimple && place == view.viewSwitch.getBounds()
               && view.gearButton.getX() - place.getRight() >= 6 && view.gearButton.getX() - place.getRight() <= 14 && size == view.getBounds(), place.toString());
        check ("switching is no change of the session: no parameter, no role, no compare, no edit, nothing to undo; the note editor stays open",
               model.paramCalls == params && model.compareCalls == compares && model.roleCalls == roles && model.changes.empty() && model.mixes.empty()
               && ! model.state.canUndo && openStays && view.isNoteEditorOpen());

        // the full view is the same as before the round trip, part by part, at several sizes
        StringArray moved;
        auto places = [&]
        {
            Array<Component*> all;
            collect (view, all);
            std::map<Component*, std::pair<Rectangle<int>, bool>> out;
            for (auto* c : all)
            {
                if (dynamic_cast<Label*> (c) != nullptr && dynamic_cast<Slider*> (c->getParentComponent()) != nullptr)
                    continue;                                                                           // (a value's box is made again)
                bool shown = true;
                for (auto* p = c; p != &view; p = p->getParentComponent())
                    shown = shown && p->isVisible();
                out[c] = { shown ? c->getBounds() : Rectangle<int>(), shown };
            }
            return out;
        };
        for (auto [w, h] : { std::pair<int, int> { kMinWidth, kMinHeight }, { kDefaultWidth, kDefaultHeight }, { 1902, 402 }, { 1200, 820 } })
            for (const bool editor : { true, false })
            {
                applySize (w, h, 1.0f);
                view.setNoteEditorOpen (editor);
                settle();
                const auto was = places();
                theme->setView (ViewMode::simple);
                theme->setView (ViewMode::full);
                for (const auto& [c, b] : places())
                    if (const auto it = was.find (c); it != was.end() && it->second.second && it->second != b)
                        moved.add (String (typeid (*c).name()) + " " + it->second.first.toString() + " -> " + b.first.toString() + " at " + String (w) + "x" + String (h));
            }
        check ("the full view after Simple is the full view of before: every part in its place", moved.isEmpty(), moved.joinIntoString (", ").substring (0, 500));
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
    }

    // ---------------------------------------------------------------- switching while the hands are busy
    auto src = Desktop::getInstance().getMainMouseSource();
    int64 clock = Time::currentTimeMillis();
    auto mk = [&] (Component& c, Point<float> pos, Point<float> down, int clicks, bool dragged)
    {
        const Time t (clock += 40);
        return MouseEvent (src, pos, ModifierKeys (ModifierKeys::leftButtonModifier), MouseInputSource::defaultPressure,
                           MouseInputSource::defaultOrientation, MouseInputSource::defaultRotation, MouseInputSource::defaultTiltX,
                           MouseInputSource::defaultTiltY, &c, &c, t, down, t, clicks, dragged);
    };
    {
        fresh (false);
        theme->setView (ViewMode::simple);
        model.state.params.link = false;
        refresh();
        auto& s = view.timingKnob.slider;
        const auto from = s.dial.getCentre().toFloat();
        s.mouseDown (mk (s, from, from, 1, false));
        s.mouseDrag (mk (s, from.translated (0.0f, 30.0f), from, 1, true));
        const double half = model.state.params.timingAmount;
        theme->setView (ViewMode::full);
        view.setState (model.state);
        s.mouseDrag (mk (s, from.translated (0.0f, 60.0f), from, 1, true));
        const double more = model.state.params.timingAmount;
        s.mouseUp (mk (s, from.translated (0.0f, 60.0f), from, 1, true));
        int gestures = 0, last = -1;
        for (const auto& c : model.changes)
            if (c.second != last) { ++gestures; last = c.second; }
        check ("switched in the middle of a drag: the drag goes on, one step of the history", half < 1.0 && more < half && gestures == 1,
               String (half, 2) + " -> " + String (more, 2) + ", " + String (gestures) + " steps");

        // a value being typed goes in
        theme->setView (ViewMode::simple);
        settle();
        view.timingKnob.slider.showTextBox();
        auto* typing = valueLabel (view.timingKnob).getCurrentTextEditor();
        if (typing != nullptr)
            typing->setText ("35", true);
        theme->setView (ViewMode::full);
        settle();
        refresh();
        check ("switched while a value is typed: the typed value counts", typing != nullptr && std::abs (model.state.params.timingAmount - 0.35) < 1.0e-6
               && std::abs (view.timingKnob.slider.getValue() - 0.35) < 1.0e-6, String (model.state.params.timingAmount, 3));

        // the 더 보기 menu of one view, chosen from in the other
        fresh (true);
        theme->setView (ViewMode::simple);
        const auto menu = panel.createToolMenu();
        theme->setView (ViewMode::full);
        panel.toolMenuChosen (NoteEditorPanel::kMenuToolBase + (int) EditTool::vibrato);
        const bool chosen = canvas.getTool() == EditTool::vibrato && panel.toolButtons[(int) EditTool::vibrato]->getToggleState();
        view.settingsMenuChosen (0);
        panel.toolMenuChosen (0);
        check ("a menu that was open while the view changed still does what was chosen in it", chosen && menu.getNumItems() > 0);
        canvas.setTool (EditTool::select);

        for (int i = 0; i < 40; ++i)
            theme->setView (i % 2 == 0 ? ViewMode::simple : ViewMode::full);
        settle();
        const auto problems = problemsNow();
        check ("switched forty times in a row: everything in its place", ! view.isSimple() && problems.isEmpty(), problems.joinIntoString (", ").substring (0, 400));

        // a window that closes with the click still on its way
        for (int i = 0; i < 4; ++i)
        {
            FakeModel own;
            own.state = sampleState();
            auto closing = std::make_unique<MainView> (own);
            closing->setState (own.state);
            closing->timingKnob.slider.showTextBox();
            (i % 2 == 0 ? closing->viewSwitch.simpleButton : closing->viewSwitch.fullButton).triggerClick();
            if (i >= 2)
                theme->setView (i % 2 == 0 ? ViewMode::simple : ViewMode::full);
            closing.reset();
            settle();
        }
        check ("a window that closes right after the click on the switch", true);
    }

    // ---------------------------------------------------------------- every control of the Simple view
    theme->setView (ViewMode::simple);
    fresh (true);
    view.setNoteEditorOpen (false);
    model.state.params.link = false;
    refresh();
    {
        struct K { Knob* knob; double Params::* value; const char* name; };
        for (const auto& k : { K { &view.timingKnob, &Params::timingAmount, "timing" }, K { &view.pitchKnob, &Params::pitchAmount, "pitch" },
                               K { &view.levelKnob, &Params::levelAmount, "level" } })
        {
            auto& s = k.knob->slider;
            auto now = [&] { return model.state.params.*(k.value); };
            auto others = [&] (const Params& was)
            {
                auto p = model.state.params;
                p.*(k.value) = was.*(k.value);
                return p == was;
            };
            const auto was = model.state.params;
            const auto at = s.dial.getCentre().toFloat();
            StringArray wrong;
            s.mouseDown (mk (s, at, at, 1, false));
            s.mouseDrag (mk (s, at.translated (0.0f, 50.0f), at, 1, true));
            s.mouseUp (mk (s, at.translated (0.0f, 50.0f), at, 1, true));
            refresh();
            const double dragged = now();
            if (! (dragged < 0.95 && dragged > 0.05)) wrong.add ("drag " + String (dragged, 3));
            MouseWheelDetails w;
            w.deltaX = 0.0f;
            w.deltaY = 0.2f;
            w.isReversed = w.isSmooth = w.isInertial = false;
            s.mouseWheelMove (MouseEvent (src, at, {}, MouseInputSource::defaultPressure, MouseInputSource::defaultOrientation, MouseInputSource::defaultRotation,
                                          MouseInputSource::defaultTiltX, MouseInputSource::defaultTiltY, &s, &s, Time (clock + 40), at, Time (clock + 40), 0, false), w);
            clock += 40;
            refresh();
            const double wheeled = now();
            if (! (wheeled > dragged)) wrong.add ("wheel " + String (wheeled, 3));
            s.mouseDoubleClick (mk (s, at, at, 2, false));
            refresh();
            if (now() != 1.0) wrong.add ("double click " + String (now(), 3));
            for (auto mode : { ViewMode::full, ViewMode::simple })          // (a click on the number opens it, in both views)
            {
                theme->setView (mode);
                settle();
                if (! valueLabel (*k.knob).isEditableOnSingleClick())
                    wrong.add ("a click on the number does not open it");
            }
            for (const auto& [typed, value] : { std::pair<const char*, double> { "37", 0.37 }, { "62 %", 0.62 }, { " 8,0 ", 0.08 }, { "abc", 0.08 }, { "", 0.08 }, { "250", 1.0 }, { "-3", 0.0 }, { "45", 0.45 } })
            {
                s.showTextBox();
                if (auto* ed = valueLabel (*k.knob).getCurrentTextEditor())
                    ed->setText (typed, true);
                else
                    wrong.add ("no box to type in");
                s.hideTextBox (false);
                refresh();
                if (std::abs (now() - value) > 1.0e-6) wrong.add ("typed \"" + String (typed) + "\" " + String (now(), 3));
            }
            if (! others (was)) wrong.add ("another setting moved");
            // the display follows what the session, the history or an automatic change says
            model.state.params.*(k.value) = 0.29;
            refresh();
            if (valueLabel (*k.knob).getText() != "29 %" || std::abs (s.getValue() - 0.29) > 1.0e-6) wrong.add ("shows " + valueLabel (*k.knob).getText());
            check (String (k.name) + ": the knob of the Simple view turns by drag and by wheel, double click = default, the value can be typed (nonsense changes "
                       "nothing, too much is the end), and it shows what the session says", wrong.isEmpty(), wrong.joinIntoString (", "));
            model.state.params = was;
            refresh();
        }

        // 연동, 원본 듣기, 음 편집, the tracks
        click (view.linkButton);
        const bool on = model.state.params.link;
        refresh();
        view.timingKnob.slider.setValue (0.5, sendNotificationSync);
        refresh();
        check (ko (u8"연동 ties the two knobs together"), on && model.state.params.timingAmount == 0.5 && model.state.params.pitchAmount == 0.5 && model.state.params.levelAmount == 1.0);
        click (view.editButton);
        const bool opened = view.isNoteEditorOpen() && panel.isVisible() && view.editButton.getToggleState();
        click (view.editButton);
        const bool closed = ! view.isNoteEditorOpen() && ! panel.isVisible() && ! view.editButton.getToggleState() && view.curveView.isVisible();
        const auto edit = model.state.edit;
        model.state.edit = nullptr;
        refresh();
        const bool nothing = ! view.editButton.isEnabled() && view.hintFor (&view.editButton).contains (ko (u8"이벤트가 없습니다"));
        model.state.edit = edit;
        refresh();
        check (ko (u8"[음 편집] opens the note editor and closes it, is lit while it is open, and says why when there is nothing to edit"), opened && closed && nothing && view.editButton.isEnabled());
        const int roles = model.roleCalls;
        click (view.trackList.rows[2]->refButton);
        refresh();
        check ("the tracks' own buttons work as in the full view", model.roleCalls == roles + 1 && model.state.tracks[2].role == Role::reference);
    }

    // ---------------------------------------------------------------- what is only in the full view
    {
        fresh (false);
        StringArray shown;
        auto look = [&] (Component& c, const String& name) { if (c.isShowing() || c.isVisible()) shown.add (name); };
        for (auto* k : { &view.detailKnob, &view.transposeKnob, &view.fineKnob, &view.maxShiftKnob, &view.timingTolKnob, &view.pitchTolKnob })
            look (*k, k->label.getText());
        look (view.octaveChoice, "octave");
        look (view.flexChoice, "flexibility");
        look (view.protectButton, "protection");
        look (view.matchChoice, "matching");
        look (view.rowToggle, "row toggle");
        check ("Simple shows none of the settings that are only in the full view", shown.isEmpty(), shown.joinIntoString (", "));

        struct H { const char* name; std::function<void (Params&)> change; String text; };
        const std::vector<H> hidden = {
            { "detail", [] (Params& p) { p.detail = 0.3; }, ko (u8"디테일 30 %") },
            { "octave", [] (Params& p) { p.octave = OctaveMode::keep; }, ko (u8"옥타브 그대로") },
            { "transpose", [] (Params& p) { p.transpose = 3; }, ko (u8"조옮김 +3 st") },
            { "fine", [] (Params& p) { p.fineCents = -12.0; }, ko (u8"미세 조율 -12 cent") },
            { "max shift", [] (Params& p) { p.maxShiftMs = 400.0; }, ko (u8"최대 이동 400 ms") },
            { "timing tolerance", [] (Params& p) { p.timingTolMs = 25.0; }, ko (u8"박자 허용 오차 25 ms") },
            { "pitch tolerance", [] (Params& p) { p.pitchTolCents = 20.0; }, ko (u8"음정 허용 오차 20 cent") },
            { "flexibility", [] (Params& p) { p.flexibility = Flexibility::wide; }, ko (u8"늘이기 범위 넓게") },
            { "protection", [] (Params& p) { p.protect = false; }, ko (u8"자음·숨 보호 끔") },
            { "matching", [] (Params& p) { p.matchMode = MatchMode::unisonOnly; }, ko (u8"매칭 유니즌만") } };
        auto label = [&] { return view.viewSwitch.fullButton.getButtonText(); };
        auto hint = [&] { return view.hintFor (&view.viewSwitch.fullButton); };
        const Params usual = model.state.params;
        const bool none = label() == ko (u8"전체") && hint().startsWith (ko (u8"전체 — "));
        StringArray wrong;
        for (const auto& h : hidden)
        {
            model.state.params = usual;
            h.change (model.state.params);
            refresh();
            if (label() != ko (u8"전체 (1)") || hint() != ko (u8"전체에서 바꾼 설정 1개: ") + h.text)
                wrong.add (String (h.name) + ": " + label() + " / " + hint());
        }
        model.state.params = usual;
        refresh();
        check ("each setting that only the full view shows is counted on the switch when it is not at its default, and named with its value in the hint; "
               "at the defaults the count is gone",
               none && wrong.isEmpty() && label() == ko (u8"전체"), wrong.joinIntoString (" | "));

        // several, all, and the room in the hint bar
        hidden[0].change (model.state.params);
        hidden[2].change (model.state.params);
        hidden[8].change (model.state.params);
        refresh();
        const bool three = label() == ko (u8"전체 (3)") && hint() == ko (u8"전체에서 바꾼 설정 3개: 디테일 30 %, 조옮김 +3 st, 자음·숨 보호 끔");
        const auto placeBefore = view.viewSwitch.getBounds();
        for (const auto& h : hidden)
            h.change (model.state.params);
        applySize (1902, 402, 1.0f);
        refresh();
        const auto wide = hint();
        bool all = label() == ko (u8"전체 (10)") && fitsHintBar (wide);
        for (const auto& h : hidden)
            all = all && wide.contains (h.text);
        applySize (kMinWidth, kMinHeight, 1.0f);
        refresh();
        const auto narrow = hint();
        check ("three of them, all ten of them; the bar has room for all ten in the smallest window too", three && all && fitsHintBar (narrow) && narrow == wide, narrow);
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
        refresh();
        const bool still = view.viewSwitch.getBounds() == placeBefore;
        click (view.viewSwitch.fullButton);
        const bool alsoFull = label() == ko (u8"전체") && view.viewSwitch.getBounds() == placeBefore;     // (what is counted shows there)
        click (view.viewSwitch.simpleButton);
        check ("the count moves nothing in the header", still && alsoFull);

        // a setting that does nothing now is not counted
        auto count = [&] { refresh(); return view.hiddenSettings().size(); };
        model.state.params.pitchAmount = 0.0;
        const int withoutPitch = count();                       // max shift, timing tolerance, flexibility, protection
        model.state.params.timingAmount = 0.0;
        const int withoutBoth = count();
        model.state.tracks[1].editedNotes = 2;                  // (a note edited by hand can have a strength of its own)
        const int withEdits = count();
        model.state.tracks[1].editedNotes = 0;
        model.state.params.timingAmount = model.state.params.pitchAmount = 1.0;
        for (auto& t : model.state.tracks)
            t.mix.timing = 0.0;
        const int tracksWithoutTiming = count();                // detail, octave, transpose, fine, pitch tolerance, protection, matching
        check ("a setting that has no effect now (음정 강도 at 0 %, 박자 강도 at 0 %, every track's share at 0 %) is not counted",
               withoutPitch == 4 && withoutBoth == 0 && withEdits == 10 && tracksWithoutTiming == 7,
               String (withoutPitch) + ", " + String (withoutBoth) + ", " + String (withEdits) + ", " + String (tracksWithoutTiming));
    }

    // ---------------------------------------------------------------- hearing something else than the result
    {
        fresh (false);
        const bool quiet = ! view.listenButton.isVisible() && view.subtitleLabel.isVisible();
        click (view.compareButton);
        refresh();
        const bool lit = view.listenButton.isVisible() && view.listenButton.getToggleState() && ! view.subtitleLabel.isVisible()
                         && view.listenButton.getButtonText() == ko (u8"원본 듣는 중 — 누르면 끕니다") && view.compareButton.getToggleState();
        click (view.listenButton);
        refresh();
        const bool ended = ! model.state.compare && ! view.listenButton.isVisible();
        fresh (true);
        model.state.compareMode = 1;
        refresh();
        const bool automatic = view.listenButton.isVisible() && view.listenButton.getButtonText().startsWith (ko (u8"자동 보정만 듣는 중"));
        click (view.listenButton);
        refresh();
        const bool back = model.state.compareMode == 2 && ! view.listenButton.isVisible();
        model.state.compareMode = 0;
        refresh();
        theme->setView (ViewMode::full);
        const bool onlySimple = ! view.listenButton.isVisible() && view.statusLabel.getText().isNotEmpty();
        theme->setView (ViewMode::simple);
        check ("while something else than the result is heard, a lit mark in the header says so, and a click on it ends it (원본; 자동 in the note editor)",
               quiet && lit && ended && automatic && back && onlySimple && view.listenButton.isVisible());
        model.state.compareMode = 2;
        refresh();
    }

    // ---------------------------------------------------------------- the note editor in the Simple view
    {
        fresh (true);
        StringArray tools;
        for (auto* b : panel.toolButtons)
            if (b->isVisible())
                tools.add (b->getButtonText());
        const bool row = tools.joinIntoString (",") == ko (u8"선택,음높이,박자,나누기") && panel.toolMoreButton.isVisible() && panel.closeButton.isVisible()
                         && ! panel.inspectorView.isVisible() && ! panel.inspectorFold.isVisible() && ! panel.snapChoice.isVisible();
        auto texts = [] (const PopupMenu& m)
        {
            StringArray out;
            for (PopupMenu::MenuItemIterator it (m, true); it.next();)
                out.add (it.getItem().text + (it.getItem().isTicked ? "*" : ""));
            return out.joinIntoString ("|");
        };
        const auto menu = texts (panel.createToolMenu());
        StringArray missing;
        for (const char* s : { u8"흔들림", u8"비브라토", u8"보호", u8"볼륨", u8"포먼트", u8"맞춤: ", u8"반음", u8"센트", u8"원래 곡선", u8"전체 보기", u8"스케일", u8"음정 맞춤", u8"트랙 보기" })
            if (! menu.contains (ko (s)))
                missing.add (ko (s));
        check (ko (u8"the note editor in Simple: 선택, 음높이, 박자, 나누기 and [더 보기] with all the rest; the properties folded away"), row && missing.isEmpty(),
               tools.joinIntoString (",") + "; missing " + missing.joinIntoString (",") + "; " + menu);

        bool works = true;
        String why;
        for (auto t : { EditTool::drift, EditTool::vibrato, EditTool::protect, EditTool::gain, EditTool::formant })
        {
            panel.toolMenuChosen (NoteEditorPanel::kMenuToolBase + (int) t);
            refresh();
            if (canvas.getTool() != t || panel.toolMoreButton.getButtonText() != toolName (t) || ! panel.toolMoreButton.getToggleState())
            {
                works = false;
                why << toolName (t) << " -> " << panel.toolMoreButton.getButtonText() << "; ";
            }
        }
        click (*panel.toolButtons[(int) EditTool::pitch]);
        const bool pitchTool = canvas.getTool() == EditTool::pitch && panel.toolMoreButton.getButtonText() == ko (u8"더 보기") && ! panel.toolMoreButton.getToggleState();
        for (int i = 0; i < kNumSnapModes - 1; ++i)
        {
            panel.toolMenuChosen (NoteEditorPanel::kMenuSnapBase + i);
            works = works && (int) canvas.getSnap() == i;
        }
        panel.toolMenuChosen (NoteEditorPanel::kMenuSnapBase + (int) SnapMode::semitone);
        const bool original = canvas.isShowingOriginal();
        panel.toolMenuChosen (NoteEditorPanel::kMenuOriginal);
        const bool other = canvas.isShowingOriginal() != original;
        panel.toolMenuChosen (NoteEditorPanel::kMenuOriginal);
        canvas.zoomTime (3.0, canvas.getLocalBounds().toFloat().getCentreX());
        const double zoomed = canvas.pixelsPerSecond();
        panel.toolMenuChosen (NoteEditorPanel::kMenuFit);
        check (ko (u8"every item of [더 보기] does what it says; the button names the tool that was chosen in it"), works && pitchTool && other && canvas.pixelsPerSecond() < zoomed, why);

        // the chosen note's name and cents, typed on the row (there is no inspector)
        click (*panel.toolButtons[(int) EditTool::select]);
        canvas.setSelection ({ 2 });
        applySize (1200, kDefaultHeight, 1.0f);
        refresh();
        canvas.setSelection ({});
        refresh();
        const bool none = ! panel.pitchBox.isVisible();
        canvas.setSelection ({ 2 });
        refresh();
        const bool box = none && panel.pitchBox.isVisible() && panel.pitchBox.cents.isEnabled();
        panel.pitchBox.cents.onTyped ("0");
        refresh();
        const double typed = model.state.edit->notes[2].centre;
        click (view.undoButton);
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
        refresh();
        check ("where the row has room, the chosen note's cents can be typed on it (nothing there without a chosen note)", box && std::abs (typed / 100.0 - std::round (typed / 100.0)) < 1.0e-6, String (typed, 2));

        // a note moved with the mouse, taken back and brought again
        const auto at = canvas.noteBox (5).getCentre();
        canvas.beginGesture (at, {});
        canvas.dragGesture (at.translated (0.0f, -40.0f), {});
        canvas.endGesture (at.translated (0.0f, -40.0f), {});
        refresh();
        const bool undoable = model.state.canUndo && view.undoButton.isEnabled() && view.undoButton.isVisible();
        click (view.undoButton);
        refresh();
        const bool redoable = model.state.canRedo && view.redoButton.isEnabled();
        click (view.redoButton);
        refresh();
        check ("a note moved by hand, Undo and Redo", undoable && redoable && model.state.canUndo);
        theme->setView (ViewMode::full);
        StringArray gone;
        for (auto* c : std::initializer_list<Component*> { panel.toolButtons[(int) EditTool::vibrato], &panel.snapChoice, &panel.inspectorFold, &panel.inspectorView, &panel.originalButton })
            if (! c->isVisible())
                gone.add (String (typeid (*c).name()));
        theme->setView (ViewMode::simple);
        check ("the full view has all the tools and the properties again", gone.isEmpty() && ! panel.inspectorView.isVisible(), gone.joinIntoString (", "));
    }

    // ---------------------------------------------------------------- every size
    for (const bool editor : { false, true })
    {
        StringArray wrong;
        int looked = 0;
        for (const bool busy : { false, true })
        {
            fresh (editor);
            if (busy)
            {
                auto& p = model.state.params;
                p.detail = 0.3; p.octave = OctaveMode::keep; p.transpose = -12; p.fineCents = 35.0; p.maxShiftMs = 400.0; p.timingTolMs = 40.0;
                p.pitchTolCents = 30.0; p.flexibility = Flexibility::wide; p.protect = false; p.matchMode = MatchMode::unisonOnly;
                model.state.compare = true;
                model.state.compareMode = 0;
                model.state.canSeek = true;                 // (the play button in the header, too)
            }
            for (auto [w, h] : { std::pair<int, int> { kMinWidth, kMinHeight }, { 1000, 380 }, { 1902, 402 }, { 1200, 439 }, { 1200, 440 }, { kMinWidth, 560 }, { kMinWidth, 620 },
                                 { 999, 640 }, { 1000, 640 }, { kDefaultWidth, kDefaultHeight }, { 1111, 777 }, { 1600, 1000 }, { 2400, 1300 }, { kMinWidth, 1300 } })
            {
                applySize (w, h, 1.0f);
                refresh();
                ++looked;
                for (const auto& p : problemsNow())
                    wrong.addIfNotAlreadyThere (p + " at " + String (w) + "x" + String (h) + (busy ? " (busy)" : ""));
                // the row of controls: inside its area, evenly, the notes or the curves with the most room
                const auto& main = editor ? static_cast<Component&> (panel) : static_cast<Component&> (view.curveView);
                if (main.getHeight() < (editor ? 125 : 100))
                    wrong.add ("only " + String (main.getHeight()) + " px for the view at " + String (w) + "x" + String (h));
                if (! view.statusLabel.isVisible() || view.statusLabel.getText().isEmpty())
                    wrong.add ("no status at " + String (w) + "x" + String (h));
            }
        }
        check (String (editor ? "with the note editor" : "with the curves") + ": nothing outside, overlapping or cut off, at " + String (looked) + " sizes",
               wrong.isEmpty(), wrong.joinIntoString (", ").substring (0, 700));
        applySize (kMinWidth, kMinHeight, 2.0f);            // (the fullest header there is)
        refresh();
        png (editor ? "simple_notes_busy_min" : "simple_busy_min");
    }
    applySize (kDefaultWidth, kDefaultHeight, 1.0f);

    // ---------------------------------------------------------------- an event too far from the reference: the status line says what to do
    {
        StringArray wrong;
        for (auto mode : { ViewMode::simple, ViewMode::full })
            for (const bool editor : { false, true })
                for (const bool small : { false, true })
                {
                    theme->setView (mode);
                    fresh (editor);
                    model.state.canSeek = true;
                    model.state.tracks[1].offBySeconds = -1.02f;
                    model.state.tracks[1].offRegions = 1;
                    model.state.tracks[2].state = TrackState::done;
                    model.state.tracks[2].doneRegions = 2;
                    applySize (small ? kMinWidth : kDefaultWidth, small ? kMinHeight : kDefaultHeight, 1.0f);
                    refresh();
                    const auto text = view.statusLabel.getText();
                    const bool fits = GlyphArrangement::getStringWidth (view.statusLabel.getLookAndFeel().getLabelFont (view.statusLabel), text) <= (float) view.statusLabel.getWidth() + 0.5f;
                    if (! fits || ! text.contains (ko (u8"1.02초 늦음")) || (! small && ! text.contains (ko (u8"이벤트를 옮기세요"))))
                        wrong.add (String (mode == ViewMode::simple ? "Simple" : "Full") + (editor ? ", notes" : "") + (small ? ", smallest" : "") + ": " + text);
                }
        check ("an event too far from the reference: the status line says how far and, at the default size, what to do", wrong.isEmpty(), wrong.joinIntoString (" | "));
        theme->setView (ViewMode::simple);
    }

    // ---------------------------------------------------------------- the marks of an edited note in the smallest window
    for (auto mode : { ViewMode::simple, ViewMode::full })
    {
        theme->setView (mode);
        fresh (true);
        applySize (kMinWidth, kMinHeight, 1.0f);
        refresh();
        canvas.fitEvent();
        settle();
        int marked = 0;
        String cut;
        for (int i = 0; i < (int) model.state.edit->notes.size(); ++i)
            if (model.state.edit->notes[(size_t) i].pinned != 0)
            {
                ++marked;
                if (const float top = canvas.noteBox (i).getY() - 12.0f; top < canvas.plotArea().getY())
                    cut << " note " << i << ": " << String (canvas.plotArea().getY() - top, 1) << " px";
            }
        check (String (mode == ViewMode::simple ? "Simple" : "Full") + ": the marks above the edited notes are whole in the smallest window",
               marked >= 4 && cut.isEmpty(), String (marked) + " marked notes" + cut);
    }
    theme->setView (ViewMode::simple);
    applySize (kDefaultWidth, kDefaultHeight, 1.0f);

    // ---------------------------------------------------------------- a short event in a wide window
    {
        fresh (false);
        model.state.curves = makeCurves (8.0);              // (800 points; sung 80 % of the time)
        applySize (1902, 402, 1.0f);
        refresh();
        (void) snapshot (frame);
        const int columns = view.curveView.getWidth() - 20, shaded = view.curveView.lastShadedColumns;
        check ("the timing strip of a short event is shaded without gaps in a wide window", columns > 1200 && shaded > columns * 3 / 4,
               String (shaded) + " of " + String (columns) + " columns, 800 points");

        // ... and the note editor's strip, the event fitted and zoomed in
        fresh (true);
        applySize (1600, 1000, 1.0f);
        refresh();
        canvas.fitEvent();
        settle();
        int looked = 0, gaps = 0;
        for (int zoomed = 0; zoomed < 2; ++zoomed)
        {
            if (zoomed != 0)
                canvas.zoomTime (4.0, canvas.plotArea().getCentreX());
            settle();
            const auto im = snapshot (frame);
            const auto strip = frame.getLocalArea (&canvas, canvas.stripArea().toNearestInt());
            const int left = frame.getLocalPoint (&canvas, Point<int>()).x;
            for (const auto& n : model.state.edit->notes)
                for (int x = jmax (strip.getX() + 4, left + (int) canvas.xForTime (n.u0) + 4); x < jmin (strip.getRight() - 4, left + (int) canvas.xForTime (n.u1) - 4); ++x)
                {
                    ++looked;
                    gaps += im.getPixelAt (x, strip.getY() + 4) == pal().well ? 1 : 0;
                }
        }
        check ("the note editor's timing strip is shaded without gaps, too, fitted and zoomed in", looked > 1500 && gaps == 0,
               String (gaps) + " gaps in " + String (looked) + " columns");
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
    }

    // ---------------------------------------------------------------- the hint bar
    {
        fresh (true);
        applySize (kMinWidth, 620, 1.0f);
        refresh();
        StringArray tooLong, none;
        for (auto* c : std::initializer_list<Component*> { &view.timingKnob, &view.pitchKnob, &view.levelKnob, &view.linkButton, &view.editButton, &view.viewSwitch.simpleButton,
                                                           &view.viewSwitch.fullButton, &view.gearButton, &panel.toolMoreButton, &panel.closeButton })
        {
            const auto h = view.hintFor (c);
            if (h == MainView::simpleHint() || h.isEmpty())
                none.add (String (typeid (*c).name()));
            if (! fitsHintBar (h))
                tooLong.add (h);
        }
        check ("mouse over nothing: one sentence on what the plug-in does; every control has a hint, and each fits the bar of the narrowest window",
               view.hintFor (nullptr) == MainView::simpleHint() && fitsHintBar (MainView::simpleHint()) && none.isEmpty() && tooLong.isEmpty(),
               none.joinIntoString (", ") + tooLong.joinIntoString (" | "));
        theme->setView (ViewMode::full);
        const bool full = view.hintFor (nullptr) == MainView::defaultHint();
        theme->setView (ViewMode::simple);
        check ("the full view keeps its own text there", full && MainView::defaultHint() != MainView::simpleHint());
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
    }

    // ---------------------------------------------------------------- at rest nothing is drawn again that was not before
    {
        struct Counter : CachedComponentImage
        {
            explicit Counter (Component& c) : owner (c) {}
            void paint (Graphics& g) override { owner.paintEntireComponent (g, false); }
            bool invalidateAll() override { area.add (owner.getLocalBounds()); return true; }
            bool invalidate (const Rectangle<int>& r) override { area.add (r); return true; }
            void releaseResources() override {}
            Component& owner;
            RectangleList<int> area;
        };
        StringArray wrong;
        for (const bool editor : { false, true })
        {
            RectangleList<int> drawn[2];
            for (auto mode : { ViewMode::full, ViewMode::simple })
            {
                theme->setView (mode);
                fresh (editor);
                view.setState (model.state);
                settle();
                auto* counter = new Counter (frame);
                frame.setCachedComponentImage (counter);
                for (int i = 0; i < 20; ++i)
                {
                    view.setState (model.state);
                    view.runTimerNow();
                }
                drawn[(int) mode] = counter->area;
                frame.setCachedComponentImage (nullptr);
            }
            // (the rows of the track list, as in the full view and as ever)
            for (const auto& r : drawn[(int) ViewMode::simple])
                if (! view.trackList.getBounds().contains (r))
                    wrong.add (String (editor ? "notes " : "curves ") + r.toString());
            for (const auto& r : drawn[(int) ViewMode::full])
                if (! view.trackList.getBounds().getUnion (frame.getLocalArea (view.trackList.getParentComponent(), view.trackList.getBounds())).contains (r))
                    wrong.add (String (editor ? "full, notes " : "full, curves ") + r.toString());
        }
        check ("twenty polls without a change draw nothing again but the rows of the track list, in both views", wrong.isEmpty(), wrong.joinIntoString (", ").substring (0, 400));
        theme->setView (ViewMode::simple);
    }

    // ---------------------------------------------------------------- pictures
    struct Shot { const char* name; int w, h; float scale; };
    const Shot shots[] = { { "100", kDefaultWidth, kDefaultHeight, 1.0f }, { "200", kDefaultWidth, kDefaultHeight, 2.0f }, { "min", kMinWidth, kMinHeight, 1.0f },
                           { "panel", 1902, 402, 1.0f }, { "large", 1600, 1000, 1.0f } };
    for (auto themeId : { ThemeId::Sakura, ThemeId::Dark })
        for (auto mode : { ViewMode::simple, ViewMode::full })
            for (const bool editor : { false, true })
            {
                theme->setTheme (themeId);
                theme->setView (mode);
                fresh (true);
                model.state.params.pitchAmount = 0.7;
                model.state.params.timingAmount = 0.8;
                view.setNoteEditorOpen (editor);
                for (const auto& s : shots)
                {
                    applySize (s.w, s.h, s.scale);
                    refresh();
                    if (editor)
                        canvas.fitEvent();
                    png (String (mode == ViewMode::simple ? "simple" : "full") + (editor ? "_notes_" : "_") + String (themeName (themeId)).toLowerCase() + "_" + s.name);
                }
            }
    // Simple with settings changed in the full view, their list in the hint bar, and the original heard
    for (auto themeId : { ThemeId::Sakura, ThemeId::Dark })
    {
        theme->setTheme (themeId);
        theme->setView (ViewMode::simple);
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
        fresh (true);
        view.setNoteEditorOpen (false);
        model.state.params.detail = 0.3;
        model.state.params.transpose = 2;
        model.state.params.protect = false;
        model.state.compare = true;
        model.state.compareMode = 0;
        refresh();
        view.hintLabel.setText (view.hintFor (&view.viewSwitch.fullButton), dontSendNotification);
        png ("simple_changed_" + String (themeName (themeId)).toLowerCase());
        view.hintLabel.setText (view.hintFor (nullptr), dontSendNotification);
        // a value being typed
        model.state.compare = false;
        model.state.compareMode = 2;
        refresh();
        view.pitchKnob.slider.showTextBox();
        png ("simple_typing_" + String (themeName (themeId)).toLowerCase());
        view.pitchKnob.slider.hideTextBox (true);
        theme->setView (ViewMode::full);
        settle();
        view.transposeKnob.slider.showTextBox();
        png ("full_typing_" + String (themeName (themeId)).toLowerCase());
        view.transposeKnob.slider.hideTextBox (true);
    }
    model.stopEditing();
    theme->setTheme (ThemeId::Sakura);
    theme->setView (ViewMode::full);
    applySize (kDefaultWidth, kDefaultHeight, 1.0f);
    view.setNoteEditorOpen (true);
    model.state = sampleState();
    refresh();
    ignoreUnused (dir);
}

//==============================================================================
// the frame: header, track list, curves, knobs and hint bar. The size of letters is measured in em px, what a text program calls it
// (JUCE counts the height of a line: with Malgun Gothic 1.33 times that), at a UI scale of 100 %

/** The em size of a text as it was drawn. */
static float emOf (const DrawnText& t) { return t.height * uiFont (100.0f, t.bold).getHeightInPoints() / 100.0f; }

static void frameTests (const String& prefix, Component& frame, MainView& view, FakeModel& model,
                        const std::function<void (int, int, float)>& applySize, const std::function<void()>& settle, const CheckFn& checkFn)
{
    say ("the frame: header, track list, curves, knobs and hint bar");
    auto check = [&] (const String& what, bool ok, const String& detail = {}) { checkFn (what, ok, detail); };
    auto click = [&] (Button& b) { b.triggerClick(); settle(); };
    SharedResourcePointer<ThemeManager> theme;
    auto refresh = [&] { view.setState (model.state); settle(); };
    auto& panel = view.getNotePanel();
    auto png = [&] (const String& name)
    {
        String err;
        (void) snapshot (frame);
        check ("wrote " + name + ".png", savePng (frame, File (prefix + "_" + name + ".png"), err), err);
    };
    auto fresh = [&] (ViewMode mode, bool editor, int w, int h)
    {
        theme->setView (mode);
        model.stopEditing();
        model.state = sampleState();
        model.changes.clear();
        model.mixes.clear();
        model.state.features = feature::all;
        if (editor)
            model.startEditing (sampleEvent());
        view.setNoteEditorOpen (editor);
        applySize (w, h, 1.0f);
        refresh();
        if (editor)
            panel.canvas.fitEvent();
    };
    const std::vector<Knob*> knobs { &view.timingKnob, &view.pitchKnob, &view.levelKnob, &view.detailKnob, &view.transposeKnob, &view.fineKnob,
                                     &view.maxShiftKnob, &view.timingTolKnob, &view.pitchTolKnob };
    auto valueLabel = [] (Knob& k) -> Label&
    {
        for (auto* c : k.slider.getChildren())
            if (auto* l = dynamic_cast<Label*> (c))
                return *l;
        jassertfalse;
        return k.label;
    };
    auto dialOf = [] (const Knob& k) { return (k.isLarge() ? k.slider.dial : k.slider.getLocalBounds().withTrimmedBottom (22)).getCentre().toFloat(); };

    // the mouse: with any button, and its wheel
    auto src = Desktop::getInstance().getMainMouseSource();
    int64 clock = Time::currentTimeMillis();
    auto mouse = [&] (Component& c, Point<float> pos, Point<float> down, ModifierKeys mods, int clicks = 1)
    {
        const Time t (clock += 40);
        return MouseEvent (src, pos, mods, MouseInputSource::defaultPressure, MouseInputSource::defaultOrientation, MouseInputSource::defaultRotation,
                           MouseInputSource::defaultTiltX, MouseInputSource::defaultTiltY, &c, &c, t, down, t, clicks, pos != down);
    };
    const ModifierKeys left (ModifierKeys::leftButtonModifier), right (ModifierKeys::rightButtonModifier), middle (ModifierKeys::middleButtonModifier);
    auto turn = [&] (Component& c, Point<float> at, float deltaY, ModifierKeys mods = {}, bool smooth = false)
    {
        MouseWheelDetails w;
        w.deltaX = 0.0f;
        w.deltaY = deltaY;
        w.isReversed = w.isInertial = false;
        w.isSmooth = smooth;
        c.mouseWheelMove (mouse (c, at, at, mods, 0), w);
    };
    constexpr float kNotch = 120.0f / 512.0f;           // (Windows: 120 units, JUCE makes 0.234 of them)

    // ---------------------------------------------------------------- the size of the letters
    for (auto mode : { ViewMode::simple, ViewMode::full })
    {
        const bool simple = mode == ViewMode::simple;
        struct Group { float least = 1000.0f; String text; };
        std::map<String, Group> groups;
        StringArray small;
        int texts = 0;
        for (auto [w, h] : { std::pair<int, int> { kDefaultWidth, kDefaultHeight }, { kMinWidth, kMinHeight } })
            for (const bool editor : { false, true })
                for (const bool other : { false, true })                    // (the original is heard)
                    for (const bool second : { false, true })               // (the other row of controls, where one shows at a time)
                    {
                        fresh (mode, editor, w, h);
                        model.state.compare = other;
                        model.state.compareMode = other ? 0 : 2;
                        refresh();
                        if (second && ! view.rowToggle.isVisible())
                            continue;
                        if (view.isShowingAdvancedRow() != second && view.rowToggle.isVisible())
                            click (view.rowToggle);
                        const auto r = readTexts (frame, 1.0f);
                        const auto note = String (w) + "x" + String (h) + (editor ? ", notes" : "");
                        auto need = [&] (const Component& c, const String& what, float em, bool bold)
                        {
                            auto& g = groups[what];
                            for (const auto* t : r.in (frame, c))
                            {
                                const float is = emOf (*t);
                                if (is < g.least) { g.least = is; g.text = t->text; }
                                if (is < em - 0.05f || (bold && ! t->bold))
                                    small.addIfNotAlreadyThere (what + " \"" + t->text + "\" " + String (is, 1) + (bold && ! t->bold ? " not bold" : "") + " (" + note + ")");
                            }
                        };
                        for (auto* k : knobs)
                            if (k->isVisible())
                            {
                                need (k->label, "names", simple ? 18.0f : 14.0f, simple);
                                need (valueLabel (*k), "values", simple ? 20.0f : 14.0f, simple);
                                if (simple)
                                    need (k->caption, "captions", 15.0f, false);
                            }
                        for (auto* b : { &view.linkButton, &view.editButton })
                            if (b->isVisible())
                                need (*b, "names", simple ? 18.0f : 14.0f, simple);
                        for (auto* l : { &view.linkCaption, &view.editCaption })
                            if (l->isVisible())
                                need (*l, "captions", 15.0f, false);
                        for (auto* c : std::initializer_list<Component*> { &view.octaveLabel, &view.matchLabel, &view.flexLabel, &view.protectLabel })
                            if (c->isVisible())
                                need (*c, "names", 14.0f, false);
                        for (auto* c : std::initializer_list<Component*> { &view.octaveChoice, &view.matchChoice, &view.flexChoice, &view.protectButton })
                            if (c->isVisible())
                                need (*c, "values", 14.0f, false);
                        need (view.hintLabel, "hint bar", 15.0f, false);
                        for (const auto* row : view.trackList.rows)
                        {
                            if (! view.trackList.viewport.getViewArea().contains (row->getBounds()))
                                continue;
                            need (row->nameLabel, "tracks' names", 14.0f, true);
                            for (const auto* c : std::initializer_list<const Component*> { &row->statusLabel, &row->shareLabel, &row->pitchMix, &row->timingMix, &row->levelMix,
                                                                                          &row->allMix, &row->refButton, &row->targetButton })
                                if (c->isVisible())
                                    need (*c, "tracks' other texts", 13.0f, false);
                        }
                        const auto notes = panel.isVisible() ? frame.getLocalArea (&panel, panel.getLocalBounds()).toFloat() : Rectangle<float>();
                        for (const auto& t : r.texts)
                            if (! notes.contains (t.box.getCentre()))
                            {
                                ++texts;
                                auto& g = groups["everything"];
                                if (emOf (t) < g.least) { g.least = emOf (t); g.text = t.text; }
                                if (emOf (t) < (simple ? 13.0f : 12.5f) - 0.05f)
                                    small.addIfNotAlreadyThere ("\"" + t.text + "\" " + String (emOf (t), 1) + " (" + note + ")");
                            }
                    }
        String measured;
        for (const auto& [what, g] : groups)
            measured << what << " " << String (g.least, 1) << " (\"" << g.text << "\"), ";
        check (String (simple ? "Simple" : "Full") + ": the letters are large enough, in em px: "
                   + (simple ? "names 18 bold, values 20 bold, captions and hint bar 15, tracks' names 14 bold, everything else 13"
                             : "names and values 14, hint bar 15, tracks' names 14 bold and their other texts 13, everything else 12.5")
                   + ", at the default size and in the smallest panel",
               small.isEmpty() && texts > 100, String (small.size()) + " too small: " + small.joinIntoString (", ").substring (0, 900));
        say ("      MEASURED " + String (simple ? "Simple" : "Full") + ", em px, the smallest of each kind: " + measured + String (texts) + " texts");
    }

    // ---------------------------------------------------------------- W4: linked knobs keep their difference
    for (auto mode : { ViewMode::simple, ViewMode::full })
    {
        fresh (mode, false, kDefaultWidth, kDefaultHeight);
        auto& p = model.state.params;
        p.link = true;
        p.timingAmount = 1.0;
        p.pitchAmount = 0.6;
        refresh();
        auto& s = view.timingKnob.slider;
        const auto at = dialOf (view.timingKnob);
        s.mouseDown (mouse (s, at, at, left));
        for (const float y : { 40.0f, 140.0f, 300.0f, 200.0f, 90.0f, 0.0f })
            s.mouseDrag (mouse (s, at.translated (0.0f, y), at, left));
        s.mouseUp (mouse (s, at, at, left));
        refresh();
        const double pitch = p.pitchAmount, timing = p.timingAmount;
        // the same with the wheel, one run of it: down to 0 and up again; the partner is the one that hits its end
        for (int i = 0; i < 40; ++i)
            turn (s, at, -kNotch);
        for (int i = 0; i < 40; ++i)
            turn (s, at, kNotch);
        refresh();
        check (String (mode == ViewMode::simple ? "Simple" : "Full") + ": 연동, timing 100 % and pitch 60 %: timing down to 0 and back in one drag, and in one run of the wheel: 100 and 60 again",
               std::abs (timing - 1.0) < 0.011 && std::abs (pitch - 0.6) < 0.011 && std::abs (p.timingAmount - 1.0) < 0.011 && std::abs (p.pitchAmount - 0.6) < 0.011,
               "drag " + String (timing, 2) + " / " + String (pitch, 2) + ", wheel " + String (p.timingAmount, 2) + " / " + String (p.pitchAmount, 2));
    }

    // ---------------------------------------------------------------- W8: the selected track is in view
    for (const int count : { 8, 40 })
    {
        StringArray out;
        for (const bool editor : { false, true })
            for (auto [w, h] : { std::pair<int, int> { kDefaultWidth, kDefaultHeight }, { kMinWidth, kMinHeight }, { 1902, 402 } })
            {
                fresh (ViewMode::full, editor, w, h);
                const auto many = model.state.tracks;
                for (int i = (int) model.state.tracks.size(); i < count; ++i)
                {
                    model.state.tracks.push_back (many[1]);
                    model.state.tracks.back().name = "Track " + String (i + 1);
                }
                refresh();
                auto& list = view.trackList;
                auto inView = [&] (int i) { return list.viewport.getViewArea().contains (list.rows[i]->getBounds()); };
                const auto where = " (" + String (w) + "x" + String (h) + (editor ? ", notes)" : ")");
                model.state.selectedTrack = count - 1;                  // (the host selected an event of the last track)
                refresh();
                if (! inView (count - 1))
                    out.add ("the last one is at " + String (list.rows[count - 1]->getY()) + ", seen " + list.viewport.getViewArea().toString() + where);
                list.viewport.setViewPosition (0, 0);                   // the user looks at the first ones: the next states leave the list there
                refresh();
                refresh();
                if (list.viewport.getViewPositionY() != 0)
                    out.add ("scrolled away from under the user" + where);
                model.state.selectedTrack = count / 2;
                refresh();
                if (! inView (count / 2))
                    out.add ("the middle one is not in view" + where);
                model.state.selectedTrack = 1;
                refresh();
                if (! inView (1))
                    out.add ("the second one is not in view" + where);
                // another size: it stays in view
                model.state.selectedTrack = count - 1;
                refresh();
                applySize (w, h == kDefaultHeight ? 560 : kDefaultHeight, 1.0f);
                settle();
                if (! inView (count - 1))
                    out.add ("out of view after another size" + where);
            }
        check (String (count) + " tracks: the one that is selected is in view, the list stays where the user scrolled it, at every size", out.isEmpty(),
               out.joinIntoString ("; ").substring (0, 700));
    }

    // ---------------------------------------------------------------- W9: the tracks' roles next to the note editor, in a low window too
    for (auto mode : { ViewMode::simple, ViewMode::full })
    {
        StringArray wrong;
        for (auto [w, h] : { std::pair<int, int> { kMinWidth, kMinHeight }, { 1902, 402 }, { kMinWidth, 620 }, { kDefaultWidth, kDefaultHeight } })
        {
            fresh (mode, true, w, h);
            const auto where = " at " + String (w) + "x" + String (h);
            auto& list = view.trackList;
            if (! list.foldButton.isVisible())
            {
                wrong.add ("no button to widen the list" + where);
                continue;
            }
            const auto narrowRow = list.rows[1]->refButton.isVisible();
            click (list.foldButton);
            auto* row = list.rows[2];
            list.viewport.setViewPosition (0, row->getY());                 // (as with the wheel)
            settle();
            const auto place = view.getLocalArea (&row->refButton, row->refButton.getLocalBounds());
            const bool there = row->refButton.isVisible() && row->targetButton.isVisible()
                               && list.getBounds().contains (view.getLocalArea (row->getParentComponent(), row->getBounds()).withHeight (30));
            auto* hit = view.getComponentAt (place.getCentre());
            if (h == kMinHeight && mode == ViewMode::simple)
                png ("wide_list_min");
            const int roles = model.roleCalls;
            if (narrowRow || ! there || hit != &row->refButton)
                wrong.add ("the [Reference] button is not there to press" + where);
            else
            {
                click (row->refButton);
                refresh();
                if (model.roleCalls != roles + 1 || model.state.tracks[2].role != Role::reference)
                    wrong.add ("the [Reference] button does nothing" + where);
            }
            if (! panel.isVisible() || panel.getWidth() < 300)
                wrong.add ("the note editor is gone" + where);
            click (list.foldButton);
            if (! list.isNarrow() || list.getWidth() > 160 || ! panel.isVisible())
                wrong.add ("not narrow again" + where);
        }
        check (String (mode == ViewMode::simple ? "Simple" : "Full") + ": the note editor open: the track list can be widened to its [기준] / [보정 대상] buttons at every size, also at 900x330, and back",
               wrong.isEmpty(), wrong.joinIntoString ("; "));
    }

    // ---------------------------------------------------------------- W10: a number typed at a knob
    {
        fresh (ViewMode::full, false, kDefaultWidth, kDefaultHeight);
        struct T { Knob* knob; const char* typed; double value; };
        const double stays = -1.0e9;
        StringArray wrong;
        for (const auto& t : { T { &view.maxShiftKnob, u8"120", 120 }, { &view.maxShiftKnob, u8"１２０", 120 }, { &view.maxShiftKnob, u8"１２０ ｍｓ", 120 }, { &view.maxShiftKnob, u8"120/3", 120 },
                               { &view.maxShiftKnob, u8"120:1", 120 }, { &view.maxShiftKnob, u8"200 300", 200 }, { &view.maxShiftKnob, u8"149,8", 150 }, { &view.maxShiftKnob, u8"1,200", 20 },
                               { &view.maxShiftKnob, u8"1,200.5", 500 }, { &view.maxShiftKnob, u8"0,125", 20 }, { &view.maxShiftKnob, u8"ms", stays }, { &view.maxShiftKnob, u8"", stays },
                               { &view.fineKnob, u8"-35", -35 }, { &view.fineKnob, u8"−35", -35 }, { &view.fineKnob, u8"–35", -35 }, { &view.fineKnob, u8"—35 cent", -35 }, { &view.fineKnob, u8"－３５", -35 },
                               { &view.fineKnob, u8"＋３５", 35 }, { &view.fineKnob, u8"+12.4", 12 }, { &view.fineKnob, u8"-12,4 cent", -12 }, { &view.fineKnob, u8"- 8", -8 }, { &view.fineKnob, u8"-", stays },
                               { &view.fineKnob, u8"20-30", 20 }, { &view.transposeKnob, u8"+2 st", 2 }, { &view.transposeKnob, u8"7반음", 7 }, { &view.transposeKnob, u8"3 4", 3 }, { &view.transposeKnob, u8"99", 12 },
                               { &view.detailKnob, u8"62 %", 0.62 }, { &view.detailKnob, u8"８％", 0.08 }, { &view.detailKnob, u8"12．0", 0.12 }, { &view.detailKnob, u8"，5", 0.01 }, { &view.detailKnob, u8"무엇", stays } })
        {
            auto& s = t.knob->slider;
            const double before = 0.5 * (s.getMinimum() + s.getMaximum()) + 0.25 * (s.getMaximum() - s.getMinimum());
            s.setValue (before, sendNotificationSync);
            const double was = s.getValue();
            s.showTextBox();
            if (auto* ed = valueLabel (*t.knob).getCurrentTextEditor())
                ed->setText (ko (t.typed), true);
            else
                wrong.add ("no box to type in");
            s.hideTextBox (false);
            settle();
            const double wanted = t.value == stays ? was : t.value;
            if (std::abs (s.getValue() - wanted) > 1.0e-6)
                wrong.add (t.knob->label.getText() + " \"" + ko (t.typed) + "\": " + String (s.getValue(), 2) + ", wanted " + String (wanted, 2));
        }
        check ("numbers typed at a knob: full-width digits and signs, every kind of dash, a decimal comma, the first number only, none changes nothing", wrong.isEmpty(),
               wrong.joinIntoString ("; ").substring (0, 900));
    }

    // ---------------------------------------------------------------- W11: hints: there is one for everything, and each has room in the smallest window
    for (auto mode : { ViewMode::simple, ViewMode::full })
    {
        StringArray none, cut;
        int looked = 0;
        for (const bool editor : { false, true })
            for (const bool second : { false, true })
            {
                fresh (mode, editor, kMinWidth, second ? kDefaultHeight : kMinHeight);
                auto look = [&] (Component& c, const String& name)
                {
                    if (! c.isShowing() && ! c.isVisible())
                        return;
                    ++looked;
                    // (what the mouse finds there: a label can let it through to what is behind it)
                    auto* under = view.getComponentAt (view.getLocalPoint (&c, c.getLocalBounds().getCentre()));
                    const auto hint = view.hintFor (under);
                    if (hint.isEmpty() || hint == view.hintFor (nullptr))
                        none.addIfNotAlreadyThere (name);
                    if (! fitsBar (view, hint))
                        cut.addIfNotAlreadyThere (hint);
                };
                for (int row = 0; row < 2; ++row)
                {
                    for (auto* k : knobs)
                        if (k->isVisible())
                        {
                            look (k->label, k->label.getText());
                            look (k->slider, k->label.getText() + " (knob)");
                            look (k->caption, k->caption.getText());
                        }
                    for (const auto& [name, c] : view.layoutParts())
                        if (c->isVisible() && c != &view.hintLabel && c != &view.versionLabel && c != &view.titleLabel && c != &view.subtitleLabel && c != &panel
                            && dynamic_cast<Knob*> (c) == nullptr)
                            look (*c, name);
                    look (view.trackList.title, "the list's title");
                    for (const auto* r : view.trackList.rows)
                        if (view.trackList.viewport.getViewArea().contains (r->getBounds()))
                            for (auto* c : r->getChildren())
                                look (*c, "a track's part");
                    if (! view.rowToggle.isVisible())
                        break;
                    click (view.rowToggle);
                }
                for (const auto& t : { MainView::defaultHint(), MainView::simpleHint() })
                    if (! fitsBar (view, t))
                        cut.addIfNotAlreadyThere (t);
            }
        check (String (mode == ViewMode::simple ? "Simple" : "Full") + ": every control, caption and label has a hint, and the bar of the narrowest window has room for each",
               none.isEmpty() && cut.isEmpty() && looked > 60, String (looked) + " looked at; without a hint: " + none.joinIntoString (", ") + "; no room for: " + cut.joinIntoString (" | ").substring (0, 600));
    }

    // ---------------------------------------------------------------- D2: hearing something else is red, with white bold letters, in both themes and views
    for (auto themeId : { ThemeId::Sakura, ThemeId::Dark })
    {
        theme->setTheme (themeId);
        StringArray wrong, measured;
        for (auto mode : { ViewMode::simple, ViewMode::full })
            for (const bool editor : { false, true })
                for (int heard = 0; heard < (editor ? 2 : 1); ++heard)
                {
                    fresh (mode, editor, kDefaultWidth, kDefaultHeight);
                    model.state.compare = ! editor;
                    model.state.compareMode = heard;
                    refresh();
                    (void) readTexts (frame, 1.0f);
                    const auto r = readTexts (frame, 1.0f);
                    std::vector<Component*> marks { editor ? static_cast<Component*> (view.compareChoice.buttons[heard]) : &view.compareButton };
                    if (mode == ViewMode::simple)
                        marks.push_back (&view.listenButton);
                    for (auto* m : marks)
                    {
                        const auto ground = r.picture.getPixelAt (frame.getLocalPoint (m, Point<int> (5, m->getHeight() / 2)).x, frame.getLocalPoint (m, Point<int> (5, m->getHeight() / 2)).y);
                        const auto found = r.in (frame, *m);
                        const bool red = ground.getFloatRed() > 0.6f && ground.getFloatGreen() < 0.3f && ground.getFloatBlue() < 0.35f;
                        if (! red || found.empty())
                            wrong.add ((mode == ViewMode::simple ? "Simple" : "Full") + String (editor ? ", notes" : "") + ": the ground is " + ground.toDisplayString (false));
                        for (const auto* t : found)
                        {
                            measured.addIfNotAlreadyThere (ground.toDisplayString (false) + " " + String (t->contrast, 1) + " : 1, " + String (emOf (*t), 1) + " px");
                            if (t->colour != Colours::white || ! t->bold || t->contrast < 4.5f)
                                wrong.add ("\"" + t->text + "\" is " + t->colour.toDisplayString (true) + (t->bold ? "" : ", not bold") + ", " + String (t->contrast, 2) + " : 1");
                        }
                    }
                    // the result again: the button that is lit then is not red
                    model.state.compare = false;
                    model.state.compareMode = 2;
                    refresh();
                    if (editor)
                    {
                        const auto at = frame.getLocalPoint (view.compareChoice.buttons[2], Point<int> (5, 17));
                        const auto lit = snapshot (frame).getPixelAt (at.x, at.y);
                        if (std::abs ((int) lit.getRed() - (int) pal().buttonOn.getRed()) > 3 || std::abs ((int) lit.getGreen() - (int) pal().buttonOn.getGreen()) > 3)
                            wrong.add (ko (u8"최종 is ") + lit.toDisplayString (false));
                    }
                }
        check (String (themeName (themeId)) + ": what is heard is not the result: red with white bold letters (원본 듣기, 원본, 자동 and the mark of the Simple view)", wrong.isEmpty(),
               wrong.joinIntoString ("; ").substring (0, 700));
        say ("      MEASURED " + String (themeName (themeId)) + ": " + measured.joinIntoString (", "));
    }
    theme->setTheme (ThemeId::Sakura);

    // ---------------------------------------------------------------- D3: the count on the switch
    {
        fresh (ViewMode::simple, false, kDefaultWidth, kDefaultHeight);
        model.state.params.detail = 0.3;
        model.state.params.transpose = 2;
        refresh();
        const auto inSimple = view.viewSwitch.fullButton.getButtonText();
        theme->setView (ViewMode::full);
        settle();
        const auto inFull = view.viewSwitch.fullButton.getButtonText();
        check (ko (u8"the switch counts the changed settings while Simple is shown, 전체 (2); in the full view, which shows them, it reads 전체"),
               inSimple == ko (u8"전체 (2)") && inFull == ko (u8"전체"), inSimple + " / " + inFull);
    }

    // ---------------------------------------------------------------- the wheel, fine movement, the other mouse buttons
    // (the wheel as each system sends it: a notch in small messages is known by their size on Windows; a Mac marks them as smooth, and
    // what it does not mark is a mouse's notch, however small)
    for (const bool mac : { false, true })
    for (auto mode : { ViewMode::simple, ViewMode::full })
    {
        const ScopedValueSetter<bool> whose (mouse::FineSlider::macWheel, mac);
        StringArray wrong;
        const String name = String (mode == ViewMode::simple ? "Simple" : "Full") + (mac ? ", a Mac's wheel" : ", a wheel on Windows");
        fresh (mode, false, kDefaultWidth, kDefaultHeight);
        model.state.params.link = false;
        refresh();
        for (auto* k : knobs)
        {
            if (! k->isVisible())
                continue;
            auto& s = k->slider;
            const auto at = dialOf (*k);
            const double low = s.getMinimum() + 0.2 * (s.getMaximum() - s.getMinimum());
            auto from = [&] { s.setValue (low, sendNotificationSync); return s.getValue(); };
            auto parts = [&] (int notches, int pieces, ModifierKeys mods)
            {
                const double start = from();
                for (int i = 0; i < notches * pieces; ++i)
                    turn (s, at, kNotch / (float) pieces, mods, mac && pieces > 1);
                return s.getValue() - start;
            };
            const auto what = k->label.getText();
            const double step = s.getInterval(), whole = parts (8, 1, {}), fine = parts (8, 1, ModifierKeys (ModifierKeys::shiftModifier));
            if (! (whole > 0.1 * (s.getMaximum() - s.getMinimum())))
                wrong.add (what + ": eight notches move " + String (whole, 2));
            for (const int pieces : { 4, 30, 120 })
                if (const double w = parts (8, pieces, {}); std::abs (w - whole) > 1.6 * step)
                    wrong.add (what + ": the same in " + String (pieces) + " parts " + String (w, 2) + ", not " + String (whole, 2));
            if (mac)                                                    // (a wheel turned slowly)
            {
                const double start = from();
                for (int i = 0; i < 8; ++i)
                    turn (s, at, kNotch / 30.0f);
                if (const double slow = s.getValue() - start; slow < 7.99 * step)
                    wrong.add (what + ": eight slow notches move " + String (slow, 3) + ", less than eight steps");
            }
            for (const auto m : { ModifierKeys::shiftModifier, ModifierKeys::ctrlModifier, ModifierKeys::commandModifier })
            {
                const double f = parts (8, 1, ModifierKeys (m)), d = [&]
                {
                    const double start = from();
                    s.mouseDown (mouse (s, at, at, left));
                    s.mouseDrag (mouse (s, at.translated (0.0f, -50.0f), at, left.withFlags (m)));
                    s.mouseUp (mouse (s, at.translated (0.0f, -50.0f), at, left.withFlags (m)));
                    return s.getValue() - start;
                }();
                if (! (f > 0.0 && f <= jmax (8.0 * step + 1.0e-9, 0.2 * whole)))
                    wrong.add (what + ": eight fine notches move " + String (f, 3));
                const double usual = 50.0 / 250.0 * (s.getMaximum() - s.getMinimum());
                if (! (std::abs (d - 0.1 * usual) <= 0.6 * step + 1.0e-9))
                    wrong.add (what + ": a fine drag of 50 px moves " + String (d, 3) + ", not " + String (0.1 * usual, 3));
            }
            ignoreUnused (fine);
            // during a drag the wheel does nothing
            from();
            s.mouseDown (mouse (s, at, at, left));
            s.mouseDrag (mouse (s, at.translated (0.0f, -30.0f), at, left));
            const double held = s.getValue();
            turn (s, at, kNotch, left);
            turn (s, at, kNotch, {});
            if (s.getValue() != held)
                wrong.add (what + ": the wheel moves it during a drag");
            s.mouseUp (mouse (s, at.translated (0.0f, -30.0f), at, left));
            // the right and the middle button
            const double before = from();
            for (const auto b : { right, middle })
            {
                s.mouseDown (mouse (s, at, at, b));
                s.mouseDrag (mouse (s, at.translated (0.0f, -60.0f), at, b));
                s.mouseUp (mouse (s, at.translated (0.0f, -60.0f), at, b));
                s.mouseDoubleClick (mouse (s, at, at, b, 2));
            }
            if (s.getValue() != before)
                wrong.add (what + ": moved by another mouse button to " + String (s.getValue(), 2));
        }
        check (name + ": the knobs: a turn of the wheel is the same way in 1, 4, 30 or 120 messages a notch; Shift, Ctrl and Cmd move finely (a tenth); no wheel during a drag; "
                      "only the left button moves them",
               wrong.isEmpty(), String (wrong.size()) + ": " + wrong.joinIntoString ("; ").substring (0, 900));
    }

    // ---------------------------------------------------------------- every button, bar and row: nothing with the right or the middle button
    for (auto mode : { ViewMode::simple, ViewMode::full })
    {
        const String name = mode == ViewMode::simple ? "Simple" : "Full";
        for (const bool editor : { false, true })
        {
            StringArray moved;
            int buttons = 0;
            fresh (mode, editor, kDefaultWidth, kDefaultHeight);
            model.state.canSeek = model.playKnown = true;
            refresh();
            auto menu = std::move (view.gearButton.onClick);
            int gears = 0;
            view.gearButton.onClick = [&gears] { ++gears; };
            auto state = [&]
            {
                return String (model.paramCalls) + "," + String (model.compareCalls) + "," + String (model.roleCalls) + "," + String (model.selectCalls) + "," + String ((int) model.mixes.size()) + ","
                       + String ((int) model.changes.size()) + "," + String ((int) model.seeks.size()) + "," + String (model.starts + model.stops) + "," + String (model.undoCalls + model.redoCalls) + ","
                       + String (model.state.compareMode) + "," + String (gears) + "," + String ((int) view.isSimple()) + String ((int) view.isNoteEditorOpen()) + String ((int) view.trackList.isNarrow());
            };
            Array<Component*> all;
            collect (view, all);
            for (auto* c : all)
            {
                if (! c->isShowing() && ! c->isVisible())
                    continue;
                if (panel.isParentOf (c))
                    continue;
                auto* b = dynamic_cast<Button*> (c);
                if (b == nullptr && dynamic_cast<ShareBar*> (c) == nullptr && dynamic_cast<TrackRow*> (c) == nullptr && c != &view.curveView)
                    continue;
                bool shown = true;
                for (auto* p = c; p != &view; p = p->getParentComponent())
                    shown = shown && p->isVisible();
                if (! shown || ! c->isEnabled())
                    continue;
                ++buttons;
                const auto was = state();
                const auto at = c->getLocalBounds().getCentre().toFloat();
                for (const auto m : { right, middle })
                {
                    c->mouseDown (mouse (*c, at, at, m));
                    c->mouseDrag (mouse (*c, at.translated (9.0f, 0.0f), at, m));
                    c->mouseUp (mouse (*c, at.translated (9.0f, 0.0f), at, m));
                    c->mouseDoubleClick (mouse (*c, at, at, m, 2));
                    settle();
                }
                if (state() != was)
                    moved.add ((b != nullptr && b->getButtonText().isNotEmpty() ? b->getButtonText() : String (typeid (*c).name())) + " " + was + " -> " + state());
            }
            view.gearButton.onClick = std::move (menu);
            model.playKnown = false;
            check (name + (editor ? ", notes" : "") + ": the right and the middle button of the mouse do nothing on buttons, choices, the tracks' rows and bars and the curves",
                   moved.isEmpty() && buttons >= 12, String (buttons) + " parts; " + moved.joinIntoString ("; ").substring (0, 700));
        }
    }

    // ---------------------------------------------------------------- the settings file: "nan", and one that could not be read at first
    {
        const File shared = ThemeManager::getSettingsFile();
        const auto file = shared.getSiblingFile ("frame.settings");
        auto text = [] (const String& scale) { return "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<PROPERTIES>\n  <VALUE name=\"theme\" val=\"Dark\"/>\n  <VALUE name=\"scale\" val=\"" + scale
                                                      + "\"/>\n  <VALUE name=\"view\" val=\"full\"/>\n</PROPERTIES>\n"; };
        ThemeManager::setSettingsFileForTesting (file);
        StringArray wrong;
        for (const char* s : { "nan", "inf", "-1", "x", "", "7" })
        {
            file.replaceWithText (text (s));
            const ThemeManager t;
            if (! std::isfinite (t.getScale()) || t.getScale() < 0.75f || t.getScale() > 2.0f || t.getView() != ViewMode::full)
                wrong.add (String (s) + " -> " + String (t.getScale(), 2));
        }
        check ("a scale in the settings file that is no scale: one that can be used", wrong.isEmpty(), wrong.joinIntoString (", "));

        // half of the file was there when the window opened (another program was writing it): what is in it counts a moment later
        file.replaceWithText (text ("1.5").substring (0, 90));
        {
            ThemeManager t;
            const bool first = t.getView() == ViewMode::simple && std::abs (t.getScale() - 1.0f) < 0.01f;
            file.replaceWithText (text ("1.5"));
            MessageManager::getInstance()->runDispatchLoopUntil (1500);
            const bool later = t.getView() == ViewMode::full && std::abs (t.getScale() - 1.5f) < 0.01f && currentTheme() == ThemeId::Dark;
            // and the other way round: what the window shows is kept with the next choice when the file cannot be read
            file.replaceWithText ("<PROPERTIES><VALUE");
            t.setTheme (ThemeId::Sakura);
            const ThemeManager next;
            const bool kept = next.getView() == t.getView() && std::abs (next.getScale() - t.getScale()) < 0.01f && ThemeManager::loadSaved() == ThemeId::Sakura;
            check ("a settings file that could not be read when the window opened is read again a second later; what the window shows is saved with the next choice", first && later && kept,
                   String (first ? "" : "first ") + (later ? "" : "later ") + (kept ? "" : "kept"));
        }
        ThemeManager::setSettingsFileForTesting (shared);
        theme->setTheme (ThemeId::Sakura);
    }
    // ---------------------------------------------------------------- the same with letters 12 % wider (another system's font)
    {
        StringArray wrong;
        int looked = 0;
        setFontStretchForTesting (1.12f);
        {
            Component holder;
            holder.setLookAndFeel (&frame.getLookAndFeel());
            MainView wide (model);
            holder.addAndMakeVisible (wide);
            for (auto mode : { ViewMode::simple, ViewMode::full })
                for (const bool editor : { false, true })
                    for (auto [w, h] : { std::pair<int, int> { kMinWidth, kMinHeight }, { kMinWidth, kDefaultHeight }, { kDefaultWidth, kDefaultHeight }, { 1379, 402 }, { 1380, 402 } })
                        for (const bool seek : { false, true })
                        {
                            theme->setView (mode);
                            model.stopEditing();
                            model.state = sampleState();
                            if (editor)
                                model.startEditing (sampleEvent());
                            model.state.canSeek = seek;
                            holder.setBounds (0, 0, w, h);
                            wide.setBounds (0, 0, w, h);
                            wide.setNoteEditorOpen (editor);
                            wide.setState (model.state);
                            settle();
                            const auto where = " (" + String (w) + "x" + String (h) + (mode == ViewMode::simple ? ", Simple" : ", Full") + (editor ? ", notes)" : ")");
                            for (int row = 0; row < 2; ++row)
                            {
                                Array<Component*> all;
                                collect (wide, all);
                                for (auto* c : all)
                                    if (const auto hint = wide.hintFor (c); c != &wide.getNotePanel() && ! wide.getNotePanel().isParentOf (c) && ! fitsBar (wide, hint))
                                        wrong.addIfNotAlreadyThere ("no room for \"" + hint.substring (0, 60) + "\"" + where);
                                looked += all.size();
                                // the frame's own texts and places (the note editor is measured by its own checks)
                                std::vector<std::pair<String, Component*>> parts;
                                for (const auto& part : wide.layoutParts())
                                    if (part.second != &wide.getNotePanel())
                                        parts.push_back (part);
                                int texts = 0;
                                const auto notes = layoutProblems (wide.getNotePanel(), {}, texts);
                                for (const auto& problem : layoutProblems (wide, parts, texts))
                                    if (! notes.contains (problem))
                                        wrong.addIfNotAlreadyThere (problem + where);
                                if (! wide.rowToggle.isVisible())
                                    break;
                                click (wide.rowToggle);
                            }
                        }
            holder.setLookAndFeel (nullptr);
        }
        setFontStretchForTesting (1.0f);
        check ("letters 12 % wider: every hint fits the bar, every text its place, nothing over another part, at every size from 900x330", wrong.isEmpty() && looked > 1000,
               String (looked) + " parts; " + wrong.joinIntoString ("; ").substring (0, 900));
    }

    // ---------------------------------------------------------------- W7: whatever size the host gives, at every scale
    {
        StringArray wrong;
        const std::pair<int, int> panels[] = { { 1902, 402 }, { 1040, 402 }, { 1040, 640 }, { 1561, 330 }, { 900, 330 }, { 700, 260 }, { 2560, 300 }, { 480, 900 }, { 1, 1 } };
        for (const float chosen : kScales)
            for (const auto& [w, h] : panels)
            {
                const float s = fittingScale (chosen, w, h);
                const int lw = roundToInt ((float) w / s), lh = roundToInt ((float) h / s);
                const bool small = w < 180 || h < 66;                       // (no window at all)
                if (s > chosen + 1.0e-6f || (! small && (lw < kMinWidth || lh < kMinHeight)))
                    wrong.add (String (w) + "x" + String (h) + " at " + String (chosen, 2) + ": " + String (s, 3) + ", " + String (lw) + "x" + String (lh));
                // no smaller than it has to be
                if (! small && s < chosen - 1.0e-4f && lw > kMinWidth + 1 && lh > kMinHeight + 1)
                    wrong.add (String (w) + "x" + String (h) + " at " + String (chosen, 2) + " is drawn at " + String (s, 3));
            }
        if (std::abs (fittingScale (1.5f, 1902, 402) - 402.0f / 330.0f) > 0.001f || std::abs (fittingScale (1.0f, 1902, 402) - 1.0f) > 0.001f || std::abs (fittingScale (2.0f, 1040, 640) - 1040.0f / 900.0f) > 0.001f)
            wrong.add ("1902x402 at 150 %: " + String (fittingScale (1.5f, 1902, 402), 3));
        check ("a panel of any size at every UI scale: the view gets at least 900x330, drawn as large as that allows and never larger than chosen", wrong.isEmpty(),
               wrong.joinIntoString ("; ").substring (0, 700));

        // a new window: no larger than the screen under a title bar
        struct Screen { int w, h; float chosen; int wantW, wantH; };
        StringArray large;
        for (const auto& t : { Screen { 1920, 1040, 1.0f, 1040, 640 }, { 1920, 1040, 1.5f, 1560, 960 }, { 1920, 1040, 2.0f, 1920, 960 }, { 1366, 728, 1.5f, 1366, 648 }, { 1366, 728, 1.0f, 1040, 640 },
                               { 1024, 728, 1.0f, 1024, 640 }, { 3840, 2080, 2.0f, 2080, 1280 }, { 0, 0, 2.0f, 2080, 1280 } })
        {
            const auto size = openingSize (roundToInt (kDefaultWidth * t.chosen), roundToInt (kDefaultHeight * t.chosen), { 10, 20, t.w, t.h });
            const float s = fittingScale (t.chosen, size.x, size.y);
            if (size.x != t.wantW || size.y != t.wantH || (float) size.x / s < kMinWidth - 0.5f || (float) size.y / s < kMinHeight - 0.5f)
                large.add (String (t.w) + "x" + String (t.h) + " at " + String (t.chosen, 2) + ": " + size.toString() + ", drawn at " + String (s, 3));
        }
        check ("a new window is no larger than the screen's work area less a title bar: first the window is smaller, then what it is drawn with", large.isEmpty(), large.joinIntoString ("; "));

        // and it says so
        fresh (ViewMode::simple, false, kDefaultWidth, kDefaultHeight);
        theme->setScale (1.5f);
        view.setShownScale (1.156f);
        auto line = [&]
        {
            const auto menu = view.createSettingsMenu();
            for (PopupMenu::MenuItemIterator i (menu); i.next();)
                if (i.getItem().text.contains (ko (u8"표시 중")))
                    return i.getItem().text + (i.getItem().isEnabled ? " enabled" : "");
            return String ("-");
        };
        const auto said = line(), hint = view.hintFor (&view.gearButton);
        view.setShownScale (1.5f);
        const auto after = line(), hintAfter = view.hintFor (&view.gearButton);
        check (ko (u8"a window drawn smaller than the chosen scale says so: in the settings menu and in the gear's hint"),
               said == ko (u8"창 크기에 맞춰 116 %로 표시 중") && hint.contains (ko (u8"고른 배율 150 %는 이 창보다 커서 116 %로 보입니다")) && fitsBar (view, hint) && after == "-"
                   && ! hintAfter.contains ("116"),
               said + " / " + hint + " / " + after);
        theme->setScale (1.0f);
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
    }

    // ---------------------------------------------------------------- a pause ends a run of the wheel
    {
        fresh (ViewMode::simple, false, kDefaultWidth, kDefaultHeight);
        double now = 1.0e6;
        const auto clockBefore = view.clock;
        view.clock = [&now] { return now; };
        auto& s = view.levelKnob.slider;
        const auto at = dialOf (view.levelKnob);
        std::vector<int> steps;
        for (const double wait : { 5000.0, 650.0, 650.0, 750.0, 100.0, 5000.0 })
        {
            now += wait;
            model.changes.clear();
            turn (s, at, -kNotch);
            steps.push_back (model.changes.empty() ? -1 : model.changes.back().second);
        }
        view.clock = clockBefore;
        check ("the wheel: notches less than 0.7 s apart are one step of the history, a longer pause begins another",
               steps[0] > 0 && steps[1] == steps[0] && steps[2] == steps[0] && steps[3] != steps[0] && steps[4] == steps[3] && steps[5] != steps[4] && steps[5] > 0,
               String (steps[0]) + " " + String (steps[1]) + " " + String (steps[2]) + " " + String (steps[3]) + " " + String (steps[4]) + " " + String (steps[5]));
    }

    // ---------------------------------------------------------------- the chosen reference has no events left
    {
        StringArray wrong, shown;
        for (auto mode : { ViewMode::simple, ViewMode::full })
            for (const bool editor : { false, true })
                for (auto [w, h] : { std::pair<int, int> { kMinWidth, kMinHeight }, { kDefaultWidth, kDefaultHeight }, { 1902, 402 } })
                    for (const char* name : { u8"Lead", u8"아주 긴 이름을 가진 리드 보컬 기준 트랙 (컴핑 끝)", u8"" })
                    {
                        fresh (mode, editor, w, h);
                        model.state.tracks.erase (model.state.tracks.begin());      // (its list has only tracks with events)
                        for (auto& t : model.state.tracks)
                            t.role = Role::target;
                        model.state.selectedTrack = 0;
                        model.state.hasReference = false;
                        model.state.referenceIsEmpty = true;
                        model.state.emptyReference = ko (name);
                        model.state.canSeek = true;
                        refresh();
                        const auto text = view.statusLabel.getText(), hint = view.hintFor (&view.statusLabel);
                        shown.addIfNotAlreadyThere (text);
                        if (mode == ViewMode::simple && ! editor && w == kDefaultWidth && String (name) == "Lead")
                            png ("empty_reference");
                        const auto font = view.statusLabel.getLookAndFeel().getLabelFont (view.statusLabel);
                        if (! text.contains (ko (u8"비어 ")) || ! text.startsWith (ko (u8"기준 트랙")) || GlyphArrangement::getStringWidth (font, text) > (float) view.statusLabel.getWidth()
                            || ! hint.contains (ko (u8"이벤트가 없어")) || ! hint.contains (ko (u8"원본")) || ! fitsBar (view, hint))
                            wrong.addIfNotAlreadyThere (String (w) + "x" + String (h) + ": " + text + " / " + hint);
                    }
        // the usual text when no track was chosen at all
        fresh (ViewMode::full, false, kDefaultWidth, kDefaultHeight);
        model.state.hasReference = false;
        refresh();
        check (ko (u8"the chosen reference track is empty: the status line says so (\"") + shown[0] + "\") and the hint what plays and what to do", wrong.isEmpty() && shown.size() >= 3
                   && ! view.statusLabel.getText().contains (ko (u8"비어 ")),
               wrong.joinIntoString ("; ").substring (0, 700));
        say ("      SHOWN " + shown.joinIntoString (" | "));
    }

    // ---------------------------------------------------------------- the line at a track's value keeps off the letters of its bar
    {
        std::vector<std::pair<int, int>> sizes;                     // (as the bars are in the list: the narrow list's, the wide one's)
        for (const bool editor : { false, true })
        {
            fresh (ViewMode::full, editor, kDefaultWidth, kDefaultHeight);
            for (const auto* row : view.trackList.rows)
                for (const auto* b : { &row->pitchMix, &row->timingMix, &row->levelMix, &row->allMix })
                    if (b->isVisible() && std::find (sizes.begin(), sizes.end(), std::pair<int, int> (b->getWidth(), b->getHeight())) == sizes.end())
                        sizes.push_back ({ b->getWidth(), b->getHeight() });
        }
        StringArray struck, lost, high;
        int looked = 0;
        float least = 1000.0f;
        for (auto themeId : { ThemeId::Sakura, ThemeId::Dark })
        {
            theme->setTheme (themeId);
            const auto& colours = paletteFor (themeId);
            for (const auto& [w, h] : sizes)
                for (const char* mixed : { "", u8"100·70·30", u8"5·100·60" })
                    for (const float scale : { 1.0f, 2.0f })
                    {
                        Component holder;
                        holder.setLookAndFeel (&frame.getLookAndFeel());
                        ShareBar bar (ko (u8"박자"));
                        holder.addAndMakeVisible (bar);
                        holder.setSize (roundToInt ((float) w * scale), roundToInt ((float) h * scale));
                        bar.setBounds (0, 0, w, h);
                        bar.setTransform (AffineTransform::scale (scale));
                        for (int percent = 0; percent <= 100; ++percent)
                        {
                            bar.show (0.01 * percent, ko (mixed));
                            const auto r = readTexts (holder, scale);
                            const auto at = String (percent) + " %" + (*mixed != 0 ? " (three values)" : "") + ", " + String (w) + " px at " + String (scale, 0) + ", " + themeName (themeId);
                            // how far a pixel is on the way from the bar's ground to the accent: the fill goes 0.24 of it
                            const auto ground = colours.button, accent = colours.accent;
                            const float dr = accent.getFloatRed() - ground.getFloatRed(), dg = accent.getFloatGreen() - ground.getFloatGreen(), db = accent.getFloatBlue() - ground.getFloatBlue();
                            auto share = [&] (Colour c)
                            {
                                return ((c.getFloatRed() - ground.getFloatRed()) * dr + (c.getFloatGreen() - ground.getFloatGreen()) * dg + (c.getFloatBlue() - ground.getFloatBlue()) * db)
                                       / (dr * dr + dg * dg + db * db);
                            };
                            for (const auto& t : r.texts)
                            {
                                ++looked;
                                if (const float off = t.box.getCentreY() / scale - 0.5f * (float) h; t.text == bar.name && std::abs (off) > 0.75f)
                                    high.addIfNotAlreadyThere (String (off, 1) + " px, " + String (h) + " px high at " + String (scale, 0));
                                const auto area = t.box.expanded (0.5f * scale, 0.0f).getSmallestIntegerContainer().getIntersection (r.behind.getBounds());
                                float most = 0.0f;
                                for (int y = area.getY(); y < area.getBottom(); ++y)
                                    for (int x = area.getX(); x < area.getRight(); ++x)
                                        most = jmax (most, share (r.behind.getPixelAt (x, y)));
                                if (most > 0.30f)
                                    struck.addIfNotAlreadyThere ("\"" + t.text + "\" (rows " + String (t.box.getY() / scale, 1) + " to " + String (t.box.getBottom() / scale, 1) + " of " + String (h) + ") at " + at);
                            }
                            // ... and the value can still be read off: the line, or its two ends, in the accent colour itself
                            if (percent >= 3)
                            {
                                const float is = (float) pixelsOf (r.behind, r.behind.getBounds(), accent) / (scale * scale);
                                least = jmin (least, is);
                                if (is < 8.0f)
                                    lost.add (String (is, 1) + " px at " + at);
                            }
                        }
                        holder.setLookAndFeel (nullptr);
                    }
        }
        theme->setTheme (ThemeId::Sakura);
        check (ko (u8"a track's bars (음정, 박자, 레벨, 믹스): the line at the value never stands in the letters or digits, for every value 0 to 100 %, in both themes"),
               struck.isEmpty() && looked > 3000 && sizes.size() >= 2,
               String (looked) + " texts, " + String (sizes.size()) + " sizes, " + String (struck.size()) + " struck: " + struck.joinIntoString ("; ").substring (0, 700));
        check ("a track's bars: the letters of the name are in the middle, not a pixel above or below it", high.isEmpty(), high.joinIntoString ("; "));
        check ("a track's bars: the line at the value, or its two ends above and below the letters, is there for every value from 3 % on (8 px of the accent colour at least)", lost.isEmpty(),
               "least " + String (least, 1) + " px, " + String (lost.size()) + " lost: " + lost.joinIntoString ("; ").substring (0, 500));
    }

    // ---------------------------------------------------------------- one word, one meaning: the header's buttons and those of the note editor's rows below it
    {
        StringArray twice;
        int looked = 0;
        for (auto mode : { ViewMode::simple, ViewMode::full })
            for (auto [w, h] : { std::pair<int, int> { kMinWidth, kMinHeight }, { kDefaultWidth, kDefaultHeight }, { 1902, 402 }, { 1600, 1000 } })
            {
                fresh (mode, true, w, h);
                Array<Component*> all;
                collect (view, all);
                std::map<String, int> above, below;
                for (auto* c : all)
                    if (auto* b = dynamic_cast<TextButton*> (c); b != nullptr && b->isShowing() == frame.isShowing() && b->isVisible() && b->getButtonText().isNotEmpty())
                    {
                        bool seen = true;
                        for (Component* k = b; k != nullptr && k != &view; k = k->getParentComponent())
                            seen = seen && k->isVisible();
                        const bool inEditor = panel.isParentOf (b);
                        if (! seen || (inEditor ? panel.inspectorView.isParentOf (b) || panel.macroPanel.isParentOf (b) || panel.scaleChooser.isParentOf (b)
                                                : view.getLocalArea (b, b->getLocalBounds()).getBottom() > panel.getY()))
                            continue;
                        ++looked;
                        ++(inEditor ? below : above)[b->getButtonText()];
                    }
                for (const auto& [text, n] : above)
                    if (below.count (text) > 0)
                        twice.addIfNotAlreadyThere ("\"" + text + "\" " + (mode == ViewMode::simple ? "Simple" : "Full") + " " + String (w) + "x" + String (h));
            }
        check ("no button of the note editor's rows says the same as one of the header right above it", twice.isEmpty() && looked > 80,
               String (looked) + " buttons; " + twice.joinIntoString (", "));
    }

    // ---------------------------------------------------------------- the notice (an ordinary insert)
    {
        StringArray wrong;
        Component holder;
        holder.setLookAndFeel (&frame.getLookAndFeel());
        NoticeView notice;
        holder.addAndMakeVisible (notice);
        for (auto [w, h] : { std::pair<int, int> { kMinWidth, kMinHeight }, { kDefaultWidth, kDefaultHeight } })
        {
            holder.setBounds (0, 0, w, h);
            notice.setBounds (0, 0, w, h);
            settle();
            const auto r = readTexts (holder, 1.0f);
            int texts = 0;
            for (const auto& problem : layoutProblems (notice, notice.layoutParts(), texts))
                wrong.add (problem);
            if (keyNames (notice.bodyLabel.getText()) != notice.bodyLabel.getText())
                wrong.add ("a key by the name it does not have on this computer");      // (on a Mac: Option, as in its manual)
            float bottom = 0.0f;
            for (const auto& t : r.texts)
            {
                const float least = notice.versionLabel.getBounds().toFloat().contains (t.box.getCentre()) ? 13.0f : 15.0f;
                if (emOf (t) < least - 0.05f || t.contrast < 4.5f)
                    wrong.add ("\"" + t.text + "\" " + String (emOf (t), 1) + " px, " + String (t.contrast, 1) + " : 1");
                if (notice.bodyLabel.getBounds().toFloat().contains (t.box.getCentre()))
                    bottom = jmax (bottom, t.box.getBottom());
            }
            const auto lines = StringArray::fromLines (notice.bodyLabel.getText()).size();
            const float needs = (float) lines * notice.bodyLabel.getFont().getHeight();
            if (r.texts.size() < 8 || needs > (float) notice.bodyLabel.getHeight() + 0.5f)
                wrong.add ("the text needs " + String (needs, 0) + " px, there are " + String (notice.bodyLabel.getHeight()));
        }
        holder.setLookAndFeel (nullptr);
        check ("the notice of an ordinary insert: letters of 15 px at least, 4.5 : 1, all of it in view at 900x330", wrong.isEmpty(), wrong.joinIntoString ("; ").substring (0, 700));
    }

    model.stopEditing();
    theme->setTheme (ThemeId::Sakura);
    theme->setView (ViewMode::full);
    applySize (kDefaultWidth, kDefaultHeight, 1.0f);
    view.setNoteEditorOpen (true);
    model.state = sampleState();
    refresh();
    ignoreUnused (png);
}

//==============================================================================
/** A harmony voice with a key change under it: eight notes a third above the reference's, from 2.9 s of the event (14.9 s of the song) on a
    tone higher, and one where the reference rests; the third one may be meant to be another note. */
static FakeEvent harmonyEvent()
{
    auto e = sampleEvent();
    for (auto& p : e.pins)
        p = {};
    e.count = 3;
    e.index = 0;
    for (auto& g : e.ghosts)
        if (g.u0 > 2.9)
            g.centre += 200.0f;
    for (auto& r : e.rec)
        if (r.t0 > 2.9)
            r.centre += 200.0f;
    return e;
}

static void harmonyDecorate (EditView& v)
{
    const auto key = [] (int tonic) { EditScale s; s.type = EditScale::Type::major; s.key = tonic; return s; };
    v.songKeys = { { -1.0e9, key (2) }, { 2.9, key (4) } };                    // D major, E major
    for (size_t i = 0; i < v.notes.size(); ++i)
    {
        auto& n = v.notes[i];
        n.harmony = true;
        n.harmonyAlone = i + 1 == v.notes.size();
        n.harmonySteps = n.harmonyAlone ? 0 : 2;
        n.harmonyUnsure = i == 2;
    }
}

static ViewState harmonyState()
{
    auto s = sampleState();
    auto done = [] (const String& name, uint32 colour, harmony::Mode m, float voice, float twice, int steps, float share)
    {
        TrackView t;
        t.name = name;
        t.colour = Colour (colour);
        t.hasColour = true;
        t.role = Role::target;
        t.state = TrackState::done;
        t.progress = 1.0f;
        t.numRegions = t.doneRegions = 3;
        t.matchedShare = 0.94f;
        t.mix.harmony = m;
        t.harmonySeconds = voice;
        t.doubleSeconds = twice;
        t.harmonySteps = steps;
        t.harmonyShare = share;
        return t;
    };
    using M = harmony::Mode;
    s.tracks = { s.tracks[0],
                 done ("Harmony High", 0xffe0457b, M::automatic, 41.0f, 1.0f, 2, 0.93f),
                 done ("Harmony Low", 0xff8a5bd5, M::on, 38.0f, 0.0f, -5, 0.71f),
                 done ("Double R", 0xff2f9e8f, M::automatic, 0.0f, 43.0f, 0, 0.0f),
                 done ("Harmony 3", 0xffd58a3b, M::automatic, 12.0f, 20.0f, -2, 0.88f),
                 done ("Double 2", 0xff5b8ad5, M::off, 0.0f, 0.0f, 0, 0.0f),
                 sampleState().tracks[2] };
    s.features = feature::all;
    s.selectedTrack = 1;
    s.songKeys = { { 0.0, 2, false, false }, { 14.9, 4, false, false } };
    s.curvesSongStart = 9.0;
    return s;
}

static void harmonyTests (const String& prefix, Component& frame, MainView& view, FakeModel& model,
                          const std::function<void (int, int, float)>& applySize, const std::function<void()>& settle, const CheckFn& checkFn)
{
    say ("harmony voices and the song's keys");
    auto check = [&] (const String& what, bool ok, const String& detail = {}) { checkFn (what, ok, detail); };
    auto click = [&] (Button& b) { b.triggerClick(); settle(); };
    SharedResourcePointer<ThemeManager> theme;
    auto& panel = view.getNotePanel();
    auto& canvas = panel.canvas;
    auto refresh = [&] { view.setState (model.state); settle(); };
    auto png = [&] (const String& name)
    {
        String err;
        (void) snapshot (frame);
        check ("wrote " + name + ".png", savePng (frame, File (prefix + "_" + name + ".png"), err), err);
    };
    auto fresh = [&] (ViewMode mode, bool editor, int w, int h)
    {
        theme->setView (mode);
        model.stopEditing();
        model.state = harmonyState();
        model.changes.clear();
        model.mixes.clear();
        model.keyCalls.clear();
        model.finds = 0;
        if (editor)
        {
            model.decorate = harmonyDecorate;
            model.startEditing (harmonyEvent());
        }
        view.setNoteEditorOpen (editor);
        applySize (w, h, 1.0f);
        refresh();
        if (editor)
            canvas.fitEvent();
    };
    auto problemsNow = [&]
    {
        int texts = 0;
        auto p = layoutProblems (view, view.layoutParts(), texts);
        p.addArray (layoutProblems (panel, panel.layoutParts(), texts));
        (void) snapshot (frame);
        if (canvas.isShowing())
            p.addArray (canvasTextProblems (canvas));
        return p;
    };
    auto itemsOf = [] (const PopupMenu& m)
    {
        String s;
        for (PopupMenu::MenuItemIterator it (m); it.next();)
        {
            const auto& i = it.getItem();
            s << (i.isSectionHeader ? "#" : "") << (i.isSeparator ? "-" : i.text) << (i.isTicked ? "*" : "") << (i.isEnabled || i.isSeparator ? "" : "!") << "|";
        }
        return s;
    };

    // ---------------------------------------------------------------- pictures; every size, both views and themes: nothing cut or over another
    {
        StringArray wrong;
        for (auto themeId : { ThemeId::Sakura, ThemeId::Dark })
            for (auto mode : { ViewMode::simple, ViewMode::full })
                for (const bool editor : { false, true })
                {
                    theme->setTheme (themeId);
                    const String name = String (mode == ViewMode::simple ? "simple" : "full") + (editor ? "_notes" : "") + "_" + String (themeName (themeId)).toLowerCase();
                    for (auto [w, h] : { std::pair<int, int> { kDefaultWidth, kDefaultHeight }, { kMinWidth, kMinHeight }, { kMinWidth, 440 }, { 1000, 380 }, { 1200, 700 }, { 1902, 402 } })
                        for (int keys : { 2, 5, 1, 0 })
                        {
                            if (keys != 2 && (themeId != ThemeId::Sakura || editor))
                                continue;
                            fresh (mode, editor, w, h);
                            if (keys == 5)
                            {
                                model.state.songKeys = { { 0.0, 1, true, true }, { 61.0, 3, false, false }, { 92.4, 10, true, false }, { 125.0, 6, true, true }, { 180.5, 8, false, false } };
                                model.state.songKeysByHand = true;
                            }
                            else if (keys < 2)
                                model.state.songKeys.resize ((size_t) keys);
                            refresh();
                            if (keys == 2 && w == kDefaultWidth)
                                png ("harmony_" + name);
                            if (keys == 5 && w == kDefaultWidth)
                                png ("harmony_keys_" + name);
                            if (keys == 2 && w == kMinWidth && h == kMinHeight)
                                png ("harmony_" + name + "_min");
                            for (const auto& p : problemsNow())
                                wrong.addIfNotAlreadyThere (p + " (" + name + ", " + String (w) + "x" + String (h) + ", " + String (keys) + " keys)");
                        }
                }
        theme->setTheme (ThemeId::Sakura);
        check ("harmony tracks and keys, both views and themes, six sizes: nothing outside, overlapping or cut off", wrong.isEmpty(),
               String (wrong.size()) + " wrong: " + wrong.joinIntoString ("; ").substring (0, 1200));
    }

    // ---------------------------------------------------------------- the tracks: what was found, and what is chosen
    {
        fresh (ViewMode::full, false, kDefaultWidth, kDefaultHeight);
        StringArray says;
        for (auto* r : view.trackList.rows)
            says.add (r->harmonyButton.isVisible() ? r->harmonyButton.getButtonText() : String ("-"));
        const auto want = StringArray { "-", ko (u8"자동: 3도 위"), ko (u8"화음: 6도 아래"), ko (u8"자동: 더블"), ko (u8"자동: 일부 3도 아래"), ko (u8"더블"), ko (u8"자동") };
        check ("each target's button says what it sings and how that was decided; the reference has none", says == want, says.joinIntoString (" | "));
        auto& row = *view.trackList.rows[1];
        const auto before = itemsOf (row.createHarmonyMenu());
        check ("its menu: automatic (with what was found, ticked), double, harmony",
               before == ko (u8"자동 — 기준과 비교해서 정하기 (3도 위)*|더블 — 기준과 같은 음에 맞추기|화음 — 기준과 어울리는 음에 맞추기|"), before);
        const auto hint = view.hintFor (&row.harmonyButton);
        check ("its hint names the interval sung most and its share", hint.contains (ko (u8"3도 위 (93 %)")) && hint.contains (shareText (0.94f)) && fitsBar (view, hint), hint);
        row.harmonyMenuChosen (TrackRow::kHarmonyDouble);
        const bool sent = model.mixes.size() == 1 && model.mixes[0].track == 1 && model.mixes[0].mix.harmony == harmony::Mode::off
                          && model.mixes[0].mix.pitch == 1.0 && row.harmonyButton.getButtonText() == ko (u8"더블");
        refresh();
        row.harmonyMenuChosen (TrackRow::kHarmonyDouble);                        // (already so: nothing is sent)
        row.harmonyMenuChosen (0);                                               // (the menu left without a choice)
        const bool quiet = model.mixes.size() == 1;
        row.harmonyMenuChosen (TrackRow::kHarmonyVoice);
        refresh();
        check ("a choice goes to the model once, as a step of its own; the button shows it at once",
               sent && quiet && model.mixes.size() == 2 && model.mixes[1].mix.harmony == harmony::Mode::on && model.mixes[1].gesture != model.mixes[0].gesture
                   && row.harmonyButton.getButtonText() == ko (u8"화음: 3도 위"),
               String ((int) model.mixes.size()) + " calls, " + row.harmonyButton.getButtonText());
        // the hints of every state fit the bar
        StringArray cut;
        for (auto mode : { harmony::Mode::off, harmony::Mode::automatic, harmony::Mode::on })
            for (int steps : { 0, 2, -5, 7, -14 })
                for (int alone : { 0, 12 })
                {
                    auto t = model.state.tracks[1];
                    t.mix.harmony = mode;
                    t.harmonySteps = steps;
                    t.pitchOnlyRegions = alone;
                    if (! fitsBar (view, harmonyHint (t)))
                        cut.add (harmonyHint (t));
                }
        check ("every hint of the button fits the hint bar", cut.isEmpty(), cut.joinIntoString (" | "));
    }

    // ---------------------------------------------------------------- the song's keys in the header
    {
        fresh (ViewMode::full, false, kDefaultWidth, kDefaultHeight);
        const auto text = view.keyButton.getButtonText();
        check ("the header says the song's keys and where they change", view.keyButton.isVisible() && ! view.subtitleLabel.isVisible() && text == ko (u8"조: D 장조 → 0:14 E 장조"), text);
        check ("its hint: found, where, and what it is for", view.hintFor (&view.keyButton).contains (ko (u8"0:14 E 장조")) && fitsBar (view, view.hintFor (&view.keyButton)),
               view.hintFor (&view.keyButton));
        model.playKnown = true;
        model.playAt = 40.0;
        const auto menu = view.createKeyMenu();
        const auto items = itemsOf (menu);
        check ("its menu: each key with where it begins, one from the play position on, found again (only for keys set by hand)",
               items == ko (u8"#곡의 조 (자동으로 찾음)|처음부터: D 장조|0:14부터: E 장조|-|재생 위치(0:40)부터 다른 조로|-|자동으로 다시 찾기!|"), items);
        int choices = 0, ticked = 0;
        for (PopupMenu::MenuItemIterator it (menu, true); it.next();)
        {
            choices += it.getItem().itemID >= MainView::kKeyBase ? 1 : 0;
            ticked += it.getItem().isTicked ? 1 : 0;
        }
        // section 0 becomes B minor (choice 12 + 11)
        view.keyMenuChosen (MainView::kKeyBase + 12 + 11);
        const bool first = model.keyCalls.size() == 1 && model.keyCalls[0].first == std::vector<SongKey> { { 0.0, 2, true, false }, { 14.9, 4, false, false } };
        check ("24 keys for each, the present one ticked; another key for the first part", choices == 49 && ticked == 2 && first,
               String (choices) + " choices, " + String (ticked) + " ticked, " + String ((int) model.keyCalls.size()) + " calls");
        model.state.songKeysByHand = true;
        model.state.songKeys = { { 0.0, 2, false, false }, { 14.9, 4, false, false } };
        refresh();
        (void) view.createKeyMenu();
        view.keyMenuChosen (MainView::kKeyHere + 5);                             // F major from 0:40 on
        const bool added = model.keyCalls.size() == 2 && model.keyCalls[1].first == std::vector<SongKey> { { 0.0, 2, false, false }, { 14.9, 4, false, false }, { 40.0, 5, false, false } };
        (void) view.createKeyMenu();
        view.keyMenuChosen (MainView::kKeyBase + MainView::kKeyStride + MainView::kKeyRemove);
        const bool gone = model.keyCalls.size() == 3 && model.keyCalls[2].first == std::vector<SongKey> { { 0.0, 2, false, false } };
        model.playAt = 14.92;
        (void) view.createKeyMenu();
        view.keyMenuChosen (MainView::kKeyHere + 7);                             // (at the change itself: that one becomes G major)
        const bool replaced = model.keyCalls.size() == 4 && model.keyCalls[3].first.size() == 2 && model.keyCalls[3].first[1].scale == 7;
        const auto handMenu = itemsOf (view.createKeyMenu());
        view.keyMenuChosen (MainView::kKeyFind);
        view.keyMenuChosen (0);
        check ("a change put in at the play position, one taken out, one replaced, all found again", added && gone && replaced && model.finds == 1
               && model.keyCalls.size() == 4 && handMenu.startsWith (ko (u8"#곡의 조 (직접 정함)|")) && handMenu.endsWith (ko (u8"자동으로 다시 찾기|"))
               && view.keyButton.getButtonText().startsWith (ko (u8"조(직접 정함): D 장조")),
               handMenu + " " + view.keyButton.getButtonText());
        model.playKnown = false;
        // nothing known: the subtitle; something else is heard in the Simple view: both have a place
        model.state.songKeys.clear();
        refresh();
        const bool none = ! view.keyButton.isVisible() && view.subtitleLabel.isVisible();
        fresh (ViewMode::simple, false, kDefaultWidth, kDefaultHeight);
        const bool alone = view.keyButton.isVisible() && ! view.listenButton.isVisible();
        model.state.compare = true;
        refresh();
        check ("without a key the subtitle stands there; beside the Simple view's mark of what is heard there is room for both",
               none && alone && view.listenButton.isVisible() && view.keyButton.isVisible() && view.keyButton.getX() >= view.listenButton.getRight(),
               view.keyButton.getBounds().toString() + " " + view.listenButton.getBounds().toString());
        model.state.compare = false;
    }

    // ---------------------------------------------------------------- the pictures of the README (docs/screenshot*.png): a lead, a harmony, a double
    for (auto themeId : { ThemeId::Sakura, ThemeId::Dark })
        for (auto [mode, editor] : { std::pair<ViewMode, bool> { ViewMode::simple, false }, { ViewMode::full, false }, { ViewMode::full, true } })
        {
            if (editor && themeId == ThemeId::Dark)
                continue;
            theme->setTheme (themeId);
            fresh (mode, editor, kDefaultWidth, kDefaultHeight);
            if (! editor)
                model.startEditing (harmonyEvent());                             // ([음 편집] has something to open)
            auto& t = model.state.tracks;
            t = { t[0], t[1], t[3] };
            t[1].name = "Harmony";
            t[2].name = "Double";
            t[2].matchedShare = 0.91f;
            t[2].mix.timing = 0.7;
            model.state.params.timingAmount = model.state.params.pitchAmount = 0.8;
            applySize (kDefaultWidth, kDefaultHeight, 2.0f);
            refresh();
            if (editor)
                canvas.fitEvent();
            png (String ("readme_") + (editor ? "harmony" : (mode == ViewMode::simple ? "simple_" : "full_") + String (themeName (themeId)).toLowerCase()));
        }
    theme->setTheme (ThemeId::Sakura);

    // ---------------------------------------------------------------- the curves and the note editor
    {
        fresh (ViewMode::full, false, kDefaultWidth, kDefaultHeight);
        (void) snapshot (frame);
        check ("the curve view: a line where the key changes, the name of each", view.curveView.lastKeyLines == 1 && view.curveView.lastKeyNames == 2,
               String (view.curveView.lastKeyLines) + " lines, " + String (view.curveView.lastKeyNames) + " names");
        fresh (ViewMode::full, true, kDefaultWidth, kDefaultHeight);
        (void) snapshot (frame);
        const auto st = canvas.lastPaint();
        check ("the note editor: a line where the key changes, both names, the lanes off each key shaded, one doubtful note marked",
               st.keyLines == 1 && st.keyNames == 2 && st.scaleLanes > 0 && st.offScaleLanes > 0 && st.unsureMarks == 1 && panel.scaleButton.getButtonText() == ko (u8"스케일: 곡의 조"),
               String (st.keyLines) + " lines, " + String (st.keyNames) + " names, " + String (st.scaleLanes) + " + " + String (st.offScaleLanes) + " lanes, "
                   + String (st.unsureMarks) + " marks, " + panel.scaleButton.getButtonText());
        // the shade itself: G (in D major, off E major) in the lane left and right of the line
        {
            const auto im = snapshot (frame);
            const auto at = [&] (double u, double cents)
            {
                const auto p = frame.getLocalPoint (&canvas, Point<float> (canvas.xForTime (u), canvas.yForCents (cents)));
                return im.getPixelAt (roundToInt (p.x), roundToInt (p.y));
            };
            const auto free = at (2.86, 7920.0), shaded = at (2.94, 7920.0), in = at (2.94, 8120.0);
            check ("G is one of D major's notes and none of E major's: its lane is shaded from the change on",
                   canvas.yForCents (7920.0) > 4.0f ? free != shaded && in != shaded : true, free.toString() + " " + shaded.toString() + " " + in.toString());
        }
        // 맞춤 스케일 and 음정 맞춤 go by the key where the note is
        click (*panel.snapChoice.buttons[(int) SnapMode::scale]);
        canvas.setTool (EditTool::select);
        auto snapped = [&] (int note, double cents)
        {
            model.ev.pins[(size_t) note].set = prop::centre;
            model.ev.pins[(size_t) note].centre = cents;
            model.publish();
            refresh();
            canvas.beginGesture (canvas.noteBox (note).getCentre(), {}, 2);
            refresh();
            return model.lastApplied.changes.empty() ? 0.0 : model.lastApplied.changes[0].centre;
        };
        const double inD = snapped (1, 7520.0), inE = snapped (5, 7520.0);        // D#5 + 20: E of D major; D# of E major
        ui::PitchMacro m;
        m.target = ui::PitchMacro::Target::scale;
        m.includeEdited = true;
        m.selectionOnly = false;
        for (int i : { 1, 5 })
        {
            model.ev.pins[(size_t) i].set = prop::centre;
            model.ev.pins[(size_t) i].centre = 7520.0;
        }
        model.publish();
        refresh();
        double macroD = 0.0, macroE = 0.0;
        const auto macro = canvas.pitchMacroCommand (m);
        for (const auto& c : macro.changes)
        {
            if (c.index == 1)
                macroD = c.centre;
            if (c.index == 5)
                macroE = c.centre;
        }
        check ("맞춤 '스케일' and 음정 맞춤 take the notes of the key the note lies in", inD == 7600.0 && inE == 7500.0 && macroD == 7600.0 && macroE == 7500.0,
               String (inD, 1) + " " + String (inE, 1) + " " + String (macroD, 1) + " " + String (macroE, 1));

        // the inspector: the interval; a doubtful one; several
        fresh (ViewMode::full, true, kDefaultWidth, kDefaultHeight);
        auto& insp = panel.inspector;
        auto said = [&] (std::vector<int> notes)
        {
            canvas.setSelection (notes);
            settle();
            const auto t = insp.gatedNote.isVisible() ? insp.gatedNote.getText() : String ("-");
            for (const auto& p : problemsNow())
                check ("inspector with " + t, false, p);
            if (! fitsBar (view, view.hintFor (&insp.gatedNote)))
                check ("the hint of " + t + " fits", false, view.hintFor (&insp.gatedNote));
            return t;
        };
        const auto one = said ({ 0 }), doubt = said ({ 2 });
        png ("harmony_note_unsure");
        const auto alone = said ({ 8 }), same = said ({ 0, 1 }), mixed = said ({ 0, 8 }), withDoubt = said ({ 1, 2, 3 });
        check ("the inspector says what a chosen note sings against the reference, and which is not certain",
               one == ko (u8"화음: 3도 위") && doubt == ko (u8"화음: 3도 위 (확실하지 않음)") && alone == ko (u8"화음 (기준이 쉬는 곳)") && same == one
                   && mixed == ko (u8"화음: 음마다 다름") && withDoubt == ko (u8"화음: 확실하지 않은 음 1개"),
               StringArray { one, doubt, alone, same, mixed, withDoubt }.joinIntoString (" | "));
        const auto over = canvas.hoverHintAt (canvas.noteBox (2).getCentre()), overSure = canvas.hoverHintAt (canvas.noteBox (1).getCentre());
        check ("hovered, too", over.contains (ko (u8"확실하지 않습니다")) && overSure.contains (ko (u8"화음: 3도 위")) && ! overSure.contains (ko (u8"확실하지"))
               && fitsBar (view, over) && fitsBar (view, overSure), over);
        // set by hand: no longer in doubt
        canvas.setSelection ({ 2 });
        canvas.nudgePitch (100.0);
        refresh();
        (void) snapshot (frame);
        check ("its pitch set by hand: the mark is gone", canvas.lastPaint().unsureMarks == 0 && insp.gatedNote.getText() == ko (u8"화음: 3도 위"), insp.gatedNote.getText());

        // the scale chooser: without a scale of its own the track goes by the song's keys
        auto& sc = panel.scaleChooser;
        click (panel.scaleButton);
        refresh();
        const auto title = [&] { for (auto* c : sc.getChildren()) if (auto* l = dynamic_cast<Label*> (c)) if (l->getText().startsWith (ko (u8"스케일 —"))) return l->getText(); return String(); };
        const auto noScale = title();
        const bool follows = canvas.followsSongKeys() && sc.noneButton.getButtonText() == ko (u8"곡의 조대로") && sc.typeButton.getButtonText() == ko (u8"곡의 조");
        for (const auto& p : problemsNow())
            check ("the scale chooser with the song's keys", false, p);
        png ("harmony_scale_chooser");
        click (*sc.keyButtons[9]);
        (void) snapshot (frame);
        const bool own = ! canvas.followsSongKeys() && canvas.lastPaint().keyLines == 0 && title() == ko (u8"스케일 — A 장조");
        click (sc.noneButton);
        const bool back = canvas.followsSongKeys();
        click (sc.cancelButton);
        refresh();
        check ("the scale chooser: 곡의 조대로 unless a key is chosen", follows && noScale == ko (u8"스케일 — 곡의 조대로") && own && back, noScale + " | " + title());
        // the track view: the keys lie on the song's time
        model.others = { harmonyEvent() };
        model.others[0].id = 9;
        model.others[0].songStart = 20.0;
        panel.setTrackView (true);
        refresh();
        canvas.fitEvent();
        (void) snapshot (frame);
        check ("the track view: the change where it is in the song", canvas.lastPaint().keyLines == 1 && std::abs (canvas.shownEdit()->songKeyAt (2.95).key - 4) == 0
               && canvas.shownEdit()->songKeyAt (2.85).key == 2, String (canvas.lastPaint().keyLines) + " lines");
        png ("harmony_track_view");
        panel.setTrackView (false);
        model.others.clear();
    }

    // ---------------------------------------------------------------- letters 12 % wider: everything still has its place
    {
        StringArray wrong;
        setFontStretchForTesting (1.12f);
        {
            Component holder;
            holder.setLookAndFeel (&frame.getLookAndFeel());
            MainView wide (model);
            holder.addAndMakeVisible (wide);
            for (auto mode : { ViewMode::simple, ViewMode::full })
                for (const bool editor : { false, true })
                    for (auto [w, h] : { std::pair<int, int> { kMinWidth, kMinHeight }, { kMinWidth, 620 }, { kDefaultWidth, kDefaultHeight }, { 1902, 402 } })
                    {
                        theme->setView (mode);
                        model.stopEditing();
                        model.state = harmonyState();
                        if (editor)
                        {
                            model.decorate = harmonyDecorate;
                            model.startEditing (harmonyEvent());
                        }
                        wide.setNoteEditorOpen (editor);
                        holder.setBounds (0, 0, w, h);
                        wide.setBounds (0, 0, w, h);
                        wide.setState (model.state);
                        settle();
                        if (editor)
                            wide.getNotePanel().canvas.setSelection ({ 2 });
                        settle();
                        (void) snapshot (holder);
                        int texts = 0;
                        auto p = layoutProblems (wide, wide.layoutParts(), texts);
                        p.addArray (layoutProblems (wide.getNotePanel(), wide.getNotePanel().layoutParts(), texts));
                        if (editor)
                            p.addArray (canvasTextProblems (wide.getNotePanel().canvas));
                        for (const auto& x : p)
                            wrong.addIfNotAlreadyThere (x + " (" + (mode == ViewMode::simple ? "Simple" : "Full") + (editor ? ", notes, " : ", ") + String (w) + "x" + String (h) + ")");
                    }
            holder.setLookAndFeel (nullptr);
        }
        setFontStretchForTesting (1.0f);
        check ("letters 12 % wider: harmony tracks, keys and their notes have their place", wrong.isEmpty(), String (wrong.size()) + " wrong: " + wrong.joinIntoString ("; ").substring (0, 1200));
    }
    model.stopEditing();
    model.state = sampleState();
    theme->setView (ViewMode::full);
    applySize (kDefaultWidth, kDefaultHeight, 1.0f);
    refresh();
}

int main (int argc, char* argv[])
{
    ScopedJuceInitialiser_GUI init;
    if (argc < 2) { say ("usage: NazoriUiShot out_prefix [main|notes|states|p2|use|changes|input|play|simple|marks|letters|frame|harmony]"); return 1; }
    const String prefix (argv[1]);
    const String part (argc > 2 ? argv[2] : "all");         // one part of the tests (each on its own window), or all
    auto runs = [&part] (const char* name) { return part == "all" || part == name; };

    // settings saved by the test go to a temp file, never to the user's real settings
    const File realSettings = ThemeManager::getSettingsFile();
    const bool realExisted = realSettings.existsAsFile();
    const Time realTime = realSettings.getLastModificationTime();
    say ("real settings file (not touched): " + realSettings.getFullPathName());
    const File testRoot = File::getSpecialLocation (File::tempDirectory)
                              .getChildFile ("NazoriUiShot_" + String::toHexString (Random::getSystemRandom().nextInt64()));
    testRoot.createDirectory();
    ThemeManager::setSettingsFileForTesting (testRoot.getChildFile ("Nazori.settings"));

    int fails = 0, checks = 0;
    auto check = [&] (const String& what, bool ok, const String& detail = {})
    {
        ++checks;
        if (! ok) ++fails;
        say (String (ok ? "  PASS " : "  FAIL ") + what + (detail.isNotEmpty() ? " (" + detail + ")" : String()));
    };

    SharedResourcePointer<ThemeManager> theme;
    if (runs ("main"))
        check ("first open, nothing saved: the Simple view", theme->getView() == ViewMode::simple);
    theme->setView (ViewMode::full);            // (the parts below are about the full view; the part "simple" looks at the other one)
    NazoriLookAndFeel lnf;
    FakeModel model;
    model.state = sampleState();

    // the editor's arrangement: a frame the size of the window, the view inside scaled by the UI scale
    Component frame;
    frame.setLookAndFeel (&lnf);
    MainView view (model);
    frame.addAndMakeVisible (view);
    view.setState (model.state);
    model.onAnswer = [&view] (EditAnswer a) { view.getNotePanel().canvas.commitAnswered (a); };
    auto applySize = [&] (int logicalW, int logicalH, float scale)
    {
        frame.setSize (roundToInt ((float) logicalW * scale), roundToInt ((float) logicalH * scale));
        view.setTransform (AffineTransform::scale (scale));
        view.setBounds (0, 0, logicalW, logicalH);
    };
    auto settle = [] { MessageManager::getInstance()->runDispatchLoopUntil (30); };
    auto click = [&] (Button& b) { b.triggerClick(); settle(); };

    if (runs ("main"))
    {
    check ("first open: Sakura theme", currentTheme() == ThemeId::Sakura);
    check ("first open: UI scale 100 %", std::abs (theme->getScale() - 1.0f) < 1.0e-6f);
    check ("version in the hint bar", view.versionLabel.getText() == String ("Nazori ") + JucePlugin_VersionString, view.versionLabel.getText());
    {
        const auto m = view.createSettingsMenu();
        String s;
        for (PopupMenu::MenuItemIterator it (m); it.next();)
            s << (it.getItem().isSectionHeader ? "#" : "") << it.getItem().text << (it.getItem().isTicked ? "*" : "") << "|";
        check ("settings menu: Theme (Sakura ticked), UI Scale (100 % ticked), the play position followed (ticked)",
               s == "#Theme|Sakura*|Dark||#UI Scale|75 %|100 %*|125 %|150 %|200 %||" + ko (u8"재생 위치 따라가기") + "*|", s);
    }

    // ---------------------------------------------------------------- screenshots: both themes, every scale
    for (auto themeId : { ThemeId::Sakura, ThemeId::Dark })
    {
        theme->setTheme (themeId);
        for (float sc : kScales)
        {
            applySize (kDefaultWidth, kDefaultHeight, sc);
            view.setState (model.state);
            settle();
            const String name = String (themeName (themeId)).toLowerCase() + "_" + String (roundToInt (sc * 100.0f));
            const File f (prefix + "_" + name + ".png");
            String err;
            const bool ok = savePng (frame, f, err);
            check ("wrote " + f.getFileName() + " " + String (frame.getWidth()) + "x" + String (frame.getHeight()), ok, err);
            int texts = 0;
            const auto problems = layoutProblems (view, view.layoutParts(), texts);
            for (int k = 0; k < jmin (6, problems.size()); ++k)
                say ("      " + problems[k]);
            check (name + ": " + String ((int) view.layoutParts().size()) + " parts, " + String (texts)
                   + " texts: nothing outside, overlapping or cut off", problems.isEmpty(), String (problems.size()) + " problems");
        }
    }
    theme->setTheme (ThemeId::Sakura);
    theme->setScale (1.0f);

    // ---------------------------------------------------------------- arbitrary embedded sizes (Studio One)
    auto checkLayout = [&] (const String& what)
    {
        int texts = 0;
        const auto problems = layoutProblems (view, view.layoutParts(), texts);
        for (int k = 0; k < jmin (6, problems.size()); ++k)
            say ("      " + problems[k]);
        check (what + ": nothing outside, overlapping or cut off", problems.isEmpty(), String (problems.size()) + " problems");
    };
    for (auto [w, h] : { std::pair<int, int> { kMinWidth, kMinHeight }, { 1000, 380 }, { 1200, kCompactBelowHeight - 1 },
                         { 1200, kCompactBelowHeight }, { kMinWidth, 560 }, { 1111, 777 }, { 1600, 1000 }, { 2400, 1300 } })
    {
        applySize (w, h, 1.0f);
        settle();
        const bool lowWindow = h < kCompactBelowHeight;
        checkLayout ("embedded at " + String (w) + "x" + String (h) + (lowWindow ? " (compact)" : ""));
        if (lowWindow)
        {
            // one row of controls at a time; the toggle switches it
            check ("compact " + String (w) + "x" + String (h) + ": the main row shows, the advanced row is hidden, the toggle is there",
                   view.isCompact() && view.timingKnob.isVisible() && ! view.maxShiftKnob.isVisible() && view.rowToggle.isVisible()
                   && view.curveView.getHeight() >= 50 && view.trackList.getHeight() >= 80,
                   "curve view " + String (view.curveView.getHeight()) + " px, track list " + String (view.trackList.getHeight()) + " px");
            click (view.rowToggle);
            check ("compact: the toggle shows the advanced row instead", view.isShowingAdvancedRow() && view.maxShiftKnob.isVisible()
                   && view.protectButton.isVisible() && ! view.timingKnob.isVisible() && view.rowToggle.getButtonText() == ko (u8"< 기본"));
            checkLayout ("compact " + String (w) + "x" + String (h) + ", advanced row");
            if (w == kMinWidth)
            {
                String err;
                check ("wrote the compact PNG", savePng (frame, File (prefix + "_compact_advanced.png"), err), err);
            }
            click (view.rowToggle);
            check ("compact: and back to the main row", ! view.isShowingAdvancedRow() && view.timingKnob.isVisible());
            if (w == kMinWidth)
            {
                String err;
                check ("wrote the compact PNG", savePng (frame, File (prefix + "_compact.png"), err), err);
            }
        }
        else
            check ("full layout at " + String (w) + "x" + String (h) + ": both rows, no toggle", ! view.isCompact()
                   && view.timingKnob.isVisible() && view.maxShiftKnob.isVisible() && ! view.rowToggle.isVisible());
    }
    applySize (kDefaultWidth, kDefaultHeight, 1.0f);

    // ---------------------------------------------------------------- error and sharing states fit their rows
    {
        auto s = sampleState();
        s.tracks[0].state = TrackState::tooLong;            // reference whose audio part is too long
        s.tracks[0].sharedEvents = true;
        s.tracks[1].state = TrackState::readError;
        s.tracks[1].sharedEvents = true;
        s.tracks[2].state = TrackState::error;
        s.tracks[2].sharedEvents = true;
        view.setState (s);
        settle();
        check ("error texts: reference too long, read error, engine error, shared events",
               view.trackList.rows[0]->statusLabel.getText() == ko (u8"기준 · 오류 — 오디오가 너무 길어 읽지 못함 · 공유 이벤트")
               && view.trackList.rows[1]->statusLabel.getText().contains (ko (u8"읽지 못함"))
               && view.trackList.rows[2]->statusLabel.getText().contains (ko (u8"공유 이벤트"))
               && view.statusLabel.getText().contains (ko (u8"오류")),
               view.trackList.rows[0]->statusLabel.getText() + " | " + view.trackList.rows[1]->statusLabel.getText());
        for (auto [w, h] : { std::pair<int, int> { kMinWidth, kMinHeight }, { kDefaultWidth, kDefaultHeight } })
        {
            applySize (w, h, 1.0f);
            settle();
            checkLayout ("error states at " + String (w) + "x" + String (h));
        }
        String err;
        check ("wrote the error-state PNG", savePng (frame, File (prefix + "_errors.png"), err), err);
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
        view.setState (model.state);
        settle();
    }

    // ---------------------------------------------------------------- the window as the plug-in opens it, both themes
    for (auto themeId : { ThemeId::Dark, ThemeId::Sakura })
    {
        // the view is built and gets its state before it has a parent with the look and feel (PluginEditor::attach); every
        // text must have the colours of a view that went through a theme change (the knobs' values were white on near-white)
        theme->setTheme (themeId);
        view.setState (model.state);
        FakeModel own;
        own.state = sampleState();
        MainView opened (own);
        opened.setState (own.state);
        Component window;
        window.setLookAndFeel (&lnf);
        window.addAndMakeVisible (opened);
        window.setSize (kDefaultWidth, kDefaultHeight);
        opened.setBounds (0, 0, kDefaultWidth, kDefaultHeight);
        settle();
        (void) snapshot (frame);                            // (the track list takes its colours when it is painted)
        (void) snapshot (window);
        Array<Component*> a, b;
        collect (view, a);
        collect (opened, b);
        int texts = 0;
        StringArray wrong;
        float lowest = 100.0f;
        const auto luminance = [] (Colour c)
        {
            auto lin = [] (float v) { return v <= 0.04045f ? v / 12.92f : std::pow ((v + 0.055f) / 1.055f, 2.4f); };
            return 0.2126f * lin (c.getFloatRed()) + 0.7152f * lin (c.getFloatGreen()) + 0.0722f * lin (c.getFloatBlue());
        };
        for (int i = 0; i < jmin (a.size(), b.size()); ++i)
        {
            auto* x = dynamic_cast<Label*> (a[i]);
            auto* y = dynamic_cast<Label*> (b[i]);
            if (x == nullptr || y == nullptr)
                continue;
            ++texts;
            if (x->findColour (Label::textColourId) != y->findColour (Label::textColourId))
                wrong.add ("\"" + y->getText() + "\" " + y->findColour (Label::textColourId).toString() + " / " + x->findColour (Label::textColourId).toString());
        }
        for (auto* k : { &opened.timingKnob, &opened.pitchKnob, &opened.maxShiftKnob })
            for (auto* c : k->slider.getChildren())
                if (auto* l = dynamic_cast<Label*> (c))
                {
                    const float t = luminance (l->findColour (Label::textColourId)), p = luminance (pal().panel);
                    lowest = jmin (lowest, (jmax (t, p) + 0.05f) / (jmin (t, p) + 0.05f));
                }
        check (String (themeName (themeId)) + ": a window opened as the plug-in opens it has the theme's colours in every text; the "
                   "knobs' values are readable (contrast at least 4.5 : 1)",
               a.size() == b.size() && texts > 20 && wrong.isEmpty() && lowest >= 4.5f && lowest < 100.0f,
               String (texts) + " texts, contrast " + String (lowest, 2) + " : 1" + (wrong.isEmpty() ? String() : ", other colours: " + wrong.joinIntoString (", ")));
        window.setLookAndFeel (nullptr);
    }

    // ---------------------------------------------------------------- the engine's take-level states (DESIGN.md 5)
    {
        struct Case { TakeState st; const char* rowText; int gated, done; float share; };
        const Case cases[] = {
            { TakeState::referenceMismatch, u8"기준과 맞지 않아 원본 그대로 재생", 1, 1, 0.30f },
            { TakeState::targetTooShort, u8"이벤트가 너무 짧음", 1, 1, 0.12f },
            { TakeState::targetSilent, u8"소리가 없음", 1, 1, std::numeric_limits<float>::quiet_NaN() },
            { TakeState::midMixSilent, u8"소리가 없음", 1, 1, std::numeric_limits<float>::quiet_NaN() },
            { TakeState::referenceNotCovering, u8"기준이 덮지 않아", 1, 1, 0.0f },
            { TakeState::referenceSilent, u8"기준 트랙에 소리가 없어 원본 그대로 재생", 1, 1, 0.0f },
            { TakeState::referenceTooNoisy, u8"기준 트랙 잡음이 커서 원본 그대로 재생", 1, 1, 0.0f },
            { TakeState::referenceMismatch, u8"기준과 맞지 않아 원본 그대로 재생 (1/3)", 1, 3, 0.71f } };
        for (const auto& k : cases)
        {
            auto s = sampleState();
            auto& d = s.tracks[1];
            d.takeState = k.st;
            d.gatedRegions = k.gated;
            d.doneRegions = k.done;
            d.matchedShare = k.share;
            s.tracks[2].state = TrackState::done;   // every target finished: the status line names the state
            s.tracks[2].doneRegions = 2;
            s.tracks[2].matchedShare = 0.97f;
            const String key = String (toString (k.st)) + (k.done == 3 ? " (1 of 3 events)" : "");
            applySize (kDefaultWidth, kDefaultHeight, 1.0f);
            view.setState (s);
            settle();
            const auto& row = *view.trackList.rows[1];
            const auto want = ko (k.rowText);
            const String shareWant = std::isfinite (k.share) ? shareText (k.share) : String();
            check ("take state " + key + ": the row says \"" + want + "\" and the share \"" + shareWant + "\"",
                   row.statusLabel.getText().contains (want)
                   && (shareWant.isEmpty() ? ! row.shareLabel.isVisible()
                                           : row.shareLabel.getText() == shareWant       // (shown where the whole status leaves room)
                                             && (row.shareLabel.isVisible() || view.hintFor (const_cast<mouse::PushButton*> (&row.harmonyButton)).contains (shareWant))),
                   row.statusLabel.getText() + " | " + row.shareLabel.getText());
            // (this track's events and the two of the other one: how many of them, or the short form with the numbers)
            auto what = takeStateText (k.st);
            if (what.startsWith (ko (u8"이벤트가 ")))
                what = what.substring (5);
            const String events (k.done + 2);
            check ("take state " + key + ": the status line says it, and that it is one event of " + events,
                   view.statusLabel.getText().endsWith (ko (u8" · 이벤트 ") + events + ko (u8"개 중 1개는 ") + what)
                   || view.statusLabel.getText().endsWith (ko (u8" · ") + takeStateShortText (k.st) + " (1/" + events + ")"), view.statusLabel.getText());
            if (k.st == TakeState::targetTooShort)
            {
                // another reason on the other track: how many, no reason; every event: the sentence without a number
                auto t = s;
                t.tracks[2].gatedRegions = 1;
                t.tracks[2].takeState = TakeState::targetSilent;
                applySize (1500, 640, 1.0f);
                view.setState (t);
                settle();
                const auto mixed = view.statusLabel.getText();
                t.tracks[2].gatedRegions = 2;
                t.tracks[2].takeState = k.st;
                view.setState (t);
                settle();
                check ("the status line with two reasons, and with the same one for every event", mixed.endsWith (ko (u8" · 이벤트 3개 중 2개는 원본 그대로 재생"))
                       && view.statusLabel.getText().endsWith (ko (u8" · ") + takeStateText (k.st) + ko (u8" (트랙 2개)")), mixed + " || " + view.statusLabel.getText());
                applySize (kDefaultWidth, kDefaultHeight, 1.0f);
                view.setState (s);
                settle();
            }
            const auto rowHint = view.hintFor (view.trackList.rows[1]);
            const auto statusHint = view.hintFor (&view.statusLabel);
            check ("take state " + key + ": the row and the status line explain it in the hint bar, and it fits",
                   rowHint == takeStateHint (k.st) && statusHint == takeStateHint (k.st)
                   && fitsBar (view, rowHint),
                   rowHint);
            // every size and scale: nothing outside, overlapping or cut off (with shared events too: the longest row)
            d.sharedEvents = k.done == 3;
            view.setState (s);
            int bad = 0;
            String firstProblem;
            for (auto [w, h, sc] : { std::tuple<int, int, float> { kMinWidth, kMinHeight, 1.0f }, { 1000, 380, 1.0f },
                                     { kMinWidth, 560, 1.0f }, { kDefaultWidth, kDefaultHeight, 0.75f },
                                     { kDefaultWidth, kDefaultHeight, 1.0f }, { kDefaultWidth, kDefaultHeight, 2.0f },
                                     { 1600, 1000, 1.0f }, { 2400, 1300, 1.0f } })
            {
                applySize (w, h, sc);
                settle();
                int texts = 0;
                const auto problems = layoutProblems (view, view.layoutParts(), texts);
                if (! problems.isEmpty() && firstProblem.isEmpty())
                    firstProblem = String (w) + "x" + String (h) + ": " + problems[0];
                bad += problems.size();
            }
            check ("take state " + key + ": laid out at 8 sizes / scales without clipping or overlap", bad == 0,
                   firstProblem);
            if (k.st == TakeState::referenceMismatch && k.done == 1)
            {
                applySize (kDefaultWidth, kDefaultHeight, 1.0f);
                settle();
                String err;
                check ("wrote the take-state PNG", savePng (frame, File (prefix + "_states.png"), err), err);
                applySize (kMinWidth, kMinHeight, 1.0f);
                settle();
                check ("wrote the compact take-state PNG", savePng (frame, File (prefix + "_states_compact.png"), err), err);
            }
        }
        {
            // a finished target with its share: "일치도 94%" on the row, the row's hint explains it
            applySize (kDefaultWidth, kDefaultHeight, 1.0f);
            view.setState (model.state);
            settle();
            const auto& row = *view.trackList.rows[1];
            check (ko (u8"done target: \"완료\" and \"일치도 94%\", the hint explains 일치도"),
                   row.statusLabel.getText() == ko (u8"완료") && row.shareLabel.isVisible()
                   && row.shareLabel.getText() == ko (u8"일치도 94%") && view.hintFor (view.trackList.rows[1]) == takeStateHint (TakeState::ok),
                   row.statusLabel.getText() + " | " + row.shareLabel.getText());
            check ("analysing target: no share shown, the row's hint is the click hint",
                   ! view.trackList.rows[2]->shareLabel.isVisible()
                   && view.hintFor (view.trackList.rows[2]) == TrackRow::selectHint());
        }
        {
            // content a corrected event lost beyond its start / end (Plan::headLostSeconds / tailLostSeconds): the
            // row and the status line say so, both hints ask to extend the event, at every size without clipping
            struct LostCase { float head, tail; const char* rowText; };
            const LostCase lostCases[] = { { 0.12f, 0.0f, u8"완료 · 앞 0.12초 잘림" }, { 0.0f, 0.08f, u8"완료 · 뒤 0.08초 잘림" },
                                           { 0.05f, 0.31f, u8"완료 · 앞뒤 잘림" }, { 0.004f, 0.0f, u8"완료" } };
            for (const auto& k : lostCases)
            {
                auto s = sampleState();
                s.tracks[1].headLostSeconds = k.head;
                s.tracks[1].tailLostSeconds = k.tail;
                s.tracks[2].state = TrackState::done;
                s.tracks[2].doneRegions = 2;
                applySize (kDefaultWidth, kDefaultHeight, 1.0f);
                view.setState (s);
                settle();
                const auto& row = *view.trackList.rows[1];
                const String key = "lost " + String (k.head, 3) + " s / " + String (k.tail, 3) + " s";
                const bool shown = hasLostContent (s.tracks[1]);
                const auto rowHint = view.hintFor (view.trackList.rows[1]);
                const auto statusHint = view.hintFor (&view.statusLabel);
                check (key + ": the row says \"" + ko (k.rowText) + "\""
                           + (shown ? ", the status line says it, both hints ask to extend the event and fit" : " (below 5 ms: nothing shown)"),
                       row.statusLabel.getText() == ko (k.rowText)
                       && (shown ? (view.statusLabel.getText().contains (ko (u8"잘린 소리")) || view.statusLabel.getText().contains (ko (u8"잘림")))
                                       && rowHint == lostHint (s.tracks[1]) && statusHint == rowHint && rowHint.contains (ko (u8"늘리세요"))
                                       && fitsBar (view, rowHint)
                                 : ! view.statusLabel.getText().contains (ko (u8"잘린")) && ! view.statusLabel.getText().contains (ko (u8"잘림"))
                                       && rowHint == takeStateHint (TakeState::ok)),
                       row.statusLabel.getText() + " | " + view.statusLabel.getText() + " | " + rowHint);
                int bad = 0;
                String firstProblem;
                for (auto [w, h, sc] : { std::tuple<int, int, float> { kMinWidth, kMinHeight, 1.0f }, { 1000, 380, 1.0f },
                                         { kMinWidth, 560, 1.0f }, { kDefaultWidth, kDefaultHeight, 0.75f },
                                         { kDefaultWidth, kDefaultHeight, 1.0f }, { kDefaultWidth, kDefaultHeight, 2.0f },
                                         { 1600, 1000, 1.0f }, { 2400, 1300, 1.0f } })
                {
                    applySize (w, h, sc);
                    settle();
                    int texts = 0;
                    const auto problems = layoutProblems (view, view.layoutParts(), texts);
                    if (! problems.isEmpty() && firstProblem.isEmpty())
                        firstProblem = String (w) + "x" + String (h) + ": " + problems[0];
                    bad += problems.size();
                }
                check (key + ": laid out at 8 sizes / scales without clipping or overlap", bad == 0, firstProblem);
                if (k.head == 0.12f)
                {
                    applySize (kDefaultWidth, kDefaultHeight, 1.0f);
                    settle();
                    String err;
                    check ("wrote the lost-content PNG", savePng (frame, File (prefix + "_lost.png"), err), err);
                }
            }
            // events further from the reference than the correction may move them: how far, and to move them
            struct OffCase { float by; int events; float lost; const char* rowText; const char* way; };
            const OffCase offCases[] = { { -1.02f, 1, 0.0f, u8"완료 · 1.02초 늦음", u8"1.02초 앞으로 옮기세요" }, { 0.34f, 1, 0.2f, u8"완료 · 0.34초 빠름", u8"0.34초 뒤로 옮기세요" },
                                         { -3.40f, 3, 0.0f, u8"완료 · 3.40초 늦음 (이벤트 3개)", u8"3.40초 앞으로 옮기세요" } };
            for (const auto& k : offCases)
            {
                auto s = sampleState();
                s.tracks[1].offBySeconds = k.by;
                s.tracks[1].offRegions = k.events;
                s.tracks[1].headLostSeconds = k.lost;
                s.tracks[2].state = TrackState::done;
                s.tracks[2].doneRegions = 2;
                applySize (kDefaultWidth, kDefaultHeight, 1.0f);
                view.setState (s);
                settle();
                const auto rowText = view.trackList.rows[1]->statusLabel.getText(), rowHint = view.hintFor (view.trackList.rows[1]), statusHint = view.hintFor (&view.statusLabel);
                int bad = 0;
                String firstProblem;
                for (auto [w, h, sc] : { std::tuple<int, int, float> { kMinWidth, kMinHeight, 1.0f }, { 1000, 380, 1.0f }, { kMinWidth, 560, 1.0f }, { kDefaultWidth, kDefaultHeight, 0.75f },
                                         { kDefaultWidth, kDefaultHeight, 1.0f }, { kDefaultWidth, kDefaultHeight, 2.0f }, { 2400, 1300, 1.0f } })
                {
                    applySize (w, h, sc);
                    settle();
                    int texts = 0;
                    const auto problems = layoutProblems (view, view.layoutParts(), texts);
                    if (! problems.isEmpty() && firstProblem.isEmpty())
                        firstProblem = String (w) + "x" + String (h) + ": " + problems[0];
                    bad += problems.size();
                }
                check ("off by " + String (k.by, 2) + " s: the row and the status line say so before anything cut off, both hints say where to move the event and fit; laid out at 7 sizes / scales",
                       rowText == ko (k.rowText) && view.statusLabel.getText().contains (offText (s.tracks[1], true)) && rowHint == offHint (s.tracks[1]) && statusHint == rowHint
                           && rowHint.contains (ko (k.way)) && rowHint.contains (ko (u8"최대 이동을 올리세요")) == (std::abs (k.by) <= 0.5f)
                           && fitsBar (view, rowHint) && bad == 0,
                       rowText + " | " + view.statusLabel.getText() + " | " + rowHint + " | " + firstProblem);
            }
            // the bounce warning: the status line and its hint (an event can also have been silent)
            auto s = sampleState();
            s.bounceIncomplete = true;
            int bad = 0;
            String firstProblem;
            for (auto [w, h, sc] : { std::tuple<int, int, float> { kMinWidth, kMinHeight, 1.0f }, { kDefaultWidth, kDefaultHeight, 1.0f },
                                     { kDefaultWidth, kDefaultHeight, 2.0f } })
            {
                applySize (w, h, sc);
                view.setState (s);
                settle();
                int texts = 0;
                const auto problems = layoutProblems (view, view.layoutParts(), texts);
                if (! problems.isEmpty() && firstProblem.isEmpty())
                    firstProblem = String (w) + "x" + String (h) + ": " + problems[0];
                bad += problems.size();
            }
            check ("bounce warning: the status line says it, the hint says the event may be silent too, laid out without clipping",
                   view.statusLabel.getText().contains (ko (u8"바운스")) && view.hintFor (&view.statusLabel).contains (ko (u8"무음"))
                   && fitsBar (view, view.hintFor (&view.statusLabel))
                   && bad == 0, firstProblem.isNotEmpty() ? firstProblem : view.statusLabel.getText());
        }
        applySize (kDefaultWidth, kDefaultHeight, 1.0f);
        view.setState (model.state);
        settle();
    }

    // ---------------------------------------------------------------- hints: every one fits the hint bar at the default size
    {
        Array<Component*> all;
        collect (view, all);
        int n = 0, tooLong = 0;
        for (auto* c : all)
            if (c->getProperties().contains ("hint"))
            {
                ++n;
                const auto text = view.hintFor (c);
                if (! fitsBar (view, text))
                {
                    ++tooLong;
                    say ("      hint too long: " + text);
                }
            }
        check ("hints: " + String (n) + " controls have one, all fit the hint bar at 100 %", n >= 15 && tooLong == 0);
        check ("default hint fits", fitsBar (view, MainView::defaultHint()));
    }

    // ---------------------------------------------------------------- interactions through EditorActions
    auto src = Desktop::getInstance().getMainMouseSource();
    int64 clock = Time::currentTimeMillis();
    auto mk = [&] (Component& c, Point<float> pos, Point<float> down, int clicks, bool dragged)
    {
        const Time t (++clock);
        return MouseEvent (src, pos, ModifierKeys (ModifierKeys::leftButtonModifier), MouseInputSource::defaultPressure,
                           MouseInputSource::defaultOrientation, MouseInputSource::defaultRotation, MouseInputSource::defaultTiltX,
                           MouseInputSource::defaultTiltY, &c, &c, t, down, t, clicks, dragged);
    };
    auto drag = [&] (Component& c, Point<float> a, Point<float> b)
    {
        c.mouseDown (mk (c, a, a, 1, false));
        for (int s = 1; s <= 8; ++s)
            c.mouseDrag (mk (c, a + (b - a) * ((float) s / 8.0f), a, 1, true));
        c.mouseUp (mk (c, b, a, 1, true));
    };
    auto refresh = [&] { view.setState (model.state); settle(); };

    {
        // role buttons: track 3 becomes the reference, the others targets
        auto* row = view.trackList.rows[2];
        click (row->refButton);
        refresh();
        check ("role: [기준] on track 3 -> setTrackRole (2, reference)", model.roleCalls == 1 && model.lastRoleTrack == 2 && model.lastRole == Role::reference);
        check ("role: track 3 shows 기준, track 1 shows 보정 대상",
               view.trackList.rows[2]->refButton.getToggleState() && view.trackList.rows[0]->targetButton.getToggleState()
               && ! view.trackList.rows[0]->refButton.getToggleState());
        click (view.trackList.rows[2]->targetButton);
        refresh();
        check ("role: [보정 대상] on the reference -> setTrackRole (2, target), no reference left",
               model.roleCalls == 2 && model.lastRole == Role::target && ! model.state.hasReference
               && view.statusLabel.getText().contains (ko (u8"기준 트랙이 없습니다")));
        click (view.trackList.rows[0]->refButton);
        refresh();
        check ("role: back to track 1 as reference", model.state.hasReference && model.state.tracks[0].role == Role::reference);

        // selecting a track (click on the row, not on a button)
        view.trackList.rows[1]->mouseDown (mk (*view.trackList.rows[1], { 30.0f, 45.0f }, { 30.0f, 45.0f }, 1, false));
        check ("click on a track row -> selectTrack (1)", model.selectCalls == 1 && model.state.selectedTrack == 1);
    }
    {
        // a track's own mix: three bars in a wide row
        auto& r1 = *view.trackList.rows[1];
        const auto& r0 = *view.trackList.rows[0];
        const bool there = r1.pitchMix.isVisible() && r1.timingMix.isVisible() && r1.levelMix.isVisible() && ! r1.allMix.isVisible()
                           && ! r0.pitchMix.isVisible() && ! r0.allMix.isVisible() && r0.getHeight() < r1.getHeight();
        const auto atStart = r1.pitchMix.texts();
        const int selects = model.selectCalls;
        auto middle = [] (Component& c) { return c.getLocalBounds().toFloat().getCentre(); };
        drag (r1.pitchMix, middle (r1.pitchMix), middle (r1.pitchMix) - Point<float> (30.0f, 0.0f));
        refresh();
        const auto one = model.mixes;
        const bool oneStep = ! one.empty() && std::all_of (one.begin(), one.end(), [&] (const FakeModel::MixCall& c)
                                 { return c.track == 1 && c.gesture == one.front().gesture && c.gesture != 0 && c.what == ko (u8"음정 믹스") && c.mix.timing == 1.0 && c.mix.level == 1.0; });
        check ("a target's row has 음정 / 박자 / 레벨 bars at 100 %, the reference's none; 음정 dragged 30 px to the left: 70 %, one step, nothing else moves, "
               "the row is not selected by it",
               there && atStart == std::vector<String> { ko (u8"음정"), "100 %" } && oneStep && std::abs (one.back().mix.pitch - 0.70) < 0.011
                   && r1.pitchMix.texts().back() == String (roundToInt (100.0 * one.back().mix.pitch)) + " %" && model.selectCalls == selects,
               one.empty() ? String ("no call") : String (one.back().mix.pitch, 3) + " " + one.back().what + " " + String ((int) one.size()) + " calls");
        model.mixes.clear();
        drag (r1.levelMix, middle (r1.levelMix), middle (r1.levelMix) - Point<float> (500.0f, 0.0f));
        refresh();
        const auto low = model.state.tracks[1].mix;
        const int steps = model.mixes.empty() ? 0 : model.mixes.back().gesture;
        r1.pitchMix.mouseDoubleClick (mk (r1.pitchMix, { 5.0f, 5.0f }, { 5.0f, 5.0f }, 2, false));
        refresh();
        check ("레벨 dragged far to the left: 0 %, another step; a double-click on 음정: 100 %, the level stays",
               low.level == 0.0 && std::abs (low.pitch - 0.70) < 0.011 && steps != one.back().gesture && model.state.tracks[1].mix.pitch == 1.0
                   && model.state.tracks[1].mix.level == 0.0, String (low.pitch, 2) + " / " + String (low.level, 2));
        // the state of a moment ago does not pull a held bar back
        r1.timingMix.mouseDown (mk (r1.timingMix, { 60.0f, 10.0f }, { 60.0f, 10.0f }, 1, false));
        r1.timingMix.mouseDrag (mk (r1.timingMix, { 20.0f, 10.0f }, { 60.0f, 10.0f }, 1, true));
        const double held = model.state.tracks[1].mix.timing;
        r1.timingMix.mouseUp (mk (r1.timingMix, { 20.0f, 10.0f }, { 60.0f, 10.0f }, 1, true));
        check ("박자 dragged by 40 px: 60 %", std::abs (held - 0.60) < 0.011, String (held, 3));
        // every hint of the bars fits; the level's names what it did
        auto fits = [&] (const String& s) { return fitsBar (view, s); };
        model.state.tracks[1].levelDb = -13.7f;
        refresh();
        const auto level = view.hintFor (&r1.levelMix);
        String tooLong;
        for (auto* b : { &r1.pitchMix, &r1.timingMix, &r1.levelMix, &r1.allMix })
            if (! fits (view.hintFor (b)))
                tooLong << view.hintFor (b) << " | ";
        check ("the bars' hints fit the hint bar; the level's says how much it moved the track", tooLong.isEmpty() && level.endsWith ("-13.7 dB"), tooLong + level);
        model.state.tracks[1].levelDb = 0.0f;

        // sung an octave away
        struct Case { float below, above; const char* row; };
        const float nan = std::numeric_limits<float>::quiet_NaN();
        bool said = true;
        String all;
        for (const auto& k : { Case { 1.0f, 0.0f, u8"완료 · 한 옥타브 아래" }, Case { 0.0f, 0.95f, u8"완료 · 한 옥타브 위" }, Case { 0.31f, 0.0f, u8"완료 · 일부 한 옥타브 아래" },
                               Case { 0.2f, 0.1f, u8"완료 · 일부 한 옥타브 위·아래" }, Case { 0.004f, 0.0f, u8"완료" }, Case { nan, nan, u8"완료" } })
        {
            model.state.tracks[1].octaveBelowShare = k.below;
            model.state.tracks[1].octaveAboveShare = k.above;
            refresh();
            const auto text = r1.statusLabel.getText(), hint = view.hintFor (&r1);
            const bool octave = ko (k.row) != ko (u8"완료");
            said = said && text == ko (k.row) && fits (hint) && (octave ? hint == octaveHint (model.state.tracks[1]) : hint == takeStateHint (TakeState::ok));
            all << text << " | ";
        }
        check ("a track sung an octave away says so, and its hint what that means", said, all);
        model.state.tracks[1].octaveBelowShare = model.state.tracks[1].octaveAboveShare = nan;

        // the reference's row: its edits, and why one of its events plays without them
        model.state.tracks[0].editedNotes = 3;
        refresh();
        const auto edits = r0.statusLabel.getText();
        model.state.tracks[0].state = TrackState::longEvent;
        model.state.tracks[0].maxEventMinutes = 20;
        model.state.tracks[0].longRegions = 1;
        refresh();
        const auto bad = r0.statusLabel.getText(), badHint = view.hintFor (view.trackList.rows[0]), status = view.statusLabel.getText();
        check ("the reference's row: its edits; an event too long for them, in the status line too",
               edits == ko (u8"기준 · 편집 3") && bad.contains (ko (u8"너무 김")) && badHint.contains (ko (u8"20분")) && fits (badHint) && status.contains (ko (u8"이벤트가 너무 김")),
               edits + " | " + bad + " | " + badHint + " | " + status);
        model.state.tracks[0].state = TrackState::idle;
        model.state.tracks[0].editedNotes = 0;
        model.state.tracks[1].mix = {};
        model.mixes.clear();
        refresh();
    }
    {
        // knobs: link on -> both amounts move by the same delta
        model.state.params = Params();
        refresh();
        auto& s = view.timingKnob.slider;
        const auto c = s.getLocalBounds().toFloat().getCentre();
        drag (s, c, c + Point<float> (0.0f, 60.0f));
        refresh();
        const auto& p = model.state.params;
        check ("timing knob dragged down: timingAmount < 1", p.timingAmount < 0.99, String (p.timingAmount, 3));
        check ("link on: pitchAmount moved by the same delta", std::abs ((1.0 - p.timingAmount) - (1.0 - p.pitchAmount)) < 1.0e-9,
               String (p.timingAmount, 3) + " / " + String (p.pitchAmount, 3));
        click (view.linkButton);
        refresh();
        check ("link button -> link off", ! model.state.params.link);
        const double timingBefore = model.state.params.timingAmount;
        auto& ps = view.pitchKnob.slider;
        drag (ps, ps.getLocalBounds().toFloat().getCentre(), ps.getLocalBounds().toFloat().getCentre() + Point<float> (0.0f, 40.0f));
        refresh();
        check ("link off: moving pitch leaves timing alone", model.state.params.timingAmount == timingBefore
               && model.state.params.pitchAmount < timingBefore);
        // the level match
        auto& ls = view.levelKnob.slider;
        const bool levelAtStart = ls.getValue() == 1.0 && model.state.params.levelAmount == 1.0;
        drag (ls, ls.getLocalBounds().toFloat().getCentre(), ls.getLocalBounds().toFloat().getCentre() + Point<float> (0.0f, 50.0f));
        refresh();
        const double level = model.state.params.levelAmount;
        ls.mouseDoubleClick (mk (ls, { 10.0f, 10.0f }, { 10.0f, 10.0f }, 2, false));
        refresh();
        check (ko (u8"레벨 맞춤: 100 % to begin with, dragged down it is less, a double-click: 100 % again"),
               levelAtStart && level < 0.95 && level > 0.0 && model.state.params.levelAmount == 1.0
                   && model.changes.back().first == ko (u8"레벨 맞춤"), String (level, 3));
        // double-click resets
        ps.mouseDoubleClick (mk (ps, { 10.0f, 10.0f }, { 10.0f, 10.0f }, 2, false));
        refresh();
        check ("double-click on 음정 강도 -> 100 %", std::abs (model.state.params.pitchAmount - 1.0) < 1.0e-9);
        check ("knob text shows percent", view.timingKnob.slider.getTextFromValue (0.5) == "50 %");
        check ("transpose text", view.transposeKnob.slider.getTextFromValue (3.0) == "+3 st"
               && view.transposeKnob.slider.getTextFromValue (-12.0) == "-12 st");
        check (ko (u8"조옮김's hint: the octave is matched first, then moved by semitones (+7 = 7 semitones above the reference)"),
               view.hintFor (&view.transposeKnob.slider).contains (ko (u8"옥타브를 맞춘 뒤"))
                   && view.hintFor (&view.transposeKnob.slider).contains (ko (u8"+7 = 기준보다 7반음 위")), view.hintFor (&view.transposeKnob.slider));

        click (*view.octaveChoice.buttons[1]);
        refresh();
        check ("옥타브 [그대로] -> OctaveMode::keep", model.state.params.octave == OctaveMode::keep);
        click (*view.matchChoice.buttons[1]);
        refresh();
        check ("매칭 [유니즌만] -> unisonOnly (100 cents)", model.state.params.matchMode == MatchMode::unisonOnly
               && model.state.params.maxPitchShiftCents() == 100.0);
        click (*view.flexChoice.buttons[2]);
        refresh();
        check ("늘이기 범위 [넓게] -> wide", model.state.params.flexibility == Flexibility::wide);
        click (view.protectButton);
        refresh();
        check ("자음·숨 보호 -> off, button reads 끔", ! model.state.params.protect && view.protectButton.getButtonText() == ko (u8"끔"));
        auto& ms = view.maxShiftKnob.slider;
        drag (ms, ms.getLocalBounds().toFloat().getCentre(), ms.getLocalBounds().toFloat().getCentre() + Point<float> (0.0f, 200.0f));
        refresh();
        check ("최대 이동 dragged to its minimum: 20 ms", std::abs (model.state.params.maxShiftMs - 20.0) < 1.0e-9,
               String (model.state.params.maxShiftMs, 1));
        check ("every edit went through setParams", model.paramCalls >= 8, String (model.paramCalls));

        click (view.compareButton);
        refresh();
        check ("A/B button -> setCompare (true), status says so", model.compareCalls == 1 && model.state.compare
               && view.statusLabel.getText().startsWith (ko (u8"원본 재생 중")));
        click (view.compareButton);
        refresh();
        check ("A/B button again -> off", model.compareCalls == 2 && ! model.state.compare);
    }
    {
        // strays: the hum inside a consonant is not drawn (hideStrays); everything else is
        const float no = std::numeric_limits<float>::quiet_NaN();
        auto line = [&] (std::vector<std::pair<int, float>> runs)
        {
            std::vector<float> v;
            for (const auto& [n, c] : runs)
                v.insert (v.end(), (size_t) n, c);
            return v;
        };
        auto left = [&] (std::vector<float> v, bool note = false)
        {
            ui::hideStrays (v, 0.0, 0.01, [&] (double, double, float) { return note; });
            int n = 0;
            for (float x : v)
                n += std::isfinite (x) ? 1 : 0;
            return n;
        };
        check ("strays: 40 ms an octave below the notes beside it is not drawn; beside one note only: neither",
               left (line ({ { 30, 6400.0f }, { 2, no }, { 4, 4900.0f }, { 2, no }, { 30, 6600.0f } })) == 60
                   && left (line ({ { 4, 4900.0f }, { 3, no }, { 30, 6600.0f } })) == 30 && left (line ({ { 30, 6600.0f }, { 3, no }, { 4, 4900.0f } })) == 30);
        check ("strays: what stays: 60 ms, a pitch near a neighbour, one with a note of its own, one far from everything, notes without a break",
               left (line ({ { 30, 6400.0f }, { 2, no }, { 7, 4900.0f }, { 2, no }, { 30, 6600.0f } })) == 67
                   && left (line ({ { 30, 6400.0f }, { 2, no }, { 4, 5800.0f }, { 2, no }, { 30, 6600.0f } })) == 64
                   && left (line ({ { 30, 6400.0f }, { 2, no }, { 4, 4900.0f }, { 2, no }, { 30, 6600.0f } }), true) == 64
                   && left (line ({ { 30, 6400.0f }, { 40, no }, { 4, 4900.0f }, { 40, no }, { 30, 6600.0f } })) == 64
                   && left (line ({ { 30, 6400.0f }, { 4, 4900.0f }, { 30, 6600.0f } })) == 64 && left ({}) == 0 && left (line ({ { 5, no } })) == 0);
    }
    {
        // the pitch view with the real engine's curves (sampleState)
        model.state = sampleState();
        refresh();
        (void) snapshot (frame);
        const auto& cv = *sampleCurves();
        size_t refV = 0, tgtV = 0, confPts = 0;
        float dMin = 0.0f, dMax = 0.0f;
        for (size_t k = 0; k < cv.size(); ++k)
        {
            refV += std::isfinite (cv.reference[k]) ? 1 : 0;
            tgtV += std::isfinite (cv.target[k]) ? 1 : 0;
            confPts += cv.confidence[k] > 0.0f ? 1 : 0;
            dMin = jmin (dMin, cv.displacement[k]);
            dMax = jmax (dMax, cv.displacement[k]);
        }
        const int columns = view.curveView.getWidth();
        check ("engine curves: the real engine aligned the synthetic pair (reference and target voiced, confidence)",
               engineCurvesInfo.startsWith ("ok") && refV > cv.size() / 3 && tgtV > cv.size() / 3 && confPts > cv.size() / 3,
               engineCurvesInfo + ", voiced ref " + String ((int) refV) + " / tgt " + String ((int) tgtV) + ", confident "
               + String ((int) confPts) + ", displacement " + String (dMin * 1000.0f, 1) + " .. " + String (dMax * 1000.0f, 1) + " ms");
        check ("engine curves drawn, confidence shading on part of the strip (none in the gaps), the displacement line "
               "and the plan's applied displacement (a corrected take: two strip lines)",
               view.curveView.lastPointsDrawn > 0 && view.curveView.lastShadedColumns > columns / 4
               && view.curveView.lastShadedColumns < columns && view.curveView.lastStripLines == 2,
               String (view.curveView.lastShadedColumns) + " of " + String (columns) + " columns shaded, "
               + String (view.curveView.lastStripLines) + " strip line(s)");
        // the real plan corrects this take: the corrected curve differs from the original where the pitch moved or the
        // timing did, and is drawn there; the strip carries the plan's applied displacement as its second line
        size_t pitchMoved = 0, timeMoved = 0;
        for (size_t k = 0; k < cv.size(); ++k)
        {
            pitchMoved += std::isfinite (cv.corrected[k]) && std::isfinite (cv.target[k])
                          && std::abs (cv.corrected[k] - cv.target[k]) > 1.0f ? 1 : 0;
            timeMoved += k < cv.applied.size() && std::abs (cv.applied[k]) > 0.001f ? 1 : 0;
        }
        check ("engine curves: the plan corrects (pitch moved at many points, timing moved), the corrected curve is "
               "drawn and the strip shows the applied displacement",
               engineCurvesInfo.contains ("plan corrects") && pitchMoved > cv.size() / 10 && timeMoved > cv.size() / 10
                   && view.curveView.lastCorrectedDrawn && view.curveView.lastCorrectedPoints > columns / 4
                   && view.curveView.lastStripLines == 2,
               String ((int) pitchMoved) + " points > 1 cent, " + String ((int) timeMoved) + " points > 1 ms, "
                   + String (view.curveView.lastCorrectedPoints) + " corrected columns, " + String (view.curveView.lastStripLines)
                   + " strip lines");
        check ("engine curves: the timing strip has one min / max stroke per pixel column and line",
               view.curveView.lastStripLines > 0
                   && view.curveView.lastStripPoints > view.curveView.lastStripLines * columns * 9 / 10
                   && view.curveView.lastStripPoints <= view.curveView.lastStripLines * columns,
               String (view.curveView.lastStripPoints) + " strokes for " + String (view.curveView.lastStripLines)
                   + " lines of " + String (columns) + " px");
        {
            String err;
            check ("wrote the corrected-take PNG", savePng (frame, File (prefix + "_corrected.png"), err), err);
        }

        // a corrected curve that equals the original (an identity plan) is not drawn; one that differs from the
        // original on one span only (2.0 - 3.0 s of 12 s, +40 cents) is drawn there and nowhere else
        auto partly = std::make_shared<Curves> (cv);
        partly->corrected = partly->target;
        std::fill (partly->applied.begin(), partly->applied.end(), 0.0f);
        model.state.curves = partly;
        refresh();
        (void) snapshot (frame);
        check ("an identity plan's corrected curve equals the original and is not drawn over it",
               ! view.curveView.lastCorrectedDrawn && view.curveView.lastStripLines == 1);
        partly = std::make_shared<Curves> (*partly);        // (another render: other curves)
        size_t changed = 0;
        for (size_t k = 0; k < partly->size(); ++k)
        {
            const double t = partly->start + (double) k * partly->step;
            if (t >= 2.0 && t < 3.0 && std::isfinite (partly->corrected[k]))
            {
                partly->corrected[k] += 40.0f;
                ++changed;
            }
        }
        model.state.curves = partly;
        refresh();
        (void) snapshot (frame);
        const int spanCols = (int) std::ceil ((double) columns / 12.0);
        check ("corrected curve drawn only on the span where it differs from the original",
               changed > 10 && view.curveView.lastCorrectedDrawn && view.curveView.lastCorrectedPoints >= spanCols / 2
                   && view.curveView.lastCorrectedPoints <= spanCols + 4,
               String (view.curveView.lastCorrectedPoints) + " columns drawn, the span is about " + String (spanCols)
                   + " columns (" + String ((int) changed) + " points changed)");
        model.state = sampleState();
        refresh();
    }
    {
        // the pitch view: min / max per pixel column for a 10-minute take
        model.state.curves = makeCurves (600.0);
        refresh();
        const double t0 = Time::getMillisecondCounterHiRes();
        (void) snapshot (frame);
        const double ms = Time::getMillisecondCounterHiRes() - t0;
        const int columns = view.curveView.getWidth();
        check ("10-minute curves (60000 points each): at most 3 x columns drawn", view.curveView.lastPointsDrawn > 0
               && view.curveView.lastPointsDrawn <= 3 * columns,
               String (view.curveView.lastPointsDrawn) + " for " + String (columns) + " px, paint " + String (ms, 1) + " ms");
        model.state = sampleState();
        model.state.curves = nullptr;
        model.state.engineIsStub = true;
        refresh();
        check ("stub engine: the pitch view says so", view.curveView.emptyText.contains (ko (u8"시험용")));
        check ("stub engine: the subtitle says so", view.subtitleLabel.getText().contains (ko (u8"시험용 엔진")));
        {
            int texts = 0;
            const auto problems = layoutProblems (view, view.layoutParts(), texts);
            for (int k = 0; k < jmin (6, problems.size()); ++k)
                say ("      " + problems[k]);
            check ("stub engine texts fit", problems.isEmpty());
        }
        {
            // the real engine corrects: the plain subtitle (no "준비 중" notice), no hint on it
            model.state.engineIsStub = false;
            refresh();
            check ("the real engine: the plain subtitle (no notice that nothing is corrected), no hint on it",
                   view.subtitleLabel.getText() == ko (u8"기준 트랙을 따라 음정·박자를 맞춥니다")
                       && ! view.subtitleLabel.getText().contains (ko (u8"준비 중"))
                       && view.hintFor (&view.subtitleLabel) == MainView::defaultHint(),
                   view.subtitleLabel.getText());

            // an event too long for the memory one job may take (JobState::memoryLimit): the row and the status line
            // say so in the error colour, the hints say how much it needs, the limit and what to do (split the event);
            // at 8 sizes / scales without clipping, every hint inside the hint bar
            model.state = sampleState();
            model.state.curves = nullptr;
            auto& m = model.state.tracks[1];
            m.state = TrackState::memoryLimit;
            m.memoryNeededGB = 17.6f;
            m.memoryLimitGB = 15.8f;
            m.matchedShare = std::numeric_limits<float>::quiet_NaN();
            model.state.tracks[2].state = TrackState::done;
            model.state.tracks[2].doneRegions = 2;
            model.state.tracks[2].matchedShare = 0.97f;
            int bad = 0;
            String firstProblem;
            for (auto [w, h, sc] : { std::tuple<int, int, float> { kMinWidth, kMinHeight, 1.0f }, { 1000, 380, 1.0f },
                                     { kMinWidth, 560, 1.0f }, { kDefaultWidth, kDefaultHeight, 0.75f },
                                     { kDefaultWidth, kDefaultHeight, 1.0f }, { kDefaultWidth, kDefaultHeight, 2.0f },
                                     { 1600, 1000, 1.0f }, { 2400, 1300, 1.0f } })
            {
                applySize (w, h, sc);
                refresh();
                int texts = 0;
                const auto problems = layoutProblems (view, view.layoutParts(), texts);
                if (! problems.isEmpty() && firstProblem.isEmpty())
                    firstProblem = String (w) + "x" + String (h) + ": " + problems[0];
                bad += problems.size();
            }
            // the hints fit the hint bar at the default size (as the take-state hints are checked)
            applySize (kDefaultWidth, kDefaultHeight, 1.0f);
            refresh();
            bool hintsFit = true;
            for (auto* c : { (Component*) &view.statusLabel, (Component*) view.trackList.rows[1] })
                if (c != nullptr)
                    hintsFit = hintsFit && fitsBar (view, view.hintFor (c));
            auto* row = view.trackList.rows[1];
            const auto rowHint = row != nullptr ? view.hintFor (row) : String();
            const auto statusHint = view.hintFor (&view.statusLabel);
            check ("memory limit: the row says 'memory' in the error colour, the status line too, the hints name the "
                   "need (17.6 GB), the limit (15.8 GB) and what to do (split the event; the original plays meanwhile)",
                   row != nullptr && row->statusLabel.getText().contains (ko (u8"메모리 부족"))
                       && row->statusLabel.findColour (Label::textColourId) == pal().error
                       && view.statusLabel.getText().contains (ko (u8"메모리 부족"))
                       && rowHint.contains ("17.6 GB") && rowHint.contains ("15.8 GB") && rowHint.contains (ko (u8"나누면"))
                       && rowHint.contains (ko (u8"원본")) && statusHint == rowHint,
                   (row != nullptr ? row->statusLabel.getText() : String ("no row")) + " | " + view.statusLabel.getText()
                       + " | " + rowHint);
            check ("memory limit: laid out at 8 sizes / scales without clipping; the hints fit the hint bar",
                   bad == 0 && hintsFit, (firstProblem.isNotEmpty() ? firstProblem : String ("layout ok")) + ", hints fit: "
                                             + String (hintsFit ? "yes" : "no"));
            {
                String err;
                check ("wrote the memory-limit PNG", savePng (frame, File (prefix + "_memory_limit.png"), err), err);
            }

            // audio the engine does not take (JobState::refused, here a sample rate outside 1-1536 kHz): the row, the
            // status line and the hints say so and that the original plays; at 8 sizes without clipping
            m.state = TrackState::refused;
            m.refusedReason = 2;
            int badR = 0;
            String firstR;
            for (auto [w, h, sc] : { std::tuple<int, int, float> { kMinWidth, kMinHeight, 1.0f }, { 1000, 380, 1.0f },
                                     { kMinWidth, 560, 1.0f }, { kDefaultWidth, kDefaultHeight, 0.75f },
                                     { kDefaultWidth, kDefaultHeight, 1.0f }, { kDefaultWidth, kDefaultHeight, 2.0f },
                                     { 1600, 1000, 1.0f }, { 2400, 1300, 1.0f } })
            {
                applySize (w, h, sc);
                refresh();
                int texts = 0;
                const auto problems = layoutProblems (view, view.layoutParts(), texts);
                if (! problems.isEmpty() && firstR.isEmpty())
                    firstR = String (w) + "x" + String (h) + ": " + problems[0];
                badR += problems.size();
            }
            applySize (kDefaultWidth, kDefaultHeight, 1.0f);
            refresh();
            auto* rowR = view.trackList.rows[1];
            const auto hintR = rowR != nullptr ? view.hintFor (rowR) : String();
            check ("refused audio: the row and the status line say so in the error colour, the hint names the reason "
                   "(the sample rate) and that the original plays, and fits; laid out at 8 sizes without clipping",
                   rowR != nullptr && rowR->statusLabel.getText().contains (ko (u8"처리할 수 없는 오디오"))
                       && rowR->statusLabel.findColour (Label::textColourId) == pal().error
                       && view.statusLabel.getText().contains (ko (u8"처리"))
                       && hintR.contains (ko (u8"샘플레이트")) && hintR.contains (ko (u8"원본"))
                       && view.hintFor (&view.statusLabel) == hintR
                       && fitsBar (view, hintR)
                       && badR == 0,
                   (rowR != nullptr ? rowR->statusLabel.getText() : String ("no row")) + " | " + view.statusLabel.getText()
                       + " | " + hintR + (firstR.isNotEmpty() ? " | " + firstR : String()));
            {
                String err;
                check ("wrote the refused-audio PNG", savePng (frame, File (prefix + "_refused.png"), err), err);
            }

            // events too long to be corrected on this computer, audio too long to be read, events of a finished track without
            // a reference: the row (in the wide and in the short form), the status line and the hint; 8 sizes / scales
            struct StateCase { TrackState state; int regions, longRegions, uncovered; const char* row; const char* status; const char* hint; };
            const StateCase longCases[] = {
                { TrackState::longEvent, 1, 1, 0, u8"오류 — 이벤트가 너무 김 · 원본 그대로 재생", u8"이벤트가 너무 김 (원본 재생)", u8"34분까지" },
                { TrackState::longEvent, 3, 2, 0, u8"오류 — 너무 긴 이벤트 2개 · 원본 그대로 재생", u8"이벤트가 너무 김 (원본 재생)", u8"34분까지" },
                { TrackState::tooLong, 3, 0, 0, u8"오류 — 오디오가 너무 길어 읽지 못함", u8"오류", u8"소리가 나지 않습니다" },
                { TrackState::done, 3, 0, 2, u8"완료 · 기준 없는 이벤트 2개", u8"", u8"자동으로 보정하지 않습니다" } };
            for (const auto& k : longCases)
            {
                model.state = sampleState();
                model.state.curves = nullptr;
                auto& t = model.state.tracks[1];
                t.state = k.state;
                t.numRegions = k.regions;
                t.doneRegions = k.regions - k.longRegions;
                t.longRegions = k.longRegions;
                t.maxEventMinutes = 34;
                t.uncoveredRegions = k.uncovered;
                model.state.tracks[2].state = TrackState::done;
                model.state.tracks[2].doneRegions = 2;
                applySize (kDefaultWidth, kDefaultHeight, 1.0f);
                refresh();
                auto* r = view.trackList.rows[1];
                const auto rowText = r->statusLabel.getText(), statusText = view.statusLabel.getText(), hint = view.hintFor (r);
                const bool isError = k.state != TrackState::done;
                const bool said = rowText == ko (k.row) && statusText.contains (ko (k.status)) && hint.contains (ko (k.hint))
                                  && (r->statusLabel.findColour (Label::textColourId) == pal().error) == isError
                                  && (! isError || view.hintFor (&view.statusLabel) == hint)
                                  && view.curveView.emptyText.contains (ko (u8"작업이 끝나면")) != isError      // (no job will bring any)
                                  && fitsBar (view, hint);
                if (k.longRegions == 1)
                {
                    String err;
                    check ("wrote the long-event PNG", savePng (frame, File (prefix + "_long_event.png"), err), err);
                }
                int badL = 0;
                String firstL;
                for (auto [w, h, sc] : { std::tuple<int, int, float> { kMinWidth, kMinHeight, 1.0f }, { 1000, 380, 1.0f },
                                         { kMinWidth, 560, 1.0f }, { kDefaultWidth, kDefaultHeight, 0.75f },
                                         { kDefaultWidth, kDefaultHeight, 1.0f }, { kDefaultWidth, kDefaultHeight, 2.0f },
                                         { 1600, 1000, 1.0f }, { 2400, 1300, 1.0f } })
                {
                    applySize (w, h, sc);
                    refresh();
                    int texts = 0;
                    const auto problems = layoutProblems (view, view.layoutParts(), texts);
                    if (! problems.isEmpty() && firstL.isEmpty())
                        firstL = String (w) + "x" + String (h) + ": " + problems[0];
                    badL += problems.size();
                }
                applySize (kDefaultWidth, kDefaultHeight, 1.0f);
                refresh();
                check (ko (k.row) + ": the row and the status line say it, the hint says what to do and fits; laid out at 8 sizes "
                           "without clipping", said && badL == 0, rowText + " | " + statusText + " | " + hint + (firstL.isNotEmpty() ? " | " + firstL : String()));
            }
            model.state = sampleState();
            model.state.curves = nullptr;
            model.state.engineIsStub = true;
            refresh();
        }
        model.state.tracks.clear();
        model.state.hasReference = false;
        refresh();
        check ("no tracks: the list says how to add Nazori", view.trackList.emptyLabel.isVisible());
        String err;
        check ("wrote empty-state PNG", savePng (frame, File (prefix + "_empty.png"), err), err);
    }

    // ---------------------------------------------------------------- the notice view (not bound to ARA)
    for (auto themeId : { ThemeId::Sakura, ThemeId::Dark })
    {
        theme->setTheme (themeId);
        Component nframe;
        nframe.setLookAndFeel (&lnf);
        NoticeView notice;
        nframe.addAndMakeVisible (notice);
        for (auto [sc, w, h] : { std::tuple<float, int, int> { 1.0f, kDefaultWidth, kDefaultHeight },
                                 { 2.0f, kDefaultWidth, kDefaultHeight }, { 1.0f, kMinWidth, kMinHeight } })
        {
            nframe.setSize (roundToInt ((float) w * sc), roundToInt ((float) h * sc));
            notice.setTransform (AffineTransform::scale (sc));
            notice.setBounds (0, 0, w, h);
            settle();
            const String name = "notice_" + String (themeName (themeId)).toLowerCase() + "_" + String (roundToInt (sc * 100.0f))
                                + (w == kMinWidth ? "_min" : "");
            String err;
            check ("wrote " + name + ".png", savePng (nframe, File (prefix + "_" + name + ".png"), err), err);
            int texts = 0;
            auto problems = layoutProblems (notice, notice.layoutParts(), texts);
            // the body is multi-line: each line must fit
            const auto font = notice.bodyLabel.getLookAndFeel().getLabelFont (notice.bodyLabel);
            StringArray lines;
            lines.addLines (notice.bodyLabel.getText());
            for (const auto& l : lines)
                if (GlyphArrangement::getStringWidth (font, l) > (float) notice.bodyLabel.getWidth())
                    problems.add ("notice line does not fit: " + l);
            const float lineH = font.getHeight() * 1.0f;
            if (lineH * (float) lines.size() > (float) notice.bodyLabel.getHeight())
                problems.add ("notice body too tall");
            for (int k = 0; k < jmin (6, problems.size()); ++k)
                say ("      " + problems[k]);
            check (name + ": nothing outside, overlapping or cut off", problems.isEmpty(), String (problems.size()) + " problems");
        }
        nframe.setLookAndFeel (nullptr);
    }
    }
    theme->setTheme (ThemeId::Sakura);

    if (runs ("notes") || runs ("states"))
        noteEditorTests (prefix, frame, view, model, applySize, settle, check, runs ("notes"), runs ("states"));
    if (runs ("p2"))
        noteEditorP2Tests (prefix, frame, view, model, applySize, settle, check);
    if (runs ("use"))
        noteEditorUseTests (prefix, frame, view, model, applySize, settle, check);
    if (runs ("changes"))
        noteEditorChangeTests (prefix, frame, view, model, applySize, settle, check);
    if (runs ("input"))
        noteEditorInputTests (prefix, frame, view, model, applySize, settle, check);
    if (runs ("play"))
        playAndCentTests (prefix, frame, view, model, applySize, settle, check);

    if (runs ("simple"))
        simpleTests (prefix, frame, view, model, applySize, settle, check);
    if (runs ("marks"))
        marksTests (prefix, frame, view, model, applySize, settle, check);
    if (runs ("letters"))
        noteEditorLetterTests (prefix, frame, view, model, applySize, settle, check);
    if (runs ("frame"))
        frameTests (prefix, frame, view, model, applySize, settle, check);
    if (runs ("harmony"))
        harmonyTests (prefix, frame, view, model, applySize, settle, check);

    check ("no text of any scene holds wrongly decoded letters", seenTexts.garbled.isEmpty() && seenTexts.texts > (part == "changes" ? -1 : part == "play" || part == "input" ? 100 : 1000),
           String (seenTexts.texts) + " texts looked at; " + seenTexts.garbled.joinIntoString (" | ").substring (0, 400));

    // the user's real settings must be untouched
    check ("the real settings file was not touched", realSettings.existsAsFile() == realExisted
           && (! realExisted || realSettings.getLastModificationTime() == realTime));
    check ("the test settings file holds the last choice (Sakura)", ThemeManager::loadSaved() == ThemeId::Sakura);

    frame.setLookAndFeel (nullptr);
    testRoot.deleteRecursively();
    say (String (checks) + " checks, " + String (fails) + " failed");
    say ("RESULT uishot checks=" + String (checks) + " failed=" + String (fails));
    return fails == 0 ? 0 : 1;
}
