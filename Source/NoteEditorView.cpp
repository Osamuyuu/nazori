#include "NoteEditorView.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <set>
#include <utility>

namespace nazori::ui
{

namespace
{
    constexpr double kMinCents = 2400.0, kMaxCents = 10800.0;   // C1 .. C8: how far the pitch axis scrolls
    constexpr double kMaxMoveSeconds = 1.0;                     // onset +-1 s from the automatic onset (DESIGN_edit 10.1)
    constexpr double kMaxPitchCents = 1200.0;                   // centre +-1200 c from the recording's (10.1)
    constexpr double kQualityCents = 700.0;                     // ... with a quality warning beyond +-700 c
    constexpr double kGhostSnapSeconds = 0.030;                 // a time drag snaps to a ghost onset within 30 ms (8.2)
    constexpr double kMinStretch = 0.5, kMaxStretch = 2.0;      // a note's length against the recording's (10.1)
    constexpr double kMinSplitSeconds = 0.060;                  // a note part is at least 60 ms (6, step 4)
    constexpr double kMergeGapSeconds = 0.150;                  // notes this close have a separation (split tool)
    constexpr float kDragThreshold = 4.0f, kEdgePx = 5.0f;
    constexpr float kMinLaneH = 4.0f, kMaxLaneH = 48.0f;
    constexpr int kPctMax = 200;

    juce::String pct (double fraction) { return juce::String (juce::roundToInt (fraction * 100.0)) + " %"; }
    /** How far a job is, as the track's row shows it: "42%". */
    juce::String progressText (float progress) { return juce::String (juce::roundToInt (juce::jlimit (0.0f, 1.0f, progress) * 100.0f)) + "%"; }

    // the letters, in em px at 100 % (frameFont). Full: names, values and buttons; the numbers at the scales and remarks. Simple: the tools;
    // the chosen note and the value beside a drag; messages
    constexpr float kEm = 14.0f, kSmallEm = 13.0f, kToolEm = 18.0f, kNoteEm = 20.0f, kMessageEm = 15.0f;

    void styleText (juce::Label& l, float em, bool bold = false,
                    juce::Justification j = juce::Justification::centredLeft)
    {
        l.setFont (frameFont (em, bold));
        l.setMinimumHorizontalScale (1.0f);
        l.setJustificationType (j);
        l.setBorderSize ({ 0, 0, 0, 0 });
        l.setInterceptsMouseClicks (false, false);
    }

    /** A caption says in the hint bar what the control beside it says. */
    void captionOf (juce::Label& caption, const juce::Component& control)
    {
        caption.setInterceptsMouseClicks (true, false);
        setHint (caption, control.getProperties()["hint"].toString());
    }

    float textWidth (const juce::String& s, const juce::Font& f) { return juce::GlyphArrangement::getStringWidth (f, s); }

    /** The width of a button with this text; in a short row it gives up to kSqueeze of it away. */
    int buttonWidth (const juce::String& text, float em = kEm) { return (int) std::ceil (textWidth (text, frameFont (em, true))) + (em > 16.0f ? 20 : 16); }
    constexpr int kSqueeze = 8;

    bool isBlackKey (int midi)
    {
        const int pc = ((midi % 12) + 12) % 12;
        return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10;
    }

    /** Diagonal hatching inside r (not pitch-shifted parts, protected areas). */
    void hatch (juce::Graphics& g, juce::Rectangle<float> r, juce::Colour c, float spacing, float thickness = 1.0f)
    {
        if (r.getWidth() <= 0.5f || r.getHeight() <= 0.5f)
            return;
        juce::Graphics::ScopedSaveState save (g);
        g.reduceClipRegion (r.getSmallestIntegerContainer());
        g.setColour (c);
        for (float x = r.getX() - r.getHeight(); x < r.getRight(); x += spacing)
            g.drawLine (x, r.getBottom(), x + r.getHeight(), r.getY(), thickness);
    }

    /** The colour of the notes' bodies: the track's, as far towards the theme's text colour as it takes to be seen on the panel (a
        white track in Sakura, a black one in Dark). */
    juce::Colour noteBodyColour (juce::Colour track)
    {
        const auto& p = pal();
        const auto solid = track.withAlpha (1.0f);
        for (float t = 0.0f; t < 1.0f; t += 0.05f)
            if (const auto c = solid.interpolatedWith (p.text, t); contrast (c, p.panel) >= 2.5f)
                return c;
        return p.text;
    }

    void dashedRect (juce::Graphics& g, juce::Rectangle<float> r, float thickness, float corner)
    {
        juce::Path p, dashed;
        p.addRoundedRectangle (r, corner);
        const float dashes[] = { 4.0f, 3.0f };
        juce::PathStrokeType (thickness).createDashedStroke (dashed, p, dashes, 2);
        g.fillPath (dashed);
    }

    void dashedVertical (juce::Graphics& g, float x, float y0, float y1, float thickness)
    {
        if (thickness < 1.5f)
            x = std::floor (x) + 0.5f;          // (on one column of pixels: between two it would be half as strong)
        juce::Path p, dashed;
        p.startNewSubPath (x, y0);
        p.lineTo (x, y1);
        const float dashes[] = { 3.0f, 3.0f };
        juce::PathStrokeType (thickness).createDashedStroke (dashed, p, dashes, 2);
        g.fillPath (dashed);
    }

    /** Value of v at the fractional index x (linear; NaN where a side is NaN, the other side used near it). */
    float sampleAt (const std::vector<float>& v, double x)
    {
        if (v.empty() || ! std::isfinite (x) || x < 0.0 || x > (double) (v.size() - 1))
            return std::numeric_limits<float>::quiet_NaN();
        const auto i = (size_t) std::floor (x);
        const float f = (float) (x - (double) i);
        const float a = v[i], b = i + 1 < v.size() ? v[i + 1] : a;
        if (std::isfinite (a) && std::isfinite (b))
            return a + (b - a) * f;
        return f < 0.5f ? a : b;
    }

    /** A note moved by 'off' seconds on both time axes (the track view shows an event from its start against the first
        event's); the sentinels and infinities of an unknown or unlimited room stay. */
    void shiftNote (EditNote& n, double off)
    {
        auto sh = [off] (double& v) { if (std::isfinite (v) && std::abs (v) < 1.0e8) v += off; };
        for (double* v : { &n.t0, &n.t1, &n.u0, &n.u1, &n.autoU0, &n.autoU1, &n.onsetMin, &n.onsetFree, &n.onsetMax, &n.endMin,
                           &n.endFree, &n.endMax, &n.frontMin, &n.frontMax, &n.backMin, &n.backMax })
            sh (*v);
        for (auto& h : n.timeHandles)
        {
            h.first += off;
            h.second += off;
        }
    }

    /** The free room of a note (every field of it) from another state of the note. */
    void copyRoom (EditNote& to, const EditNote& from)
    {
        to.onsetMin = from.onsetMin;
        to.onsetFree = from.onsetFree;
        to.onsetMax = from.onsetMax;
        to.endMin = from.endMin;
        to.endFree = from.endFree;
        to.endMax = from.endMax;
        to.onsetMinWhy = from.onsetMinWhy;
        to.onsetMaxWhy = from.onsetMaxWhy;
        to.endMinWhy = from.endMinWhy;
        to.endMaxWhy = from.endMaxWhy;
        to.frontMin = from.frontMin;
        to.frontMax = from.frontMax;
        to.backMin = from.backMin;
        to.backMax = from.backMax;
        to.frontMinWhy = from.frontMinWhy;
        to.frontMaxWhy = from.frontMaxWhy;
        to.backMinWhy = from.backMinWhy;
        to.backMaxWhy = from.backMaxWhy;
    }

    // the same note, the same protected area in another state of a view: a note is its event and the start of its input span
    // (DESIGN_edit 5.3: it survives moves and edits), counted from the event's start (the track view's time 0 is its first
    // event's start, which can change); its index is only its place in one state's list

    constexpr double kSameTime = 1.0e-6;

    uint64_t eventOf (const std::vector<uint64_t>& events, int i) noexcept
    {
        return i >= 0 && i < (int) events.size() ? events[(size_t) i] : 0;
    }

    double eventStart (const EditView& e, uint64_t event) noexcept
    {
        for (const auto& s : e.eventStarts)
            if (s.first == event)
                return s.second;
        return 0.0;
    }

    /** The model's committed state as it is: no preview of a drag in it, and no newer commit still to be shown. */
    bool isSettled (const EditView& e) noexcept { return e.previewSerial == 0 && ! e.pending; }

    struct NoteKey
    {
        uint64_t event = 0;
        double t0 = 0.0;
        int index = -1;
    };

    std::vector<NoteKey> noteKeys (const EditView& e)
    {
        std::vector<NoteKey> keys;
        keys.reserve (e.notes.size());
        double start = 0.0;
        for (int i = 0; i < (int) e.notes.size(); ++i)
        {
            const auto event = eventOf (e.noteEvents, i);
            if (i == 0 || event != keys.back().event)
                start = eventStart (e, event);
            keys.push_back ({ event, e.notes[(size_t) i].t0 - start, i });
        }
        return keys;
    }

    /** Where each note of 'was' is in 'now', another state of the same view: its index there, -1 when it is gone. */
    std::vector<int> notesIn (const EditView& was, const EditView& now)
    {
        auto before = [] (const NoteKey& a, const NoteKey& b) { return a.event != b.event ? a.event < b.event : a.t0 < b.t0; };
        auto keys = noteKeys (now);
        std::sort (keys.begin(), keys.end(), before);
        std::vector<int> at;
        at.reserve (was.notes.size());
        for (const auto& k : noteKeys (was))
        {
            const auto it = std::lower_bound (keys.begin(), keys.end(), NoteKey { k.event, k.t0 - kSameTime, -1 }, before);
            at.push_back (it != keys.end() && it->event == k.event && std::abs (it->t0 - k.t0) < kSameTime ? it->index : -1);
        }
        return at;
    }

    /** The protected area of 'event' that shares most time with [t0, t1] (input; -1: none). */
    int areaWith (const EditView& e, uint64_t event, double t0, double t1)
    {
        int best = -1;
        double shared = kSameTime;
        for (int i = 0; i < (int) e.protectedAreas.size(); ++i)
        {
            const auto& a = e.protectedAreas[(size_t) i];
            const double both = juce::jmin (a.t1, t1) - juce::jmax (a.t0, t0);
            if (eventOf (e.areaEvents, i) == event && both > shared)
            {
                shared = both;
                best = i;
            }
        }
        return best;
    }

    /** Where a protected area of 'was' is in 'now' (-1: gone). An edge moved, or the area beside it taken in, leave it the same. */
    int areaIn (const EditView& was, int area, const EditView& now)
    {
        if (area < 0 || area >= (int) was.protectedAreas.size())
            return -1;
        const auto event = eventOf (was.areaEvents, area);
        const auto& a = was.protectedAreas[(size_t) area];
        const double off = eventStart (now, event) - eventStart (was, event);
        return areaWith (now, event, a.t0 + off, a.t1 + off);
    }

    /** The track view's event whose span holds u, else the nearest (0 in an event's own view). */
    uint64_t eventAt (const EditView& e, double u)
    {
        uint64_t best = 0;
        double nearest = 1.0e18;
        for (size_t i = 0; i < e.eventStarts.size() && i < e.eventSpans.size(); ++i)
        {
            const auto& sp = e.eventSpans[i];
            const double dist = u < sp.first ? sp.first - u : u > sp.second ? u - sp.second : 0.0;
            if (dist < nearest)
            {
                nearest = dist;
                best = e.eventStarts[i].first;
            }
        }
        return best;
    }

    /** The areas as the model keeps them: each event's in their order, those that overlap or touch as one
        (TakeEdits::canonical). So an area of a drag's preview has the index there that it gets with the commit. */
    void joinAreas (EditView& e)
    {
        struct Area { size_t event; EditArea a; };
        std::vector<Area> all;
        for (int i = 0; i < (int) e.protectedAreas.size(); ++i)
        {
            const auto event = eventOf (e.areaEvents, i);
            size_t place = 0;
            while (place < e.eventStarts.size() && e.eventStarts[place].first != event)
                ++place;
            all.push_back ({ place, e.protectedAreas[(size_t) i] });
        }
        std::stable_sort (all.begin(), all.end(), [] (const Area& x, const Area& y)
                          { return x.event != y.event ? x.event < y.event : x.a.t0 < y.a.t0; });
        const bool merged = ! e.areaEvents.empty();
        e.protectedAreas.clear();
        e.areaEvents.clear();
        for (size_t i = 0; i < all.size(); ++i)
        {
            const auto& a = all[i].a;
            if (i > 0 && all[i].event == all[i - 1].event && a.t0 <= e.protectedAreas.back().t1)
            {
                auto& b = e.protectedAreas.back();
                b.t1 = juce::jmax (b.t1, a.t1);
                b.u1 = juce::jmax (b.u1, a.u1);
                continue;
            }
            e.protectedAreas.push_back (a);
            if (merged)
                e.areaEvents.push_back (all[i].event < e.eventStarts.size() ? e.eventStarts[all[i].event].first : 0);
        }
    }

    /** The protected area a command is about: its event and its index there (in an event's own view: 0 and the index). */
    void nameArea (EditCommand& c, const EditView& e, int area)
    {
        jassert (area >= 0 && area < (int) e.protectedAreas.size());
        c.eventId = eventOf (e.areaEvents, area);
        c.area = 0;
        for (int i = 0; i < area; ++i)
            if (eventOf (e.areaEvents, i) == c.eventId)
                ++c.area;
    }

    bool sameChange (const NoteChange& a, const NoteChange& b)
    {
        return a.index == b.index && a.set == b.set && a.reset == b.reset && a.centre == b.centre && a.driftPct == b.driftPct
               && a.vibratoPct == b.vibratoPct && a.onsetOut == b.onsetOut && a.endOut == b.endOut
               && a.pitchStrength == b.pitchStrength && a.timingStrength == b.timingStrength && a.gainDb == b.gainDb
               && a.formantCents == b.formantCents && a.transitionIn == b.transitionIn && a.attack == b.attack
               && a.detail == b.detail && a.timeHandles == b.timeHandles && a.eventId == b.eventId;
    }

    bool sameEdit (const EditCommand& a, const EditCommand& b)
    {
        if (a.kind != b.kind || a.changes.size() != b.changes.size() || a.area != b.area || a.t0 != b.t0 || a.t1 != b.t1
            || a.u0 != b.u0 || a.u1 != b.u1 || a.time != b.time || a.soft != b.soft || a.scale != b.scale
            || a.eventId != b.eventId)
            return false;
        for (size_t i = 0; i < a.changes.size(); ++i)
            if (! sameChange (a.changes[i], b.changes[i]))
                return false;
        return true;
    }

    /** The values of a command equal what the note already has: nothing would change. */
    bool changesNothing (const EditCommand& c, const EditView& e)
    {
        if (c.kind == EditCommand::Kind::setScale)
            return c.scale == e.scale;
        if (c.kind == EditCommand::Kind::timeHandle)
            return c.changes.empty() || (c.changes[0].index >= 0 && c.changes[0].index < (int) e.notes.size()
                                         && e.notes[(size_t) c.changes[0].index].timeHandles == c.changes[0].timeHandles);
        if (c.kind != EditCommand::Kind::notes && c.kind != EditCommand::Kind::correctPitch)
            return c.kind == EditCommand::Kind::none;
        for (const auto& ch : c.changes)
        {
            if (ch.index < 0 || ch.index >= (int) e.notes.size())
                continue;
            const auto& n = e.notes[(size_t) ch.index];
            if ((ch.reset & n.pinned) != 0)
                return false;
            if ((ch.set & prop::centre) && std::abs (ch.centre - (double) n.centre) > 1.0e-6)
                return false;
            if ((ch.set & prop::onsetOut) && std::abs (ch.onsetOut - n.u0) > 1.0e-9)
                return false;
            if ((ch.set & prop::endOut) && std::abs (ch.endOut - n.u1) > 1.0e-9)
                return false;
            if ((ch.set & prop::drift) && (! (n.pinned & prop::drift) || std::abs (ch.driftPct - (double) n.driftPct) > 1.0e-6))
                return false;
            if ((ch.set & prop::vibrato) && (! (n.pinned & prop::vibrato) || std::abs (ch.vibratoPct - (double) n.vibratoPct) > 1.0e-6))
                return false;
            if ((ch.set & prop::pitchStrength)
                && (! (n.pinned & prop::pitchStrength) || std::abs (ch.pitchStrength - (double) n.pitchStrength) > 1.0e-9))
                return false;
            if ((ch.set & prop::timingStrength)
                && (! (n.pinned & prop::timingStrength) || std::abs (ch.timingStrength - (double) n.timingStrength) > 1.0e-9))
                return false;
            // P2: a value counts as a change unless the note has it pinned at that value already
            auto same = [&n] (uint32_t bit, double a, double b, double eps) { return (n.pinned & bit) != 0 && std::abs (a - b) <= eps; };
            if (((ch.set & prop::gain) && ! same (prop::gain, ch.gainDb, n.gainDb, 1.0e-9))
                || ((ch.set & prop::formant) && ! same (prop::formant, ch.formantCents, n.formantCents, 1.0e-9))
                || ((ch.set & prop::transitionIn) && ! same (prop::transitionIn, ch.transitionIn, n.transitionIn, 1.0e-12))
                || ((ch.set & prop::attack) && ! same (prop::attack, ch.attack, n.attack, 1.0e-12))
                || ((ch.set & prop::detail) && ! same (prop::detail, ch.detail, n.detail, 1.0e-12))
                || ((ch.set & prop::mute) && ! (n.pinned & prop::mute)))
                return false;
        }
        return true;
    }

    /** The points of a note's own time map: (input, output) at its onset, its time handles, its end. */
    std::vector<std::pair<double, double>> notePoints (const EditNote& n)
    {
        std::vector<std::pair<double, double>> pts;
        pts.reserve (n.timeHandles.size() + 2);
        pts.push_back ({ n.t0, n.u0 });
        for (const auto& h : n.timeHandles)
            if (h.first > n.t0 && h.first < n.t1)
                pts.push_back (h);
        pts.push_back ({ n.t1, n.u1 });
        return pts;
    }

    /** Input time at output time u inside a note (its map is piecewise linear through notePoints), and back. */
    double inputInNote (const EditNote& n, double u)
    {
        const auto pts = notePoints (n);
        for (size_t k = 0; k + 1 < pts.size(); ++k)
            if (u <= pts[k + 1].second || k + 2 == pts.size())
            {
                const double du = pts[k + 1].second - pts[k].second;
                const double f = du > 1.0e-12 ? (u - pts[k].second) / du : 0.0;
                return pts[k].first + juce::jlimit (0.0, 1.0, f) * (pts[k + 1].first - pts[k].first);
            }
        return n.t0;
    }

    double outputInNote (const EditNote& n, double t)
    {
        const auto pts = notePoints (n);
        for (size_t k = 0; k + 1 < pts.size(); ++k)
            if (t <= pts[k + 1].first || k + 2 == pts.size())
            {
                const double dt = pts[k + 1].first - pts[k].first;
                const double f = dt > 1.0e-12 ? (t - pts[k].first) / dt : 0.0;
                return pts[k].second + juce::jlimit (0.0, 1.0, f) * (pts[k + 1].second - pts[k].second);
            }
        return n.u0;
    }

    juce::String msText (double seconds)
    {
        const int ms = juce::roundToInt (seconds * 1000.0);
        return (ms > 0 ? "+" : "") + juce::String (ms) + " ms";
    }

    juce::String octaveHint() { return ko (u8"원래 음높이에서 ±1200센트(한 옥타브)까지만 옮길 수 있습니다"); }
    juce::String stretchHint() { return ko (u8"녹음 길이의 0.5배 ~ 2배까지만 늘이거나 줄일 수 있습니다"); }

    juce::String roomHint (RoomLimit why)
    {
        switch (why)
        {
            case RoomLimit::neighbourPinned: return ko (u8"더 옮길 공간이 없습니다 (옆 음이 고정됨: 손으로 옮긴 음은 밀리지 않습니다)");
            case RoomLimit::neighbourFull:   return ko (u8"더 옮길 공간이 없습니다 (옆 음을 더 줄이거나 늘일 수 없음)");
            case RoomLimit::held:            return ko (u8"더 옮길 공간이 없습니다 (옆에 보호 구간이나 박자 강도를 따로 정한 음이 있음)");
            case RoomLimit::stretch:         return stretchHint();
            case RoomLimit::none:            break;
        }
        return ko (u8"더 옮길 공간이 없습니다 (이벤트 끝)");
    }

    /** A join whose transition speed changes nothing (EditNote::transitionWorks): what a click on its mark, the mark's
        hint and the inspector say. */
    juce::String transitionRefusal() { return ko (u8"이 두 음 사이는 전환 속도를 바꿀 수 없습니다 — 높이 차이가 작거나 넘어가는 모양이 뚜렷하지 않습니다"); }
    /** ... and what the value does where it does change something. */
    juce::String transitionHint() { return ko (u8"전환 속도 — 이어진 앞 음에서 이 음으로 넘어가는 빠르기 (25 ~ 400 %, 자동 = 녹음 그대로). 100 % 미만은 두 음의 가운데까지만 늘어납니다"); }

    /** The pill's short form of a limit's hint. */
    juce::String limitShort (const juce::String& why)
    {
        if (why.contains (ko (u8"공간")))  return ko (u8"더 옮길 공간 없음");
        if (why.contains (ko (u8"1초")))   return ko (u8"자동 위치 ±1초까지");
        if (why.contains ("0.5"))          return ko (u8"0.5 ~ 2배까지");
        if (why.contains ("1200"))         return ko (u8"한 옥타브까지");
        if (why.contains ("200 %"))        return ko (u8"0 ~ 200 %");
        return ko (u8"더 못 바꿈");
    }

    juce::String secondsLabel (double t, double step)
    {
        // as many decimals as the step has (0.25 s: two), and rounded to them before the minutes are taken off (59.99 s is 1:00)
        const bool tenths = std::abs (step * 10.0 - std::round (step * 10.0)) < 1.0e-6;
        const int decimals = step > 0.999 ? 0 : tenths ? 1 : 2, unit = decimals == 0 ? 1 : decimals == 1 ? 10 : 100;
        const auto n = (juce::int64) std::llround (std::abs (t) * unit), seconds = n / unit;
        auto s = juce::String (t < 0.0 && n > 0 ? "-" : "") + juce::String (seconds / 60) + ":" + juce::String (seconds % 60).paddedLeft ('0', 2);
        return decimals == 0 ? s : s + "." + juce::String (n % unit).paddedLeft ('0', decimals);
    }
}

//==============================================================================
juce::String noteName (int midi)
{
    static const char* const names[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    const int pc = ((midi % 12) + 12) % 12;
    return juce::String (names[pc]) + juce::String ((midi - pc) / 12 - 1);
}

juce::String centsText (double cents)
{
    const int c = juce::roundToInt (cents);
    return (c > 0 ? "+" : c < 0 ? "-" : "") + juce::String (std::abs (c)) + ko (u8"¢");
}

/** How far a pitch is from the note pitchText names (cents, -50..50). */
static double offName (double cents) { return std::isfinite (cents) ? cents - 100.0 * juce::roundToInt (cents / 100.0) : 0.0; }

juce::String pitchText (double cents)
{
    if (! std::isfinite (cents))
        return ko (u8"—");
    const int semis = juce::roundToInt (cents / 100.0);
    const int off = juce::roundToInt (cents - 100.0 * semis);
    return off == 0 ? noteName (semis) : noteName (semis) + " " + centsText (off);
}

juce::String toolName (EditTool t)
{
    switch (t)
    {
        case EditTool::select:  return ko (u8"선택");
        case EditTool::pitch:   return ko (u8"음높이");
        case EditTool::drift:   return ko (u8"흔들림");
        case EditTool::vibrato: return ko (u8"비브라토");
        case EditTool::time:    return ko (u8"박자");
        case EditTool::split:   return ko (u8"나누기");
        case EditTool::protect: return ko (u8"보호");
        case EditTool::gain:    return ko (u8"볼륨");
        case EditTool::formant: return ko (u8"포먼트");
    }
    return {};
}

juce::String toolHint (EditTool t)
{
    switch (t)
    {
        case EditTool::select:  return ko (u8"선택 (V) — 음 가운데를 끌면 음높이나 박자, 양 끝을 끌면 길이. 빈 곳을 끌면 여러 음 선택, 두 번 클릭: 맞춤");
        case EditTool::pitch:   return ko (u8"음높이 (P) — 위아래로 끌어 음높이를 바꿉니다 (Alt: 1센트 단위, Shift: 천천히). 두 번 클릭: [맞춤] 설정에 맞춤");
        case EditTool::drift:   return ko (u8"흔들림 (D) — 위아래로 끌어 음 안의 느린 흔들림을 0~200 %로 (100 % = 녹음 그대로). 두 번 클릭: 자동 ↔ 0 %");
        case EditTool::vibrato: return ko (u8"비브라토 (M) — 위아래로 끌어 비브라토를 0~200 %로 (100 % = 녹음 그대로). 두 번 클릭: 자동 ↔ 0 %");
        case EditTool::time:    return ko (u8"박자 (T) — 옆으로 끌어 음을 옮기고, 양 끝을 끌어 늘이거나 줄입니다. 기준 음 시작에 붙음 (Alt: 안 붙음)");
        case EditTool::split:   return ko (u8"나누기 (S) — 누른 곳에서 음을 나눕니다. 음 사이 경계: 두 번 클릭 = 합치기, Alt+클릭 = 이어짐 ↔ 끊김");
        case EditTool::protect: return ko (u8"보호 (R) — 끌어서 자동 보정을 끄는 구간을 만듭니다. 가장자리를 끌어 조절, Delete나 두 번 클릭으로 지움");
        case EditTool::gain:    return ko (u8"볼륨 (G) — 위아래로 끌어 음의 볼륨을 -60 ~ +12 dB로 바꿉니다 (Shift: 천천히). 두 번 클릭: 음소거 ↔ 해제");
        case EditTool::formant: return ko (u8"포먼트 (F) — 위아래로 끌어 음색(포먼트)을 ±700센트 옮깁니다. 음높이는 그대로. 두 번 클릭: 되돌리기");
    }
    return {};
}

juce::String intervalText (int steps)
{
    if (steps == 0)
        return ko (u8"같은 음");
    const int n = std::abs (steps);
    return (n == 7 ? ko (u8"한 옥타브") : n == 14 ? ko (u8"두 옥타브") : juce::String (n + 1) + ko (u8"도"))
           + (steps > 0 ? ko (u8" 위") : ko (u8" 아래"));
}

juce::String harmonyText (const EditNote& n)
{
    return n.harmonyAlone ? ko (u8"화음 (기준이 쉬는 곳)") : ko (u8"화음: ") + (n.harmonySteps == 0 ? ko (u8"기준과 같은 음") : intervalText (n.harmonySteps));
}

juce::String keyName (int pc)
{
    static const char* const names[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    return names[((pc % 12) + 12) % 12];
}

juce::String scaleTypeName (EditScale::Type t)
{
    using T = EditScale::Type;
    switch (t)
    {
        case T::none:          return ko (u8"없음");
        case T::major:         return ko (u8"장조");
        case T::naturalMinor:  return ko (u8"자연 단조");
        case T::harmonicMinor: return ko (u8"화성 단조");
        case T::melodicMinor:  return ko (u8"가락 단조");
        case T::dorian:        return ko (u8"도리안");
        case T::phrygian:      return ko (u8"프리지안");
        case T::lydian:        return ko (u8"리디안");
        case T::mixolydian:    return ko (u8"믹솔리디안");
        case T::locrian:       return ko (u8"로크리안");
        case T::chromatic:     return ko (u8"반음계");
        case T::custom:        return ko (u8"사용자 지정");
    }
    return {};
}

juce::String scaleName (const EditScale& s)
{
    using T = EditScale::Type;
    if (! s.isSet())
        return ko (u8"스케일 없음");
    if (s.type == T::chromatic)
        return scaleTypeName (s.type);
    if (s.type == T::custom)
    {
        int count = 0;
        for (int d = 0; d < 12; ++d)
            count += (s.degrees() >> d) & 1;
        return keyName (s.key) + " " + scaleTypeName (s.type) + " (" + juce::String (count) + ko (u8"음)");
    }
    return keyName (s.key) + " " + scaleTypeName (s.type);
}

juce::String dbText (double db)
{
    if (std::abs (db) < 0.05)
        return "0 dB";
    return (db > 0.0 ? "+" : "-") + juce::String (std::abs (db), 1) + " dB";
}

juce::String speedText (double speed) { return juce::String (juce::roundToInt (speed * 100.0)) + " %"; }

/** A time handle's command pins the note's onset and end where they play when they are not pinned yet (proto
    time_handle_command): moving a handle warps the note's inside while its ends stay, as in Melodyne. */
static void pinEnds (NoteChange& ch, const EditNote& n)
{
    if ((n.pinned & prop::onsetOut) == 0)
    {
        ch.set |= prop::onsetOut;
        ch.onsetOut = n.u0;
    }
    if ((n.pinned & prop::endOut) == 0)
    {
        ch.set |= prop::endOut;
        ch.endOut = n.u1;
    }
}

juce::String transitionReachText (double kappa)
{
    if (! (kappa < 1.0))
        return ko (u8" (100 % = 녹음 그대로, 위로 끌면 빠르게)");
    return ko (u8" — 느린 전환은 두 음의 가운데를 넘지 못해 실제로는 약 ") + speedText (range::reachedTransition (kappa));
}

juce::String NoteEditorView::featureRefusal()
{
    return ko (u8"이 기능은 아직 쓸 수 없습니다 — Nazori 다음 버전에서 엔진과 연결됩니다");
}

/** What the row's texts need of an event further from the reference than the correction may move it. */
static TrackView offOf (const EditView& e)
{
    TrackView t;
    t.offRegions = 1;
    t.offBySeconds = e.offBySeconds;
    t.reachSeconds = e.reachSeconds;
    return t;
}

juce::String editBanner (const EditView& e)
{
    switch (e.mode)
    {
        case EditMode::analysing:
            return (e.message.isNotEmpty() ? e.message : ko (u8"분석 중 ") + progressText (e.progress))
                   + ko (u8" — 분석이 끝나면 편집할 수 있습니다");
        case EditMode::unavailable:
            return e.message.isNotEmpty() ? e.message : ko (u8"이 이벤트는 편집할 수 없습니다");
        case EditMode::readOnly:
            return ko (u8"읽기 전용 — 새 버전의 Nazori에서 만든 편집입니다");
        case EditMode::editable:
            break;
    }
    if (e.applyFailed)
        return ko (u8"편집 반영 실패 · 다시 시도 중 — 그동안 이전 소리가 재생됩니다");
    if (! e.orphans.empty())
        return ko (u8"편집 ") + juce::String ((int) e.orphans.size()) + ko (u8"개를 이 이벤트의 음에 다시 붙이지 못했습니다");
    if (e.editsUnreadable)
        return ko (u8"편집 기록을 읽지 못했습니다 — 이 이벤트의 이전 편집은 빠졌습니다");
    switch (e.takeState)
    {
        case TakeState::ok:                   break;
        case TakeState::targetSilent:
        case TakeState::midMixSilent:         return ko (u8"소리가 없어 편집할 음이 없습니다");
        case TakeState::referenceMismatch:
        case TakeState::referenceNotCovering:
        case TakeState::targetTooShort:
        case TakeState::referenceSilent:
        case TakeState::referenceTooNoisy:    return takeStateManualText (e.takeState);     // as the track's row says
    }
    if (e.noReference)
        return ko (u8"기준 없음 · 수동 편집만");
    if (const auto t = offOf (e); isFarOff (t))
        return ko (u8"기준보다 ") + offText (t, true)
               + (t.offBySeconds > 0.0f ? ko (u8" — 이벤트를 그만큼 뒤로 옮기세요") : ko (u8" — 이벤트를 그만큼 앞으로 옮기세요"));
    if (e.shared)
        return ko (u8"공유 이벤트: 편집이 복사본에도 적용됩니다");
    const bool head = e.headLostSeconds >= kLostShownSeconds, tail = e.tailLostSeconds >= kLostShownSeconds;
    if (head || tail)
    {
        TrackView t;
        t.headLostSeconds = e.headLostSeconds;
        t.tailLostSeconds = e.tailLostSeconds;
        return lostText (t, false) + ko (u8" — 이벤트 밖으로 밀린 소리는 재생되지 않습니다");
    }
    if (e.ofReference)
        return ko (u8"기준 트랙 — 여기서 고친 음을 다른 트랙이 따라갑니다");
    return {};
}

juce::String editBannerHint (const EditView& e)
{
    switch (e.mode)
    {
        case EditMode::analysing:
            return e.message.isNotEmpty() ? e.message + ko (u8" — Studio One이 이 이벤트의 오디오를 넘겨주면 분석을 시작합니다")
                                          : ko (u8"분석 중 — 음을 찾는 중입니다. 끝나면 음이 나오고 도구를 쓸 수 있습니다");
        case EditMode::unavailable: return editBanner (e);
        case EditMode::readOnly:    return ko (u8"읽기 전용 — 더 새 버전에서 만든 편집이라 이 버전은 그대로 두고 저장합니다. 새 버전으로 열면 편집됩니다");
        case EditMode::editable:    break;
    }
    if (e.applyFailed)
        return ko (u8"편집 반영 실패 — 편집한 소리를 만들지 못했습니다. 자동으로 다시 시도하며, 그동안 이전 소리가 재생됩니다");
    if (! e.orphans.empty())
        return ko (u8"붙지 못한 편집 — 녹음이 바뀌어 원래 음을 찾지 못한 편집입니다. 적용되지 않으며 [목록]에서 보거나 지울 수 있습니다");
    if (e.editsUnreadable)
        return ko (u8"편집 기록을 읽지 못함 — 저장된 편집이 손상되어 무시했습니다. 새로 편집하면 새 기록으로 저장됩니다");
    if (e.takeState != TakeState::ok)
        return ko (u8"자동 보정 안 함 — 이 이벤트는 기준과 맞지 않아 자동 보정이 꺼져 있지만, 손으로 한 편집은 적용됩니다");
    if (e.noReference)
        return ko (u8"기준 없음 — 이 이벤트 밑에 기준 이벤트가 없어 자동 보정은 없고, 손으로 한 편집만 적용됩니다");
    if (e.offBySeconds != 0.0f)
        return offHint (offOf (e));
    if (e.shared)
        return ko (u8"공유 이벤트 — 같은 오디오를 쓰는 복사본(Ctrl+끌기)이 있어 여기서 한 편집이 복사본에도 적용됩니다");
    TrackView t;
    t.headLostSeconds = e.headLostSeconds;
    t.tailLostSeconds = e.tailLostSeconds;
    if (e.ofReference && ! hasLostContent (t))
        return ko (u8"기준 트랙 — 음높이·박자·크기를 고치면 보정 대상 트랙이 바뀐 음에 맞춰 자동으로 다시 보정됩니다. 고치지 않은 음은 녹음 그대로 재생됩니다");
    return lostHint (t);
}

//==============================================================================
NoteEditorView::NoteEditorView (EditorActions& a) : playhead (a), actions (a)
{
    setWantsKeyboardFocus (true);
    setMouseClickGrabsKeyboardFocus (true);
    addAndMakeVisible (playhead);
    playhead.xForSongTime = [this] (double s) -> float
    {
        const auto* e = shownEdit();
        return e == nullptr ? std::numeric_limits<float>::quiet_NaN() : xForTime (s - e->songStart) - (float) playhead.getX();
    };
    playhead.onLeft = [this] (double s) { followPlayhead (s); };
    for (auto* b : { &timeBar, &pitchBar })
    {
        b->setAutoHide (false);
        b->addListener (this);
        addAndMakeVisible (b);
    }
    setHint (*this, toolHint (tool));
    setHint (timeBar, ko (u8"시간 스크롤 — Shift+휠로도 옮길 수 있습니다 (Ctrl+휠: 확대·축소)"));
    setHint (pitchBar, ko (u8"음높이 스크롤 — 휠로도 옮길 수 있습니다 (Alt+휠: 음높이 칸 확대·축소)"));
}

NoteEditorView::~NoteEditorView()
{
    for (auto* b : { &timeBar, &pitchBar })
        b->removeListener (this);
}

const EditView* NoteEditorView::shownEdit() const noexcept
{
    if (preview != nullptr)
        return preview.get();
    return base.get();
}

void NoteEditorView::setEdit (std::shared_ptr<const EditView> e, const Context& c)
{
    context = c;
    if (e == base)
    {
        // the adapter polls: the same snapshot again; only an old preview after a commit may need dropping
        if (base != nullptr && modelCaughtUp())
            repaint();
        return;
    }
    const auto previous = base;
    const std::shared_ptr<const EditView> shownBefore = preview != nullptr ? std::shared_ptr<const EditView> (preview) : base;
    base = std::move (e);
    bool selectionMoved = false;
    roomed = roomedFrom = nullptr;          // rooms asked for the previous state are not this one's
    attackAsked.clear();
    attackRequests = 0;
    if (base == nullptr)
    {
        drag = {};
        preview.reset();
        awaiting = dropping = false;
        selection.clear();
        selectedArea = anchorNote = -1;
        playhead.viewMoved();
        changed (false);
        repaint();
        return;
    }
    if (isDragging() && drag.base != nullptr && drag.base->eventId != base->eventId)
    {
        // another event under a drag: the drag is over, and its preview goes from the event it was made on
        if (drag.previews > 0 && ! lastPreviewCommand.isEmpty())
            dropPreview();
        lastPreviewCommand = {};
        lastPreviewSerial = 0;
        drag = {};
        preview.reset();
        ++externalChanges;
    }
    modelCaughtUp();
    // the same view with other notes (an undo, a split, another event of the track analysed): every note held here, the
    // selection's and a drag's, is found again in the new list
    if (previous != nullptr && previous->eventId == base->eventId)
        selectionMoved = followNotes (*previous);
    if (base->eventId != fittedEvent || ! fitted)
    {
        // another event: its own view and selection
        if (previous != nullptr && previous->eventId == fittedEvent)
            keepPlace (*previous);
        fittedEvent = base->eventId;
        fitted = false;
        opened.reset();
        selection.clear();
        selectedArea = anchorNote = hoverNote = -1;
        selectionMoved = false;             // (the panel shows the new event's anyway)
        awaiting = dropping = false;
        preview.reset();
        askedFrom.reset();
        if (const auto place = places.find (fittedEvent); place != places.end())
        {
            opened = std::make_unique<WindowState::Place> (place->second);
            showPlace (*opened);
        }
        else if (getWidth() > 0)
            fitEvent();
    }
    else if (autoFit && ! isDragging() && previous != nullptr && previous->notes.empty() && previous->ghosts.empty()
             && (! base->notes.empty() || ! base->ghosts.empty()))
    {
        fitEvent();                         // the first notes of an event opened while it was analysed: a low voice lies
                                            // outside the range shown without notes
    }
    // the composed result of the newest preview of this drag replaces the local preview (DESIGN_edit 8.3)
    if (isDragging() && lastPreviewSerial != 0 && base->previewSerial == lastPreviewSerial)
        preview.reset();
    if (shownBefore != nullptr && shownBefore->eventId == base->eventId)
        selectedArea = areaIn (*shownBefore, selectedArea, *shownEdit());
    if (selectionMoved && onSelectionChanged)
        onSelectionChanged();
    checkAsked();
    updateScrollBars();
    playhead.viewMoved();
    changed (false);
    repaint();
}

bool NoteEditorView::modelCaughtUp()
{
    if (! awaiting && ! dropping)
        return false;
    // the commit arrived (a newer revision), or the model did not take it; the dropped preview is out of the model's view
    const bool late = juce::Time::getMillisecondCounter() - awaitSince > awaitTimeout;
    if (late || (base->revision != awaitRevision && ! base->pending))
        awaiting = false;
    if (late || base->previewSerial == 0)
        dropping = false;
    if (awaiting || dropping || (isDragging() && drag.moved))
        return false;                       // (a drag that runs has a preview of its own)
    if (isDragging() && preview != nullptr)
        drag.base = base;                   // (pressed on that preview, not moved yet)
    preview.reset();
    return true;
}

const EditScale& NoteEditorView::gridScale() const noexcept
{
    static const EditScale none;
    if (previewScale != nullptr)
        return *previewScale;
    const auto* e = shownEdit();
    return e != nullptr ? e->scale : none;
}

bool NoteEditorView::followsSongKeys() const noexcept
{
    const auto* e = shownEdit();
    return e != nullptr && ! e->songKeys.empty() && ! gridScale().isSet();
}

EditScale NoteEditorView::scaleAt (double u) const
{
    return followsSongKeys() ? shownEdit()->songKeyAt (u) : gridScale();
}

std::pair<double, double> NoteEditorView::attackReach (int note)
{
    const std::pair<double, double> whole { range::attackMin, range::attackMax };
    const auto* e = base.get();
    if (e == nullptr || note < 0 || note >= (int) e->notes.size())
        return whole;
    auto fit = [&whole] (double lo, double hi) -> std::pair<double, double>
    {
        if (lo > hi)                                    // computed, nothing reachable (+inf / -inf): 범위 없음
            return { std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity() };
        if (! (std::isfinite (lo) && std::isfinite (hi)))
            return whole;                               // not known
        lo = juce::jlimit (range::attackMin, range::attackMax, lo);
        return { lo, juce::jlimit (lo, range::attackMax, hi) };
    };
    const auto& n = e->notes[(size_t) note];
    if (! std::isnan (n.attackMin) && ! std::isnan (n.attackMax))     // (an empty range is infinite, not NaN)
        return fit (n.attackMin, n.attackMax);
    for (const auto& a : attackAsked)
        if (a.first == note)
            return a.second;
    if (attackRequests >= kMaxRoomRequests)
        return whole;
    ++attackRequests;
    EditNote out = n;
    const auto r = actions.attackRange (note, out) ? fit (out.attackMin, out.attackMax) : whole;
    attackAsked.push_back ({ note, r });
    return r;
}

void NoteEditorView::setModal (bool m)
{
    if (m == modal)
        return;
    modal = m;
    if (modal && isDragging() && drag.kind != DragKind::external)
        cancelGesture();
    setInterceptsMouseClicks (! modal, true);       // the panel over the view (a child) still takes its clicks
    changed (false);
}

void NoteEditorView::setPreviewScale (const EditScale* s)
{
    if (s == nullptr)
        previewScale.reset();
    else
        previewScale = std::make_unique<EditScale> (*s);
    repaint();
}

void NoteEditorView::setTool (EditTool t)
{
    if (t == tool)
        return;
    if (isDragging())
        cancelGesture();
    tool = t;
    setFeedback ({}, false);
    if (onToolChanged)
        onToolChanged();
    updateMouseCursor();                    // a key changed the tool: the cursor follows without a mouse move
    repaint();
}

void NoteEditorView::setSnap (SnapMode s)
{
    if (s == snap)
        return;
    snap = s;
    if (onSnapChanged)
        onSnapChanged();
}

void NoteEditorView::setShowOriginal (bool b)
{
    if (b == showOriginal)
        return;
    showOriginal = b;
    if (onViewChanged)
        onViewChanged();
    repaint();
}

bool NoteEditorView::isDragging() const noexcept { return drag.kind != DragKind::none; }

bool NoteEditorView::canEdit() const noexcept { return base != nullptr && base->editable(); }

juce::String NoteEditorView::refusal() const
{
    if (base == nullptr)
        return ko (u8"편집할 이벤트가 없습니다 — Studio One에서 이벤트를 고르세요");
    switch (base->mode)
    {
        case EditMode::editable:    return {};
        case EditMode::analysing:   return ko (u8"분석이 끝나면 편집할 수 있습니다");
        case EditMode::readOnly:    return ko (u8"읽기 전용 — 새 버전의 Nazori에서 만든 편집이라 바꿀 수 없습니다");
        case EditMode::unavailable: return base->message.isNotEmpty() ? base->message : ko (u8"이 이벤트는 편집할 수 없습니다");
    }
    return {};
}

//==============================================================================
// geometry

juce::Rectangle<float> NoteEditorView::plotArea() const noexcept
{
    auto r = getLocalBounds().toFloat().reduced (1.0f);
    r.removeFromLeft (kGutterW);
    r.removeFromRight (kBarW + 2.0f);
    r.removeFromBottom (kBarW + 2.0f);
    r.removeFromBottom (kRulerH);
    if (r.getHeight() >= 150.0f)
        r.removeFromBottom (kStripH + 4.0f);
    r.removeFromTop (2.0f);
    return r;
}

juce::Rectangle<float> NoteEditorView::stripArea() const noexcept
{
    auto r = getLocalBounds().toFloat().reduced (1.0f);
    r.removeFromLeft (kGutterW);
    r.removeFromRight (kBarW + 2.0f);
    r.removeFromBottom (kBarW + 2.0f);
    r.removeFromBottom (kRulerH);
    if (r.getHeight() - 2.0f < 150.0f)
        return {};
    return r.removeFromBottom (kStripH + 4.0f).withTrimmedTop (4.0f);
}

juce::Rectangle<float> NoteEditorView::rulerArea() const noexcept
{
    auto r = getLocalBounds().toFloat().reduced (1.0f);
    r.removeFromLeft (kGutterW);
    r.removeFromRight (kBarW + 2.0f);
    r.removeFromBottom (kBarW + 2.0f);
    return r.removeFromBottom (kRulerH);
}

float NoteEditorView::xForTime (double u) const noexcept
{
    return plotArea().getX() + (float) ((u - viewU0) * pxPerSec);
}

double NoteEditorView::timeForX (float x) const noexcept
{
    return viewU0 + (double) (x - plotArea().getX()) / pxPerSec;
}

float NoteEditorView::yForCents (double c) const noexcept
{
    return plotArea().getY() + (float) ((topC - c) / 100.0) * laneH;
}

double NoteEditorView::centsForY (float y) const noexcept
{
    return topC - (double) ((y - plotArea().getY()) / laneH) * 100.0;
}

juce::Rectangle<float> NoteEditorView::noteBox (int i) const
{
    const auto* e = shownEdit();
    if (e == nullptr || i < 0 || i >= (int) e->notes.size())
        return {};
    const auto& n = e->notes[(size_t) i];
    const float x0 = xForTime (n.u0), x1 = xForTime (n.u1);
    // F9: the height follows the note's loudness (its recorded level and its gain): the loudest note at full height,
    // 30 dB below at 40 % of it
    const double level = n.levelDb + ((n.pinned & prop::gain) != 0 ? n.gainDb : 0.0);
    const float factor = juce::jlimit (0.4f, 1.0f, 1.0f + (float) level / 50.0f);
    const float h = juce::jmax (6.0f, laneH * 0.86f * factor);
    const float yc = yForCents (n.centre);
    return { x0, yc - h * 0.5f, juce::jmax (2.0f, x1 - x0), h };
}

//==============================================================================
// view

void NoteEditorView::resized()
{
    auto r = getLocalBounds().reduced (1);
    pitchBar.setBounds (r.getRight() - (int) kBarW, r.getY() + 2, (int) kBarW,
                        juce::jmax (0, r.getHeight() - (int) kBarW - 4 - (int) kRulerH));
    timeBar.setBounds (r.getX() + (int) kGutterW, r.getBottom() - (int) kBarW,
                       juce::jmax (0, r.getWidth() - (int) kGutterW - (int) kBarW - 2), (int) kBarW);
    const auto over = plotArea().withBottom (rulerArea().getBottom()).getSmallestIntegerContainer();
    playhead.setBounds (over);
    playhead.setRulerTop (rulerArea().getY() - (float) over.getY());
    // until the user zooms or scrolls, the view keeps showing the whole event at any size
    if (base != nullptr && opened != nullptr)
        showPlace (*opened);
    else if (base != nullptr && (! fitted || autoFit))
        fitEvent();
    else
    {
        clampView();
        updateScrollBars();
    }
    followView();
}

void NoteEditorView::fitEvent()
{
    const auto* e = shownEdit();
    const auto plot = plotArea();
    if (e == nullptr || plot.getWidth() < 20.0f || plot.getHeight() < 10.0f)
        return;
    const double len = juce::jmax (0.5, e->length);
    const double pad = juce::jmax (0.05, len * 0.02);
    pxPerSec = (double) plot.getWidth() / (len + 2.0 * pad);
    viewU0 = -pad;
    double lo = 1.0e9, hi = -1.0e9;
    for (const auto& n : e->notes)
    {
        lo = juce::jmin (lo, (double) juce::jmin (n.centre, n.originalCentre));
        hi = juce::jmax (hi, (double) juce::jmax (n.centre, n.originalCentre));
    }
    for (const auto& gh : e->ghosts)
    {
        lo = juce::jmin (lo, (double) gh.centre);
        hi = juce::jmax (hi, (double) gh.centre);
    }
    if (lo > hi)
    {
        lo = 6000.0;
        hi = 7200.0;
    }
    const double highest = hi;
    lo -= 250.0;
    hi += 250.0;
    if (hi - lo < 1200.0)
    {
        const double mid = 0.5 * (lo + hi);
        lo = mid - 600.0;
        hi = mid + 600.0;
    }
    laneH = juce::jlimit (kMinLaneH, kMaxLaneH, plot.getHeight() / (float) ((hi - lo) / 100.0));
    topC = 0.5 * (lo + hi) + (double) (plot.getHeight() * 0.5f / laneH) * 100.0;
    // (in a low window the margin of 2.5 semitones is less than the marks above the highest note need)
    topC = juce::jmax (topC, highest + (double) ((juce::jmax (6.0f, laneH * 0.86f) * 0.5f + 13.0f) / laneH) * 100.0);
    fitted = true;
    autoFit = true;
    opened.reset();
    clampView();
    updateScrollBars();
    followView();
    if (onViewChanged)
        onViewChanged();
    repaint();
}

void NoteEditorView::keepPlace (const EditView& e)
{
    if (! fitted || autoFit)
        places.erase (e.eventId);
    else        // (the track view's origin is its first event's start, which another track does not share: in song time)
        places[e.eventId] = { viewU0 + (e.eventId == kTrackViewId ? e.songStart : 0.0), pxPerSec, topC, laneH };
}

void NoteEditorView::showPlace (const WindowState::Place& p)
{
    viewU0 = p.start - (base->eventId == kTrackViewId ? base->songStart : 0.0);
    pxPerSec = p.pxPerSec;
    topC = p.topCents;
    laneH = juce::jlimit (kMinLaneH, kMaxLaneH, p.laneHeight);
    fitted = true;
    autoFit = false;
    clampView();
    updateScrollBars();
    if (onViewChanged)
        onViewChanged();
    repaint();
}

std::map<uint64_t, WindowState::Place> NoteEditorView::getPlaces() const
{
    auto all = places;
    if (base != nullptr && base->eventId == fittedEvent)
    {
        if (! fitted || autoFit)
            all.erase (fittedEvent);
        else if (opened != nullptr)
            all[fittedEvent] = *opened;     // (not moved since the window opened: as it came, whatever this window's size)
        else
            all[fittedEvent] = { viewU0 + (fittedEvent == kTrackViewId ? base->songStart : 0.0), pxPerSec, topC, laneH };
    }
    return all;
}

void NoteEditorView::setPlaces (std::map<uint64_t, WindowState::Place> p) { places = std::move (p); }

void NoteEditorView::reveal (double u0, double u1)
{
    const double visible = (double) plotArea().getWidth() / pxPerSec;
    if (base == nullptr || autoFit || u1 <= u0 || isDragging())
        return;
    const double seen = juce::jmin (u1, viewU0 + visible) - juce::jmax (u0, viewU0);
    if (seen >= juce::jmin (0.25 * visible, 0.9 * (u1 - u0)))
        return;
    opened.reset();
    viewU0 = u0 - 0.05 * visible;
    clampView();
    updateScrollBars();
    if (onViewChanged)
        onViewChanged();
    repaint();
}

void NoteEditorView::zoomToSelection()
{
    const auto* e = shownEdit();
    const auto plot = plotArea();
    if (e == nullptr || selection.empty() || plot.getWidth() < 20.0f)
        return;
    double u0 = 1.0e9, u1 = -1.0e9, lo = 1.0e9, hi = -1.0e9;
    for (int i : selection)
    {
        const auto& n = e->notes[(size_t) i];
        u0 = juce::jmin (u0, n.u0 - n.leadIn);
        u1 = juce::jmax (u1, n.u1 + n.tail);
        lo = juce::jmin (lo, (double) n.centre);
        hi = juce::jmax (hi, (double) n.centre);
    }
    const double span = juce::jmax (0.2, u1 - u0);
    userMoved();
    pxPerSec = (double) plot.getWidth() / (span * 1.2);
    viewU0 = u0 - span * 0.1;
    const double cents = juce::jmax (800.0, hi - lo + 600.0);
    laneH = juce::jlimit (kMinLaneH, kMaxLaneH, plot.getHeight() / (float) (cents / 100.0));
    topC = 0.5 * (lo + hi) + (double) (plot.getHeight() * 0.5f / laneH) * 100.0;
    clampView();
    updateScrollBars();
    followView();
    if (onViewChanged)
        onViewChanged();
    repaint();
}

float NoteEditorView::zoomAnchor() const noexcept
{
    return playhead.isInView() ? (float) playhead.getX() + playhead.lineX() : plotArea().getCentreX();
}

void NoteEditorView::zoomTime (double factor, float anchorX)
{
    const double anchor = timeForX (anchorX);
    userMoved();
    pxPerSec *= factor;
    clampView();
    viewU0 = anchor - (double) (anchorX - plotArea().getX()) / pxPerSec;
    clampView();
    updateScrollBars();
    followView();
    if (onViewChanged)
        onViewChanged();
    repaint();
}

void NoteEditorView::zoomPitch (double factor, float anchorY)
{
    const double anchor = centsForY (anchorY);
    userMoved();
    laneH = juce::jlimit (kMinLaneH, kMaxLaneH, (float) (laneH * factor));
    topC = anchor + (double) ((anchorY - plotArea().getY()) / laneH) * 100.0;
    clampView();
    updateScrollBars();
    followView();
    repaint();
}

void NoteEditorView::scrollTime (double seconds)
{
    userMoved();
    viewU0 += seconds;
    clampView();
    updateScrollBars();
    followView();
    repaint();
}

void NoteEditorView::scrollPitch (double cents)
{
    userMoved();
    topC += cents;
    clampView();
    updateScrollBars();
    followView();
    repaint();
}

void NoteEditorView::clampView()
{
    const auto plot = plotArea();
    const auto* e = shownEdit();
    const double len = e != nullptr ? juce::jmax (0.5, e->length) : 10.0;
    const double w = juce::jmax (1.0, (double) plot.getWidth());
    pxPerSec = juce::jlimit (w / (len + 4.0), 4000.0, pxPerSec);
    const double visible = w / pxPerSec;
    const double lo = -1.0, hi = len + 1.0;
    if (visible >= hi - lo)
        viewU0 = lo - 0.5 * (visible - (hi - lo));
    else
        viewU0 = juce::jlimit (lo, hi - visible, viewU0);
    const double visibleCents = (double) (plot.getHeight() / laneH) * 100.0;
    if (visibleCents >= kMaxCents - kMinCents)
        topC = 0.5 * (kMaxCents + kMinCents) + 0.5 * visibleCents;
    else
        topC = juce::jlimit (kMinCents + visibleCents, kMaxCents, topC);
    playhead.viewMoved();                   // (every change of the view ends here)
}

void NoteEditorView::followPlayhead (double songSeconds)
{
    const auto* e = shownEdit();
    if (e == nullptr || autoFit || isDragging() || modal || seeking || (followsPlayback && ! followsPlayback()))
        return;
    const double u = songSeconds - e->songStart, visible = (double) plotArea().getWidth() / pxPerSec;
    if (u < 0.0 || u > e->length)
        return;                             // the event is over (or not reached): the view stays with it
    opened.reset();
    viewU0 = u - 0.05 * visible;
    clampView();
    updateScrollBars();
    if (onViewChanged)
        onViewChanged();
    repaint();
}

void NoteEditorView::seekTo (float px)
{
    const auto* e = shownEdit();
    const auto ruler = rulerArea();
    px = juce::jlimit (ruler.getX(), ruler.getRight(), px);
    if (e == nullptr || std::abs (px - soughtX) < 1.0f)
        return;
    soughtX = px;
    actions.setPlayPosition (juce::jmax (0.0, e->songStart + timeForX (px)));
}

void NoteEditorView::updateScrollBars()
{
    const auto plot = plotArea();
    const auto* e = shownEdit();
    const double len = e != nullptr ? juce::jmax (0.5, e->length) : 10.0;
    const double visible = juce::jmax (0.001, (double) plot.getWidth() / pxPerSec);
    timeBar.setRangeLimits (juce::jmin (-1.0, viewU0), juce::jmax (len + 1.0, viewU0 + visible), juce::dontSendNotification);
    timeBar.setCurrentRange (viewU0, visible, juce::dontSendNotification);
    const double visibleCents = (double) (plot.getHeight() / laneH) * 100.0;
    pitchBar.setRangeLimits (0.0, juce::jmax (kMaxCents - kMinCents, kMaxCents - topC + visibleCents), juce::dontSendNotification);
    pitchBar.setCurrentRange (kMaxCents - topC, visibleCents, juce::dontSendNotification);
}

void NoteEditorView::followView()
{
    if (drag.kind == DragKind::none || drag.kind == DragKind::external)
        return;
    drag.start = { xForTime (drag.startU), yForCents (drag.startC) };
}

bool NoteEditorView::autoScroll (juce::Point<float> pos)
{
    lastScroll = {};
    const bool horizontal = drag.kind == DragKind::time || drag.kind == DragKind::front || drag.kind == DragKind::back
                            || drag.kind == DragKind::newArea || drag.kind == DragKind::areaStart
                            || drag.kind == DragKind::areaEnd || drag.kind == DragKind::band;
    const bool vertical = drag.kind == DragKind::pitch || drag.kind == DragKind::band;
    if (! horizontal && ! vertical)
        return false;
    if (clamped)
    {
        // the last step hit a limit (the octave, the free room): more view that way would show nothing reachable
        scrollClock = -1.0;
        return false;
    }
    const auto plot = plotArea();
    if (plot.getWidth() < 4.0f * kAutoScrollEdge || plot.getHeight() < 2.0f * kAutoScrollEdge)
        return false;
    // how far the pointer is past the line where an edge starts scrolling (positive: past it, toward the edge); the
    // line is the edge itself when the drag began inside that margin (grabbing a note at the edge does not scroll)
    auto past = [] (float p, float edge, float origin, float inward)
    {
        const float line = (origin - (edge + inward)) * inward < 0.0f ? edge : edge + inward;
        return (line - p) * (inward > 0.0f ? 1.0f : -1.0f);
    };
    // pixels per second toward an edge
    auto speed = [] (float over) { return over <= 0.0f ? 0.0f : juce::jmin (kAutoScrollMaxSpeed, 40.0f + 20.0f * over); };
    float vx = 0.0f, vy = 0.0f;
    if (horizontal)
        vx = speed (past (pos.x, plot.getRight(), drag.origin.x, -kAutoScrollEdge))
             - speed (past (pos.x, plot.getX(), drag.origin.x, kAutoScrollEdge));
    if (vertical)
        vy = speed (past (pos.y, plot.getBottom(), drag.origin.y, -kAutoScrollEdge))
             - speed (past (pos.y, plot.getY(), drag.origin.y, kAutoScrollEdge));
    if (vx == 0.0f && vy == 0.0f)
    {
        scrollClock = -1.0;
        return false;
    }
    // the time since the last step (entering the zone starts the clock: no jump), at least 10 ms apart
    const double now = clock != nullptr ? clock() : juce::Time::getMillisecondCounterHiRes();
    if (scrollClock < 0.0)
    {
        scrollClock = now;
        return false;
    }
    if (now - scrollClock < 10.0)
        return false;
    const float seconds = (float) (juce::jmin (50.0, now - scrollClock) / 1000.0);
    scrollClock = now;
    const float dx = vx * seconds, dy = vy * seconds;
    const double u0 = viewU0, c0 = topC;
    viewU0 += (double) dx / pxPerSec;
    topC -= (double) dy / (double) laneH * 100.0;
    clampView();
    if (viewU0 == u0 && topC == c0)
        return false;                       // at the end of the scroll range
    userMoved();
    lastScroll = { (float) ((viewU0 - u0) * pxPerSec), (float) ((c0 - topC) / 100.0 * (double) laneH) };
    updateScrollBars();
    followView();
    if (onViewChanged)
        onViewChanged();
    return true;
}

void NoteEditorView::scrollBarMoved (juce::ScrollBar* bar, double start)
{
    userMoved();
    if (bar == &timeBar)
        viewU0 = start;
    else
        topC = kMaxCents - start;
    clampView();
    followView();
    repaint();
}

//==============================================================================
// selection

void NoteEditorView::setSelection (std::vector<int> s)
{
    const auto* e = shownEdit();
    const int n = e != nullptr ? (int) e->notes.size() : 0;
    s.erase (std::remove_if (s.begin(), s.end(), [n] (int i) { return i < 0 || i >= n; }), s.end());
    std::sort (s.begin(), s.end());
    s.erase (std::unique (s.begin(), s.end()), s.end());
    if (s == selection)
        return;
    selection = std::move (s);
    if (onSelectionChanged)
        onSelectionChanged();
    changed (false);
    repaint();
}

void NoteEditorView::selectAll()
{
    const auto* e = shownEdit();
    if (e == nullptr)
        return;
    std::vector<int> all ((size_t) e->notes.size());
    for (size_t i = 0; i < all.size(); ++i)
        all[i] = (int) i;
    setSelection (std::move (all));
}

std::vector<int> NoteEditorView::notesNow (const EditView& was, const std::vector<int>& notes) const
{
    std::vector<int> found;
    if (base == nullptr || was.eventId != base->eventId)
        return found;
    const auto at = notesIn (was, *base);
    for (int i : notes)
        if (i >= 0 && i < (int) at.size() && at[(size_t) i] >= 0)
            found.push_back (at[(size_t) i]);
    std::sort (found.begin(), found.end());
    return found;
}

bool NoteEditorView::followNotes (const EditView& was)
{
    const auto at = notesIn (was, *base);
    bool same = was.notes.size() == base->notes.size() && was.eventStarts == base->eventStarts;
    for (int i = 0; same && i < (int) at.size(); ++i)
        same = at[(size_t) i] == i;
    if (! same)
    {
        auto now = [&at] (int i) { return i >= 0 && i < (int) at.size() ? at[(size_t) i] : -1; };
        // the track view's time 0 is its first event's start: with another one the notes stay where they are on screen
        const double origin = was.eventId == kTrackViewId ? was.songStart - base->songStart : 0.0;
        if (origin != 0.0)
        {
            viewU0 += origin;
            drag.startU += origin;
            clampView();
            followView();
            askedFrom.reset();              // (its times are the old ones)
        }
        std::vector<std::pair<int, double>> asked;
        for (const auto& a : askedTimes)
            if (const int i = now (a.first); i >= 0)
                asked.push_back ({ i, base->notes[(size_t) i].t0 });
        askedTimes = std::move (asked);
        anchorNote = now (anchorNote);
        hoverNote = now (hoverNote);
        const auto before = std::exchange (selection, notesNow (was, selection));
        if (isDragging())
        {
            if (! followDrag (at))
                endLostDrag();
        }
        else
        {
            if (preview != nullptr)
                preview = withValuesOf (*preview, at);      // (a finished drag's: modelCaughtUp)
            if (origin != 0.0 && autoFit)
                fitEvent();
        }
        return selection != before;
    }
    // an edge of a protected area is dragged: the areas can be others too (in a state with neither the drag's preview in it nor a
    // commit still to come)
    if ((drag.kind == DragKind::areaStart || drag.kind == DragKind::areaEnd) && isSettled (*base) && ! followDrag (at))
        endLostDrag();
    if (! isDragging() || drag.base == nullptr || ! isSettled (*base))
        return false;
    // an edit made outside the view (the inspector's, 음정 맞춤's) goes on from what an undo, or a commit that was on its way, made
    if (drag.kind == DragKind::external && base->revision != drag.base->revision)
    {
        drag.base = base;
        lastPreviewCommand = {};            // (the model dropped its preview with it)
        ++externalChanges;
        buildPreview();
        sendPreview();
    }
    return false;
}

void NoteEditorView::endLostDrag()
{
    if (drag.kind == DragKind::external)
        ++externalChanges;
    cancelGesture();
}

bool NoteEditorView::followDrag (const std::vector<int>& at)
{
    const auto held = drag.base;
    if (held == nullptr || held->notes.size() != at.size())
        return false;
    // the same note, as long as it was
    auto now = [&] (int i)
    {
        if (i < 0 || i >= (int) at.size() || at[(size_t) i] < 0)
            return -1;
        const auto& a = held->notes[(size_t) i];
        const auto& b = base->notes[(size_t) at[(size_t) i]];
        return std::abs ((b.t1 - b.t0) - (a.t1 - a.t0)) < kSameTime ? at[(size_t) i] : -1;
    };
    auto d = drag;
    for (int& i : d.notes)
        if ((i = now (i)) < 0)
            return false;
    if (d.note >= 0 && (d.note = now (d.note)) < 0)
        return false;
    for (auto& ch : d.command.changes)
    {
        const int i = now (ch.index);
        if (i < 0)
            return false;
        const double off = base->notes[(size_t) i].t0 - held->notes[(size_t) ch.index].t0;
        for (double* v : { &ch.t0, &ch.t1, &ch.onsetOut, &ch.endOut })
            *v += off;
        for (auto& h : ch.timeHandles)
        {
            h.first += off;
            h.second += off;
        }
        ch.index = i;
    }
    if ((d.kind == DragKind::areaStart || d.kind == DragKind::areaEnd) && isSettled (*base)
        && (d.area = areaIn (*held, d.area, *base)) < 0)
        return false;
    std::vector<int> band;
    for (int i : d.bandBase)
        if (i >= 0 && i < (int) at.size() && at[(size_t) i] >= 0)
            band.push_back (at[(size_t) i]);
    d.bandBase = std::move (band);
    d.base = withValuesOf (*held, at);
    d.roomsAsked = false;                   // (asked again where the new state does not carry it)
    drag = std::move (d);
    if (drag.kind == DragKind::external)
    {
        ++externalChanges;
        buildPreview();
        sendPreview();
    }
    else if (drag.moved)
        dragTo (drag.now, drag.mods, false);
    else if (preview != nullptr)
        preview = withValuesOf (*preview, at);
    return true;
}

std::shared_ptr<EditView> NoteEditorView::withValuesOf (const EditView& was, const std::vector<int>& at) const
{
    auto out = std::make_shared<EditView> (*base);
    struct Moved { int from, to; double off; };
    std::vector<Moved> moved;               // the notes whose curve is another one now
    auto next = [&at] (int i, int by) { return i + by >= 0 && i + by < (int) at.size() ? at[(size_t) (i + by)] : -1; };
    for (int i = 0; i < (int) at.size() && i < (int) was.notes.size(); ++i)
    {
        const int j = at[(size_t) i];
        if (j < 0)
            continue;
        const auto& o = was.notes[(size_t) i];
        const auto& n = base->notes[(size_t) j];
        const double off = n.t0 - o.t0;
        if (std::abs (n.t1 - o.t1 - off) >= kSameTime)
            continue;                       // (another note begins there now)
        auto& to = out->notes[(size_t) j];
        to = o;
        shiftNote (to, off);
        // what it has with the notes beside it is as they are now
        to.softBefore = n.softBefore;
        to.softAfter = n.softAfter;
        to.transitionWorks = n.transitionWorks;
        if (next (i, -1) != j - 1 || (next (i, 1) != j + 1 && j + 1 < (int) base->notes.size()))
            copyRoom (to, n);
        if (to.u0 != n.u0 || to.u1 != n.u1 || to.centre != n.centre || to.driftPct != n.driftPct || to.vibratoPct != n.vibratoPct)
            moved.push_back ({ i, j, off });
    }
    if (! isSettled (*base))
    {
        // (the new state shows the protected areas as dragged, or as they were before a commit)
        out->protectedAreas = was.protectedAreas;
        out->areaEvents = was.areaEvents;
        for (int i = 0; i < (int) out->protectedAreas.size(); ++i)
        {
            const auto event = eventOf (out->areaEvents, i);
            const double off = eventStart (*base, event) - eventStart (was, event);
            auto& a = out->protectedAreas[(size_t) i];
            for (double* v : { &a.t0, &a.t1, &a.u0, &a.u1 })
                *v += off;
        }
        for (int i = 0; i < (int) base->areaEvents.size(); ++i)
            if (std::none_of (was.eventStarts.begin(), was.eventStarts.end(), [&] (const auto& s) { return s.first == base->areaEvents[(size_t) i]; }))
            {
                out->protectedAreas.push_back (base->protectedAreas[(size_t) i]);
                out->areaEvents.push_back (base->areaEvents[(size_t) i]);
            }
    }
    auto& cv = out->curves;
    const auto& old = was.curves;
    if (! (cv.step > 0.0 && old.step > 0.0))
        return out;
    auto points = [&cv] (double u0, double u1, const std::function<void (size_t)>& f)
    {
        const auto k0 = (size_t) juce::jmax (0.0, std::ceil ((u0 - cv.start) / cv.step));
        const auto k1 = (size_t) juce::jmax (0.0, std::floor ((u1 - cv.start) / cv.step));
        for (size_t k = k0; k <= k1 && k < cv.size(); ++k)
            f (k);
    };
    auto put = [] (std::vector<float>& v, size_t k, float x) { if (k < v.size()) v[k] = x; };
    for (const auto& m : moved)
        points (base->notes[(size_t) m.to].u0, base->notes[(size_t) m.to].u1, [&] (size_t k)
        {
            put (cv.corrected, k, std::numeric_limits<float>::quiet_NaN());
            put (cv.original, k, std::numeric_limits<float>::quiet_NaN());
        });
    for (const auto& m : moved)
        points (was.notes[(size_t) m.from].u0 + m.off, was.notes[(size_t) m.from].u1 + m.off, [&] (size_t k)
        {
            const double x = (cv.start + (double) k * cv.step - m.off - old.start) / old.step;
            put (cv.corrected, k, sampleAt (old.corrected, x));
            put (cv.original, k, sampleAt (old.original, x));
        });
    return out;
}

void NoteEditorView::selectFromClick (int note, juce::ModifierKeys mods)
{
    if (mods.isShiftDown() && anchorNote >= 0)
    {
        std::vector<int> range;
        for (int i = juce::jmin (anchorNote, note); i <= juce::jmax (anchorNote, note); ++i)
            range.push_back (i);
        setSelection (range);
        return;
    }
    if (std::find (selection.begin(), selection.end(), note) == selection.end())
        setSelection ({ note });
    anchorNote = note;
}

//==============================================================================
// hit testing

int NoteEditorView::firstVisibleNote (const EditView& e, double u) const
{
    // notes are sorted by u0 and do not overlap: the first whose end (with its tail) reaches u
    auto it = std::lower_bound (e.notes.begin(), e.notes.end(), u,
                                [] (const EditNote& n, double t) { return n.u1 + n.tail < t; });
    return (int) (it - e.notes.begin());
}

juce::Point<float> NoteEditorView::transitionMark (int note) const
{
    const auto a = noteBox (note), b = noteBox (note + 1);
    return { a.getRight(), 0.5f * (a.getCentreY() + b.getCentreY()) };
}

int NoteEditorView::transitionMarkAt (const EditView& e, juce::Point<float> p, float reach) const
{
    int best = -1;
    const int first = firstVisibleNote (e, timeForX (p.x) - 0.5);
    for (int i = juce::jmax (0, first - 1); i < juce::jmin ((int) e.notes.size() - 1, first + 65); ++i)
        if (e.notes[(size_t) i].softAfter)
        {
            const float d = p.getDistanceFrom (transitionMark (i));
            if (d <= reach)
            {
                reach = d;
                best = i;
            }
        }
    return best;
}

NoteEditorView::Hit NoteEditorView::hitAt (juce::Point<float> p) const
{
    Hit h;
    const auto* e = shownEdit();
    if (e == nullptr)
        return h;
    const auto plot = plotArea(), strip = stripArea();
    if (tool == EditTool::protect && (plot.contains (p) || strip.contains (p)))
    {
        for (int i = 0; i < (int) e->protectedAreas.size(); ++i)
        {
            const auto& a = e->protectedAreas[(size_t) i];
            const float x0 = xForTime (a.u0), x1 = xForTime (a.u1);
            if (std::abs (p.x - x0) <= kEdgePx)
                return { Part::areaStart, -1, i };
            if (std::abs (p.x - x1) <= kEdgePx)
                return { Part::areaEnd, -1, i };
            if (p.x > x0 && p.x < x1)
                h = { Part::area, -1, i };
        }
        if (h.part != Part::none)
            return h;
    }
    if (! plot.contains (p))
        return h;
    if (tool == EditTool::split)
    {
        for (int i = 0; i + 1 < (int) e->notes.size(); ++i)
        {
            const auto& a = e->notes[(size_t) i];
            const auto& b = e->notes[(size_t) i + 1];
            if (! a.softAfter && b.u0 - a.u1 > kMergeGapSeconds)
                continue;
            const float bx = a.softAfter ? xForTime (a.u1) : 0.5f * (xForTime (a.u1) + xForTime (b.u0));
            const auto ba = noteBox (i), bb = noteBox (i + 1);
            if (std::abs (p.x - bx) <= 4.0f && p.y >= juce::jmin (ba.getY(), bb.getY()) - 4.0f
                && p.y <= juce::jmax (ba.getBottom(), bb.getBottom()) + 4.0f)
                return { Part::separation, i, -1 };
        }
    }
    // F3: the mark of a transition (the pitch tool) is grabbed where it is drawn: over the blobs' ends when they are wide
    // enough to keep a body beside it, and between the blobs when the step is wider than a blob
    const bool marks = tool == EditTool::pitch && hasFeature (feature::transition);
    const int first = firstVisibleNote (*e, timeForX (p.x) - 0.5);
    for (int i = juce::jmin ((int) e->notes.size() - 1, first + 64); i >= juce::jmax (0, first - 1); --i)
    {
        const auto box = noteBox (i);
        const auto& n = e->notes[(size_t) i];
        // F6: a time handle (the 박자 tool) over the edges, its head under the blob included
        if (tool == EditTool::time && p.y >= box.getY() - 2.0f && p.y <= box.getBottom() + 8.0f)
            for (int k = 0; k < (int) n.timeHandles.size(); ++k)
                if (std::abs (p.x - xForTime (n.timeHandles[(size_t) k].second)) <= 4.0f)
                    return { Part::handle, i, -1, k };
        if (! box.expanded (0.0f, 2.0f).contains (p))
            continue;
        // F3: the rear part of a note before a legato neighbour (the pitch tool): the transition into the next note
        // (where its speed changes nothing only the mark answers, saying so)
        if (tool == EditTool::pitch && n.softAfter && i + 1 < (int) e->notes.size() && e->notes[(size_t) i + 1].transitionWorks
            && box.getWidth() >= 3.0f * kEdgePx && box.getRight() - p.x <= kEdgePx + 3.0f)
            return { Part::transition, i, -1 };
        if (marks && box.getWidth() >= 3.0f * kEdgePx)
            if (const int m = transitionMarkAt (*e, p, 4.5f); m >= 0)
                return { Part::transition, m, -1 };
        if ((tool == EditTool::select || tool == EditTool::time) && box.getWidth() >= 3.0f * kEdgePx)
        {
            if (p.x - box.getX() <= kEdgePx)
                return { Part::front, i, -1 };
            if (box.getRight() - p.x <= kEdgePx)
                return { Part::back, i, -1 };
        }
        return { Part::body, i, -1 };
    }
    if (marks)
        if (const int m = transitionMarkAt (*e, p, 7.0f); m >= 0)
            return { Part::transition, m, -1 };
    return h;
}

//==============================================================================
// limits (DESIGN_edit 10.1) and free room (decision 5)

double NoteEditorView::clampCentre (const EditNote& n, double c, juce::String& why) const
{
    const double lo = (double) n.originalCentre - kMaxPitchCents, hi = (double) n.originalCentre + kMaxPitchCents;
    if (c < lo || c > hi)
        why = octaveHint();
    return juce::jlimit (lo, hi, c);
}

std::shared_ptr<const EditView> NoteEditorView::roomBase() const
{
    if (drag.base != nullptr)
        return drag.base;
    return roomed != nullptr && roomedFrom == base ? roomed : base;
}

std::shared_ptr<const EditView> NoteEditorView::withRooms (std::shared_ptr<const EditView> e, const std::vector<int>& notes)
{
    if (e == nullptr || notes.empty())
        return e;
    // a run of consecutive notes moves as a block: its first note faces left, its last note right (clampMove)
    auto sorted = notes;
    std::sort (sorted.begin(), sorted.end());
    sorted.erase (std::unique (sorted.begin(), sorted.end()), sorted.end());
    std::vector<int> ends;
    for (size_t k = 0; k < sorted.size();)
    {
        size_t j = k;
        while (j + 1 < sorted.size() && sorted[j + 1] == sorted[j] + 1)
            ++j;
        ends.push_back (sorted[k]);
        if (j != k)
            ends.push_back (sorted[j]);
        k = j + 1;
    }
    std::shared_ptr<EditView> copy;
    int asked = 0;
    for (int i : ends)
    {
        if (i < 0 || i >= (int) e->notes.size() || hasNoteRoom (e->notes[(size_t) i]))
            continue;
        if (asked++ >= kMaxRoomRequests)
            break;
        auto n = e->notes[(size_t) i];
        ++numRoomRequests;
        if (! actions.noteRoom (i, n) || ! hasNoteRoom (n))
            continue;                       // not known: the editor's own limits only (+-1 s, 0.5 - 2 x)
        if (copy == nullptr)
            copy = std::make_shared<EditView> (*e);
        auto& c = copy->notes[(size_t) i];
        copyRoom (c, n);
    }
    return copy != nullptr ? std::shared_ptr<const EditView> (copy) : e;
}

void NoteEditorView::prepareRooms (const std::vector<int>& notes)
{
    if (base == nullptr)
        return;
    const auto model = roomed != nullptr && roomedFrom == base ? roomed : base;
    roomed = withRooms (model, notes);
    roomedFrom = base;
}

double NoteEditorView::clampMove (const std::vector<int>& notes, double delta, juce::String& why) const
{
    why.clear();
    const auto held = roomBase();
    const EditView* e = held.get();
    if (e == nullptr || notes.empty())
        return 0.0;
    double lo = -1.0e9, hi = 1.0e9;
    juce::String loWhy, hiWhy;
    auto tighten = [] (double& bound, double value, bool upper, juce::String& text, const juce::String& reason)
    {
        if (upper ? value < bound : value > bound)
        {
            bound = value;
            text = reason;
        }
    };
    // runs of consecutive notes move as blocks: the block's first note faces left, its last note faces right
    size_t k = 0;
    while (k < notes.size())
    {
        size_t j = k;
        while (j + 1 < notes.size() && notes[j + 1] == notes[j] + 1)
            ++j;
        const auto& a = e->notes[(size_t) notes[k]];
        const auto& b = e->notes[(size_t) notes[j]];
        // the side before the block: its first note moving earlier. One note: the room of a move of the whole note.
        // A block: the side alone, from the stretch limits where a neighbour ends them (exact there), else from the
        // whole note's room (closer than needed: the next note of the block counts as fixed in it)
        const bool beforeExact = j != k && hasEdgeRoom (a) && a.frontMinWhy != RoomLimit::stretch;
        tighten (lo, (beforeExact ? a.frontMin : a.onsetMin) - a.u0, false, loWhy,
                 roomHint (beforeExact ? a.frontMinWhy : a.onsetMinWhy));
        tighten (hi, a.onsetMax - a.u0, true, hiWhy, roomHint (a.onsetMaxWhy));     // ... moving later (trailing)
        // the side after the block: its last note
        const bool afterExact = j != k && hasEdgeRoom (b) && b.backMaxWhy != RoomLimit::stretch;
        tighten (lo, b.endMin - b.u1, false, loWhy, roomHint (b.endMinWhy));       // ... moving earlier (trailing)
        tighten (hi, (afterExact ? b.backMax : b.endMax) - b.u1, true, hiWhy, roomHint (afterExact ? b.backMaxWhy : b.endMaxWhy));
        k = j + 1;
    }
    const auto secondText = ko (u8"자동 보정 위치에서 1초까지만 옮길 수 있습니다");
    for (int i : notes)
    {
        const auto& n = e->notes[(size_t) i];
        tighten (lo, n.autoU0 - kMaxMoveSeconds - n.u0, false, loWhy, secondText);
        tighten (hi, n.autoU0 + kMaxMoveSeconds - n.u0, true, hiWhy, secondText);
    }
    lo = juce::jmin (lo, 0.0);
    hi = juce::jmax (hi, 0.0);
    if (delta < lo - 1.0e-12)
    {
        why = loWhy;
        return lo;
    }
    if (delta > hi + 1.0e-12)
    {
        why = hiWhy;
        return hi;
    }
    return delta;
}

double NoteEditorView::clampFront (int i, double onset, juce::String& why) const
{
    why.clear();
    const auto held = roomBase();
    const EditView* e = held.get();
    if (e == nullptr || i < 0 || i >= (int) e->notes.size())
        return onset;
    const auto& n = e->notes[(size_t) i];
    double lo, hi;
    juce::String loWhy, hiWhy;
    if (hasEdgeRoom (n))
    {
        // the engine's limits of the onset with the end fixed: the neighbours' side and the note's own 0.5 - 2 x
        lo = n.frontMin;
        hi = n.frontMax;
        loWhy = roomHint (n.frontMinWhy);
        hiWhy = roomHint (n.frontMaxWhy);
    }
    else
    {
        // not known: the room of the whole note and the editor's own 0.5 - 2 x of the recorded length
        const double rec = juce::jmax (1.0e-3, n.t1 - n.t0);
        lo = n.onsetMin;
        hi = n.onsetMax;
        loWhy = roomHint (n.onsetMinWhy);
        hiWhy = roomHint (n.onsetMaxWhy);
        if (n.u1 - kMaxStretch * rec > lo)
        {
            lo = n.u1 - kMaxStretch * rec;
            loWhy = stretchHint();
        }
        if (n.u1 - kMinStretch * rec < hi)
        {
            hi = n.u1 - kMinStretch * rec;
            hiWhy = stretchHint();
        }
    }
    const auto secondText = ko (u8"자동 보정 위치에서 1초까지만 옮길 수 있습니다");
    if (n.autoU0 - kMaxMoveSeconds > lo)
    {
        lo = n.autoU0 - kMaxMoveSeconds;
        loWhy = secondText;
    }
    if (n.autoU0 + kMaxMoveSeconds < hi)
    {
        hi = n.autoU0 + kMaxMoveSeconds;
        hiWhy = secondText;
    }
    lo = juce::jmin (lo, n.u0);
    hi = juce::jmax (hi, n.u0);
    if (onset < lo)
    {
        why = loWhy;
        return lo;
    }
    if (onset > hi)
    {
        why = hiWhy;
        return hi;
    }
    return onset;
}

double NoteEditorView::clampBack (int i, double end, juce::String& why) const
{
    why.clear();
    const auto held = roomBase();
    const EditView* e = held.get();
    if (e == nullptr || i < 0 || i >= (int) e->notes.size())
        return end;
    const auto& n = e->notes[(size_t) i];
    double lo, hi;
    juce::String loWhy, hiWhy;
    if (hasEdgeRoom (n))
    {
        // the engine's limits of the end with the onset fixed
        lo = n.backMin;
        hi = n.backMax;
        loWhy = roomHint (n.backMinWhy);
        hiWhy = roomHint (n.backMaxWhy);
    }
    else
    {
        const double rec = juce::jmax (1.0e-3, n.t1 - n.t0);
        lo = n.endMin;
        hi = n.endMax;
        loWhy = roomHint (n.endMinWhy);
        hiWhy = roomHint (n.endMaxWhy);
        if (n.u0 + kMinStretch * rec > lo)
        {
            lo = n.u0 + kMinStretch * rec;
            loWhy = stretchHint();
        }
        if (n.u0 + kMaxStretch * rec < hi)
        {
            hi = n.u0 + kMaxStretch * rec;
            hiWhy = stretchHint();
        }
    }
    lo = juce::jmin (lo, n.u1);
    hi = juce::jmax (hi, n.u1);
    if (end < lo)
    {
        why = loWhy;
        return lo;
    }
    if (end > hi)
    {
        why = hiWhy;
        return hi;
    }
    return end;
}

std::vector<NoteEditorView::Span> NoteEditorView::neighbourSpans (const EditView& e, const std::vector<Span>& moved) const
{
    std::vector<Span> out;
    std::set<int> movedSet;
    for (const auto& m : moved)
        movedSet.insert (m.note);
    const int count = (int) e.notes.size();
    constexpr double shortest = 0.005;
    auto placed = [&e] (int i)
    {
        const auto& n = e.notes[(size_t) i];
        return (n.pinned & (prop::onsetOut | prop::endOut)) != 0 || ! n.timeHandles.empty();
    };
    auto touch = [&e] (int i) { return e.notes[(size_t) i + 1].t0 <= e.notes[(size_t) i].t1; };     // (i and i + 1: one separation)
    // the parts first .. last of one sung note take the span [u0, u1) together
    auto respan = [&e, &out] (int first, int last, double u0, double u1)
    {
        const double a = e.notes[(size_t) first].u0, len = juce::jmax (1.0e-9, e.notes[(size_t) last].u1 - a);
        auto at = [=] (double u) { return u0 + (u - a) * ((u1 - u0) / len); };
        for (int i = first; i <= last; ++i)
            out.push_back ({ i, at (e.notes[(size_t) i].u0), i == last ? u1 : at (e.notes[(size_t) i].u1) });
    };
    for (const auto& m : moved)
    {
        if (m.note < 0 || m.note >= count)
            continue;
        const auto& n = e.notes[(size_t) m.note];
        if (const int r = m.note + 1; r < count && movedSet.count (r) == 0)
        {
            int lastPart = r;
            const bool own = ! placed (r);
            while (own && lastPart + 1 < count && e.notes[(size_t) lastPart + 1].splitBefore && ! placed (lastPart + 1) && movedSet.count (lastPart + 1) == 0)
                ++lastPart;
            const double was = e.notes[(size_t) r].u0, end = e.notes[(size_t) lastPart].u1;
            double now = was;
            if (touch (m.note) && (! own || m.u1 < n.u1 - 1.0e-12))
                now += m.u1 - n.u1;                    // the shared separation; the edge moves away: it stretches after it
            else if (own && m.u1 > n.endFree + 1.0e-12)
                now += m.u1 - n.endFree;               // facing: it gives up room, its far edge stays
            now = juce::jmin (now, end - shortest);
            if (now != was)
                respan (r, lastPart, now, end);
        }
        if (const int l = m.note - 1; l >= 0 && movedSet.count (l) == 0)
        {
            int firstPart = l;
            const bool own = ! placed (l);
            while (own && firstPart > 0 && e.notes[(size_t) firstPart].splitBefore && ! placed (firstPart - 1) && movedSet.count (firstPart - 1) == 0)
                --firstPart;
            const double was = e.notes[(size_t) l].u1, start = e.notes[(size_t) firstPart].u0;
            double now = was;
            if (touch (l) && (! own || m.u0 > n.u0 + 1.0e-12))
                now += m.u0 - n.u0;
            else if (own && m.u0 < n.onsetFree - 1.0e-12)
                now -= n.onsetFree - m.u0;
            now = juce::jmax (now, start + shortest);
            if (now != was)
                respan (firstPart, l, start, now);
        }
    }
    return out;
}

//==============================================================================
// snapping

int NoteEditorView::ghostFor (const EditView& e, double u0, double u1) const
{
    int best = -1;
    double bestOverlap = 0.0;
    for (int g = 0; g < (int) e.ghosts.size(); ++g)
    {
        const auto& gh = e.ghosts[(size_t) g];
        const double ov = juce::jmin (u1, gh.u1) - juce::jmax (u0, gh.u0);
        if (ov > bestOverlap)
        {
            bestOverlap = ov;
            best = g;
        }
    }
    return best;
}

double NoteEditorView::snapCentre (const EditView& e, int note, double wanted, double startCentre, double delta,
                                   bool freeMode) const
{
    if (freeMode || snap == SnapMode::free)
        return (double) juce::roundToInt (wanted);
    if (snap == SnapMode::scale)
        return scaleAt (e.notes[(size_t) note]).nearest (wanted);   // the nearest note of the key / scale (a semitone without one)
    if (snap == SnapMode::semitoneRelative)
        return startCentre + 100.0 * (double) juce::roundToInt (delta / 100.0);
    if (snap == SnapMode::reference)
    {
        const auto& n = e.notes[(size_t) note];
        const int g = ghostFor (e, n.u0, n.u1);
        if (g >= 0)
        {
            // the semitone grid tuned to the reference note: exactly on it near its pitch
            const double gc = (double) e.ghosts[(size_t) g].centre;
            return gc + 100.0 * (double) juce::roundToInt ((wanted - gc) / 100.0);
        }
    }
    // the semitone grid, shifted by the scale's tuning where one is set (the reference's, from 기준에서 찾기: proto
    // scale_snap's tuning_cents); 0 otherwise
    const double tune = gridScale().isSet() ? gridScale().tuningCents : 0.0;
    return tune + 100.0 * (double) juce::roundToInt ((wanted - tune) / 100.0);
}

//==============================================================================
// the 음정 맞춤 macro (F4)

EditCommand NoteEditorView::pitchMacroCommand (const PitchMacro& m) const
{
    // proto edit.py correct_pitch_command: pins only. Per note: skipped when tuned by hand (a centre / drift / vibrato
    // pin without the macroPitch flag) unless includeEdited; centre = now + pct (target - now); drift = its start % x
    // (1 - reduction); the transition speed on notes after a soft separation when one is given; the macroPitch flag
    // on the notes it gave a pitch pin, unless tuned by hand (they stay so)
    EditCommand c;
    // while its own preview is shown (an external drag), from the state before it: the model may already show the
    // preview composed (DESIGN_edit 10.2), and the macro applied to that would change nothing
    const auto* src = drag.kind == DragKind::external && drag.base != nullptr ? drag.base.get() : base.get();
    if (src == nullptr)
        return c;
    const auto& e = *src;
    std::vector<int> notes;
    if (m.selectionOnly)
        notes = selection;
    else
        for (int i = 0; i < (int) e.notes.size(); ++i)
            notes.push_back (i);
    std::sort (notes.begin(), notes.end());
    notes.erase (std::unique (notes.begin(), notes.end()), notes.end());
    c.kind = EditCommand::Kind::correctPitch;
    c.macro = m;
    c.label = ko (u8"음정 맞춤");
    const auto& scale = gridScale();
    EditScale chromatic;                    // the semitone grid, shifted by the scale's tuning
    chromatic.tuningCents = scale.isSet() ? scale.tuningCents : 0.0;
    const double centrePct = juce::jlimit (0.0, 100.0, m.centrePct), reduction = juce::jlimit (0.0, 100.0, m.driftReductionPct);
    for (int i : notes)
    {
        if (i < 0 || i >= (int) e.notes.size())
            continue;
        const auto& n = e.notes[(size_t) i];
        const bool byHand = (n.pinned & (prop::centre | prop::drift | prop::vibrato)) != 0 && (n.pinned & prop::macroPitch) == 0;
        if (byHand && ! m.includeEdited)
            continue;
        auto ch = changeFor (e, i);
        ch.set = 0;
        bool pitch = false;
        if (centrePct > 0.0)
        {
            double target = m.target == PitchMacro::Target::semitone ? chromatic.nearest (n.centre) : scaleAt (n).nearest (n.centre);
            if (m.target == PitchMacro::Target::ghost)
            {
                const int g = ghostFor (e, n.u0, n.u1);
                if (g >= 0)
                    target = e.ghosts[(size_t) g].centre;
            }
            juce::String why;
            ch.set |= prop::centre;
            ch.centre = clampCentre (n, std::round ((n.centre + centrePct / 100.0 * (target - n.centre)) * 100.0) / 100.0, why);
            pitch = true;
        }
        if (reduction > 0.0)
        {
            const double now = (n.pinned & prop::drift) != 0 ? n.driftPct : n.driftStartPct;
            ch.set |= prop::drift;
            ch.driftPct = (double) juce::roundToInt (now * (1.0 - reduction / 100.0));
            pitch = true;
        }
        if (std::isfinite (m.transition) && n.softBefore)
        {
            ch.set |= prop::transitionIn;
            ch.transitionIn = juce::jlimit (range::transitionMin, range::transitionMax, m.transition);
        }
        if (pitch && ! byHand)
            ch.set |= prop::macroPitch;
        if (ch.set != 0)
            c.changes.push_back (ch);
    }
    if (c.changes.empty() || changesNothing (c, e))
        return {};
    return c;
}

//==============================================================================
// gestures

NoteChange NoteEditorView::changeFor (const EditView& e, int i) const
{
    NoteChange c;
    const auto& n = e.notes[(size_t) i];
    c.index = i;
    c.t0 = n.t0;
    c.t1 = n.t1;
    c.centre = n.centre;
    c.driftPct = n.driftPct;
    c.vibratoPct = n.vibratoPct;
    c.onsetOut = n.u0;
    c.endOut = n.u1;
    c.pitchStrength = n.pitchStrength;
    c.timingStrength = n.timingStrength;
    c.gainDb = n.gainDb;
    c.formantCents = n.formantCents;
    c.transitionIn = n.transitionIn;
    c.attack = n.attack;
    c.detail = (n.pinned & prop::detail) != 0 ? n.detail : context.detailAmount;
    c.timeHandles = n.timeHandles;
    return c;
}

void NoteEditorView::beginGesture (juce::Point<float> pos, juce::ModifierKeys mods, int clicks)
{
    if (modal)
        return;                             // a panel over the view takes the clicks (setModal)
    if (isDragging())
        cancelGesture();
    clamped = false;
    setFeedback ({}, false);
    const auto* e = shownEdit();
    if (e == nullptr)
        return;
    if (clicks >= 2 && ! (context.canSeek && rulerArea().contains (pos)))
    {
        doubleClick (pos, mods);
        return;
    }
    pressSplit = false;
    if (context.canSeek && rulerArea().contains (pos))
    {
        seeking = true;                     // (the selection stays)
        soughtX = -1.0e9f;
        seekTo (pos.x);
        if (clicks >= 2)
            actions.setPlaying (true);
        return;
    }
    const auto hit = hitAt (pos);
    drag = {};
    scrollClock = -1.0;
    drag.start = drag.now = drag.origin = pos;
    drag.startU = timeForX (pos.x);
    drag.startC = centsForY (pos.y);
    drag.mods = mods;
    drag.base = preview != nullptr ? std::shared_ptr<const EditView> (preview) : roomBase();   // (a finished drag's: modelCaughtUp)
    drag.note = hit.note;
    drag.area = hit.area;
    const bool editing = canEdit();

    if (tool == EditTool::protect)
    {
        if (! editing)
        {
            drag = {};
            setFeedback (refusal(), true);
            return;
        }
        if (hit.part == Part::areaStart || hit.part == Part::areaEnd)
        {
            selectedArea = hit.area;
            drag.kind = hit.part == Part::areaStart ? DragKind::areaStart : DragKind::areaEnd;
        }
        else if (hit.part == Part::area)
        {
            selectedArea = hit.area;
            drag = {};
            setFeedback (ko (u8"보호 구역 선택됨 — Delete로 지우거나 가장자리를 끌어 조절합니다"), false);
        }
        else
        {
            selectedArea = -1;
            drag.kind = DragKind::newArea;
        }
        repaint();
        return;
    }
    if (tool == EditTool::split)
    {
        drag = {};
        if (! editing)
        {
            setFeedback (refusal(), true);
            return;
        }
        if (hit.part == Part::separation)
        {
            if (mods.isAltDown())
            {
                const auto& a = e->notes[(size_t) hit.note];
                EditCommand c;
                c.kind = EditCommand::Kind::separation;
                c.changes = { changeFor (*e, hit.note), changeFor (*e, hit.note + 1) };
                c.soft = ! a.softAfter;
                c.time = a.softAfter ? a.t1 : 0.5 * (a.t1 + e->notes[(size_t) hit.note + 1].t0);
                c.outTime = a.u1;
                c.label = c.soft ? ko (u8"이어짐으로") : ko (u8"끊김으로");
                apply (c);
                setFeedback (c.soft ? ko (u8"두 음을 이어지게(레가토) 했습니다") : ko (u8"두 음 사이를 끊었습니다"), false);
            }
            else
                setFeedback (ko (u8"음 사이 경계 — 두 번 클릭하면 합치고, Alt+클릭하면 이어짐 ↔ 끊김을 바꿉니다"), false);
            return;
        }
        if (hit.note >= 0)
        {
            const auto& n = e->notes[(size_t) hit.note];
            const double u = timeForX (pos.x);
            if (u - n.u0 < kMinSplitSeconds || n.u1 - u < kMinSplitSeconds)
            {
                setFeedback (ko (u8"음 끝에 너무 가까워 나눌 수 없습니다 (양쪽 모두 60 ms 이상이어야 함)"), true);
                return;
            }
            EditCommand c;
            c.kind = EditCommand::Kind::split;
            c.changes = { changeFor (*e, hit.note) };
            c.outTime = u;
            c.time = n.t0 + (u - n.u0) / juce::jmax (1.0e-9, n.u1 - n.u0) * (n.t1 - n.t0);
            c.label = ko (u8"나누기");
            apply (c);
            pressSplit = true;
        }
        return;
    }

    // F6: a time handle with the 박자 tool (Ctrl+click on a note makes a new one); F3: the transition into the next
    // legato note with the pitch tool (the rear part of the note before it)
    if ((tool == EditTool::time && (hit.part == Part::handle || (hit.part == Part::body && mods.isCommandDown())))
        || (tool == EditTool::pitch && hit.part == Part::transition))
    {
        const bool handle = tool == EditTool::time;
        if (! editing || ! hasFeature (handle ? feature::timeHandles : feature::transition))
        {
            drag = {};
            setFeedback (! editing ? refusal() : featureRefusal(), true);
            return;
        }
        const int owner = handle ? hit.note : hit.note + 1;     // a transition belongs to the note after the boundary
        setSelection ({ owner });
        anchorNote = owner;
        if (! handle && ! e->notes[(size_t) owner].transitionWorks)
        {
            drag = {};
            setFeedback (transitionRefusal(), true);
            repaint();
            return;
        }
        drag.kind = handle ? DragKind::handle : DragKind::transition;
        drag.notes = { owner };
        drag.handle = handle ? hit.handle : -1;                 // -1: a new handle where the drag began
        repaint();
        return;
    }
    if (hit.note >= 0 && (tool == EditTool::gain || tool == EditTool::formant)
        && ! hasFeature (tool == EditTool::gain ? feature::gain : feature::formant))
    {
        drag = {};
        setFeedback (featureRefusal(), true);
        return;
    }

    if (hit.note >= 0)
    {
        if (mods.isCommandDown())
        {
            auto s = selection;
            auto it = std::find (s.begin(), s.end(), hit.note);
            if (it != s.end())
                s.erase (it);
            else
                s.push_back (hit.note);
            setSelection (s);
            anchorNote = hit.note;
            drag = {};
            return;
        }
        selectFromClick (hit.note, mods);
        drag.notes = selection;
        if (! editing)
        {
            drag = {};
            setFeedback (refusal(), true);
            return;
        }
        switch (tool)
        {
            case EditTool::select:
                drag.kind = hit.part == Part::front ? DragKind::front : hit.part == Part::back ? DragKind::back : DragKind::pending;
                break;
            case EditTool::time:
                drag.kind = hit.part == Part::front ? DragKind::front : hit.part == Part::back ? DragKind::back : DragKind::time;
                break;
            case EditTool::pitch:   drag.kind = DragKind::pitch; break;
            case EditTool::drift:   drag.kind = DragKind::drift; break;
            case EditTool::vibrato: drag.kind = DragKind::vibrato; break;
            case EditTool::gain:    drag.kind = DragKind::gain; break;
            case EditTool::formant: drag.kind = DragKind::formant; break;
            case EditTool::split:
            case EditTool::protect: break;
        }
        if (drag.kind == DragKind::front || drag.kind == DragKind::back)
        {
            drag.notes = { hit.note };
            setSelection ({ hit.note });
        }
    }
    else
    {
        drag.kind = DragKind::band;
        if (mods.isShiftDown() || mods.isCommandDown())
            drag.bandBase = selection;
        else
            setSelection ({});
    }
    repaint();
}

void NoteEditorView::dragGesture (juce::Point<float> pos, juce::ModifierKeys mods)
{
    // (an edit made outside the view, the inspector's or 음정 맞춤's, is not the mouse's to move or end)
    if (seeking)
    {
        seekTo (pos.x);
        return;
    }
    if (modal || drag.kind == DragKind::external)
        return;
    altUsed = altUsed || (mods.isAltDown() && hasKeyboardFocus (false));
    dragTo (pos, mods, true);
}

float NoteEditorView::dragDistance (DragKind kind, juce::Point<float> d)
{
    switch (kind)
    {
        case DragKind::pitch:
        case DragKind::drift:
        case DragKind::vibrato:
        case DragKind::gain:
        case DragKind::formant:
        case DragKind::transition:  return std::abs (d.y);
        case DragKind::time:
        case DragKind::front:
        case DragKind::back:
        case DragKind::handle:      return std::abs (d.x);
        case DragKind::none:
        case DragKind::pending:
        case DragKind::band:
        case DragKind::newArea:
        case DragKind::areaStart:
        case DragKind::areaEnd:
        case DragKind::areaMove:
        case DragKind::external:    break;
    }
    return d.getDistanceFromOrigin();
}

void NoteEditorView::dragTo (juce::Point<float> pos, juce::ModifierKeys mods, bool scroll)
{
    if (drag.kind == DragKind::none || drag.base == nullptr)
        return;
    drag.now = pos;
    drag.mods = mods;
    auto d = pos - drag.start;
    if (! drag.moved && dragDistance (drag.kind, d) < kDragThreshold)
        return;
    drag.moved = true;
    if (drag.kind == DragKind::pending)
        drag.kind = std::abs (d.x) >= std::abs (d.y) ? DragKind::time : DragKind::pitch;
    if ((drag.kind == DragKind::time || drag.kind == DragKind::front || drag.kind == DragKind::back) && ! drag.roomsAsked)
    {
        // a move in time or a stretch: the moved notes' free room where the event did not carry it (long takes)
        drag.roomsAsked = true;
        const auto model = roomed != nullptr && roomedFrom == base ? roomed : base;
        if (drag.base == model)
        {
            prepareRooms (drag.notes);      // kept for the next moves of this state of the event
            drag.base = roomed != nullptr && roomedFrom == base ? roomed : base;
        }
        else
            drag.base = withRooms (drag.base, drag.notes);     // a drag on the local preview of a commit
    }
    // past an edge: the view scrolls and the drag keeps measuring from the content it began on
    if (scroll && autoScroll (pos))
        d = pos - drag.start;
    if (drag.kind != DragKind::band && dragDistance (drag.kind, d) < kDragThreshold)
    {
        // back where it started: no change (DESIGN_edit 5.5: such a drag makes no undo step); the preview goes
        drag.command = {};
        showDragBase();
        neighbourPreview.clear();
        clamped = false;
        sendPreview();
        lastPreviewSerial = 0;
        setFeedback ({}, false);
        repaint();
        return;
    }
    const auto& e = *drag.base;
    const double fine = mods.isShiftDown() ? 0.25 : 1.0;
    EditCommand c;
    c.kind = EditCommand::Kind::notes;
    clamped = false;
    juce::String limitText, valueText;

    switch (drag.kind)
    {
        case DragKind::band:
        {
            const auto band = juce::Rectangle<float> (drag.start, pos);
            auto s = drag.bandBase;
            for (int i = 0; i < (int) e.notes.size(); ++i)
                if (noteBox (i).intersects (band))
                    s.push_back (i);
            setSelection (s);
            repaint();
            return;
        }
        case DragKind::pitch:
        {
            const double delta = -(double) (d.y / laneH) * 100.0 * fine;
            const bool freeMode = mods.isAltDown();
            for (int i : drag.notes)
            {
                const auto& n = e.notes[(size_t) i];
                auto ch = changeFor (e, i);
                ch.set = prop::centre;
                ch.centre = clampCentre (n, snapCentre (e, i, (double) n.centre + delta, (double) n.centre, delta, freeMode), limitText);
                c.changes.push_back (ch);
            }
            c.label = ko (u8"음높이");
            if (! c.changes.empty())
            {
                const auto& main = drag.note >= 0 && drag.note < (int) e.notes.size() ? e.notes[(size_t) drag.note] : e.notes[(size_t) drag.notes[0]];
                double newC = c.changes[0].centre;
                for (const auto& ch : c.changes)
                    if (ch.index == drag.note)
                        newC = ch.centre;
                valueText = ko (u8"음높이 ") + pitchText (newC) + ko (u8" (원래보다 ") + centsText (newC - main.originalCentre) + ")";
                if (std::abs (newC - (double) main.originalCentre) > kQualityCents)
                    valueText << ko (u8" — 7반음 넘게 옮기면 음질이 떨어질 수 있습니다");
            }
            break;
        }
        case DragKind::time:
        {
            double dt = (double) d.x / pxPerSec * fine;
            const int primary = drag.note >= 0 ? drag.note : drag.notes.front();
            const auto& pn = e.notes[(size_t) primary];
            if (! mods.isAltDown())
            {
                double best = kGhostSnapSeconds;
                for (const auto& gh : e.ghosts)
                    if (std::abs (gh.u0 - (pn.u0 + dt)) <= best)
                    {
                        best = std::abs (gh.u0 - (pn.u0 + dt));
                        dt = gh.u0 - pn.u0;
                    }
            }
            juce::String why;
            const double dc = clampMove (drag.notes, dt, why);
            if (why.isNotEmpty())
                limitText = why;
            for (int i : drag.notes)
            {
                auto ch = changeFor (e, i);
                ch.set = prop::onsetOut | prop::endOut;
                ch.onsetOut = e.notes[(size_t) i].u0 + dc;
                ch.endOut = e.notes[(size_t) i].u1 + dc;
                c.changes.push_back (ch);
            }
            c.label = ko (u8"박자");
            valueText = ko (u8"박자 ") + msText (pn.u0 + dc - pn.autoU0) + ko (u8" (자동 보정 위치 기준)");
            break;
        }
        case DragKind::front:
        case DragKind::back:
        {
            const int i = drag.notes.front();
            const auto& n = e.notes[(size_t) i];
            double dt = (double) d.x / pxPerSec * fine;
            juce::String why;
            auto ch = changeFor (e, i);
            ch.set = prop::onsetOut | prop::endOut;
            if (drag.kind == DragKind::front)
            {
                double s = n.u0 + dt;
                if (! mods.isAltDown())
                    for (const auto& gh : e.ghosts)
                        if (std::abs (gh.u0 - s) <= kGhostSnapSeconds)
                            s = gh.u0;
                ch.onsetOut = clampFront (i, s, why);
            }
            else
                ch.endOut = clampBack (i, n.u1 + dt, why);
            if (why.isNotEmpty())
                limitText = why;
            c.changes.push_back (ch);
            c.label = ko (u8"길이");
            const double autoLen = juce::jmax (1.0e-6, n.autoU1 - n.autoU0);
            valueText = ko (u8"길이 ") + pct ((ch.endOut - ch.onsetOut) / autoLen) + ko (u8" (자동 보정 길이 기준)");
            break;
        }
        case DragKind::drift:
        case DragKind::vibrato:
        {
            const bool isDrift = drag.kind == DragKind::drift;
            const double deltaPct = -(double) d.y * fine;
            bool hit = false;
            for (int i : drag.notes)
            {
                const auto& n = e.notes[(size_t) i];
                const uint32_t bit = isDrift ? prop::drift : prop::vibrato;
                const double startPct = (n.pinned & bit) ? (isDrift ? n.driftPct : n.vibratoPct)
                                                         : (isDrift ? n.driftStartPct : n.vibratoStartPct);
                double v = (double) juce::roundToInt (startPct + deltaPct);
                if (v < 0.0 || v > (double) kPctMax)
                {
                    hit = true;
                    v = juce::jlimit (0.0, (double) kPctMax, v);
                }
                auto ch = changeFor (e, i);
                ch.set = bit;
                (isDrift ? ch.driftPct : ch.vibratoPct) = v;
                c.changes.push_back (ch);
            }
            c.label = isDrift ? ko (u8"흔들림") : ko (u8"비브라토");
            if (! c.changes.empty())
                valueText = c.label + " " + juce::String (juce::roundToInt (isDrift ? c.changes[0].driftPct : c.changes[0].vibratoPct))
                            + ko (u8" % (100 % = 녹음 그대로)");
            if (hit)
                limitText = ko (u8"0 ~ 200 % 사이만 됩니다");
            break;
        }
        case DragKind::newArea:
        case DragKind::areaStart:
        case DragKind::areaEnd:
        {
            double a = drag.startU, b = timeForX (pos.x);
            if (drag.kind != DragKind::newArea && drag.area >= 0 && drag.area < (int) e.protectedAreas.size())
            {
                const auto& ar = e.protectedAreas[(size_t) drag.area];
                a = drag.kind == DragKind::areaStart ? ar.u1 : ar.u0;
            }
            const double u0 = juce::jlimit (0.0, juce::jmax (0.0, e.length), juce::jmin (a, b));
            const double u1 = juce::jlimit (0.0, juce::jmax (0.0, e.length), juce::jmax (a, b));
            c.kind = drag.kind == DragKind::newArea ? EditCommand::Kind::protect : EditCommand::Kind::resizeArea;
            if (drag.kind != DragKind::newArea)
                nameArea (c, e, drag.area);
            c.u0 = u0;
            c.u1 = u1;
            // input time: through the notes' spans where the area touches them (the model maps it exactly)
            auto toInput = [&e] (double u)
            {
                for (const auto& n : e.notes)
                    if (u >= n.u0 && u <= n.u1 && n.u1 > n.u0)
                        return n.t0 + (u - n.u0) / (n.u1 - n.u0) * (n.t1 - n.t0);
                return u;
            };
            c.t0 = toInput (u0);
            c.t1 = toInput (u1);
            c.label = ko (u8"보호 구역");
            valueText = ko (u8"보호 구역 ") + juce::String (u1 - u0, 2) + ko (u8"초 — 이 구간은 자동 보정을 하지 않습니다");
            if (u1 - u0 < 0.01)
                c.kind = EditCommand::Kind::none;
            break;
        }
        case DragKind::gain:
        case DragKind::formant:
        {
            // F1 / F2: vertical, 0.2 dB / 2 cents per pixel (Shift: a quarter); each selected note by the same amount
            const bool isGain = drag.kind == DragKind::gain;
            const uint32_t bit = isGain ? prop::gain : prop::formant;
            const double delta = -(double) d.y * (isGain ? 0.2 : 2.0) * fine;
            const double lo = isGain ? range::gainMinDb : -range::formantMaxCents;
            const double hi = isGain ? range::gainMaxDb : range::formantMaxCents;
            bool hit = false;
            for (int i : drag.notes)
            {
                const auto& n = e.notes[(size_t) i];
                const double start = (n.pinned & bit) != 0 ? (isGain ? n.gainDb : n.formantCents) : 0.0;
                double v = isGain ? std::round ((start + delta) * 10.0) / 10.0 : (double) juce::roundToInt (start + delta);
                if (v < lo || v > hi)
                {
                    hit = true;
                    v = juce::jlimit (lo, hi, v);
                }
                auto ch = changeFor (e, i);
                ch.set = bit;
                (isGain ? ch.gainDb : ch.formantCents) = v;
                c.changes.push_back (ch);
            }
            c.label = isGain ? ko (u8"볼륨") : ko (u8"포먼트");
            if (! c.changes.empty())
            {
                double v = isGain ? c.changes[0].gainDb : c.changes[0].formantCents;
                for (const auto& ch : c.changes)
                    if (ch.index == drag.note)
                        v = isGain ? ch.gainDb : ch.formantCents;
                valueText = isGain ? ko (u8"볼륨 ") + dbText (v) + ko (u8" (녹음 그대로 = 0 dB)")
                                   : ko (u8"포먼트 ") + centsText (v) + ko (u8" (음높이는 그대로)");
            }
            if (hit)
                limitText = isGain ? ko (u8"볼륨은 -60 ~ +12 dB 사이만 됩니다") : ko (u8"포먼트는 ±700센트까지만 옮길 수 있습니다");
            break;
        }
        case DragKind::transition:
        {
            // F3: the transition into the note after the boundary; up = faster (80 px doubles it), 25 - 400 %
            const int i = drag.notes.front();
            const auto& n = e.notes[(size_t) i];
            const double start = (n.pinned & prop::transitionIn) != 0 ? n.transitionIn : 1.0;
            double v = std::round (start * std::pow (2.0, -(double) d.y * fine / 80.0) * 100.0) / 100.0;
            const bool hit = v < range::transitionMin || v > range::transitionMax;
            v = juce::jlimit (range::transitionMin, range::transitionMax, v);
            auto ch = changeFor (e, i);
            ch.set = prop::transitionIn;
            ch.transitionIn = v;
            c.changes.push_back (ch);
            c.label = ko (u8"전환 속도");
            valueText = ko (u8"전환 속도 ") + speedText (v) + transitionReachText (v);
            if (hit)
                limitText = ko (u8"전환 속도는 25 ~ 400 % 사이만 됩니다");
            break;
        }
        case DragKind::handle:
        {
            // F6: a handle inside the note: its input time stays, its output time follows the drag; both parts of the
            // note next to it stay within 0.5 - 2 x of their recorded length (the stretch range of DESIGN_edit 7.4)
            const int i = drag.notes.front();
            const auto& n = e.notes[(size_t) i];
            auto hs = n.timeHandles;
            double tIn = 0.0, u0h = 0.0;
            if (drag.handle >= 0 && drag.handle < (int) hs.size())
            {
                tIn = hs[(size_t) drag.handle].first;
                u0h = hs[(size_t) drag.handle].second;
                hs.erase (hs.begin() + drag.handle);
            }
            else
            {
                u0h = juce::jlimit (n.u0, n.u1, drag.startU);
                tIn = inputInNote (n, u0h);
            }
            double prevT = n.t0, prevU = n.u0, nextT = n.t1, nextU = n.u1;
            for (const auto& h : hs)
            {
                if (h.first < tIn && h.first > prevT)
                {
                    prevT = h.first;
                    prevU = h.second;
                }
                if (h.first > tIn && h.first < nextT)
                {
                    nextT = h.first;
                    nextU = h.second;
                }
            }
            const double lo = juce::jmax (prevU + kMinStretch * (tIn - prevT), nextU - kMaxStretch * (nextT - tIn));
            const double hi = juce::jmin (prevU + kMaxStretch * (tIn - prevT), nextU - kMinStretch * (nextT - tIn));
            double u = u0h + (double) d.x / pxPerSec * fine;
            if (lo <= hi && (u < lo || u > hi))
            {
                u = juce::jlimit (lo, hi, u);
                limitText = ko (u8"시간 손잡이는 음 안을 녹음 길이의 0.5배 ~ 2배까지만 늘이거나 줄입니다");
            }
            if (tIn <= n.t0 || tIn >= n.t1)
                break;
            hs.push_back ({ tIn, u });
            std::sort (hs.begin(), hs.end());
            auto ch = changeFor (e, i);
            ch.timeHandles = hs;
            pinEnds (ch, n);
            c.kind = EditCommand::Kind::timeHandle;
            c.changes.push_back (ch);
            c.label = ko (u8"시간 손잡이");
            valueText = ko (u8"시간 손잡이 ") + msText (u - u0h) + ko (u8" — 손잡이 앞뒤가 늘어나거나 줄어듭니다");
            break;
        }
        case DragKind::none:
        case DragKind::pending:
        case DragKind::areaMove:
        case DragKind::external:
            return;
    }
    clamped = limitText.isNotEmpty();
    drag.command = c;
    buildPreview();
    sendPreview();
    if (! clamped && ! neighbourPreview.empty())
        valueText << ko (u8" — 옆 음이 자리를 내줍니다 (점선: 옆 음의 새 길이)");
    setFeedback (clamped ? limitText : valueText, clamped);
    repaint();
}

void NoteEditorView::endGesture (juce::Point<float> pos, juce::ModifierKeys mods)
{
    if (std::exchange (seeking, false))
        return;
    if (modal || drag.kind == DragKind::none || drag.kind == DragKind::external)
        return;                             // (an external edit ends with endExternal only)
    dragTo (pos, mods, false);              // the release: the value under the pointer, no further scroll
    finishDrag();
    saidOver = placeAt (pos);
}

void NoteEditorView::finishDrag()
{
    const auto kind = drag.kind;
    if (kind == DragKind::handle && ! drag.moved && drag.handle < 0 && drag.base != nullptr && ! drag.notes.empty())
    {
        // F6: Ctrl+click without a drag: a handle where it was clicked (the note's timing there unchanged)
        const auto held = drag.base;
        const int i = drag.notes.front();
        const auto& n = held->notes[(size_t) i];
        const double u = drag.startU;
        drag = {};
        lastPreviewSerial = 0;
        if (u > n.u0 + 0.005 && u < n.u1 - 0.005)
        {
            auto ch = changeFor (*held, i);
            ch.timeHandles.push_back ({ inputInNote (n, u), u });
            std::sort (ch.timeHandles.begin(), ch.timeHandles.end());
            pinEnds (ch, n);
            EditCommand c;
            c.kind = EditCommand::Kind::timeHandle;
            c.changes = { ch };
            c.label = ko (u8"시간 손잡이");
            apply (c);
            setFeedback (ko (u8"시간 손잡이를 놓았습니다 — 끌면 손잡이 앞뒤가 늘어나거나 줄어듭니다 (두 번 클릭: 지우기)"), false);
        }
        changed();
        repaint();
        return;
    }
    if (kind == DragKind::band || kind == DragKind::pending || ! drag.moved || drag.base == nullptr
        || drag.command.isEmpty() || changesNothing (drag.command, *drag.base))
    {
        leaveDrag();
        changed();
        repaint();
        return;
    }
    auto c = drag.command;
    // the commit carries the serial of the drag's newest preview: the model ends that preview with it (its
    // composed result is the committed edit); a drag the model never saw a preview of gets a new serial
    const uint32_t serial = drag.previews > 0 && ! lastPreviewCommand.isEmpty() && sameEdit (c, lastPreviewCommand)
                                ? lastPreviewSerial : 0;
    lastPreviewCommand = {};                // the commit replaces the model's preview
    awaitRevision = base->revision;
    awaitSince = juce::Time::getMillisecondCounter();
    awaitTimeout = 1500;
    awaiting = true;
    dropping = false;                       // (the commit ends the model's preview)
    drag = {};
    lastPreviewSerial = 0;
    applyWithSerial (c, serial);
    changed();
    repaint();
}

void NoteEditorView::cancelGesture()
{
    seeking = false;
    if (drag.kind == DragKind::none)
        return;
    leaveDrag();
    setFeedback ({}, false);
    repaint();
}

void NoteEditorView::showDragBase()
{
    if (drag.base == nullptr)
        return;
    if (drag.kind == DragKind::areaStart || drag.kind == DragKind::areaEnd)
        selectedArea = drag.area;
    preview = std::make_shared<EditView> (*drag.base);
}

void NoteEditorView::leaveDrag()
{
    if (drag.previews > 0 && ! lastPreviewCommand.isEmpty())
        dropPreview();
    lastPreviewCommand = {};
    lastPreviewSerial = 0;
    if (drag.moved && drag.base != nullptr && base != nullptr)
    {
        if (base->previewSerial != 0 && drag.base->previewSerial == 0 && ! dropping)
        {
            dropping = true;
            if (! awaiting)
            {
                awaitSince = juce::Time::getMillisecondCounter();
                awaitTimeout = 1500;
            }
        }
        if (awaiting || dropping)
            showDragBase();
        else
        {
            if (drag.kind == DragKind::areaStart || drag.kind == DragKind::areaEnd)
                selectedArea = areaIn (*drag.base, drag.area, *base);
            preview.reset();
        }
    }
    drag = {};
}

void NoteEditorView::beginExternal()
{
    if (isDragging())
        cancelGesture();
    drag = {};
    drag.kind = DragKind::external;
    drag.base = preview != nullptr ? std::shared_ptr<const EditView> (preview) : roomBase();
}

void NoteEditorView::previewExternal (const EditCommand& c)
{
    if (! canEdit())
        return;
    if (drag.kind != DragKind::external)
        beginExternal();
    drag.moved = true;
    drag.command = c;
    buildPreview();
    sendPreview();
    repaint();
}

void NoteEditorView::endExternal (bool commit)
{
    if (drag.kind != DragKind::external)
        return;
    if (commit)
        finishDrag();
    else
        cancelGesture();
}

void NoteEditorView::doubleClick (juce::Point<float> pos, juce::ModifierKeys mods)
{
    juce::ignoreUnused (mods);
    const auto* e = base.get();
    if (e == nullptr)
        return;
    const auto hit = hitAt (pos);
    if (! canEdit())
    {
        if (hit.note >= 0 || hit.area >= 0)
            setFeedback (refusal(), true);
        return;
    }
    if (tool == EditTool::protect)
    {
        if (hit.area >= 0)
        {
            e = shownEdit();                // (a commit on its way: its areas are shown and are the model's, not those of 'base')
            EditCommand c;
            c.kind = EditCommand::Kind::unprotect;
            nameArea (c, *e, hit.area);
            const auto& a = e->protectedAreas[(size_t) hit.area];
            c.t0 = a.t0;
            c.t1 = a.t1;
            c.u0 = a.u0;
            c.u1 = a.u1;
            c.label = ko (u8"보호 구역 지우기");
            selectedArea = -1;
            apply (c);
        }
        return;
    }
    if (tool == EditTool::split)
    {
        if (hit.part == Part::separation && ! pressSplit)
        {
            EditCommand c;
            c.kind = EditCommand::Kind::merge;
            c.changes = { changeFor (*e, hit.note), changeFor (*e, hit.note + 1) };
            c.time = 0.5 * (e->notes[(size_t) hit.note].t1 + e->notes[(size_t) hit.note + 1].t0);
            c.outTime = e->notes[(size_t) hit.note].u1;
            c.label = ko (u8"합치기");
            apply (c);
        }
        return;
    }
    if (hit.note < 0)
        return;
    if ((tool == EditTool::time && hit.part == Part::handle) || (tool == EditTool::pitch && hit.part == Part::transition))
    {
        const bool handle = tool == EditTool::time;
        if (! hasFeature (handle ? feature::timeHandles : feature::transition))
        {
            setFeedback (featureRefusal(), true);
            return;
        }
        EditCommand c;
        if (handle)
        {
            // F6: double-click on a handle removes it
            auto ch = changeFor (*e, hit.note);
            if (hit.handle >= 0 && hit.handle < (int) ch.timeHandles.size())
                ch.timeHandles.erase (ch.timeHandles.begin() + hit.handle);
            pinEnds (ch, e->notes[(size_t) hit.note]);
            c.kind = EditCommand::Kind::timeHandle;
            c.changes = { ch };
            c.label = ko (u8"시간 손잡이 지우기");
        }
        else
        {
            // F3: the transition back to 자동 (as recorded)
            auto ch = changeFor (*e, hit.note + 1);
            ch.reset = prop::transitionIn;
            c.kind = EditCommand::Kind::notes;
            c.changes = { ch };
            c.label = ko (u8"전환 속도");
        }
        if (! changesNothing (c, *e))
            apply (c);
        else if (! handle && ! e->notes[(size_t) hit.note + 1].transitionWorks)
            setFeedback (transitionRefusal(), true);
        return;
    }
    if ((tool == EditTool::gain && ! hasFeature (feature::gain)) || (tool == EditTool::formant && ! hasFeature (feature::formant)))
    {
        setFeedback (featureRefusal(), true);
        return;
    }
    std::vector<int> targets;
    if (std::find (selection.begin(), selection.end(), hit.note) != selection.end())
        targets = selection;
    else
    {
        targets = { hit.note };
        setSelection (targets);
        anchorNote = hit.note;
    }
    if (tool == EditTool::time)
        prepareRooms (targets);             // the onset onto the ghost: clamped to the free room
    // the switches (흔들림, 비브라토, 음소거) go the way of the clicked note for the whole selection
    const uint32_t switched = tool == EditTool::drift ? prop::drift : tool == EditTool::vibrato ? prop::vibrato : prop::mute;
    const bool switchOff = (e->notes[(size_t) hit.note].pinned & switched) != 0;
    EditCommand c;
    c.kind = EditCommand::Kind::notes;
    for (int i : targets)
    {
        const auto& n = e->notes[(size_t) i];
        auto ch = changeFor (*e, i);
        switch (tool)
        {
            case EditTool::select:
            case EditTool::pitch:
            {
                // 기준 음: onto the reference note; 스케일: its nearest note; otherwise the nearest semitone (the fine
                // offset to 0)
                const double tune = gridScale().isSet() ? gridScale().tuningCents : 0.0;
                double target = snap == SnapMode::scale ? scaleAt (n).nearest (n.centre)
                                                        : tune + 100.0 * (double) juce::roundToInt (((double) n.centre - tune) / 100.0);
                if (snap == SnapMode::reference)
                {
                    const int g = ghostFor (*e, n.u0, n.u1);
                    if (g >= 0)
                        target = (double) e->ghosts[(size_t) g].centre;
                }
                juce::String why;
                ch.set = prop::centre;
                ch.centre = clampCentre (n, target, why);
                c.label = ko (u8"음높이 맞춤");
                break;
            }
            case EditTool::drift:
            case EditTool::vibrato:
            case EditTool::gain:
                // 0 % (or any value) -> 자동, 자동 -> 0 %; F1: mutes / unmutes (DESIGN_edit 8.2)
                (switchOff ? ch.reset : ch.set) = switched;
                if (! switchOff && tool == EditTool::drift)
                    ch.driftPct = 0.0;
                if (! switchOff && tool == EditTool::vibrato)
                    ch.vibratoPct = 0.0;
                c.label = tool == EditTool::drift ? ko (u8"흔들림") : tool == EditTool::vibrato ? ko (u8"비브라토")
                          : switchOff ? ko (u8"음소거 해제") : ko (u8"음소거");
                break;
            case EditTool::time:
            {
                const int g = ghostFor (*e, n.u0 - 0.1, n.u1);
                if (g < 0)
                    continue;
                juce::String why;
                const double dt = clampMove ({ i }, e->ghosts[(size_t) g].u0 - n.u0, why);
                if (why.isNotEmpty())
                {
                    clamped = true;
                    setFeedback (why, true);
                }
                ch.set = prop::onsetOut | prop::endOut;
                ch.onsetOut = n.u0 + dt;
                ch.endOut = n.u1 + dt;
                c.label = ko (u8"박자 맞춤");
                break;
            }
            case EditTool::formant:
                // F2: double-click resets the formant
                if (n.pinned & prop::formant)
                    ch.reset = prop::formant;
                c.label = ko (u8"포먼트");
                break;
            case EditTool::split:
            case EditTool::protect:
                break;
        }
        if (ch.set != 0 || ch.reset != 0)
            c.changes.push_back (ch);
    }
    if (! changesNothing (c, *e))
        apply (c);
}

void NoteEditorView::applyPitchDelta (double cents, const juce::String& label)
{
    const auto held = base;                 // (the model's answer may replace 'base' inside apply)
    const auto* e = held.get();
    if (e == nullptr || selection.empty())
        return;
    if (! canEdit())
    {
        setFeedback (refusal(), true);
        return;
    }
    EditCommand c;
    c.kind = EditCommand::Kind::notes;
    c.label = label;
    juce::String why;
    for (int i : selection)
    {
        const auto& n = e->notes[(size_t) i];
        auto ch = changeFor (*e, i);
        ch.set = prop::centre;
        ch.centre = clampCentre (n, n.centre + n.aheadCents + cents, why);
        c.changes.push_back (ch);
    }
    clamped = why.isNotEmpty();
    setFeedback (why, clamped);
    applyKeys (c, *e);
}

void NoteEditorView::applyTimeDelta (double seconds)
{
    const auto held = base;                 // (the model's answer may replace 'base' inside apply)
    const auto* e = held.get();
    if (e == nullptr || selection.empty())
        return;
    if (! canEdit())
    {
        setFeedback (refusal(), true);
        return;
    }
    juce::String why;
    prepareRooms (selection);
    const double ahead = e->notes[(size_t) selection.front()].aheadOnset;
    const double dt = clampMove (selection, ahead + seconds, why) - ahead;
    clamped = why.isNotEmpty();
    setFeedback (why, clamped);
    EditCommand c;
    c.kind = EditCommand::Kind::notes;
    c.label = ko (u8"박자");
    for (int i : selection)
    {
        const auto& n = e->notes[(size_t) i];
        auto ch = changeFor (*e, i);
        ch.set = prop::onsetOut | prop::endOut;
        ch.onsetOut = n.u0 + n.aheadOnset + dt;
        ch.endOut = n.u1 + n.aheadEnd + dt;
        c.changes.push_back (ch);
    }
    applyKeys (c, *e);
}

void NoteEditorView::applyKeys (const EditCommand& c, const EditView& e)
{
    if (e.pending || ! changesNothing (c, e))              // (with a commit on its way the notes shown are no measure)
        apply (c);
}

bool NoteEditorView::keyCommand (const juce::KeyPress& key)
{
    const auto mods = key.getModifiers();
    int code = key.getKeyCode();
    if (code >= 'a' && code <= 'z')
        code -= 'a' - 'A';
    if (code == juce::KeyPress::spaceKey)
        return false;                       // never: Studio One's transport (DESIGN_edit 8.5)
    if (modal)
    {
        // a panel over the view: Esc closes it; the view's own keys do nothing (they would change what it previews)
        if (code == juce::KeyPress::escapeKey && ! mods.isAnyModifierKeyDown())
        {
            if (onModalEscape)
                onModalEscape();
            return true;
        }
        const bool plain = ! mods.isCommandDown() && ! mods.isAltDown() && ! mods.isShiftDown();
        return (mods.isCommandDown() && (code == 'Z' || code == 'Y' || code == 'A'))
               || (plain && ((code >= 'A' && code <= 'Z') || (code >= '0' && code <= '9')))
               || code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey
               || code == juce::KeyPress::upKey || code == juce::KeyPress::downKey
               || code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey;
    }
    if (isDragging())
    {
        // the mouse button is down: an undo or redo ends the drag first (its notes can be gone with it); a press that has not moved
        // is a click and over; what edits or selects does not run on the notes under a drag
        const bool history = mods.isCommandDown() && (code == 'Z' || code == 'Y');
        const bool edits = code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey || code == juce::KeyPress::upKey
                           || code == juce::KeyPress::downKey || code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey
                           || (mods.isCommandDown() && code == 'A');
        if (history || (edits && ! drag.moved && drag.kind != DragKind::external))
            cancelGesture();
        else if (edits)
            return true;
        // (nor does the view move away under it: see mouseWheelMove)
        if (drag.kind != DragKind::none && drag.kind != DragKind::external && ! mods.isCommandDown() && (code == 'H' || code == 'Z'))
            return true;
    }
    if (mods.isCommandDown())
    {
        if (code == 'Z')
        {
            setFeedback ({}, false);        // (what was said of the step before is over)
            if (mods.isShiftDown())
                actions.redo();
            else
                actions.undo();
            return true;
        }
        if (code == 'Y')
        {
            setFeedback ({}, false);
            actions.redo();
            return true;
        }
        if (code == 'A')
        {
            selectAll();
            return true;
        }
        if ((code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey) && base != nullptr)
        {
            if (! canEdit())
                setFeedback (refusal(), true);
            else if (onResetEdits)
                onResetEdits (mods.isShiftDown());
            return true;
        }
        return false;
    }
    if (code == juce::KeyPress::escapeKey)
    {
        if (isDragging())
        {
            cancelGesture();
            return true;
        }
        if (! selection.empty() || selectedArea >= 0)
        {
            selectedArea = -1;
            setSelection ({});
            repaint();
            return true;
        }
        return false;
    }
    if (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey)
    {
        const auto* e = base.get();
        if (e == nullptr)
            return false;
        if (const auto* shown = shownEdit(); tool == EditTool::protect && selectedArea >= 0 && selectedArea < (int) shown->protectedAreas.size())
        {
            if (! canEdit())
            {
                setFeedback (refusal(), true);
                return true;
            }
            EditCommand c;
            c.kind = EditCommand::Kind::unprotect;
            nameArea (c, *shown, selectedArea);         // (as it is shown: 'base' can be the state before the last commit)
            const auto& a = shown->protectedAreas[(size_t) selectedArea];
            c.t0 = a.t0;
            c.t1 = a.t1;
            c.u0 = a.u0;
            c.u1 = a.u1;
            c.label = ko (u8"보호 구역 지우기");
            selectedArea = -1;
            apply (c);
            return true;
        }
        if (! canEdit())
        {
            setFeedback (refusal(), true);
            return true;
        }
        if (selection.empty())
        {
            // not the host's: it would delete the event itself
            setFeedback (keyNames (ko (u8"선택한 음이 없습니다 — 이 이벤트의 손 편집을 모두 지우려면 Ctrl+Delete")), true);
            return true;
        }
        EditCommand c;
        c.kind = EditCommand::Kind::notes;
        c.label = ko (u8"자동으로 되돌리기");
        for (int i : selection)
        {
            auto ch = changeFor (*e, i);
            ch.reset = prop::editable | (e->notes[(size_t) i].pinned & prop::advanced);     // the P2 pins too
            c.changes.push_back (ch);
        }
        if (! changesNothing (c, *e))
            apply (c);
        return true;
    }
    if (code == juce::KeyPress::upKey || code == juce::KeyPress::downKey)
    {
        if (selection.empty())
            return false;
        const double step = mods.isAltDown() ? 1.0 : mods.isShiftDown() ? 10.0 : 100.0;
        applyPitchDelta (code == juce::KeyPress::upKey ? step : -step, ko (u8"음높이"));
        return true;
    }
    if (code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey)
    {
        if (selection.empty())
            return false;
        const double step = mods.isShiftDown() ? 0.001 : 0.010;
        applyTimeDelta (code == juce::KeyPress::rightKey ? step : -step);
        return true;
    }
    // letters and digits only on their own: with Shift, Alt or Ctrl they stay the host's (Studio One's shortcuts)
    if (mods.isAltDown() || mods.isShiftDown() || mods.isCtrlDown() || mods.isCommandDown())
        return false;
    switch (code)
    {
        case 'V': setTool (EditTool::select); return true;
        case 'P': setTool (EditTool::pitch); return true;
        case 'D': setTool (EditTool::drift); return true;
        case 'M': setTool (EditTool::vibrato); return true;
        case 'T': setTool (EditTool::time); return true;
        case 'S': setTool (EditTool::split); return true;
        case 'R': setTool (EditTool::protect); return true;
        case 'G':                               // P2: only where the model takes them (else the host's key)
            if (! hasFeature (feature::gain))
                return false;
            setTool (EditTool::gain);
            return true;
        case 'F':
            if (! hasFeature (feature::formant))
                return false;
            setTool (EditTool::formant);
            return true;
        case 'H': fitEvent(); return true;
        case 'Z': zoomToSelection(); return true;
        case 'O': setShowOriginal (! showOriginal); return true;
        case '1': actions.setCompareMode (0); return true;
        case '2': actions.setCompareMode (1); return true;
        case '3': actions.setCompareMode (2); return true;
        case '4': case '5': case '6': case '7': case '8': case '9': case '0':
            // a value typed without its field open is no shortcut of the host's (one may delete a range of the song there)
            if (base == nullptr)
                return false;
            setFeedback (ko (u8"숫자는 칸을 두 번 클릭한 뒤 입력합니다 (센트, 음높이 …) — Studio One으로 넘기지 않았습니다"), true);
            return true;
        default:  break;
    }
    return false;
}

//==============================================================================
// commands

EditAnswer NoteEditorView::apply (EditCommand c)
{
    answered = EditAnswer::refused;
    applyWithSerial (std::move (c), 0);
    return answered;
}

void NoteEditorView::applyWithSerial (EditCommand c, uint32_t serial)
{
    if (! canEdit() || c.isEmpty())
        return;
    c.serial = serial != 0 ? serial : nextSerial++;
    last = c;
    ++numApplied;
    const auto before = base;
    accepted = false;
    actions.applyEdit (c);                  // (it answers with commitAnswered, and may send its new view at once)
    if (! accepted)
        return;
    if (onApplied)
        onApplied();
    askedTimes.clear();
    if (c.kind == EditCommand::Kind::notes)
        for (const auto& ch : c.changes)
            if (ch.set & (prop::onsetOut | prop::endOut))
                askedTimes.push_back ({ ch.index, ch.t0 });
    askedFrom = before;
    if (base != before)
        checkAsked();
}

void NoteEditorView::checkAsked()
{
    if (askedFrom == nullptr || base == nullptr || base->pending || base == askedFrom)
        return;
    const auto from = std::move (askedFrom);
    askedFrom.reset();
    if (isDragging())
        return;                             // (another edit has begun)
    bool length = false, place = false, strength = false;
    double cents = 0.0;
    for (const auto& [i, t0] : askedTimes)
        if (i < (int) base->notes.size() && std::abs (base->notes[(size_t) i].t0 - t0) < 1.0e-6)
        {
            length = length || base->notes[(size_t) i].lengthMissed;
            place = place || base->notes[(size_t) i].placeMissed;
        }
    for (const auto& n : base->notes)
    {
        if (n.centreMissed <= 0.0 && ! n.strengthMissed)
            continue;
        const auto was = std::find_if (from->notes.begin(), from->notes.end(), [&n] (const EditNote& x) { return std::abs (x.t0 - n.t0) < 1.0e-6; });
        if (was == from->notes.end() || n.centreMissed > was->centreMissed + 1.0)
            cents = juce::jmax (cents, n.centreMissed);
        strength = strength || (n.strengthMissed && (was == from->notes.end() || ! was->strengthMissed));
    }
    if (length)
        showNotice (ko (u8"일부 음은 옆 음 때문에 고른 길이가 되지 않았습니다"));
    else if (place)
        showNotice (ko (u8"일부 음은 옆 음 때문에 고른 자리까지 가지 못했습니다"));
    else if (cents > 0.0)
        showNotice (ko (u8"음이 짧거나 옆 음과 이어져 있어 고른 음정에서 ") + juce::String (juce::roundToInt (cents)) + ko (u8"센트 벗어났습니다"));
    else if (base->areaMissed && ! from->areaMissed)
        showNotice (ko (u8"옆 음을 옮기면서 보호 구간의 박자도 조금 움직였습니다"));
    else if (strength)
        showNotice (ko (u8"옆 음 때문에 일부 음의 박자 강도가 그대로 적용되지 않았습니다"));
}

void NoteEditorView::commitAnswered (EditAnswer answer)
{
    accepted = answer == EditAnswer::applied;
    answered = answer;
    if (accepted)
    {
        if (awaiting)
            awaitTimeout = 10000;           // the model has it: wait for its composed state, however long the render
        return;
    }
    if (awaiting)
    {
        awaiting = false;
        preview.reset();
    }
    if (answer == EditAnswer::refused)
        showNotice (ko (u8"편집을 반영하지 못했습니다 — 이벤트가 바뀌었거나 편집할 수 없는 상태입니다"));
    else if (answer == EditAnswer::notStorable)
        showNotice (ko (u8"편집을 반영하지 않았습니다 — 이대로는 곡에 저장할 수 없습니다"));
    else if (answer == EditAnswer::tooNear)
        showNotice (ko (u8"음 끝에 너무 가까워 나눌 수 없습니다 — 조금 더 안쪽에서 나눠 주세요"));
    repaint();
}

void NoteEditorView::dropPreview()
{
    EditCommand none;
    none.serial = nextSerial++;
    actions.previewEdit (none);
}

void NoteEditorView::sendPreview()
{
    if (drag.command.isEmpty())
    {
        if (drag.previews > 0 && ! lastPreviewCommand.isEmpty())
        {
            dropPreview();
            lastPreviewCommand = {};
        }
        return;
    }
    if (drag.previews > 0 && sameEdit (drag.command, lastPreviewCommand))
        return;                             // the model already has this one
    auto c = drag.command;
    c.serial = nextSerial++;
    lastPreviewSerial = c.serial;
    lastPreviewCommand = c;
    ++drag.previews;
    ++numPreviews;
    actions.previewEdit (c);
}

void NoteEditorView::buildPreview()
{
    if (drag.base == nullptr)
        return;
    const auto& b = *drag.base;
    auto p = std::make_shared<EditView> (b);
    const auto& cmd = drag.command;
    neighbourPreview.clear();
    std::vector<Span> moved;
    if (cmd.kind == EditCommand::Kind::notes || cmd.kind == EditCommand::Kind::correctPitch)
    {
        auto& curves = p->curves;
        for (const auto& ch : cmd.changes)
        {
            if (ch.index < 0 || ch.index >= (int) p->notes.size())
                continue;
            auto& n = p->notes[(size_t) ch.index];
            const auto& o = b.notes[(size_t) ch.index];
            if (ch.set & prop::centre)
            {
                // the final curve moves with the note's centre
                const float dc = (float) (ch.centre - (double) o.centre);
                n.centre = (float) ch.centre;
                const auto k0 = (size_t) juce::jmax (0.0, std::ceil ((o.u0 - curves.start) / curves.step));
                const auto k1 = (size_t) juce::jmax (0.0, std::floor ((o.u1 - curves.start) / curves.step));
                for (size_t k = k0; k <= k1 && k < curves.corrected.size(); ++k)
                    if (std::isfinite (curves.corrected[k]))
                        curves.corrected[k] += dc;
            }
            if (ch.set & (prop::onsetOut | prop::endOut))
                moved.push_back ({ ch.index, (ch.set & prop::onsetOut) ? ch.onsetOut : o.u0, (ch.set & prop::endOut) ? ch.endOut : o.u1 });
            if (ch.set & prop::drift)
                n.driftPct = ch.driftPct;
            if (ch.set & prop::vibrato)
                n.vibratoPct = ch.vibratoPct;
            if (ch.set & prop::pitchStrength)
                n.pitchStrength = ch.pitchStrength;
            if (ch.set & prop::timingStrength)
                n.timingStrength = ch.timingStrength;
            // P2 values (the blob's height follows the gain, F9)
            if (ch.set & prop::gain)
                n.gainDb = ch.gainDb;
            if (ch.set & prop::formant)
                n.formantCents = ch.formantCents;
            if (ch.set & prop::transitionIn)
                n.transitionIn = ch.transitionIn;
            if (ch.set & prop::attack)
                n.attack = ch.attack;
            if (ch.set & prop::detail)
                n.detail = ch.detail;
            if ((ch.set | ch.reset) & prop::mute)
                n.muted = (ch.set & prop::mute) != 0;
            n.pinned = (n.pinned | ch.set) & ~ch.reset;
            if (ch.set & (prop::drift | prop::vibrato))
                reshapeBody (*p, o, ch);
        }
        if (! moved.empty())
        {
            neighbourPreview = neighbourSpans (b, moved);
            auto all = moved;
            all.insert (all.end(), neighbourPreview.begin(), neighbourPreview.end());
            // the curves inside each changed span follow it (linear in time); everything else stays
            const auto src = curves;
            auto index = [&src] (double u) { return (u - src.start) / src.step; };
            for (const auto& s : all)
            {
                const auto& o = b.notes[(size_t) s.note];
                const auto k0 = (size_t) juce::jmax (0.0, std::ceil (index (o.u0)));
                const auto k1 = (size_t) juce::jmax (0.0, std::floor (index (o.u1)));
                for (size_t k = k0; k <= k1 && k < src.size(); ++k)
                {
                    curves.corrected[k] = std::numeric_limits<float>::quiet_NaN();
                    if (k < curves.original.size())
                        curves.original[k] = std::numeric_limits<float>::quiet_NaN();
                }
            }
            for (const auto& s : all)
            {
                const auto& o = b.notes[(size_t) s.note];
                auto& n = p->notes[(size_t) s.note];
                n.u0 = s.u0;
                n.u1 = s.u1;
                for (auto& h : n.timeHandles)       // the note's time handles go along with it (F6)
                    h.second = s.u0 + (h.second - o.u0) / juce::jmax (1.0e-9, o.u1 - o.u0) * (s.u1 - s.u0);
                const auto k0 = (size_t) juce::jmax (0.0, std::ceil (index (s.u0)));
                const auto k1 = (size_t) juce::jmax (0.0, std::floor (index (s.u1)));
                const double span = juce::jmax (1.0e-9, s.u1 - s.u0);
                for (size_t k = k0; k <= k1 && k < src.size(); ++k)
                {
                    const double u = src.start + (double) k * src.step;
                    const double from = o.u0 + (u - s.u0) / span * (o.u1 - o.u0);
                    curves.corrected[k] = sampleAt (src.corrected, index (from));
                    if (k < curves.original.size())
                        curves.original[k] = sampleAt (src.original, index (from));
                }
            }
        }
    }
    else if (cmd.kind == EditCommand::Kind::timeHandle && ! cmd.changes.empty() && cmd.changes[0].index >= 0
             && cmd.changes[0].index < (int) p->notes.size())
    {
        // F6: the note's handles move; its curves inside it follow its new map (input time stays where it was sung)
        const int i = cmd.changes[0].index;
        const auto& o = b.notes[(size_t) i];
        auto& n = p->notes[(size_t) i];
        n.timeHandles = cmd.changes[0].timeHandles;
        n.pinned = (n.pinned | cmd.changes[0].set) & ~cmd.changes[0].reset;     // (the ends pinned where they play)
        auto& cv = p->curves;
        const auto src = cv;
        if (cv.step > 0.0)
        {
            auto index = [&src] (double u) { return (u - src.start) / src.step; };
            const auto k0 = (size_t) juce::jmax (0.0, std::ceil (index (n.u0)));
            const auto k1 = (size_t) juce::jmax (0.0, std::floor (index (n.u1)));
            for (size_t k = k0; k <= k1 && k < src.size(); ++k)
            {
                const double from = outputInNote (o, inputInNote (n, src.start + (double) k * src.step));
                cv.corrected[k] = sampleAt (src.corrected, index (from));
                if (k < cv.original.size())
                    cv.original[k] = sampleAt (src.original, index (from));
            }
        }
    }
    else if (cmd.kind == EditCommand::Kind::protect)
    {
        p->protectedAreas.push_back ({ cmd.t0, cmd.t1, cmd.u0, cmd.u1 });
        if (! p->eventStarts.empty())
            p->areaEvents.push_back (eventAt (*p, 0.5 * (cmd.u0 + cmd.u1)));
        joinAreas (*p);
    }
    else if (cmd.kind == EditCommand::Kind::resizeArea && drag.area >= 0 && drag.area < (int) p->protectedAreas.size())
    {
        p->protectedAreas[(size_t) drag.area] = { cmd.t0, cmd.t1, cmd.u0, cmd.u1 };
        joinAreas (*p);
        selectedArea = areaWith (*p, cmd.eventId, cmd.t0, cmd.t1);
    }
    preview = std::move (p);
}

/** The local preview of a drift / vibrato change: the note's body rebuilt from the recording's slow and fast parts as
    the composition does (DESIGN_edit 7.5 step 4: drift' = % x the recording's drift, vibrato' = % x the recording's
    vibrato), with a 180 ms moving average standing in for the 450 ms smoother. The composed result replaces it. */
void NoteEditorView::reshapeBody (EditView& v, const EditNote& o, const NoteChange& ch) const
{
    auto& cv = v.curves;
    if (cv.step <= 0.0 || cv.original.size() != cv.corrected.size())
        return;
    const double len = o.u1 - o.u0;
    const double b0 = o.u0 + juce::jmin (0.080, 0.25 * len), b1 = o.u1 - juce::jmin (0.060, 0.20 * len);
    const auto k0 = (size_t) juce::jmax (0.0, std::ceil ((o.u0 - cv.start) / cv.step));
    const auto k1 = juce::jmin (cv.size(), (size_t) juce::jmax (0.0, std::floor ((o.u1 - cv.start) / cv.step)) + 1);
    if (k1 <= k0 + 2)
        return;
    const auto half = (size_t) juce::jmax (1, juce::roundToInt (0.09 / cv.step));
    auto smooth = [&] (const std::vector<float>& x, size_t k)
    {
        double sum = 0.0;
        int count = 0;
        for (size_t j = (k > k0 + half ? k - half : k0); j < juce::jmin (k1, k + half + 1); ++j)
            if (std::isfinite (x[j]))
            {
                sum += x[j];
                ++count;
            }
        return count > 0 ? sum / count : std::numeric_limits<double>::quiet_NaN();
    };
    const std::vector<float> corrected (cv.corrected.begin(), cv.corrected.end());
    for (size_t k = k0; k < k1; ++k)
    {
        const double u = cv.start + (double) k * cv.step;
        if (u < b0 || u > b1 || ! std::isfinite (corrected[k]) || ! std::isfinite (cv.original[k]))
            continue;
        const double origSlow = smooth (cv.original, k), corrSlow = smooth (corrected, k);
        if (! std::isfinite (origSlow) || ! std::isfinite (corrSlow))
            continue;
        const double slow = (ch.set & prop::drift) ? o.centre + 0.01 * ch.driftPct * (origSlow - o.originalCentre) : corrSlow;
        const double fast = (ch.set & prop::vibrato) ? 0.01 * ch.vibratoPct * ((double) cv.original[k] - origSlow)
                                                     : (double) corrected[k] - corrSlow;
        cv.corrected[k] = (float) (slow + fast);
    }
}

//==============================================================================
// feedback

void NoteEditorView::setFeedback (const juce::String& text, bool limit)
{
    feedback = text;
    feedbackIsLimit = limit;
    saidOver.reset();
    setHint (*this, getFeedback());
    if (onFeedbackChanged)
        onFeedbackChanged();
}

void NoteEditorView::showNotice (const juce::String& text)
{
    notice = text;
    noticeSince = clock();
    setFeedback (text, text.isNotEmpty());
}

juce::String NoteEditorView::getNotice() const
{
    return feedback == notice && clock() - noticeSince < (double) kNoticeMs ? notice : juce::String();
}

juce::String NoteEditorView::getFeedback() const
{
    if (feedback.isNotEmpty())
        return feedback;
    if (hover.isNotEmpty() && ! isDragging())
        return hover;
    if (base != nullptr && ! canEdit())
        return refusal();
    if (! isDragging() && summary)
    {
        const auto s = summary();
        if (s.isNotEmpty())
            return s;
    }
    return toolHint (tool);
}

void NoteEditorView::changed (bool fb)
{
    if (fb || feedback.isEmpty())
        setHint (*this, getFeedback());
    if (onFeedbackChanged)
        onFeedbackChanged();
}

//==============================================================================
// mouse and keys

void NoteEditorView::mouseDown (const juce::MouseEvent& e)
{
    if (e.mods.isPopupMenu() || mouse::isOther (e))
        return;
    beginGesture (e.position, e.mods, e.getNumberOfClicks());
    // while the button is held, drag events keep coming without a mouse move: the auto-scroll at an edge goes on
    if (isDragging())
        beginDragAutoRepeat (kAutoScrollRepeatMs);
}

void NoteEditorView::mouseDrag (const juce::MouseEvent& e) { dragGesture (e.position, e.mods); }

void NoteEditorView::mouseUp (const juce::MouseEvent& e) { endGesture (e.position, e.mods); }

void NoteEditorView::mouseMove (const juce::MouseEvent& e)
{
    const auto h = hitAt (e.position);
    if (h.note != hoverNote)
    {
        hoverNote = h.note;
        repaint();
    }
    const auto text = hoverHintAt (e.position);
    if (text != hover)
    {
        hover = text;
        changed (false);
    }
    // what a drag or a key said was about the thing under the mouse then: over the next one it is over (a notice: once it was read)
    if (feedback.isEmpty() || isDragging())
        return;
    const auto now = placeAt (e.position);
    if (! saidOver.has_value())
        saidOver = now;
    else if (*saidOver != now && getNotice().isEmpty())
        setFeedback ({}, false);
}

NoteEditorView::MousePlace NoteEditorView::placeAt (juce::Point<float> p) const
{
    const auto h = hitAt (p);
    return { h.note, h.area, plotArea().contains (p) ? 1 : stripArea().contains (p) ? 2 : rulerArea().contains (p) ? 3 : 0 };
}

void NoteEditorView::mouseExit (const juce::MouseEvent&)
{
    if (hoverNote >= 0)
    {
        hoverNote = -1;
        repaint();
    }
    if (hover.isNotEmpty() || feedback.isNotEmpty())
    {
        hover.clear();
        setFeedback ({}, false);
    }
}

juce::String NoteEditorView::hoverHintAt (juce::Point<float> p) const
{
    const auto* e = shownEdit();
    if (e == nullptr)
        return {};
    if (context.canSeek && rulerArea().contains (p))
        return ko (u8"시간 (곡의 시간) — 누르거나 끌면 재생바가 그리로 갑니다. 두 번 누르면 거기서부터 재생. Shift+휠: 옆으로, Ctrl+휠: 확대·축소");
    if (rulerArea().contains (p))
        return ko (u8"시간 (곡의 시간) — Shift+휠: 옆으로 옮기기, Ctrl+휠: 확대·축소, H: 이벤트 전체 보기");
    const auto strip = stripArea();
    if (! strip.isEmpty() && strip.contains (p))
        return ko (u8"박자 띠 — 선: 기준과 남은 박자 차이 (위 = 기준이 늦음). 배경이 진할수록 정렬을 믿을 수 있습니다");
    if (! plotArea().contains (p))
        return {};
    const auto part = hitAt (p);
    if (part.part == Part::transition)
        return e->notes[(size_t) part.note + 1].transitionWorks
                   ? ko (u8"전환 — 위아래로 끌면 다음 음으로 넘어가는 속도가 바뀝니다 (25 ~ 400 %, 위: 빠르게). 두 번 클릭: 자동")
                   : transitionRefusal();
    if (part.part == Part::handle)
        return ko (u8"시간 손잡이 — 좌우로 끌면 손잡이 앞뒤의 음이 늘어나거나 줄어듭니다 (0.5 ~ 2배). 두 번 클릭: 지우기");
    const int first = firstVisibleNote (*e, timeForX (p.x) - 0.5);
    for (int i = juce::jmin ((int) e->notes.size() - 1, first + 64); i >= juce::jmax (0, first - 1); --i)
        if (noteBox (i).expanded (0.0f, 2.0f).contains (p))
        {
            const auto& n = e->notes[(size_t) i];
            if (n.muted)
                return ko (u8"음 ") + pitchText (n.centre) + ko (u8" — 음소거됨 (재생되지 않음). 볼륨 도구로 두 번 클릭하면 다시 들립니다");
            if (isDoubtful (n))
                return ko (u8"음 ") + pitchText (n.centre) + ko (u8" (녹음 ") + pitchText (n.originalCentre)
                       + ko (u8") — 이 구절에는 기준 트랙의 소리가 적어 음정을 그대로 두었습니다. 맞는 음이면 [기준에 맞추기]");
            if (n.harmony)
                return ko (u8"음 ") + pitchText (n.centre) + ko (u8" (녹음 ") + pitchText (n.originalCentre) + ko (u8") — ") + harmonyText (n)
                       + (isUnsure (n) ? ko (u8". 이 음이 맞는지는 확실하지 않습니다. 듣고 틀리면 위아래로 끌어 옮기세요") : juce::String());
            return ko (u8"음 ") + pitchText (n.centre) + ko (u8" (녹음 ") + pitchText (n.originalCentre)
                   + ko (u8") — 진한 선: 보정된 음높이, 회색 선: 녹음 그대로, 빗금: 자음·숨 (음높이를 바꾸지 않음)");
        }
    const double u = timeForX (p.x);
    for (const auto& a : e->protectedAreas)
        if (u >= a.u0 && u <= a.u1)
            return ko (u8"보호 구역 — 이 구간은 자동 보정을 하지 않습니다 (손 편집은 적용). 보호 도구(R)로 조절하거나 지웁니다");
    const float h = juce::jmax (6.0f, laneH * 0.86f);
    for (const auto& gh : e->ghosts)
        if (u >= gh.u0 && u <= gh.u1 && std::abs (p.y - yForCents (gh.centre)) <= h * 0.5f + 2.0f)
        {
            const bool moved = std::any_of (e->notes.begin(), e->notes.end(), [&gh] (const EditNote& n) { return n.harmony && n.u0 < gh.u1 && n.u1 > gh.u0; });
            return (moved ? ko (u8"화음 음 ") : ko (u8"기준 음 ")) + pitchText (gh.centre)
                   + (moved ? ko (u8" (파란 점선) — 기준 트랙의 음을 화음 간격만큼 옮긴 음") : ko (u8" (파란 점선) — 기준 트랙이 부르는 음"))
                   + ko (u8". 맞춤이 '기준 음'이면 끌 때 여기에 붙습니다");
        }
    return {};
}

juce::MouseCursor NoteEditorView::getMouseCursor()
{
    return cursorAt (getMouseXYRelative().toFloat());
}

juce::MouseCursor NoteEditorView::cursorAt (juce::Point<float> pos) const
{
    using C = juce::MouseCursor;
    // a drag keeps the cursor of what it does, wherever the pointer is (past an edge, over another note)
    switch (drag.kind)
    {
        case DragKind::pitch:
        case DragKind::drift:
        case DragKind::vibrato:
        case DragKind::gain:
        case DragKind::formant:
        case DragKind::transition:  return C::UpDownResizeCursor;
        case DragKind::time:
        case DragKind::front:
        case DragKind::back:
        case DragKind::areaStart:
        case DragKind::areaEnd:
        case DragKind::areaMove:
        case DragKind::handle:      return C::LeftRightResizeCursor;
        case DragKind::pending:     return C::DraggingHandCursor;
        case DragKind::band:
        case DragKind::newArea:     return C::CrosshairCursor;
        case DragKind::none:
        case DragKind::external:    break;
    }
    if (context.canSeek && rulerArea().contains (pos))
        return C::PointingHandCursor;
    const auto h = hitAt (pos);
    if (! canEdit())
        return h.note >= 0 ? C::PointingHandCursor : C::NormalCursor;    // notes can be selected, not changed
    // a P2 part the model does not take, or a transition whose speed changes nothing: no editing cursor (a click only
    // selects)
    if ((h.part == Part::transition && ! (hasFeature (feature::transition) && shownEdit()->notes[(size_t) h.note + 1].transitionWorks))
        || (h.part == Part::handle && ! hasFeature (feature::timeHandles))
        || (h.part == Part::body && ((tool == EditTool::gain && ! hasFeature (feature::gain))
                                     || (tool == EditTool::formant && ! hasFeature (feature::formant)))))
        return C::PointingHandCursor;
    switch (h.part)
    {
        case Part::transition:  return C::UpDownResizeCursor;                   // faster / slower
        case Part::handle:
        case Part::front:
        case Part::back:
        case Part::areaStart:
        case Part::areaEnd:     return C::LeftRightResizeCursor;
        case Part::separation:  return C::PointingHandCursor;
        case Part::area:        return C::PointingHandCursor;          // the protect tool selects it
        case Part::body:
            switch (tool)
            {
                case EditTool::pitch:
                case EditTool::drift:
                case EditTool::vibrato:
                case EditTool::gain:
                case EditTool::formant: return C::UpDownResizeCursor;
                case EditTool::time:    return C::LeftRightResizeCursor;
                case EditTool::split:   return C::IBeamCursor;               // cuts where it points
                case EditTool::select:  return C::DraggingHandCursor;
                case EditTool::protect: break;
            }
            break;
        case Part::none:        break;
    }
    if (tool == EditTool::protect && (plotArea().contains (pos) || stripArea().contains (pos)))
        return C::CrosshairCursor;                                          // drag a new protected area
    return C::NormalCursor;
}

void NoteEditorView::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    // while a button is held on something here the view stays under it (the release would apply another value than the one shown);
    // past an edge it scrolls by itself
    if (seeking || (isDragging() && drag.kind != DragKind::external))
        return;
    // sideways (a tilting wheel, two fingers): along the time. With a key for it either direction does the same (a Mac makes the wheel
    // go sideways while Shift is held)
    if (std::abs (w.deltaX) > std::abs (w.deltaY) && ! e.mods.isCommandDown() && ! e.mods.isAltDown())
    {
        scrollTime (-(double) w.deltaX * 4.0 * 0.15 * (double) plotArea().getWidth() / pxPerSec);
        return;
    }
    const float dy = w.deltaY != 0.0f ? w.deltaY : w.deltaX;
    if (dy == 0.0f)
        return;
    if (e.mods.isCommandDown())
        zoomTime (std::pow (1.25, (double) dy * 4.0), e.position.x);
    else if (e.mods.isAltDown())
    {
        altUsed = hasKeyboardFocus (false);
        zoomPitch (std::pow (1.2, (double) dy * 4.0), e.position.y);
    }
    else if (e.mods.isShiftDown())
        scrollTime (-(double) dy * 4.0 * 0.15 * (double) plotArea().getWidth() / pxPerSec);
    else
        scrollPitch ((double) dy * 4.0 * 300.0);
}

bool NoteEditorView::keyPressed (const juce::KeyPress& k)
{
    const bool used = keyCommand (k);
    altUsed = altUsed || (used && k.getModifiers().isAltDown());
    return used;
}

bool NoteEditorView::keyStateChanged (bool isKeyDown)
{
    if (endKeyDown && ! juce::KeyPress::isKeyCurrentlyDown (juce::KeyPress::returnKey))
    {
        endKeyDown = false;
        if (! isKeyDown)
            return true;
    }
    if (juce::ModifierKeys::getCurrentModifiers().isAltDown())
        return false;
    const bool release = altUsed && ! isKeyDown;
    altUsed = false;
    return release;
}

//==============================================================================
// painting

void NoteEditorView::drawText (juce::Graphics& g, const juce::String& text, juce::Rectangle<float> box,
                               juce::Justification j, juce::Colour colour, bool bold, float em)
{
    const auto f = frameFont (em, bold);
    g.setFont (f);
    g.setColour (colour);
    g.drawText (text, box, j, false);
    stats.texts.push_back ({ text, box, textWidth (text, f) });
}

void NoteEditorView::setLarge (bool b)
{
    large = b;
    repaint();
}

void NoteEditorView::drawPill (juce::Graphics& g, const juce::String& text, juce::Rectangle<float> note,
                               juce::Colour textColour, juce::Colour fill)
{
    const float em = large ? kNoteEm : kEm, gap = 14.0f;            // (the gap: the badges are above the note)
    const float w = textWidth (text, frameFont (em, true)) + 14.0f, h = (float) lineOf (em) + 4.0f;
    const auto plot = plotArea().reduced (2.0f);
    // above the note; below it where the lanes' top leaves no room; beside it where neither does (a low view)
    auto r = juce::Rectangle<float> (note.getCentreX() - w * 0.5f, note.getY() - gap - h, w, h);
    if (r.getY() < plot.getY())
    {
        r.setY (note.getBottom() + gap);
        if (r.getBottom() > plot.getBottom())
        {
            r.setY (note.getCentreY() - h * 0.5f);
            r.setX (note.getRight() + 8.0f + w <= plot.getRight() ? note.getRight() + 8.0f : note.getX() - 8.0f - w);
        }
    }
    r.setX (juce::jlimit (plot.getX(), juce::jmax (plot.getX(), plot.getRight() - w), r.getX()));
    r.setY (juce::jlimit (plot.getY(), juce::jmax (plot.getY(), plot.getBottom() - h), r.getY()));
    g.setColour (fill);
    g.fillRoundedRectangle (r, 6.0f);
    g.setColour (textColour.withAlpha (0.35f));
    g.drawRoundedRectangle (r, 6.0f, 1.0f);
    drawText (g, text, r, juce::Justification::centred, textColour, true, em);
}

void NoteEditorView::paint (juce::Graphics& g)
{
    const double started = juce::Time::getMillisecondCounterHiRes();
    const auto clip = g.getClipBounds().toFloat(), lanes = plotArea();
    const bool whole = clip.getX() <= lanes.getX() && clip.getRight() >= lanes.getRight();
    paintFrom = whole ? lanes.getX() : juce::jmax (lanes.getX(), clip.getX() - kPaintBefore);
    paintTo = whole ? lanes.getRight() : juce::jmin (lanes.getRight(), clip.getRight() + kPaintAfter);
    paintGutter = whole || clip.getX() <= kGutterW;
    auto lastWhole = std::move (stats);
    stats = {};
    const auto& p = pal();
    const auto bounds = getLocalBounds().toFloat();
    g.setColour (p.panel);
    g.fillRoundedRectangle (bounds, 6.0f);
    g.setColour (p.panelLine);
    g.drawRoundedRectangle (bounds.reduced (0.5f), 6.0f, 1.0f);

    const auto* e = shownEdit();
    const auto plot = plotArea();
    auto lap = [t = started]() mutable { const double t0 = t; t = juce::Time::getMillisecondCounterHiRes(); return (float) (t - t0); };
    paintLanes (g, plot, e);
    stats.lanesMs = lap();
    if (e != nullptr)
    {
        {
            juce::Graphics::ScopedSaveState save (g);
            g.reduceClipRegion (plot.getSmallestIntegerContainer());
            paintNotes (g, plot, *e);
            stats.notesMs = lap();
            paintCurves (g, *e);
            stats.outlinesMs = lap() - stats.curvesMs;
            paintDragOverlay (g, plot, *e);
        }
        const auto strip = stripArea();
        if (! strip.isEmpty())
        {
            paintStrip (g, strip, *e);
            drawText (g, ko (u8"박자"), juce::Rectangle<float> (2.0f, strip.getY(), kGutterW - 6.0f, strip.getHeight()),
                      juce::Justification::centredRight, p.textDim);
        }
    }
    paintRuler (g, rulerArea(), e);

    // what there is to see when there are no notes
    juce::String empty;
    if (e == nullptr)
        empty = ko (u8"편집할 이벤트가 없습니다");
    else if (e->mode == EditMode::analysing)
        empty = ko (u8"분석이 끝나면 음이 나옵니다");
    else if (e->mode == EditMode::unavailable)
        empty = ko (u8"편집할 음이 없습니다");
    else if (e->notes.empty())
        empty = ko (u8"이 이벤트에서 찾은 음이 없습니다");
    if (empty.isNotEmpty())
    {
        const float em = large ? kMessageEm : kEm;
        const float w = juce::jmin (textWidth (empty, frameFont (em)) + 24.0f, plot.getWidth());
        const float h = juce::jlimit (20.0f, 30.0f, plot.getHeight() - 2.0f);
        auto r = juce::Rectangle<float> (w, h).withCentre (plot.getCentre()).constrainedWithin (plot);
        g.setColour (p.panel.withAlpha (0.92f));
        g.fillRoundedRectangle (r, 6.0f);
        drawText (g, empty, r, juce::Justification::centred, p.textDim, false, em);
        stats.emptyText = true;
    }
    stats.ms = juce::Time::getMillisecondCounterHiRes() - started;
    if (! whole)
    {
        lastStripMs = stats.ms;
        stats = std::move (lastWhole);
    }
}

void NoteEditorView::paintLanes (juce::Graphics& g, juce::Rectangle<float> plot, const EditView* e)
{
    const auto& p = pal();
    const int top = (int) std::ceil (centsForY (plot.getY()) / 100.0) + 1;
    const int bottom = (int) std::floor (centsForY (plot.getBottom()) / 100.0) - 1;
    {
        juce::Graphics::ScopedSaveState save (g);
        g.reduceClipRegion (plot.getSmallestIntegerContainer());
        // the scale: one all over, or the song's keys one after the other
        struct Stretch { float x0, x1; EditScale scale; };
        std::vector<Stretch> stretches;
        if (followsSongKeys())
        {
            const auto& keys = e->songKeys;
            for (size_t i = 0; i < keys.size(); ++i)
            {
                const float x0 = i == 0 ? plot.getX() : juce::jmax (plot.getX(), std::floor (xForTime (keys[i].first)));
                const float x1 = i + 1 == keys.size() ? plot.getRight() : juce::jmin (plot.getRight(), std::floor (xForTime (keys[i + 1].first)));
                if (x1 > x0)
                    stretches.push_back ({ x0, x1, keys[i].second });
            }
        }
        else
            stretches.push_back ({ plot.getX(), plot.getRight(), gridScale() });
        for (int m = bottom; m <= top; ++m)
        {
            const float y0 = yForCents (100.0 * m + 50.0), y1 = yForCents (100.0 * m - 50.0);
            for (const auto& [x0, x1, scale] : stretches)
            {
                const auto lane = juce::Rectangle<float> (x0, y0, x1 - x0, y1 - y0);
                if (scale.isSet() ? ! scale.contains (m) : isBlackKey (m))
                {
                    // a scale set (F5): the notes off the scale shaded (darker than black keys: they are the ones to avoid)
                    g.setColour (p.grid.withAlpha (scale.isSet() ? (p.light ? 0.85f : 0.75f) : (p.light ? 0.55f : 0.45f)));
                    g.fillRect (lane);
                }
                if (scale.isSet())
                {
                    if (scale.contains (m) && ((m - scale.key) % 12 + 12) % 12 == 0)
                    {
                        g.setColour (p.accent.withAlpha (0.10f));       // the tonic
                        g.fillRect (lane);
                    }
                    ++(scale.contains (m) ? stats.scaleLanes : stats.offScaleLanes);
                }
            }
            const bool octave = ((m % 12) + 12) % 12 == 0;
            g.setColour (octave ? p.panelLine : p.grid);
            g.drawHorizontalLine (juce::roundToInt (y1), plot.getX(), plot.getRight());
            ++stats.lanes;
        }
        // the track view (F8): where no event plays is shaded, each event's edges drawn
        if (e != nullptr && ! e->eventSpans.empty())
        {
            double from = -1.0e9;
            auto shade = [&] (double a, double b)
            {
                const float x0 = juce::jmax (plot.getX(), xForTime (a)), x1 = juce::jmin (plot.getRight(), xForTime (b));
                if (x1 > x0)
                {
                    g.setColour (p.grid.withAlpha (p.light ? 0.55f : 0.65f));
                    g.fillRect (juce::Rectangle<float> (x0, plot.getY(), x1 - x0, plot.getHeight()));
                }
            };
            for (const auto& sp : e->eventSpans)
            {
                if (sp.first > from)
                    shade (from, sp.first);
                from = juce::jmax (from, sp.second);
            }
            shade (from, 1.0e9);
            g.setColour (p.textDim.withAlpha (0.8f));       // (over the shade, which starts at the same pixel)
            for (const auto& sp : e->eventSpans)
            {
                for (const double u : { sp.first, sp.second })
                {
                    const float x = xForTime (u);
                    if (x >= plot.getX() && x <= plot.getRight())
                        dashedVertical (g, x, plot.getY(), plot.getBottom(), 1.0f);
                }
                ++stats.eventBorders;
            }
        }
    }
    paintKeys (g, plot, e);
    if (! paintGutter)
        return;
    // note names in the gutter: every lane when there is room for the letters, else the C of each octave
    const bool every = laneH >= 15.0f;
    const float labelH = every ? juce::jmin (18.0f, laneH - 0.1f) : 18.0f;
    juce::Graphics::ScopedSaveState save (g);
    g.reduceClipRegion (juce::Rectangle<float> (0.0f, plot.getY(), kGutterW + 1.0f, plot.getHeight()).getSmallestIntegerContainer());
    float lastBottom = -1.0e9f;
    for (int m = top; m >= bottom; --m)         // top to bottom: y grows
    {
        const bool isC = ((m % 12) + 12) % 12 == 0;
        if (! every && ! isC)
            continue;
        const float yc = yForCents (100.0 * m);
        auto box = juce::Rectangle<float> (2.0f, yc - labelH * 0.5f, kGutterW - 6.0f, labelH);
        // whole labels only, inside the lanes, never on top of the previous one
        if (box.getY() < plot.getY() || box.getBottom() > plot.getBottom() || box.getY() < lastBottom)
            continue;
        drawText (g, noteName (m), box, juce::Justification::centredRight, isC ? p.text : p.textDim, isC);
        lastBottom = box.getBottom();
    }
}

void NoteEditorView::paintKeys (juce::Graphics& g, juce::Rectangle<float> plot, const EditView* e)
{
    // where the song goes into another key: a line, and the keys' names at the lanes' top (that of the first one in view at the left edge)
    if (! followsSongKeys())
        return;
    const auto& p = pal();
    const auto& keys = e->songKeys;
    juce::Graphics::ScopedSaveState save (g);
    g.reduceClipRegion (plot.getSmallestIntegerContainer());
    const auto font = frameFont (kSmallEm, true);
    const float h = (float) lineOf (kSmallEm);
    for (size_t i = 0; i < keys.size(); ++i)
    {
        const float x0 = i == 0 ? plot.getX() - 1.0f : xForTime (keys[i].first);
        const float x1 = i + 1 == keys.size() ? plot.getRight() : juce::jmin (plot.getRight(), xForTime (keys[i + 1].first));
        if (x1 <= plot.getX() || x0 >= plot.getRight())
            continue;
        if (x0 >= plot.getX())
        {
            g.setColour (p.accent.withAlpha (0.9f));
            g.drawVerticalLine (juce::roundToInt (std::floor (x0)), plot.getY(), plot.getBottom());
            ++stats.keyLines;
        }
        const auto name = scaleName (keys[i].second);
        const float w = textWidth (name, font) + 8.0f, x = juce::jmax (plot.getX(), x0) + 3.0f;
        if (x + w > x1)
            continue;                           // (no room for it: the header has the keys, too)
        // at the top, or where a note lies there at the bottom
        auto box = juce::Rectangle<float> (x, plot.getY() + 2.0f, w, h);
        auto covered = [this, e, &box]
        {
            for (int k = juce::jmax (0, firstVisibleNote (*e, timeForX (box.getX())) - 1); k < (int) e->notes.size(); ++k)
            {
                const auto note = noteBox (k);
                if (note.getX() > box.getRight())
                    return false;
                if (note.expanded (4.0f, 1.0f).intersects (box))
                    return true;
            }
            return false;
        };
        if (covered())
        {
            box.setY (plot.getBottom() - 2.0f - h);
            if (covered())
                continue;
        }
        g.setColour (p.panel.withAlpha (0.85f));
        g.fillRoundedRectangle (box, 3.0f);
        drawText (g, name, box, juce::Justification::centred, p.text, true, kSmallEm);
        ++stats.keyNames;
    }
}

void NoteEditorView::paintNotes (juce::Graphics& g, juce::Rectangle<float> plot, const EditView& e)
{
    const auto& p = pal();
    const double uLeft = timeForX (paintFrom) - 0.05, uRight = timeForX (paintTo) + 0.05;

    // protected areas: hatched over the lanes
    for (int i = 0; i < (int) e.protectedAreas.size(); ++i)
    {
        const auto& a = e.protectedAreas[(size_t) i];
        if (a.u1 < uLeft || a.u0 > uRight)
            continue;
        const auto r = juce::Rectangle<float> (xForTime (a.u0), plot.getY(), xForTime (a.u1) - xForTime (a.u0), plot.getHeight());
        g.setColour (p.textDim.withAlpha (0.08f));
        g.fillRect (r);
        hatch (g, r, p.textDim.withAlpha (0.22f), 9.0f);
        g.setColour (i == selectedArea ? p.text : p.textDim);
        const float x0 = std::floor (r.getX()), x1 = std::ceil (r.getRight());          // (its edges on whole pixels)
        g.drawRect (r.withX (x0).withRight (x1), i == selectedArea ? 2.0f : 1.0f);
        ++stats.areas;
    }

    // ghosts: the reference's notes; filled faintly here, their dashed outline goes over the blobs below
    auto ghostBox = [this] (const EditGhost& gh)
    {
        const float h = juce::jmax (6.0f, laneH * 0.86f);
        return juce::Rectangle<float> (xForTime (gh.u0), yForCents (gh.centre) - h * 0.5f,
                                       juce::jmax (2.0f, xForTime (gh.u1) - xForTime (gh.u0)), h);
    };
    // (everything of one kind goes into one path: one fill or stroke per kind keeps the paint cheap with many notes)
    juce::Path ghostShapes;
    for (const auto& gh : e.ghosts)
        if (gh.u1 >= uLeft && gh.u0 <= uRight)
        {
            ghostShapes.addRoundedRectangle (ghostBox (gh), 3.0f);
            ++stats.ghosts;
        }
    g.setColour (p.reference.withAlpha (0.10f));
    g.fillPath (ghostShapes);

    // blobs
    const auto colour = noteBodyColour (context.noteColour);
    const auto line = withContrast (context.noteColour, p.panel, 4.5f);     // (thin lines between the pixels lose a third)
    const int first = firstVisibleNote (e, uLeft);
    juce::Path fills, hoverFill, connectors;
    for (int i = juce::jmax (0, first - 1); i < (int) e.notes.size(); ++i)
    {
        const auto& n = e.notes[(size_t) i];
        if (n.u0 - n.leadIn > uRight)
            break;
        if (n.u1 + n.tail < uLeft)
            continue;
        const auto box = noteBox (i);
        // lead-in and tail: hatched (moved with the note, never pitch-shifted)
        if (n.leadIn > 0.0)
            hatch (g, box.withLeft (xForTime (n.u0 - n.leadIn)).withRight (box.getX()), line, 4.0f, 1.2f);
        if (n.tail > 0.0)
            hatch (g, box.withLeft (box.getRight()).withRight (xForTime (n.u1 + n.tail)), line, 4.0f, 1.2f);
        if (! n.muted)
            (i == hoverNote ? hoverFill : fills).addRoundedRectangle (box, juce::jmin (5.0f, box.getHeight() * 0.4f));
        else
            ++stats.muted;                  // a muted note: its outline only (DESIGN_edit 8.1)
        stats.minBlobHeight = stats.notes == 0 ? box.getHeight() : juce::jmin (stats.minBlobHeight, box.getHeight());
        stats.maxBlobHeight = juce::jmax (stats.maxBlobHeight, box.getHeight());
        // legato: a connector to the next note
        if (n.softAfter && i + 1 < (int) e.notes.size())
        {
            const auto next = noteBox (i + 1);
            connectors.startNewSubPath (box.getRight(), box.getCentreY());
            connectors.lineTo (next.getX(), next.getCentreY());
        }
        ++stats.notes;
    }
    g.setColour (colour.withAlpha (0.35f));
    g.fillPath (fills);
    g.setColour (colour.withAlpha (0.45f));
    g.fillPath (hoverFill);
    g.setColour (line);
    strokePieces (g, connectors, juce::PathStrokeType (2.0f));
    // the ghosts' dashed outlines over the blobs: a ghost under a corrected note stays visible
    // (dashed one by one: each ghost's dashes start at its own corner, whatever else is painted with it, a strip or all)
    juce::Path dashed;
    const float dashes[] = { 4.0f, 3.0f };
    for (const auto& gh : e.ghosts)
        if (gh.u1 >= uLeft && gh.u0 <= uRight)
        {
            juce::Path outline, own;
            outline.addRoundedRectangle (ghostBox (gh), 3.0f);
            juce::PathStrokeType (1.4f).createDashedStroke (own, outline, dashes, 2);
            dashed.addPath (own);
        }
    g.setColour (p.reference.withAlpha (0.95f));
    g.fillPath (dashed);
}

void NoteEditorView::paintCurves (juce::Graphics& g, const EditView& e)
{
    const auto& p = pal();
    const auto& cv = e.curves;
    if (cv.size() == 0 || cv.step <= 0.0)
        return;
    // min / max per pixel column, broken at gaps (as CurveView)
    auto draw = [&] (const std::vector<float>& v, juce::Colour colour, float thickness) -> int
    {
        if (v.empty())
            return 0;
        const double uLeft = timeForX (paintFrom), uRight = timeForX (paintTo);
        const auto k0 = (size_t) juce::jlimit (0.0, (double) v.size(), std::floor ((uLeft - cv.start) / cv.step) - 1.0);
        const auto k1 = (size_t) juce::jlimit (0.0, (double) v.size(), std::ceil ((uRight - cv.start) / cv.step) + 2.0);
        juce::Path path;
        int col = std::numeric_limits<int>::min(), columns = 0;
        float lo = 0.0f, hi = 0.0f;
        bool have = false, open = false, gap = false;
        auto flush = [&]
        {
            if (! have)
                return;
            const float x = (float) col + 0.5f;
            if (! open)
            {
                path.startNewSubPath (x, yForCents (hi));
                open = true;
            }
            else
                path.lineTo (x, yForCents (hi));
            if (lo != hi)
                path.lineTo (x, yForCents (lo));
            ++columns;
            have = false;
        };
        for (size_t k = k0; k < k1; ++k)
        {
            const float y = v[k];
            if (! std::isfinite (y))
            {
                gap = true;
                continue;
            }
            const int c = (int) std::floor (xForTime (cv.start + (double) k * cv.step));
            if (have && c == col)
            {
                lo = juce::jmin (lo, y);
                hi = juce::jmax (hi, y);
                gap = false;
                continue;
            }
            flush();
            if (gap && c > col + 1)
                open = false;
            gap = false;
            col = c;
            lo = hi = y;
            have = true;
        }
        flush();
        g.setColour (colour);
        strokeCurve (g, path, thickness);
        return columns;
    };
    const double started = juce::Time::getMillisecondCounterHiRes();
    stats.referenceColumns = draw (cv.reference, p.reference, 2.0f);
    if (showOriginal)
        stats.originalColumns = draw (cv.original, p.target, 2.0f);
    stats.correctedColumns = draw (cv.corrected, p.corrected, 2.4f);
    stats.curvesMs = (float) (juce::Time::getMillisecondCounterHiRes() - started);

    // outlines, selection, pinned badges (over the curves)
    const auto colour = withContrast (context.noteColour, p.panel, 3.6f);      // (a pale track colour of the host: darker here)
    juce::Path outlines, selectedOutlines;
    const double uLeft = timeForX (paintFrom) - 0.05, uRight = timeForX (paintTo) + 0.05;
    const int first = firstVisibleNote (e, uLeft);
    for (int i = juce::jmax (0, first - 1); i < (int) e.notes.size(); ++i)
    {
        const auto& n = e.notes[(size_t) i];
        if (n.u0 - n.leadIn > uRight)
            break;
        if (n.u1 + n.tail < uLeft)
            continue;
        const auto box = noteBox (i);
        const bool sel = std::binary_search (selection.begin(), selection.end(), i);
        const float corner = juce::jmin (5.0f, box.getHeight() * 0.4f);
        (sel ? selectedOutlines : outlines).addRoundedRectangle (box, corner);
        stats.selected += sel ? 1 : 0;
        // badges: one small mark per pinned property, above the blob's left end (P2: 볼륨, 음소거, 포먼트, 전환, 어택;
        // the per-note 디테일 is a strength: the % mark)
        struct Badge { uint32_t bits; int kind; };
        const Badge badges[] = { { prop::centre, 0 }, { prop::onsetOut | prop::endOut, 1 },
                                 { prop::pitchStrength | prop::timingStrength | prop::detail, 2 }, { prop::drift, 3 },
                                 { prop::vibrato, 4 }, { prop::gain, 5 }, { prop::mute, 6 }, { prop::formant, 7 },
                                 { prop::transitionIn, 8 }, { prop::attack, 9 } };
        float bx = box.getX() + 1.0f;
        const float by = box.getY() - 11.0f;
        // (as far as the next note: past it the rest is three dots; the inspector lists every value)
        const float maxX = i + 1 < (int) e.notes.size() ? juce::jmax (box.getRight(), noteBox (i + 1).getX() - 2.0f)
                                                         : box.getRight() + 24.0f;
        if (isUnsure (n))
        {
            // a harmony's note that may be meant to be another: a question mark, until its pitch is set by hand
            const auto r = juce::Rectangle<float> (bx, by - 3.0f, 11.0f, 15.0f);
            g.setColour (p.panel.withAlpha (0.9f));
            g.fillRoundedRectangle (r, 2.0f);
            g.setColour (p.busy);
            g.setFont (frameFont (kSmallEm, true));
            g.drawText ("?", r, juce::Justification::centred, false);
            bx += 13.0f;
            ++stats.unsureMarks;
        }
        for (const auto& b : badges)
        {
            if ((n.pinned & b.bits) == 0)
                continue;
            if (bx + 10.0f > maxX && bx > box.getX() + 1.0f)
            {
                g.setColour (p.text);
                for (int d = 0; d < 3; ++d)
                    g.fillEllipse (bx + 0.5f + 3.2f * (float) d, by + 6.5f, 2.2f, 2.2f);
                break;
            }
            const auto r = juce::Rectangle<float> (bx, by, 10.0f, 10.0f);
            g.setColour (p.panel.withAlpha (0.9f));
            g.fillRoundedRectangle (r.expanded (1.0f), 2.0f);
            g.setColour (p.text);
            const auto c = r.getCentre();
            juce::Path icon;
            switch (b.kind)
            {
                case 0:     // 음높이: a diamond
                    icon.addQuadrilateral (c.x, r.getY(), r.getRight(), c.y, c.x, r.getBottom(), r.getX(), c.y);
                    g.fillPath (icon);
                    break;
                case 1:     // 박자: a double arrow
                    icon.addArrow ({ c.x, c.y, r.getX(), c.y }, 1.4f, 5.0f, 3.5f);
                    icon.addArrow ({ c.x, c.y, r.getRight(), c.y }, 1.4f, 5.0f, 3.5f);
                    g.fillPath (icon);
                    break;
                case 2:     // 강도: a percent sign
                    g.drawLine (r.getRight() - 1.5f, r.getY() + 1.0f, r.getX() + 1.5f, r.getBottom() - 1.0f, 1.3f);
                    g.fillEllipse (r.getX(), r.getY(), 3.6f, 3.6f);
                    g.fillEllipse (r.getRight() - 3.6f, r.getBottom() - 3.6f, 3.6f, 3.6f);
                    break;
                case 3:     // 흔들림: a slow wave
                case 4:     // 비브라토: a fast wave
                {
                    const int periods = b.kind == 3 ? 1 : 2;
                    for (int s = 0; s <= 20; ++s)
                    {
                        const float x = r.getX() + r.getWidth() * (float) s / 20.0f;
                        const float y = c.y - 3.2f * std::sin (juce::MathConstants<float>::twoPi * (float) periods * (float) s / 20.0f);
                        if (s == 0)
                            icon.startNewSubPath (x, y);
                        else
                            icon.lineTo (x, y);
                    }
                    g.strokePath (icon, juce::PathStrokeType (1.4f));
                    break;
                }
                case 5:     // 볼륨: a loudspeaker
                case 6:     // 음소거: a loudspeaker, crossed
                {
                    icon.addRectangle (r.getX(), c.y - 1.8f, 2.6f, 3.6f);
                    icon.addTriangle (r.getX() + 2.2f, c.y, r.getX() + 6.2f, r.getY() + 0.5f, r.getX() + 6.2f, r.getBottom() - 0.5f);
                    g.fillPath (icon);
                    if (b.kind == 6)
                    {
                        g.drawLine (r.getRight() - 3.2f, c.y - 2.0f, r.getRight(), c.y + 2.0f, 1.2f);
                        g.drawLine (r.getRight() - 3.2f, c.y + 2.0f, r.getRight(), c.y - 2.0f, 1.2f);
                    }
                    else
                        g.drawLine (r.getRight() - 2.2f, c.y - 2.4f, r.getRight() - 2.2f, c.y + 2.4f, 1.2f);
                    break;
                }
                case 7:     // 포먼트: three peaks of a spectrum
                    for (int k = 0; k < 3; ++k)
                    {
                        const float x = r.getX() + 1.5f + 3.3f * (float) k;
                        const float hgt = k == 1 ? 8.0f : k == 0 ? 5.0f : 6.5f;
                        g.drawLine (x, r.getBottom(), x, r.getBottom() - hgt, 1.6f);
                    }
                    break;
                case 8:     // 전환: an S-shaped step
                {
                    for (int k = 0; k <= 16; ++k)
                    {
                        const float f = (float) k / 16.0f;
                        const float w = f * f * (3.0f - 2.0f * f);
                        const float x = r.getX() + r.getWidth() * f, y = r.getBottom() - 1.0f - (r.getHeight() - 2.0f) * w;
                        if (k == 0)
                            icon.startNewSubPath (x, y);
                        else
                            icon.lineTo (x, y);
                    }
                    g.strokePath (icon, juce::PathStrokeType (1.4f));
                    break;
                }
                case 9:     // 어택: an envelope's rise
                    icon.startNewSubPath (r.getX(), r.getBottom() - 0.5f);
                    icon.lineTo (r.getX() + 3.5f, r.getY() + 1.0f);
                    icon.lineTo (r.getRight(), r.getY() + 3.0f);
                    g.strokePath (icon, juce::PathStrokeType (1.4f));
                    break;
                default:
                    break;
            }
            stats.badgeKinds |= n.pinned & b.bits;
            ++stats.badges;
            bx += 12.0f;
        }
        // F6: time handles: a tick through the blob with a small head under it (the badges are above the blob;
        // stronger with the 박자 tool)
        for (const auto& h : n.timeHandles)
        {
            const float x = xForTime (h.second);
            if (x < box.getX() || x > box.getRight())
                continue;
            g.setColour (tool == EditTool::time ? p.text : p.text.withAlpha (0.75f));
            g.drawLine (x, box.getY() - 1.0f, x, box.getBottom() + 3.0f, tool == EditTool::time ? 1.6f : 1.1f);
            juce::Path head;
            head.addTriangle (x - 3.0f, box.getBottom() + 6.0f, x + 3.0f, box.getBottom() + 6.0f, x, box.getBottom() + 2.0f);
            g.fillPath (head);
            ++stats.handles;
        }
        // F2: a pinned formant: a bar inside the blob, above its middle for a higher formant, below for a lower one
        if ((n.pinned & prop::formant) != 0 && std::abs (n.formantCents) >= 1.0 && box.getWidth() > 8.0f)
        {
            const float off = (float) juce::jlimit (-1.0, 1.0, n.formantCents / range::formantMaxCents) * (box.getHeight() * 0.5f - 1.5f);
            g.setColour (p.text.withAlpha (0.85f));
            g.drawLine (box.getX() + 3.0f, box.getCentreY() - off, box.getRight() - 3.0f, box.getCentreY() - off, 1.3f);
            ++stats.formantMarks;
        }
        // F3: the transition into the next legato note: a mark at the boundary (pinned: solid; with the pitch tool:
        // every legato boundary shows where to grab it; crossed where its speed cannot be changed)
        if (n.softAfter && i + 1 < (int) e.notes.size() && hasFeature (feature::transition))
        {
            const auto& next = e.notes[(size_t) i + 1];
            const bool pinned = (next.pinned & prop::transitionIn) != 0;
            if (pinned || tool == EditTool::pitch)
            {
                const auto r = juce::Rectangle<float> (7.0f, 7.0f).withCentre (transitionMark (i));
                g.setColour (p.panel);
                g.fillEllipse (r.expanded (1.0f));
                g.setColour (pinned ? p.text : p.textDim);
                if (pinned && next.transitionWorks)
                    g.fillEllipse (r);
                else
                    g.drawEllipse (r, 1.2f);
                if (! next.transitionWorks)
                {
                    g.drawLine (r.getX() - 1.0f, r.getBottom() + 1.0f, r.getRight() + 1.0f, r.getY() - 1.0f, 1.2f);
                    ++stats.lockedTransitions;
                }
                ++stats.transitionMarks;
            }
        }
    }
    g.setColour (colour);
    strokePieces (g, outlines, juce::PathStrokeType (1.2f));
    g.setColour (p.text);
    strokePieces (g, selectedOutlines, juce::PathStrokeType (2.0f));
}

void NoteEditorView::paintDragOverlay (juce::Graphics& g, juce::Rectangle<float> plot, const EditView& e)
{
    const auto& p = pal();
    if (drag.kind == DragKind::band && drag.moved)
    {
        const auto band = juce::Rectangle<float> (drag.start, drag.now);
        g.setColour (p.accent.withAlpha (0.12f));
        g.fillRect (band);
        g.setColour (p.accent);
        g.drawRect (band, 1.0f);
        return;
    }
    // the neighbours making room (decision 5): their new spans, dashed
    for (const auto& s : neighbourPreview)
    {
        if (s.note < 0 || s.note >= (int) e.notes.size())
            continue;
        g.setColour (p.textDim);
        dashedRect (g, noteBox (s.note).expanded (2.0f), 1.2f, 4.0f);
        ++stats.neighbourPreviews;
    }
    const bool timeDrag = drag.kind == DragKind::time || drag.kind == DragKind::front || drag.kind == DragKind::back;
    if (timeDrag && drag.moved && drag.base != nullptr && ! drag.notes.empty())
    {
        // the free room: where the moved block's edges can go; the part a neighbour gives up is lighter
        const auto& b = *drag.base;
        const auto& a = b.notes[(size_t) drag.notes.front()];
        const auto& z = b.notes[(size_t) drag.notes.back()];
        // the ends: where the clamps stop (the room, the stretch limits, the +-1 s rule)
        juce::String unused;
        double lo = a.u0 + clampMove (drag.notes, -1.0e9, unused), hi = z.u1 + clampMove (drag.notes, 1.0e9, unused);
        if (drag.kind == DragKind::front)
        {
            lo = clampFront (drag.notes.front(), -1.0e9, unused);
            hi = z.u1;
        }
        if (drag.kind == DragKind::back)
        {
            lo = a.u0;
            hi = clampBack (drag.notes.front(), 1.0e9, unused);
        }
        double loFree = juce::jmax (lo, juce::jmin (a.u0, a.onsetFree)), hiFree = juce::jmin (hi, juce::jmax (z.u1, z.endFree));
        if (drag.kind == DragKind::back)
            loFree = a.u0;
        if (drag.kind == DragKind::front)
            hiFree = z.u1;
        const auto strip = stripArea();
        const float y0 = plot.getY(), y1 = plot.getBottom();
        auto guide = [&] (double u, bool limit, bool hitNow)
        {
            if (u < -1.0e8 || u > 1.0e8)
                return;
            g.setColour (hitNow ? p.error : limit ? p.text.withAlpha (0.85f) : p.textDim.withAlpha (0.8f));
            dashedVertical (g, xForTime (u), y0, y1, hitNow ? 2.0f : 1.0f);
            stats.guides.push_back (xForTime (u));
        };
        const auto& cmd = drag.command;
        bool hitLo = false, hitHi = false;
        if (clamped && ! cmd.changes.empty())
        {
            const double movedLo = cmd.changes.front().onsetOut, movedHi = cmd.changes.back().endOut;
            hitLo = movedLo < a.u0 - 1.0e-9 || (drag.kind == DragKind::front && cmd.changes.front().onsetOut < a.u0);
            hitHi = movedHi > z.u1 + 1.0e-9 || (drag.kind == DragKind::back && cmd.changes.front().endOut > z.u1);
            stats.clampMark = true;
        }
        guide (lo, true, hitLo);
        guide (hi, true, hitHi);
        if (loFree > lo + 1.0e-6)
            guide (loFree, false, false);
        if (hiFree < hi - 1.0e-6)
            guide (hiFree, false, false);
        if (! strip.isEmpty())
        {
            // drawn in the strip after it (paintStrip draws the bar when roomBar is set)
            const double at0 = cmd.changes.empty() ? a.u0 : cmd.changes.front().onsetOut;
            const double at1 = cmd.changes.empty() ? z.u1 : cmd.changes.back().endOut;
            roomBar = { juce::jmax (lo, -1.0e3), loFree, hiFree, juce::jmin (hi, 1.0e3), at0, at1, hitLo, hitHi };
            stats.roomBar = true;
        }
    }
    else
        roomBar = {};
    // the value being dragged, next to the note
    if (drag.moved && drag.note >= 0 && drag.note < (int) e.notes.size() && feedback.isNotEmpty()
        && drag.kind != DragKind::band)
    {
        const auto box = noteBox (drag.note);
        auto text = feedback.upToFirstOccurrenceOf (ko (u8" ("), false, false).upToFirstOccurrenceOf (ko (u8" — "), false, false);
        if (feedbackIsLimit)
            text = limitShort (feedback);
        drawPill (g, text, box, feedbackIsLimit ? p.error : p.text, p.panel.withAlpha (0.95f));
    }
}

void NoteEditorView::paintStrip (juce::Graphics& g, juce::Rectangle<float> strip, const EditView& e)
{
    const auto& p = pal();
    g.setColour (p.well);
    g.fillRoundedRectangle (strip, 3.0f);
    const auto& cv = e.curves;
    const int columns = juce::jmax (1, (int) strip.getWidth());
    // the points of a curve between paintFrom and paintTo
    auto points = [&] (const std::vector<float>& v) -> std::pair<size_t, size_t>
    {
        if (v.empty() || cv.step <= 0.0)
            return { 0, 0 };
        return { (size_t) juce::jlimit (0.0, (double) v.size(), std::floor ((timeForX (paintFrom) - cv.start) / cv.step) - 1.0),
                 (size_t) juce::jlimit (0.0, (double) v.size(), std::ceil ((timeForX (paintTo) - cv.start) / cv.step) + 2.0) };
    };
    if (! cv.confidence.empty() && cv.step > 0.0)
    {
        std::vector<float> conf ((size_t) columns, 0.0f);
        auto columnOf = [&] (size_t k) { return (int) std::floor (juce::jlimit (-2.0f, strip.getWidth() + 2.0f, xForTime (cv.start + (double) k * cv.step) - strip.getX())); };
        const auto range = points (cv.confidence);
        for (size_t k = range.first; k < range.second; ++k)
        {
            const float v = cv.confidence[k];
            if (! (v > 0.0f))
                continue;
            // (a point reaches to the next one: zoomed in there are fewer points than columns)
            const int c = columnOf (k), end = juce::jmin (columns, juce::jmax (c + 1, columnOf (k + 1)));
            for (int i = juce::jmax (0, c); i < end; ++i)
                conf[(size_t) i] = juce::jmax (conf[(size_t) i], juce::jmin (1.0f, v));
        }
        int c0 = 0;
        while (c0 < columns)
        {
            const int q = juce::roundToInt (conf[(size_t) c0] * 8.0f);
            int c1 = c0 + 1;
            while (c1 < columns && juce::roundToInt (conf[(size_t) c1] * 8.0f) == q)
                ++c1;
            if (q > 0)
            {
                g.setColour (p.accent.withAlpha (0.03f + 0.17f * (float) q / 8.0f));
                g.fillRect (juce::Rectangle<float> (strip.getX() + (float) c0, strip.getY() + 1.0f, (float) (c1 - c0), strip.getHeight() - 2.0f));
            }
            c0 = c1;
        }
    }
    g.setColour (p.textDim.withAlpha (0.8f));
    g.drawHorizontalLine (juce::roundToInt (strip.getCentreY()), strip.getX(), strip.getRight());
    if (! cv.offset.empty() && cv.step > 0.0)
    {
        juce::Path path;
        bool started = false;
        const float half = strip.getHeight() * 0.5f - 2.0f;
        const auto range = points (cv.offset);
        for (size_t k = range.first; k < range.second; ++k)
        {
            const float v = cv.offset[k];
            const float x = xForTime (cv.start + (double) k * cv.step);
            if (! std::isfinite (v) || x < strip.getX() || x > strip.getRight())
            {
                started = false;
                continue;
            }
            const float y = strip.getCentreY() - juce::jlimit (-1.0f, 1.0f, v / 0.15f) * half;
            if (! started)
                path.startNewSubPath (x, y);
            else
                path.lineTo (x, y);
            started = true;
        }
        g.setColour (p.corrected);
        strokePieces (g, path, juce::PathStrokeType (2.0f));
    }
    // protected areas in the strip too
    for (const auto& a : e.protectedAreas)
    {
        const float x0 = juce::jmax (strip.getX(), xForTime (a.u0)), x1 = juce::jmin (strip.getRight(), xForTime (a.u1));
        if (x1 > x0)
            hatch (g, juce::Rectangle<float> (x0, strip.getY(), x1 - x0, strip.getHeight()), p.text.withAlpha (0.35f), 6.0f);
    }
    // a time drag's room bar
    if (stats.roomBar)
    {
        // where the moved notes can go: solid = free (a gap absorbs the move), hatched = a neighbour gives way,
        // the end caps = the limits (red when the drag hits one), the dark mark = where the notes are now
        g.setColour (p.panel.withAlpha (0.85f));
        g.fillRect (strip.reduced (0.0f, 1.0f));
        const float yb = strip.getCentreY() - 5.0f;
        auto span = [&] (double a, double b)
        {
            const float x0 = juce::jmax (strip.getX(), xForTime (a)), x1 = juce::jmin (strip.getRight(), xForTime (b));
            return juce::Rectangle<float> (x0, yb, juce::jmax (0.0f, x1 - x0), 10.0f);
        };
        for (const auto& r : { span (roomBar.lo, roomBar.loFree), span (roomBar.hiFree, roomBar.hi) })
            if (r.getWidth() > 0.0f)
            {
                g.setColour (p.accent.withAlpha (0.22f));
                g.fillRect (r);
                hatch (g, r, p.accent, 4.0f, 1.2f);
            }
        const auto free = span (roomBar.loFree, roomBar.hiFree);
        g.setColour (p.accent.withAlpha (0.75f));
        g.fillRect (free);
        const auto now = span (roomBar.at0, roomBar.at1);
        g.setColour (p.text);
        g.fillRect (now.withHeight (4.0f).withY (yb + 3.0f));
        auto cap = [&] (double u, bool hit)
        {
            const float x = xForTime (u);
            if (x < strip.getX() || x > strip.getRight())
                return;
            g.setColour (hit ? p.error : p.text);
            g.fillRect (juce::Rectangle<float> (x - 1.5f, strip.getY() + 1.0f, 3.0f, strip.getHeight() - 2.0f));
        };
        cap (roomBar.lo, roomBar.hitLo);
        cap (roomBar.hi, roomBar.hitHi);
    }
}

void NoteEditorView::paintRuler (juce::Graphics& g, juce::Rectangle<float> ruler, const EditView* e)
{
    const auto& p = pal();
    if (e == nullptr || ruler.getWidth() < 20.0f)
        return;
    // the smallest step whose labels are at least 80 px apart ("12:34.25" is 60 px wide)
    const double steps[] = { 0.05, 0.1, 0.25, 0.5, 1.0, 2.0, 5.0, 10.0, 15.0, 30.0, 60.0, 120.0, 300.0 };
    double step = steps[std::size (steps) - 1];
    for (double s : steps)
        if (s * pxPerSec >= 80.0)
        {
            step = s;
            break;
        }
    const double uLeft = timeForX (ruler.getX()), uRight = timeForX (ruler.getRight());
    // labels in song time (the event starts at songStart)
    juce::Graphics::ScopedSaveState save (g);
    g.reduceClipRegion (ruler.getSmallestIntegerContainer());
    g.setColour (p.panelLine);
    g.drawHorizontalLine (juce::roundToInt (ruler.getY()), ruler.getX(), ruler.getRight());
    for (auto k = (juce::int64) std::ceil ((e->songStart + uLeft) / step - 1.0e-6);; ++k)
    {
        const double s = (double) k * step;     // (not one step after the other: the rounding would add up)
        if (s - e->songStart > uRight)
            break;
        const float x = xForTime (s - e->songStart);
        if (x > paintTo || x + 100.0f < paintFrom)
            continue;                       // (a label is at most 80 px wide)
        g.setColour (p.textDim.withAlpha (0.8f));
        g.drawVerticalLine (juce::roundToInt (x), ruler.getY(), ruler.getY() + 5.0f);
        const auto label = secondsLabel (s, step);
        const float w = textWidth (label, frameFont (kSmallEm)) + 4.0f;
        if (x + 3.0f + w > ruler.getRight())
            continue;
        drawText (g, label, juce::Rectangle<float> (x + 3.0f, ruler.getY() + 1.0f, w, ruler.getHeight() - 1.0f),
                  juce::Justification::centredLeft, p.textDim);
    }
}

//==============================================================================
ValueField::ValueField()
{
    setFont (frameFont (kEm));
    setMinimumHorizontalScale (1.0f);
    setJustificationType (juce::Justification::centredRight);
    setBorderSize ({ 0, 4, 0, 6 });
    setEditable (false, true, false);
    setRepaintsOnMouseActivity (true);
}

void ValueField::mouseDown (const juce::MouseEvent& e)
{
    held = ! mouse::isOther (e);
    lastY = e.position.y;
    moved = 0.0f;
    dragging = false;
}

void ValueField::mouseDrag (const juce::MouseEvent& e)
{
    if (! held || ! isEnabled() || isBeingEdited())
        return;
    const float dy = lastY - e.position.y;
    if (! dragging && std::abs (dy) < 3.0f)
        return;
    dragging = true;
    // each movement counts by the keys held during it: one pressed or let go of in the middle of a drag makes no jump
    lastY = e.position.y;
    moved += dy * (mouse::isFine (e) ? kFine : 1.0f);
    if (onDrag)
        onDrag (moved, false);
}

void ValueField::mouseDoubleClick (const juce::MouseEvent& e)
{
    if (! mouse::isOther (e))
        juce::Label::mouseDoubleClick (e);
}

void ValueField::mouseUp (const juce::MouseEvent& e)
{
    if (! std::exchange (held, false))
        return;
    if (dragging)
    {
        dragging = false;
        if (onDragEnd)
            onDragEnd();
        return;
    }
    juce::Label::mouseUp (e);
}

void ValueField::paint (juce::Graphics& g)
{
    const auto& p = pal();
    auto r = getLocalBounds().toFloat().reduced (0.5f);
    g.setColour (p.button.withAlpha (isEnabled() ? 1.0f : 0.5f));
    g.fillRoundedRectangle (r, 4.0f);
    g.setColour (isMouseOverOrDragging() && isEnabled() ? p.accent : p.panelLine);
    g.drawRoundedRectangle (r, 4.0f, 1.0f);
    if (! isBeingEdited())
    {
        const auto textColour = findColour (juce::Label::textColourId);
        g.setColour (isEnabled() ? textColour : faded (textColour));
        g.setFont (getFont());
        g.drawText (getText(), getBorderSize().subtractedFrom (getLocalBounds()), getJustificationType(), false);
    }
}

juce::TextEditor* ValueField::createEditorComponent()
{
    auto* ed = juce::Label::createEditorComponent();
    endKeys.ended = false;
    ed->addKeyListener (&endKeys);
    return ed;
}

void ValueField::editorShown (juce::TextEditor* ed)
{
    juce::Label::editorShown (ed);
    if (onOpened)
        onOpened();
}

void ValueField::editorAboutToBeHidden (juce::TextEditor* ed)
{
    juce::Label::editorAboutToBeHidden (ed);
    if (! std::exchange (endKeys.ended, false))
        return;
    juce::Component::SafePointer<ValueField> safe (this);
    juce::MessageManager::callAsync ([safe]
    {
        if (safe != nullptr && safe->onKeyEnd)
            safe->onKeyEnd();
    });
}

void ValueField::textWasEdited()
{
    if (onTyped)
        onTyped (getText());
}

//==============================================================================
namespace
{
    juce::String eventChangedText() { return ko (u8"메뉴를 연 사이에 다른 이벤트로 바뀌어 아무것도 바꾸지 않았습니다"); }

    enum Row { rowPitch = 0, rowTiming, rowLength, rowDrift, rowVibrato, rowPitchStrength, rowTimingStrength,
               rowGain, rowFormant, rowTransition, rowAttack, rowDetail, kNumRows, rowCents /* 음높이's second field */ };
    constexpr int kInspRowH = 24, kDenseRowH = 20, kLabelW = 74, kResetW = 22, kLinkW = 42;

    /** The text of a field, unless the user is typing in it: setText closes an open editor, and the window's state comes
        every 66 ms. */
    void setFieldText (ValueField& f, const juce::String& text)
    {
        if (! f.isBeingEdited())
            f.setText (text, juce::dontSendNotification);
    }
}

NoteInspector::NoteInspector (NoteEditorView& c)
    : pitchReset (IconButton::Icon::reset), timingReset (IconButton::Icon::reset), lengthReset (IconButton::Icon::reset),
      driftReset (IconButton::Icon::reset), vibratoReset (IconButton::Icon::reset), pitchStrengthReset (IconButton::Icon::reset),
      timingStrengthReset (IconButton::Icon::reset), centDown (IconButton::Icon::minus), centUp (IconButton::Icon::plus),
      resetMenuButton (IconButton::Icon::menu),
      gainReset (IconButton::Icon::reset), formantReset (IconButton::Icon::reset), transitionReset (IconButton::Icon::reset),
      attackReset (IconButton::Icon::reset), detailReset (IconButton::Icon::reset), canvas (c)
{
    styleText (title, kEm, true);
    styleText (emptyLabel, kEm);
    emptyLabel.setText (ko (u8"음을 누르면 값이 나옵니다"), juce::dontSendNotification);
    struct L { juce::Label* l; const char* text; };
    for (const auto& x : { L { &pitchLabel, u8"음높이" }, L { &centLabel, u8"센트" }, L { &timingLabel, u8"박자" }, L { &lengthLabel, u8"길이" },
                           L { &driftLabel, u8"흔들림" }, L { &vibratoLabel, u8"비브라토" },
                           L { &pitchStrengthLabel, u8"음정 강도" }, L { &timingStrengthLabel, u8"박자 강도" },
                           L { &gainLabel, u8"볼륨" }, L { &formantLabel, u8"포먼트" }, L { &transitionLabel, u8"전환 속도" },
                           L { &attackLabel, u8"어택" }, L { &detailLabel, u8"디테일" } })
    {
        styleText (*x.l, kEm);
        x.l->setText (ko (x.text), juce::dontSendNotification);
    }
    for (auto* l : { &originalLabel, &autoLabel, &gatedNote, &transitionReach, &attackReach })
        styleText (*l, kSmallEm);
    for (auto* b : { &linkButton, &resetButton, &matchButton, &offButton, &muteButton })
        setTextEm (*b, kEm);
    transitionReach.setInterceptsMouseClicks (true, false);     // (their hints)
    attackReach.setInterceptsMouseClicks (true, false);
    gatedNote.setText (ko (u8"자동 보정 꺼짐: 강도 효과 없음"), juce::dontSendNotification);
    linkButton.setButtonText (ko (u8"연동"));
    linkButton.setClickingTogglesState (true);
    resetButton.setButtonText (ko (u8"자동으로 되돌리기"));
    matchButton.setButtonText (ko (u8"기준에 맞추기"));
    offButton.setButtonText (ko (u8"보정 끄기"));

    ValueField* fields[] = { &pitchValue, &timingValue, &lengthValue, &driftValue, &vibratoValue, &pitchStrengthValue,
                             &timingStrengthValue, &gainValue, &formantValue, &transitionValue, &attackValue, &detailValue };
    IconButton* resets[] = { &pitchReset, &timingReset, &lengthReset, &driftReset, &vibratoReset, &pitchStrengthReset,
                             &timingStrengthReset, &gainReset, &formantReset, &transitionReset, &attackReset, &detailReset };
    const uint32_t bits[] = { prop::centre, prop::onsetOut | prop::endOut, prop::onsetOut | prop::endOut, prop::drift,
                              prop::vibrato, prop::pitchStrength, prop::timingStrength, prop::gain, prop::formant,
                              prop::transitionIn, prop::attack, prop::detail };
    const char* names[] = { u8"음높이", u8"박자", u8"길이", u8"흔들림", u8"비브라토", u8"음정 강도", u8"박자 강도",
                            u8"볼륨", u8"포먼트", u8"전환 속도", u8"어택", u8"디테일" };
    for (int r = 0; r < kNumRows; ++r)
    {
        auto* f = fields[r];
        f->onDrag = [this, r] (float px, bool fine) { dragValue (r, px, fine); };
        f->onDragEnd = [this] { endDrag(); };
        f->onOpened = [this, f] { boxOpened (*f); };
        f->onKeyEnd = [this] { canvas.takeKeyboard(); };
        f->onTyped = [this, r] (const juce::String& s) { typed (r, s); };
        if (r == rowTiming || r == rowLength)
            resets[r]->onClick = [this, r] { resetTime (r == rowLength); };
        else
            resets[r]->onClick = [this, r, bits, names] { resetProps (bits[r], ko (names[r])); };
        setHint (*resets[r], ko (u8"이 값만 자동으로 되돌립니다 (") + ko (names[r]) + ")");
    }
    centValue.onDrag = [this] (float px, bool fine) { dragValue (rowCents, px, fine); };
    centValue.onDragEnd = [this] { endDrag(); };
    centValue.onOpened = [this] { boxOpened (centValue); };
    centValue.onKeyEnd = [this] { canvas.takeKeyboard(); };
    centValue.onTyped = [this] (const juce::String& s) { typed (rowCents, s); };
    centDown.onClick = [this] { canvas.nudgePitch (juce::ModifierKeys::currentModifiers.isShiftDown() ? -10.0 : -1.0); };
    centUp.onClick = [this] { canvas.nudgePitch (juce::ModifierKeys::currentModifiers.isShiftDown() ? 10.0 : 1.0); };
    setHint (centValue, ko (u8"센트 — 음 이름에서 벗어난 정도 (100센트 = 반음). 위아래로 끌면 1센트씩, 두 번 클릭해 입력: 0, -12, +30"));
    setHint (centDown, ko (u8"1센트 내리기 (Shift+클릭: 10센트) — 키는 Alt+↓ 1센트, Shift+↓ 10센트"));
    setHint (centUp, ko (u8"1센트 올리기 (Shift+클릭: 10센트) — 키는 Alt+↑ 1센트, Shift+↑ 10센트"));
    setHint (pitchValue, ko (u8"음높이 — 위아래로 끌거나 두 번 클릭해 입력: A4 +3 (음 이름 + 센트), +2 (반음 더하기), +30c (센트 더하기)"));
    setHint (timingValue, ko (u8"박자 — 자동 보정된 시작에서 얼마나 옮겼는지 (ms). 좌우가 아니라 위아래로 끌거나 두 번 클릭해 입력"));
    setHint (lengthValue, ko (u8"길이 — 자동 보정된 길이 대비 % (녹음 길이의 0.5 ~ 2배). 위아래로 끌거나 두 번 클릭해 입력"));
    setHint (driftValue, ko (u8"흔들림 — 녹음된 느린 음높이 흔들림을 몇 % 남길지 (0 ~ 200 %, 자동 = 자동 보정을 따름)"));
    setHint (vibratoValue, ko (u8"비브라토 — 녹음된 비브라토를 몇 % 남길지 (0 ~ 200 %, 자동 = 자동 보정을 따름)"));
    setHint (pitchStrengthValue, ko (u8"음정 강도 — 이 음만 자동 음정 보정의 세기를 바꿉니다 (자동 = 아래 음정 강도 노브를 따름)"));
    setHint (timingStrengthValue, ko (u8"박자 강도 — 이 음만 자동 박자 보정의 세기 (자동 = 노브). 이어진 음 안에서는 옆 음 박자도 조금 바뀝니다"));
    setHint (linkButton, ko (u8"연동 — 켜면 이 음의 음정 강도와 박자 강도가 같은 만큼 함께 움직입니다 (처음엔 노브의 연동을 따름)"));
    setHint (resetButton, ko (u8"자동으로 되돌리기 (Delete) — 선택한 음의 손 편집을 모두 지웁니다. 이 이벤트 전체는 Ctrl+Delete, 트랙 전체는 Ctrl+Shift+Delete"));
    setHint (matchButton, ko (u8"기준에 맞추기 — 선택한 음의 음정·박자 강도를 100 %로. '보정 안 함'인 음은 기준 음의 높이로 옮깁니다"));
    setHint (offButton, ko (u8"보정 끄기 — 선택한 음의 음정·박자 강도를 0 %로 (자동 보정 없이 녹음 그대로)"));
    setHint (resetMenuButton, ko (u8"종류별로 되돌리기 — 음높이·박자·흔들림·비브라토·강도·나눔만, 또는 이 이벤트·트랙의 편집 전부"));
    setHint (gatedNote, ko (u8"자동 보정이 꺼진 이벤트 — 기준과 맞지 않아 자동 보정이 없으므로 음마다의 강도는 소리를 바꾸지 않습니다"));
    setHint (gainValue, ko (u8"볼륨 — 이 음의 볼륨 (-60 ~ +12 dB, 녹음 그대로 = 0 dB). 위아래로 끌거나 두 번 클릭해 입력: -6, +3 dB"));
    setHint (formantValue, ko (u8"포먼트 — 음색(포먼트)을 옮김 (±700센트, 음높이는 그대로). 위아래로 끌거나 두 번 클릭해 입력: +120, -50c"));
    setHint (transitionValue, transitionHint());
    setHint (attackValue, ko (u8"어택 — 음 시작의 빠르기 (50 ~ 200 %, 자동 = 녹음 그대로). 빠를수록 음이 또렷하게 시작합니다"));
    setHint (attackReach, ko (u8"이 음에서 낼 수 있는 어택 빠르기 (음 시작의 자음·숨은 그대로 두고 0.5 ~ 2배까지). 범위 없음: 그대로 낼 수 있는 빠르기가 없음"));
    setHint (detailValue, ko (u8"디테일 — 이 음만 기준의 비브라토·잔떨림을 옮겨오는 정도 (0 ~ 100 %, 자동 = 디테일 노브)"));
    setHint (muteButton, ko (u8"음소거 — 이 음을 재생하지 않습니다 (볼륨 도구로 음을 두 번 클릭해도 됩니다)"));
    for (auto [caption, value] : std::initializer_list<std::pair<juce::Label*, juce::Component*>> {
             { &pitchLabel, &pitchValue }, { &centLabel, &centValue }, { &timingLabel, &timingValue }, { &lengthLabel, &lengthValue },
             { &driftLabel, &driftValue }, { &vibratoLabel, &vibratoValue }, { &pitchStrengthLabel, &pitchStrengthValue },
             { &timingStrengthLabel, &timingStrengthValue }, { &gainLabel, &gainValue }, { &formantLabel, &formantValue },
             { &transitionLabel, &transitionValue }, { &attackLabel, &attackValue }, { &detailLabel, &detailValue } })
        captionOf (*caption, *value);
    for (auto* l : { &originalLabel, &autoLabel, &emptyLabel, &gatedNote })
        l->setInterceptsMouseClicks (true, false);
    setHint (originalLabel, ko (u8"원래 — 녹음된 음높이 (음 이름 + 센트)"));
    setHint (autoLabel, ko (u8"자동 — 자동 보정이 맞춘 음높이, 손으로 고치기 전 (음 이름 + 센트)"));
    setHint (emptyLabel, ko (u8"속성 — 고른 음의 값이 나오는 곳입니다. 음을 누르면 고르고, Shift+클릭은 거기까지, Ctrl+클릭은 하나씩 더합니다"));
    muteButton.setButtonText (ko (u8"음소거"));
    muteButton.setClickingTogglesState (true);
    muteButton.onClick = [this]
    {
        const bool on = muteButton.getToggleState();
        sendChange ([on] (NoteChange& ch, const EditNote& n)
        {
            if (on)
                ch.set = prop::mute;
            else if (n.pinned & prop::mute)
            {
                ch.set = 0;
                ch.reset = prop::mute;
            }
            else
                ch.set = 0;
        }, prop::mute, on ? ko (u8"음소거") : ko (u8"음소거 해제"), false);
    };

    linkButton.onClick = [this] { link = linkButton.getToggleState(); linkSet = true; };
    resetButton.onClick = [this] { resetProps (prop::editable, ko (u8"자동으로 되돌리기")); };
    matchButton.onClick = [this]
    {
        sendChange ([this] (NoteChange& ch, const EditNote& n)
        {
            juce::String why;
            matchReference (ch, n);
            ch.centre = canvas.clampCentre (n, ch.centre, why);
            limited (why);
        }, prop::pitchStrength | prop::timingStrength, ko (u8"기준에 맞추기"), false);
    };
    offButton.onClick = [this] { setStrengths (0.0, ko (u8"보정 끄기")); };
    resetMenuButton.onClick = [this]
    {
        juce::Component::SafePointer<NoteInspector> safe (this);
        createResetMenu().showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&resetMenuButton),
                                         [safe] (int r) { if (safe != nullptr) safe->resetMenuChosen (r); });
    };

    // (the title is shown by the panel, above the scrolling rows)
    for (auto* comp : std::initializer_list<juce::Component*> {
             &emptyLabel, &pitchLabel, &pitchValue, &pitchReset, &centLabel, &centValue, &centDown, &centUp,
             &originalLabel, &autoLabel, &timingLabel,
             &timingValue, &timingReset, &lengthLabel, &lengthValue, &lengthReset, &driftLabel, &driftValue, &driftReset,
             &vibratoLabel, &vibratoValue, &vibratoReset, &pitchStrengthLabel, &pitchStrengthValue, &pitchStrengthReset,
             &timingStrengthLabel, &timingStrengthValue, &timingStrengthReset, &linkButton, &gatedNote, &resetButton,
             &resetMenuButton, &matchButton, &offButton })
        addAndMakeVisible (comp);
    for (auto* comp : std::initializer_list<juce::Component*> {
             &gainLabel, &gainValue, &gainReset, &formantLabel, &formantValue, &formantReset, &transitionLabel,
             &transitionValue, &transitionReset, &attackLabel, &attackValue, &attackReset, &detailLabel, &detailValue,
             &detailReset, &muteButton, &transitionReach, &attackReach })
        addChildComponent (comp);           // the 고급 page
    setSize (NoteEditorPanel::kInspectorW - 10, idealHeight (NoteEditorPanel::kInspectorW - 10));
    refresh();
}

std::vector<int> NoteInspector::targets() const { return typedFor != nullptr ? *typedFor : canvas.getSelection(); }

void NoteInspector::boxOpened (ValueField& f)
{
    box = &f;
    boxView = canvas.getEditPtr();
    boxNotes = canvas.getSelection();
}

void NoteInspector::setLink (bool b)
{
    link = b;
    linkButton.setToggleState (b, juce::dontSendNotification);
}

void NoteInspector::setOwnLink (int b)
{
    linkSet = b >= 0;
    if (linkSet)
        setLink (b != 0);
}

bool NoteInspector::presetsSideBySide (int w) const
{
    // [기준에 맞추기] [보정 끄기] in one row when there is room for both texts
    const auto f = frameFont (kEm, true);
    return textWidth (matchButton.getButtonText(), f) + textWidth (offButton.getButtonText(), f) + 20.0f <= (float) (w - 16);
}

bool NoteInspector::originalAndAutoOnOneLine (int w) const
{
    const auto f = frameFont (kSmallEm);
    return textWidth (originalLabel.getText(), f) + 14.0f + textWidth (autoLabel.getText(), f) <= (float) (w - 12);
}

void NoteInspector::setPage (int pg)
{
    pg = juce::jlimit (0, 1, pg);
    if (pg == page)
        return;
    page = pg;
    refresh();
}

void NoteInspector::setDense (bool d)
{
    if (d == dense)
        return;
    dense = d;
    resized();
}

int NoteInspector::idealHeight (int w, bool d) const
{
    if (emptyLabel.isVisible())
        return 2 + kInspRowH + 4;
    if (page == 1)
    {
        // 볼륨, 포먼트, 전환 속도 (+ its reach), 어택 (+ its reach), 디테일, 음소거, the reset row
        const int rowH = d ? kDenseRowH : kInspRowH;
        const int lines = 5 + (transitionReach.isVisible() ? 1 : 0) + (attackReach.isVisible() ? 1 : 0) + 1;
        return 2 + lines * rowH + (d ? 2 : 4) + (d ? 26 : 28) + 4;
    }
    if (d)
    {
        // 음높이, 센트 (+ 원래 · 자동 on one or two lines), 6 rows, (the gated note), 연동 + the reset row, the presets
        const int lines = 2 + (originalAndAutoOnOneLine (w) ? 1 : 2) + 6 + (gatedNote.isVisible() ? 1 : 0);
        return 2 + lines * kDenseRowH + 2 + 28 + (presetsSideBySide (w) ? 26 : 54) + 4;
    }
    // 음높이, 센트 + 원래 + 자동, 6 rows, (the gated note), 연동, the reset row, the presets
    return 2 + 10 * kInspRowH + (gatedNote.isVisible() ? kInspRowH : 0) + kInspRowH + 4 + 30
           + (presetsSideBySide (w) ? 28 : 58) + 4;
}

void NoteInspector::refresh()
{
    nameShown = {};
    refreshValues();
    if (onRefreshed)
        onRefreshed();
}

void NoteInspector::refreshValues()
{
    const auto* e = canvas.shownEdit();
    const auto sel = canvas.getSelection();
    const bool have = e != nullptr && ! sel.empty();
    const bool editable = canvas.canEdit();
    if (box == nullptr || ! box->isBeingEdited())
        boxView.reset();                    // (closed with nothing typed)
    if (! linkSet)
        setLink (canvas.getContext().link);
    // values: the same for every selected note, else "—" (a drag then changes each by the same amount)
    auto common = [&] (const std::function<juce::String (const EditNote&)>& f) -> juce::String
    {
        juce::String v;
        for (size_t k = 0; k < sel.size(); ++k)
        {
            const auto s = f (e->notes[(size_t) sel[k]]);
            if (k == 0)
                v = s;
            else if (s != v)
                return ko (u8"—");
        }
        return v;
    };
    // the theme's colours, with and without a chosen note
    const auto& p = pal();
    for (auto* l : { &title, &pitchLabel, &centLabel, &timingLabel, &lengthLabel, &driftLabel, &vibratoLabel, &pitchStrengthLabel,
                     &timingStrengthLabel, &gainLabel, &formantLabel, &transitionLabel, &attackLabel, &detailLabel })
        l->setColour (juce::Label::textColourId, p.text);
    for (auto* l : { &originalLabel, &autoLabel, &emptyLabel, &transitionReach, &attackReach })
        l->setColour (juce::Label::textColourId, p.textDim);
    gatedNote.setColour (juce::Label::textColourId, p.busy);
    for (auto* f : { &pitchValue, &centValue, &timingValue, &lengthValue, &driftValue, &vibratoValue, &pitchStrengthValue,
                     &timingStrengthValue, &gainValue, &formantValue, &transitionValue, &attackValue, &detailValue })
        f->setColour (juce::Label::textColourId, p.text);
    title.setText (! have ? ko (u8"선택한 음 없음") : sel.size() == 1 ? ko (u8"1음 선택") : juce::String ((int) sel.size()) + ko (u8"음 선택"),
                   juce::dontSendNotification);
    // with nothing selected: how to get values, or why there are none
    juce::String empty = ko (u8"음을 누르면 값이 나옵니다");
    if (e == nullptr)
        empty = ko (u8"편집할 이벤트가 없습니다");
    else if (e->mode == EditMode::analysing)
        empty = ko (u8"분석 중입니다");
    else if (e->mode == EditMode::unavailable)
        empty = ko (u8"편집할 수 없습니다");
    else if (e->notes.empty())
        empty = ko (u8"찾은 음이 없습니다");
    emptyLabel.setText (empty, juce::dontSendNotification);
    emptyLabel.setVisible (! have);
    for (auto* comp : std::initializer_list<juce::Component*> {
             &pitchLabel, &pitchValue, &pitchReset, &centLabel, &centValue, &centDown, &centUp, &originalLabel, &autoLabel,
             &timingLabel, &timingValue, &timingReset,
             &lengthLabel, &lengthValue, &lengthReset, &driftLabel, &driftValue, &driftReset, &vibratoLabel, &vibratoValue,
             &vibratoReset, &pitchStrengthLabel, &pitchStrengthValue, &pitchStrengthReset, &timingStrengthLabel,
             &timingStrengthValue, &timingStrengthReset, &linkButton, &matchButton, &offButton })
        comp->setVisible (have && page == 0);
    for (auto* comp : std::initializer_list<juce::Component*> {
             &gainLabel, &gainValue, &gainReset, &formantLabel, &formantValue, &formantReset, &transitionLabel,
             &transitionValue, &transitionReset, &attackLabel, &attackValue, &attackReset, &detailLabel, &detailValue,
             &detailReset, &muteButton, &transitionReach, &attackReach })
        comp->setVisible (have && page == 1);
    resetButton.setVisible (have);
    resetMenuButton.setVisible (have);
    const bool gated = e != nullptr && (e->takeState != TakeState::ok || e->noReference || e->ofReference);
    // ... and notes that were left as they are, the reference having little sound there
    int doubtful = 0;
    if (have && ! gated)
        for (int i : sel)
            doubtful += isDoubtful (e->notes[(size_t) i]) ? 1 : 0;
    // ... and a harmony's notes: which one of the reference's, and whether that is certain
    int voices = 0, unsure = 0;
    if (have && ! gated && doubtful == 0)
        for (int i : sel)
        {
            voices += e->notes[(size_t) i].harmony ? 1 : 0;
            unsure += isUnsure (e->notes[(size_t) i]) ? 1 : 0;
        }
    gatedNote.setVisible (have && (gated || doubtful > 0 || voices > 0) && page == 0);
    if (voices > 0)
    {
        const auto which = common ([] (const EditNote& n) { return n.harmony ? harmonyText (n) : juce::String(); });
        gatedNote.setText (unsure > 1 ? ko (u8"화음: 확실하지 않은 음 ") + juce::String (unsure) + ko (u8"개")
                           : unsure == 1 && sel.size() == 1 ? which + ko (u8" (확실하지 않음)")
                           : unsure == 1 ? ko (u8"화음: 확실하지 않은 음 1개")
                           : which == ko (u8"—") ? ko (u8"화음: 음마다 다름") : which,
                           juce::dontSendNotification);
        gatedNote.setColour (juce::Label::textColourId, unsure > 0 ? p.busy : p.text);
        setHint (gatedNote, unsure > 0
                                ? ko (u8"화음 — 이 음은 다른 음이었을 가능성도 있습니다 (? 표시). 듣고 틀리면 음을 위아래로 끌거나 ↑↓ 키로 옮기세요")
                                : ko (u8"화음 — 기준 트랙의 음과 몇 도 차이인지입니다. 이 간격과 곡의 조에 맞는 음으로 보정합니다"));
    }
    if (doubtful > 0)
    {
        gatedNote.setText (doubtful == 1 ? ko (u8"기준 소리 적음: 보정 안 함")
                                         : ko (u8"기준 소리 적은 ") + juce::String (doubtful) + ko (u8"음: 보정 안 함"),
                           juce::dontSendNotification);
        setHint (gatedNote, ko (u8"기준 소리 적음 — 이 구절에는 기준 트랙의 소리가 적어 음정을 그대로 두었습니다. 기준 음이 맞으면 [기준에 맞추기]를 누르세요"));
    }
    if (gated)
    {
        // per-note strengths act on the automatic layer: with none (DESIGN_edit 3.4, 3.5) they change nothing
        gatedNote.setText (e->ofReference ? ko (u8"기준 트랙: 강도 효과 없음")
                           : e->noReference ? ko (u8"기준 없음: 강도 효과 없음") : ko (u8"자동 보정 꺼짐: 강도 효과 없음"),
                           juce::dontSendNotification);
        setHint (gatedNote, e->ofReference
                                ? ko (u8"기준 트랙 — 따라갈 기준이 없어 음마다의 강도는 소리를 바꾸지 않습니다. 음높이·박자·길이와 고급의 값은 적용됩니다")
                            : e->noReference
                                ? ko (u8"기준 없음 — 이 이벤트 밑에 기준이 없어 자동 보정이 없으므로 음마다의 강도는 소리를 바꾸지 않습니다")
                                : ko (u8"자동 보정이 꺼진 이벤트 — 기준과 맞지 않아 자동 보정이 없으므로 음마다의 강도는 소리를 바꾸지 않습니다"));
    }
    if (! have)
    {
        resized();
        repaint();
        return;
    }
    // (with the edits on their way, EditView::pending: a step shows at once)
    setFieldText (pitchValue, common ([] (const EditNote& n) { return pitchText (n.centre + n.aheadCents); }));
    setFieldText (centValue, common ([] (const EditNote& n) { return centsText (offName (n.centre + n.aheadCents)); }));
    nameShown = common ([] (const EditNote& n) { const double c = n.centre + n.aheadCents; return pitchText (c - offName (c)); });
    if (nameShown == ko (u8"—"))
        nameShown = {};
    originalLabel.setText (ko (u8"원래 ") + common ([] (const EditNote& n) { return pitchText (n.originalCentre); }), juce::dontSendNotification);
    autoLabel.setText (ko (u8"자동 ") + common ([] (const EditNote& n) { return pitchText (n.autoCentre); }), juce::dontSendNotification);
    setFieldText (timingValue, common ([] (const EditNote& n) { return msText (n.u0 - n.autoU0); }));
    setFieldText (lengthValue, common ([] (const EditNote& n) { return pct ((n.u1 - n.u0) / juce::jmax (1.0e-6, n.autoU1 - n.autoU0)); }));
    setFieldText (driftValue, common ([] (const EditNote& n) { return (n.pinned & prop::drift) ? juce::String (juce::roundToInt (n.driftPct)) + " %" : ko (u8"자동"); }));
    setFieldText (vibratoValue, common ([] (const EditNote& n) { return (n.pinned & prop::vibrato) ? juce::String (juce::roundToInt (n.vibratoPct)) + " %" : ko (u8"자동"); }));
    setFieldText (pitchStrengthValue, common ([] (const EditNote& n) { return (n.pinned & prop::pitchStrength) ? pct (n.pitchStrength) : ko (u8"자동"); }));
    setFieldText (timingStrengthValue, common ([] (const EditNote& n) { return (n.pinned & prop::timingStrength) ? pct (n.timingStrength) : ko (u8"자동"); }));
    // the 고급 page (P2)
    setFieldText (gainValue, common ([] (const EditNote& n) { return dbText ((n.pinned & prop::gain) ? n.gainDb : 0.0); }));
    setFieldText (formantValue, common ([] (const EditNote& n) { return centsText ((n.pinned & prop::formant) ? n.formantCents : 0.0); }));
    // the transition from a legato neighbour, where its speed can be changed (EditNote::transitionWorks)
    int legato = 0, transitions = 0;
    for (int i : sel)
    {
        const auto& n = e->notes[(size_t) i];
        legato += n.softBefore ? 1 : 0;
        transitions += n.softBefore && n.transitionWorks ? 1 : 0;
    }
    setFieldText (transitionValue, common ([] (const EditNote& n)
    {
        return ! n.softBefore ? ko (u8"—") : (n.pinned & prop::transitionIn) ? speedText (n.transitionIn)
               : n.transitionWorks ? ko (u8"자동") : ko (u8"—");
    }));
    setFieldText (attackValue, common ([] (const EditNote& n) { return (n.pinned & prop::attack) ? speedText (n.attack) : ko (u8"자동"); }));
    setFieldText (detailValue, common ([] (const EditNote& n) { return (n.pinned & prop::detail) ? pct (n.detail) : ko (u8"자동"); }));
    bool allMuted = true;
    for (int i : sel)
        allMuted = allMuted && e->notes[(size_t) i].muted;
    muteButton.setToggleState (allMuted, juce::dontSendNotification);
    // (owner decision 2026-12-23) how fast a slow transition really gets, or that it cannot be changed; the attack speeds
    // the notes can reach
    juce::String reached;
    bool reachedSame = true;
    for (int i : sel)
    {
        const auto& n = e->notes[(size_t) i];
        if (! n.softBefore || ! n.transitionWorks || (n.pinned & prop::transitionIn) == 0 || ! (n.transitionIn < 1.0))
            continue;
        const auto t = speedText (range::reachedTransition (n.transitionIn));
        reachedSame = reachedSame && (reached.isEmpty() || reached == t);
        if (reached.isEmpty())
            reached = t;
    }
    transitionReach.setText (reached.isNotEmpty() ? (reachedSame ? ko (u8"실제로는 약 ") + reached : ko (u8"실제로는 음마다 다름"))
                             : transitions == legato ? juce::String()
                             : transitions == 0 ? ko (u8"전환을 바꿀 수 없는 음") : ko (u8"일부 음만 바꿀 수 있음"),
                             juce::dontSendNotification);
    setHint (transitionReach, reached.isNotEmpty()
                                  ? ko (u8"느린 전환은 두 음의 가운데를 넘어 늘어나지 못해, 실제 빠르기는 고른 값보다 덜 느립니다 (재 본 노래의 중간값: 25 %는 약 41 %, 50 %는 약 59 %)")
                                  : transitionRefusal());
    transitionReach.setVisible (page == 1 && transitionReach.getText().isNotEmpty() && canvas.hasFeature (feature::transition));
    setHint (transitionValue, legato > 0 && transitions == 0 ? transitionRefusal() : transitionHint());
    captionOf (transitionLabel, transitionValue);
    // (the model's reach of each selected note: EditView's, else asked now, on this page only). A note that takes no
    // attack anchor ([1, 1]) or whose range is empty (computed, nothing reachable) does not narrow the others'
    double reachLo = range::attackMin, reachHi = range::attackMax;
    bool anyChangeable = false, anyEmpty = false;
    if (page == 1 && canvas.hasFeature (feature::attack))
        for (int i : sel)
        {
            const auto r = canvas.attackReach (i);
            if (r.first > r.second)
            {
                anyEmpty = true;
                continue;
            }
            if (r.second - r.first <= 0.005)
                continue;
            reachLo = juce::jmax (reachLo, r.first);
            reachHi = juce::jmin (reachHi, r.second);
            anyChangeable = true;
        }
    attackReach.setText (! anyChangeable ? (anyEmpty ? ko (u8"범위 없음") : ko (u8"어택을 바꿀 수 없는 음"))
                         : reachLo <= reachHi + 1.0e-9 ? ko (u8"가능 ") + juce::String (juce::roundToInt (reachLo * 100.0)) + " ~ " + speedText (reachHi)
                                                       : ko (u8"가능한 범위가 음마다 다름"),
                         juce::dontSendNotification);
    attackReach.setVisible (page == 1 && canvas.hasFeature (feature::attack));
    // the ↺ of a row only where some selected note has that property edited
    auto anyPinned = [&] (uint32_t bits)
    {
        for (int i : sel)
            if (e->notes[(size_t) i].pinned & bits)
                return true;
        return false;
    };
    pitchReset.setEnabled (editable && anyPinned (prop::centre));
    timingReset.setEnabled (editable && anyPinned (prop::onsetOut | prop::endOut));
    lengthReset.setEnabled (editable && anyPinned (prop::onsetOut | prop::endOut));
    driftReset.setEnabled (editable && anyPinned (prop::drift));
    vibratoReset.setEnabled (editable && anyPinned (prop::vibrato));
    pitchStrengthReset.setEnabled (editable && anyPinned (prop::pitchStrength));
    timingStrengthReset.setEnabled (editable && anyPinned (prop::timingStrength));
    resetButton.setEnabled (editable && anyPinned (prop::all));
    centDown.setEnabled (editable);
    centUp.setEnabled (editable);
    for (auto* f : { &pitchValue, &centValue, &timingValue, &lengthValue, &driftValue, &vibratoValue, &pitchStrengthValue, &timingStrengthValue })
    {
        f->setEnabled (editable);
        f->setEditable (false, editable, false);
        f->setWantsKeyboardFocus (false);       // (setEditable asks for it) typing opens an editor that takes it itself
    }
    // P2 fields: only where the model takes them (ViewState::features) and they change something; a pin that no longer
    // does can still be taken back
    struct P2 { ValueField* field; IconButton* reset; uint32_t bit, feature; bool extra; };
    for (const auto& x : { P2 { &gainValue, &gainReset, prop::gain, feature::gain, true },
                           P2 { &formantValue, &formantReset, prop::formant, feature::formant, true },
                           P2 { &transitionValue, &transitionReset, prop::transitionIn, feature::transition, transitions > 0 },
                           P2 { &attackValue, &attackReset, prop::attack, feature::attack, page != 1 || anyChangeable },
                           P2 { &detailValue, &detailReset, prop::detail, feature::detail, true } })
    {
        const bool takes = editable && canvas.hasFeature (x.feature), on = takes && x.extra;
        x.field->setEnabled (on);
        x.field->setEditable (false, on, false);
        x.field->setWantsKeyboardFocus (false);
        x.reset->setEnabled (takes && anyPinned (x.bit));
    }
    muteButton.setEnabled (editable && canvas.hasFeature (feature::gain));
    for (auto* b : { &matchButton, &offButton, &linkButton })
        b->setEnabled (editable);
    resized();
    repaint();
}

juce::String NoteInspector::summary() const
{
    const auto* e = canvas.shownEdit();
    const auto sel = canvas.getSelection();
    if (e == nullptr || sel.empty())
        return {};
    juce::String s = (sel.size() == 1 ? ko (u8"1음") : juce::String ((int) sel.size()) + ko (u8"음")) + ": "
                     + pitchValue.getText() + ko (u8" · 박자 ") + timingValue.getText() + ko (u8" · 길이 ") + lengthValue.getText()
                     + ko (u8" · 흔들림 ") + driftValue.getText() + ko (u8" · 비브라토 ") + vibratoValue.getText()
                     + ko (u8" · 강도 ") + pitchStrengthValue.getText() + " / " + timingStrengthValue.getText();
    return s;
}

void NoteInspector::resized()
{
    const int w = getWidth();
    // the dense form (a low column): 20 px rows, 원래 · 자동 on one line where they fit, 26 px buttons
    const int rowH = dense ? kDenseRowH : kInspRowH, buttonH = dense ? 26 : 28;
    int y = 2;
    title.setBounds (6, y, w - 12, kInspRowH);         // (not shown: the panel shows its text)
    emptyLabel.setBounds (6, y, w - 12, kInspRowH);
    const int valueX = 6 + kLabelW, valueW = w - valueX - kResetW - 8;
    auto row = [&] (juce::Label& l, juce::Component& v, juce::Component& r)
    {
        l.setBounds (6, y, kLabelW - 2, rowH);
        v.setBounds (valueX, y + 1, valueW, rowH - 2);
        r.setBounds (valueX + valueW + 4, y + 2, kResetW, rowH - 4);
        y += rowH;
    };
    if (page == 1)
    {
        // 고급 (P2): 볼륨, 포먼트, 전환 속도, 어택, 디테일, [음소거], the reset row
        auto note = [&] (juce::Label& l)            // a dim line under the row before it, where it says something
        {
            if (! l.isVisible())
                return;
            l.setBounds (valueX - 50, y, w - (valueX - 50) - 4, rowH);
            y += rowH;
        };
        row (gainLabel, gainValue, gainReset);
        row (formantLabel, formantValue, formantReset);
        row (transitionLabel, transitionValue, transitionReset);
        note (transitionReach);
        row (attackLabel, attackValue, attackReset);
        note (attackReach);
        row (detailLabel, detailValue, detailReset);
        muteButton.setBounds (valueX, y + 1, 64, rowH - 2);
        y += rowH + (dense ? 2 : 4);
        resetButton.setBounds (6, y, w - 12 - 30, buttonH);
        resetMenuButton.setBounds (w - 6 - 26, y + (buttonH - 26) / 2, 26, 26);
        return;
    }
    row (pitchLabel, pitchValue, pitchReset);
    // 센트 [value] [−] [+]
    centLabel.setBounds (6, y, kLabelW - 2, rowH);
    centValue.setBounds (valueX, y + 1, valueW - kResetW - 2, rowH - 2);
    centDown.setBounds (valueX + valueW - kResetW + 2, y + 2, kResetW, rowH - 4);
    centUp.setBounds (valueX + valueW + 4, y + 2, kResetW, rowH - 4);
    y += rowH;
    if (dense && originalAndAutoOnOneLine (w))
    {
        const auto f = frameFont (kSmallEm);
        const int wo = (int) std::ceil (textWidth (originalLabel.getText(), f)) + 2;
        const int x0 = juce::jmax (6, w - 6 - (wo + 10 + (int) std::ceil (textWidth (autoLabel.getText(), f)) + 2));
        originalLabel.setBounds (x0, y, wo, rowH);
        autoLabel.setBounds (x0 + wo + 10, y, w - 6 - (x0 + wo + 10), rowH);
        y += rowH;
    }
    else
    {
        originalLabel.setBounds (valueX - 40, y, w - (valueX - 40) - 6, rowH);
        y += rowH;
        autoLabel.setBounds (valueX - 40, y, w - (valueX - 40) - 6, rowH);
        y += rowH;
    }
    row (timingLabel, timingValue, timingReset);
    row (lengthLabel, lengthValue, lengthReset);
    row (driftLabel, driftValue, driftReset);
    row (vibratoLabel, vibratoValue, vibratoReset);
    row (pitchStrengthLabel, pitchStrengthValue, pitchStrengthReset);
    row (timingStrengthLabel, timingStrengthValue, timingStrengthReset);
    if (gatedNote.isVisible())
    {
        gatedNote.setBounds (6, y, w - 12, rowH);
        y += rowH;
    }
    if (! dense)
    {
        linkButton.setBounds (valueX, y + 1, 56, rowH - 2);
        y += rowH;
    }
    y += dense ? 2 : 4;
    const int left = dense ? 6 + kLinkW + 4 : 6;    // (the dense form: one row less, 연동 beside the reset button)
    if (dense)
        linkButton.setBounds (6, y, kLinkW, buttonH);
    resetButton.setBounds (left, y, w - 6 - left - 30, buttonH);
    resetMenuButton.setBounds (w - 6 - 26, y + (buttonH - 26) / 2, 26, 26);
    y += buttonH + 2;
    if (presetsSideBySide (w))
    {
        // (as much room around the one text as around the other)
        const auto f = frameFont (kEm, true);
        const int first = (w - 16) / 2 + juce::roundToInt (0.5f * (textWidth (matchButton.getButtonText(), f) - textWidth (offButton.getButtonText(), f)));
        matchButton.setBounds (6, y, first, buttonH);
        offButton.setBounds (6 + first + 4, y, w - 16 - first, buttonH);
    }
    else
    {
        matchButton.setBounds (6, y, w - 12, buttonH);
        offButton.setBounds (6, y + buttonH + 2, w - 12, buttonH);
    }
}

void NoteInspector::paint (juce::Graphics& g)
{
    juce::ignoreUnused (g);
}

void NoteInspector::sendChange (const std::function<void (NoteChange&, const EditNote&)>& fill, uint32_t bits,
                                const juce::String& label, bool preview)
{
    const auto* e = preview ? canvas.externalBase() : canvas.shownEdit();
    if (e == nullptr || ! canvas.canEdit())
        return;
    EditCommand c;
    c.kind = EditCommand::Kind::notes;
    c.label = label;
    limitReason = {};
    numLimited = 0;
    for (int i : targets())
    {
        if (i < 0 || i >= (int) e->notes.size())
            continue;
        const auto& n = e->notes[(size_t) i];
        NoteChange ch;
        ch.index = i;
        ch.t0 = n.t0;
        ch.t1 = n.t1;
        ch.set = bits;
        ch.centre = n.centre;
        ch.driftPct = n.driftPct;
        ch.vibratoPct = n.vibratoPct;
        ch.onsetOut = n.u0;
        ch.endOut = n.u1;
        ch.pitchStrength = n.pitchStrength;
        ch.timingStrength = n.timingStrength;
        fill (ch, n);
        c.changes.push_back (ch);
    }
    if (c.changes.empty())
        return;
    canvas.showNotice (numLimited == 0 ? juce::String()                         // (what was said before is over)
                       : numLimited == (int) c.changes.size() ? limitReason : ko (u8"일부 음 — ") + limitReason);
    if (preview)
        canvas.previewExternal (c);
    else
        canvas.apply (c);
}

void NoteInspector::limited (const juce::String& why)
{
    if (why.isEmpty())
        return;
    if (limitReason.isEmpty())
        limitReason = why;
    ++numLimited;
}

void NoteInspector::prepareOwnRooms()
{
    const auto notes = targets();
    if ((int) notes.size() <= NoteEditorView::kMaxRoomRequests)
        for (int i : notes)
            canvas.prepareRooms ({ i });
}

void NoteInspector::dragValue (int row, float pixels, bool fine)
{
    if (! canvas.canEdit())
        return;
    if (! dragHeld)
    {
        dragHeld = true;
        if (row == rowTiming || row == rowLength)
            prepareOwnRooms();
        canvas.beginExternal();
    }
    else if (canvas.externalBase() == nullptr)
        return;                             // Esc, an undo or another event ended it: the held button moves nothing any more
    const double scale = fine ? (double) ValueField::kFine : 1.0;
    const double steps = (double) juce::roundToInt ((double) pixels * scale);
    const bool linked = link;
    switch (row)
    {
        case rowPitch:
        case rowCents:
            sendChange ([this, steps] (NoteChange& ch, const EditNote& n)
            {
                juce::String why;
                ch.centre = canvas.clampCentre (n, (double) n.centre + n.aheadCents + steps, why);
                limited (why);
            }, prop::centre, ko (u8"음높이"), true);
            break;
        case rowTiming:
            sendChange ([this, steps] (NoteChange& ch, const EditNote& n)
            {
                juce::String why;
                const double dt = canvas.clampMove ({ ch.index }, steps * 0.001, why);
                ch.onsetOut = n.u0 + dt;
                ch.endOut = n.u1 + dt;
                limited (why);
            }, prop::onsetOut | prop::endOut, ko (u8"박자"), true);
            break;
        case rowLength:
            sendChange ([this, steps] (NoteChange& ch, const EditNote& n)
            {
                juce::String why;
                const double autoLen = juce::jmax (1.0e-6, n.autoU1 - n.autoU0);
                ch.endOut = canvas.clampBack (ch.index, n.u1 + steps * 0.01 * autoLen, why);
                limited (why);
            }, prop::onsetOut | prop::endOut, ko (u8"길이"), true);
            break;
        case rowDrift:
        case rowVibrato:
        {
            const bool isDrift = row == rowDrift;
            sendChange ([isDrift, steps] (NoteChange& ch, const EditNote& n)
            {
                const uint32_t bit = isDrift ? prop::drift : prop::vibrato;
                const double start = (n.pinned & bit) ? (isDrift ? n.driftPct : n.vibratoPct) : (isDrift ? n.driftStartPct : n.vibratoStartPct);
                (isDrift ? ch.driftPct : ch.vibratoPct) = juce::jlimit (0.0, (double) kPctMax, start + steps);
            }, isDrift ? prop::drift : prop::vibrato, isDrift ? ko (u8"흔들림") : ko (u8"비브라토"), true);
            break;
        }
        case rowGain:
        case rowFormant:
        {
            const bool isGain = row == rowGain;
            if (! canvas.hasFeature (isGain ? feature::gain : feature::formant))
                break;
            const double px = (double) pixels * scale;
            sendChange ([isGain, px] (NoteChange& ch, const EditNote& n)
            {
                if (isGain)
                    ch.gainDb = juce::jlimit (range::gainMinDb, range::gainMaxDb,
                                              std::round ((((n.pinned & prop::gain) ? n.gainDb : 0.0) + 0.2 * px) * 10.0) / 10.0);
                else
                    ch.formantCents = juce::jlimit (-range::formantMaxCents, range::formantMaxCents,
                                                    (double) juce::roundToInt (((n.pinned & prop::formant) ? n.formantCents : 0.0) + 2.0 * px));
            }, isGain ? prop::gain : prop::formant, isGain ? ko (u8"볼륨") : ko (u8"포먼트"), true);
            break;
        }
        case rowTransition:
        case rowAttack:
        {
            const bool isTransition = row == rowTransition;
            if (! canvas.hasFeature (isTransition ? feature::transition : feature::attack))
                break;
            const double factor = std::pow (2.0, (double) pixels * scale / 80.0);
            sendChange ([this, isTransition, factor] (NoteChange& ch, const EditNote& n)
            {
                if (isTransition && ! (n.softBefore && n.transitionWorks))
                {
                    ch.set = 0;                     // no transition into this note, or none whose speed can be changed
                    return;
                }
                const uint32_t bit = isTransition ? prop::transitionIn : prop::attack;
                const double start = (n.pinned & bit) ? (isTransition ? n.transitionIn : n.attack) : 1.0;
                const double v = std::round (start * factor * 100.0) / 100.0;
                if (isTransition)
                    ch.transitionIn = juce::jlimit (range::transitionMin, range::transitionMax, v);
                else
                {
                    const auto r = canvas.attackReach (ch.index);
                    if (r.second - r.first <= 0.005)
                        ch.set = 0;                 // no attack anchor, or nothing reachable: left as it is
                    else
                        ch.attack = juce::jlimit (r.first, r.second, v);
                }
            }, isTransition ? prop::transitionIn : prop::attack, isTransition ? ko (u8"전환 속도") : ko (u8"어택"), true);
            break;
        }
        case rowDetail:
        {
            if (! canvas.hasFeature (feature::detail))
                break;
            const auto& knobsD = canvas.getContext();
            sendChange ([steps, knobsD] (NoteChange& ch, const EditNote& n)
            {
                const double start = (n.pinned & prop::detail) ? n.detail : knobsD.detailAmount;
                ch.detail = juce::jlimit (0.0, 1.0, start + steps * 0.01);
            }, prop::detail, ko (u8"디테일"), true);
            break;
        }
        case rowPitchStrength:
        case rowTimingStrength:
        {
            const bool pitchRow = row == rowPitchStrength;
            const auto& knobs = canvas.getContext();
            sendChange ([pitchRow, steps, linked, knobs] (NoteChange& ch, const EditNote& n)
            {
                const double ps = (n.pinned & prop::pitchStrength) ? (double) n.pitchStrength : knobs.pitchAmount;
                const double ts = (n.pinned & prop::timingStrength) ? (double) n.timingStrength : knobs.timingAmount;
                const double d = steps * 0.01;
                if (pitchRow || linked)
                    ch.pitchStrength = juce::jlimit (0.0, 1.0, ps + d);
                if (! pitchRow || linked)
                    ch.timingStrength = juce::jlimit (0.0, 1.0, ts + d);
            }, linked ? (prop::pitchStrength | prop::timingStrength) : pitchRow ? prop::pitchStrength : prop::timingStrength,
               pitchRow ? ko (u8"음정 강도") : ko (u8"박자 강도"), true);
            break;
        }
        default:
            break;
    }
}

void NoteInspector::endDrag()
{
    dragHeld = false;
    canvas.endExternal (true);
}

void NoteInspector::typed (int row, const juce::String& rawText)
{
    // a value typed is for the notes its box was opened on, wherever they are in the list by now
    std::vector<int> notes = canvas.getSelection();
    if (const auto openedOn = std::exchange (boxView, nullptr))
    {
        notes = canvas.notesNow (*openedOn, boxNotes);
        if (notes.empty() && ! boxNotes.empty())
        {
            canvas.showNotice (ko (u8"입력하는 동안 그 음이 없어져 아무것도 바꾸지 않았습니다"));
            refresh();
            return;
        }
    }
    const auto text = plainText (rawText).trim();
    const auto* e = canvas.shownEdit();
    if (e == nullptr || notes.empty())
        return;
    const juce::ScopedValueSetter<const std::vector<int>*> scope (typedFor, &notes, nullptr);
    const bool autoWord = text.isEmpty() || text == ko (u8"자동");
    // (how far the values go: +-1200 cents, +-1000 ms, else some hundreds)
    const double most = row == rowPitch || row == rowCents ? kMaxPitchCents : row == rowTiming ? kMaxMoveSeconds * 1000.0 : 0.0;
    double number = 0.0;
    const bool read = typedNumber (text, number, most);
    const auto unread = [this, row]
    {
        canvas.showNotice (row == rowPitch ? ko (u8"음 이름을 읽지 못해 바꾸지 않았습니다 — 예: A4, A4 +20, +1 (반음), -30c")
                                           : ko (u8"숫자를 읽지 못해 바꾸지 않았습니다"));
    };
    if (! autoWord && ! read)
    {
        unread();
        refresh();
        return;
    }
    switch (row)
    {
        case rowPitch:
        {
            if (autoWord)
            {
                resetProps (prop::centre, ko (u8"음높이"));
                break;
            }
            // "A4 +3" / "a#3 -20": absolute; "+2" / "-1": semitones added; "+30c" / "-5¢": cents added
            // (the 센트 field below: cents from the note's name)
            const auto lower = text.toLowerCase();
            const bool cents = lower.endsWithChar ('c') || text.endsWith (ko (u8"¢")) || lower.endsWith ("cent") || text.endsWith (ko (u8"센트"));
            if (text.startsWithChar ('+') || text.startsWithChar ('-'))
            {
                const double add = cents ? number : 100.0 * number;
                sendChange ([this, add] (NoteChange& ch, const EditNote& n)
                {
                    juce::String why;
                    ch.centre = canvas.clampCentre (n, (double) n.centre + n.aheadCents + add, why);
                    limited (why);
                }, prop::centre, ko (u8"음높이"), false);
                break;
            }
            static const char* const letters = "c d ef g a b";
            const char* at = lower[0] > ' ' && lower[0] < 128 ? std::strchr (letters, (int) lower[0]) : nullptr;
            if (at == nullptr)
            {
                unread();
                break;
            }
            int pc = (int) (at - letters);
            int pos = 1;
            if (lower[pos] == '#')
            {
                ++pc;
                ++pos;
            }
            else if (lower[pos] == 'b' && lower.length() > pos + 1 && juce::CharacterFunctions::isDigit (lower[pos + 1]))
            {
                --pc;
                ++pos;
            }
            const auto rest = lower.substring (pos).trim();
            const auto octaveText = (rest.startsWithChar ('-') ? juce::String ("-") : juce::String())
                                    + rest.trimCharactersAtStart ("-").initialSectionContainingOnly ("0123456789");
            if (! octaveText.containsAnyOf ("0123456789"))
            {
                unread();
                break;
            }
            const int octave = octaveText.getIntValue();
            double off = 0.0;
            typedNumber (rest.substring (octaveText.length()), off, most);
            const double centre = 100.0 * (double) ((octave + 1) * 12 + pc) + off;
            sendChange ([this, centre] (NoteChange& ch, const EditNote& n)
            {
                juce::String why;
                ch.centre = canvas.clampCentre (n, centre, why);
                limited (why);
            }, prop::centre, ko (u8"음높이"), false);
            break;
        }
        case rowCents:
        {
            if (autoWord)
            {
                resetProps (prop::centre, ko (u8"음높이"));
                break;
            }
            sendChange ([this, number] (NoteChange& ch, const EditNote& n)
            {
                juce::String why;
                const double now = (double) n.centre + n.aheadCents;
                ch.centre = canvas.clampCentre (n, now - offName (now) + number, why);
                limited (why);
            }, prop::centre, ko (u8"음높이"), false);
            break;
        }
        case rowTiming:
        case rowLength:
        {
            const bool lengthRow = row == rowLength;
            if (autoWord)
            {
                resetTime (lengthRow);
                break;
            }
            prepareOwnRooms();
            sendChange ([this, lengthRow, number] (NoteChange& ch, const EditNote& n)
            {
                juce::String why;
                if (lengthRow)
                    ch.endOut = canvas.clampBack (ch.index, n.u0 + number * 0.01 * (n.autoU1 - n.autoU0), why);
                else
                {
                    const double dt = canvas.clampMove ({ ch.index }, n.autoU0 + number * 0.001 - n.u0, why);
                    ch.onsetOut = n.u0 + dt;
                    ch.endOut = n.u1 + dt;
                }
                limited (why);
            }, prop::onsetOut | prop::endOut, lengthRow ? ko (u8"길이") : ko (u8"박자"), false);
            break;
        }
        case rowDrift:
        case rowVibrato:
        {
            const bool isDrift = row == rowDrift;
            const uint32_t bit = isDrift ? prop::drift : prop::vibrato;
            if (autoWord)
            {
                resetProps (bit, isDrift ? ko (u8"흔들림") : ko (u8"비브라토"));
                break;
            }
            const double v = juce::jlimit (0.0, (double) kPctMax, number);
            sendChange ([isDrift, v] (NoteChange& ch, const EditNote&) { (isDrift ? ch.driftPct : ch.vibratoPct) = v; },
                        bit, isDrift ? ko (u8"흔들림") : ko (u8"비브라토"), false);
            break;
        }
        case rowGain:
        case rowFormant:
        {
            const bool isGain = row == rowGain;
            if (! canvas.hasFeature (isGain ? feature::gain : feature::formant))
                break;
            if (autoWord)
            {
                resetProps (isGain ? prop::gain : prop::formant, isGain ? ko (u8"볼륨") : ko (u8"포먼트"));
                break;
            }
            sendChange ([isGain, number] (NoteChange& ch, const EditNote&)
            {
                if (isGain)
                    ch.gainDb = juce::jlimit (range::gainMinDb, range::gainMaxDb, std::round (number * 10.0) / 10.0);
                else
                    ch.formantCents = juce::jlimit (-range::formantMaxCents, range::formantMaxCents, (double) juce::roundToInt (number));
            }, isGain ? prop::gain : prop::formant, isGain ? ko (u8"볼륨") : ko (u8"포먼트"), false);
            break;
        }
        case rowTransition:
        case rowAttack:
        case rowDetail:
        {
            const uint32_t bit = row == rowTransition ? prop::transitionIn : row == rowAttack ? prop::attack : prop::detail;
            const juce::String label = row == rowTransition ? ko (u8"전환 속도") : row == rowAttack ? ko (u8"어택") : ko (u8"디테일");
            if (! canvas.hasFeature (row == rowTransition ? feature::transition : row == rowAttack ? feature::attack : feature::detail))
                break;
            if (autoWord)
            {
                resetProps (bit, label);
                break;
            }
            sendChange ([this, bit, number] (NoteChange& ch, const EditNote& n)
            {
                if (bit == prop::transitionIn && ! (n.softBefore && n.transitionWorks))
                    ch.set = 0;
                else if (bit == prop::detail)
                    ch.detail = juce::jlimit (0.0, 1.0, number / 100.0);
                else if (bit == prop::transitionIn)
                    ch.transitionIn = juce::jlimit (range::transitionMin, range::transitionMax, number / 100.0);
                else
                {
                    const auto r = canvas.attackReach (ch.index);
                    if (r.second - r.first <= 0.005)
                        ch.set = 0;                 // no attack anchor, or nothing reachable: left as it is
                    else
                        ch.attack = juce::jlimit (r.first, r.second, number / 100.0);
                }
            }, bit, label, false);
            break;
        }
        case rowPitchStrength:
        case rowTimingStrength:
        {
            const bool pitchRow = row == rowPitchStrength;
            if (autoWord)
            {
                resetProps (pitchRow ? prop::pitchStrength : prop::timingStrength, pitchRow ? ko (u8"음정 강도") : ko (u8"박자 강도"));
                break;
            }
            const double v = juce::jlimit (0.0, 1.0, number * 0.01);
            const bool linked = link;
            sendChange ([pitchRow, linked, v] (NoteChange& ch, const EditNote&)
            {
                if (pitchRow || linked)
                    ch.pitchStrength = v;
                if (! pitchRow || linked)
                    ch.timingStrength = v;
            }, linked ? (prop::pitchStrength | prop::timingStrength) : pitchRow ? prop::pitchStrength : prop::timingStrength,
               pitchRow ? ko (u8"음정 강도") : ko (u8"박자 강도"), false);
            break;
        }
        default:
            break;
    }
    refresh();
}

void NoteInspector::resetProps (uint32_t bits, const juce::String& label)
{
    // every property (prop::editable): the note's pinned P2 properties go too (gain, mute, formant ...)
    sendChange ([bits] (NoteChange& ch, const EditNote& n)
    {
        ch.set = 0;
        ch.reset = bits == prop::editable ? (prop::editable | (n.pinned & prop::advanced)) : bits;
    }, 0, label, false);
}

void NoteInspector::resetTime (bool lengthRow)
{
    prepareOwnRooms();
    sendChange ([this, lengthRow] (NoteChange& ch, const EditNote& n)
    {
        const double autoLen = n.autoU1 - n.autoU0, len = n.u1 - n.u0, shift = n.u0 - n.autoU0;
        if (lengthRow ? std::abs (shift) < 0.0005 : std::abs (len - autoLen) < 0.0005)
        {
            ch.set = 0;                             // nothing else is changed: both ends automatic again
            ch.reset = prop::onsetOut | prop::endOut;
            return;
        }
        juce::String why;
        if (lengthRow)
            ch.endOut = canvas.clampBack (ch.index, n.u0 + autoLen, why);
        else
        {
            const double dt = canvas.clampMove ({ ch.index }, -shift, why);
            ch.onsetOut = n.u0 + dt;
            ch.endOut = n.u1 + dt;
        }
        limited (why);
    }, prop::onsetOut | prop::endOut, lengthRow ? ko (u8"길이") : ko (u8"박자"), false);
}

void NoteInspector::setStrengths (double value, const juce::String& label)
{
    sendChange ([value] (NoteChange& ch, const EditNote&)
    {
        ch.pitchStrength = value;
        ch.timingStrength = value;
    }, prop::pitchStrength | prop::timingStrength, label, false);
}

juce::PopupMenu NoteInspector::createResetMenu() const
{
    menuEvent = shownEvent();
    juce::PopupMenu m;
    m.setLookAndFeel (&getLookAndFeel());
    const bool sel = ! targets().empty() && canvas.canEdit();
    m.addSectionHeader (ko (u8"선택한 음에서 되돌리기"));
    m.addItem (1, ko (u8"음높이"), sel);
    m.addItem (2, ko (u8"박자 (위치·길이)"), sel);
    m.addItem (3, ko (u8"흔들림"), sel);
    m.addItem (4, ko (u8"비브라토"), sel);
    m.addItem (5, ko (u8"강도"), sel);
    // P2 (DESIGN_edit 8.4: 볼륨 / 포먼트 ... before 나눔), each where the model takes it
    struct P2 { int id; const char* name; uint32_t feature; };
    for (const auto& x : { P2 { 20, u8"볼륨·음소거", feature::gain }, P2 { 21, u8"포먼트", feature::formant },
                           P2 { 22, u8"전환 속도", feature::transition }, P2 { 23, u8"어택", feature::attack },
                           P2 { 24, u8"디테일", feature::detail }, P2 { 25, u8"시간 손잡이", feature::timeHandles } })
        if (canvas.hasFeature (x.feature))
            m.addItem (x.id, ko (x.name), sel);
    m.addItem (6, ko (u8"나눔·합침"), sel);
    m.addSeparator();
    auto all = [&m, this] (int id, const juce::String& text, const char* key)
    {
        juce::PopupMenu::Item item (text);
        item.itemID = id;
        item.isEnabled = canvas.canEdit();
        item.shortcutKeyDescription = keyNames (key);
        m.addItem (item);
    };
    all (10, ko (u8"이 이벤트의 편집 모두"), "Ctrl+Delete");
    all (11, ko (u8"이 트랙의 편집 모두"), "Ctrl+Shift+Delete");
    return m;
}

void NoteInspector::resetEdits (bool track)
{
    if (canvas.shownEdit() == nullptr || ! canvas.canEdit())
        return;
    EditCommand c;
    c.kind = track ? EditCommand::Kind::resetTrack : EditCommand::Kind::resetEvent;
    c.label = track ? ko (u8"트랙 편집 모두 되돌리기") : ko (u8"이벤트 편집 모두 되돌리기");
    // the selected notes' events, one step per event; with no note selected the event the host shows
    auto runs = track ? std::vector<Run>() : selectedRuns();
    if (runs.empty())
        runs.push_back ({});
    int applied = 0;
    for (const auto& run : runs)
    {
        c.eventId = run.eventId;
        c.t0 = run.t0;
        c.t1 = run.t1;
        const auto answer = canvas.apply (c);
        if (answer == EditAnswer::applied)
            ++applied;
        else if (answer != EditAnswer::unchanged)
            return;                         // (the note view has said why)
    }
    canvas.showNotice (applied == 0 ? (track ? ko (u8"이 트랙에는 지울 손 편집이 없습니다") : ko (u8"이 이벤트에는 지울 손 편집이 없습니다"))
                       : keyNames (track ? ko (u8"이 트랙의 손 편집을 모두 지웠습니다 — Ctrl+Z로 되돌립니다")
                                   : applied > 1 ? ko (u8"이벤트 ") + juce::String (applied) + ko (u8"개의 손 편집을 모두 지웠습니다 — Ctrl+Z로 하나씩 되돌립니다")
                                   : ko (u8"이 이벤트의 손 편집을 모두 지웠습니다 — Ctrl+Z로 되돌립니다")));
}

std::vector<NoteInspector::Run> NoteInspector::selectedRuns() const
{
    std::vector<Run> runs;
    const auto* e = canvas.shownEdit();
    if (e == nullptr)
        return runs;
    for (int i : targets())
    {
        if (i < 0 || i >= (int) e->notes.size())
            continue;
        const auto& n = e->notes[(size_t) i];
        const uint64_t event = eventOf (e->noteEvents, i);
        if (runs.empty() || runs.back().eventId != event)
            runs.push_back ({ event, n.t0, n.t1 });
        runs.back().t1 = n.t1;
    }
    return runs;
}

std::pair<uint64_t, uint64_t> NoteInspector::shownEvent() const
{
    const auto* e = canvas.shownEdit();
    return e != nullptr ? std::make_pair (e->eventId, e->shownEvent) : std::make_pair ((uint64_t) 0, (uint64_t) 0);
}

void NoteInspector::resetMenuChosen (int r)
{
    const auto openedOn = std::exchange (menuEvent, {});
    if (r > 0 && openedOn.first != 0 && openedOn != shownEvent())
    {
        canvas.showNotice (eventChangedText());
        return;
    }
    switch (r)
    {
        case 1: resetProps (prop::centre, ko (u8"음높이 되돌리기")); break;
        case 2: resetProps (prop::onsetOut | prop::endOut, ko (u8"박자 되돌리기")); break;
        case 3: resetProps (prop::drift, ko (u8"흔들림 되돌리기")); break;
        case 4: resetProps (prop::vibrato, ko (u8"비브라토 되돌리기")); break;
        case 5: resetProps (prop::pitchStrength | prop::timingStrength, ko (u8"강도 되돌리기")); break;
        case 10: resetEdits (false); break;
        case 11: resetEdits (true); break;
        case 6:
        {
            // the boundaries within the selection (one step per event)
            EditCommand c;
            c.kind = EditCommand::Kind::resetBoundaries;
            c.label = ko (u8"나눔·합침 되돌리기");
            for (const auto& run : selectedRuns())
            {
                c.eventId = run.eventId;
                c.t0 = run.t0;
                c.t1 = run.t1;
                canvas.apply (c);
            }
            break;
        }
        case 20: resetProps (prop::gain | prop::mute, ko (u8"볼륨 되돌리기")); break;
        case 21: resetProps (prop::formant, ko (u8"포먼트 되돌리기")); break;
        case 22: resetProps (prop::transitionIn, ko (u8"전환 속도 되돌리기")); break;
        case 23: resetProps (prop::attack, ko (u8"어택 되돌리기")); break;
        case 24: resetProps (prop::detail, ko (u8"디테일 되돌리기")); break;
        case 25:
        {
            // every selected note's time handles removed (one step)
            const auto* e = canvas.shownEdit();
            if (e == nullptr || ! canvas.canEdit())
                break;
            EditCommand c;
            c.kind = EditCommand::Kind::timeHandle;
            c.label = ko (u8"시간 손잡이 되돌리기");
            for (int i : targets())
                if (i >= 0 && i < (int) e->notes.size() && ! e->notes[(size_t) i].timeHandles.empty())
                {
                    NoteChange ch;
                    ch.index = i;
                    ch.t0 = e->notes[(size_t) i].t0;
                    ch.t1 = e->notes[(size_t) i].t1;
                    c.changes.push_back (ch);           // (no handles)
                }
            if (! c.changes.empty())
                canvas.apply (c);
            break;
        }
        default:
            break;
    }
}

//==============================================================================
PitchBox::PitchBox (NoteInspector& i) : down (IconButton::Icon::minus), up (IconButton::Icon::plus), inspector (i)
{
    styleText (name, kEm, true, juce::Justification::centredRight);
    cents.setFont (frameFont (kEm, true));
    for (auto* c : std::initializer_list<juce::Component*> { &name, &cents, &down, &up })
        addAndMakeVisible (c);
    cents.onDrag = [this] (float px, bool fine) { inspector.centValue.onDrag (px, fine); };
    cents.onDragEnd = [this] { inspector.centValue.onDragEnd(); };
    cents.onOpened = [this] { inspector.boxOpened (cents); };
    cents.onKeyEnd = [this] { inspector.centValue.onKeyEnd(); };
    cents.onTyped = [this] (const juce::String& s) { inspector.centValue.onTyped (s); };
    down.onClick = [this] { inspector.centDown.onClick(); };
    up.onClick = [this] { inspector.centUp.onClick(); };
    setHint (cents, ko (u8"센트 — 고른 음이 음 이름에서 벗어난 정도 (100센트 = 반음). 위아래로 끌면 1센트씩, 두 번 클릭해 입력: 0, -12, +30"));
    setHint (down, ko (u8"고른 음 1센트 내리기 (Shift+클릭: 10센트) — 키는 Alt+↓ 1센트, Shift+↓ 10센트"));
    setHint (up, ko (u8"고른 음 1센트 올리기 (Shift+클릭: 10센트) — 키는 Alt+↑ 1센트, Shift+↑ 10센트"));
    name.setInterceptsMouseClicks (true, false);
    setHint (name, ko (u8"고른 음의 이름 — 오른쪽 칸은 거기서 벗어난 정도입니다 (100센트 = 반음)"));
    refresh();
}

void PitchBox::refresh()
{
    const auto& p = pal();
    const auto named = inspector.noteNameShown();
    const bool have = inspector.hasSelection();
    name.setText (named.isNotEmpty() ? named : ko (u8"센트"), juce::dontSendNotification);
    name.setColour (juce::Label::textColourId, have ? p.text : p.textDim);
    if (! cents.isBeingEdited())
        cents.setText (have ? inspector.centValue.getText() : juce::String(), juce::dontSendNotification);
    const bool usable = have && inspector.centUp.isEnabled();
    for (juce::Component* c : { (juce::Component*) &cents, (juce::Component*) &down, (juce::Component*) &up })
        c->setEnabled (usable);
    cents.setEditable (false, usable, false);
    cents.setWantsKeyboardFocus (false);        // (setEditable asks for it) typing opens an editor that takes it itself
    for (auto id : { juce::Label::textColourId, juce::Label::textWhenEditingColourId })
        cents.setColour (id, p.text);           // (the field draws it weaker while it is off)
}

void PitchBox::setLarge (bool b)
{
    large = b;
    name.setFont (frameFont (large ? kNoteEm : kEm, true));
    cents.setFont (frameFont (large ? kNoteEm : kEm, true));
    resized();
}

int PitchBox::centsWidth() const { return (int) std::ceil (textWidth (centsText (-50.0), cents.getFont())) + 14; }

int PitchBox::getIdealWidth() const
{
    const auto f = name.getFont();
    return (int) std::ceil (juce::jmax (textWidth ("A#4", f), textWidth ("G#5", f), textWidth (ko (u8"센트"), f))) + 6 + 4 + centsWidth() + 4 + 2 * buttonSize() + 3;
}

void PitchBox::resized()
{
    auto r = getLocalBounds();
    up.setBounds (r.removeFromRight (buttonSize()).reduced (0, 1));
    r.removeFromRight (3);
    down.setBounds (r.removeFromRight (buttonSize()).reduced (0, 1));
    r.removeFromRight (4);
    cents.setBounds (r.removeFromRight (centsWidth()).reduced (0, 2));
    r.removeFromRight (4);
    name.setBounds (r);
}

//==============================================================================
// the track view (F8)

bool TrackViewAdapter::currentSpan (double& u0, double& u1) const
{
    for (size_t i = 0; view != nullptr && i < events.size(); ++i)
        if (events[i]->eventId == currentEvent)
        {
            u0 = view->eventSpans[i].first;
            u1 = view->eventSpans[i].second;
            return true;
        }
    return false;
}

void TrackViewAdapter::setEvents (const std::vector<std::shared_ptr<const EditView>>& evs, uint64_t current)
{
    bool same = view != nullptr && evs.size() == events.size() && current == currentEvent;
    for (size_t i = 0; same && i < evs.size(); ++i)
        same = evs[i] == events[i];
    if (same)
        return;                             // the same states: the same view (a drag and the selection go on)
    events.clear();
    for (const auto& e : evs)
        if (e != nullptr)
            events.push_back (e);
    currentEvent = current;
    notes.clear();
    offsets.clear();
    view = nullptr;
    if (events.empty())
        return;
    auto v = std::make_shared<EditView>();
    const double origin = events.front()->songStart;
    double end = 0.0, step = 0.005;
    bool anyEditable = false;
    for (const auto& e : events)
    {
        end = juce::jmax (end, e->songStart - origin + e->length);
        if (e->curves.step > 0.0)
            step = juce::jmin (step, e->curves.step);
        anyEditable = anyEditable || e->editable();
    }
    v->eventId = kTrackViewId;
    v->shownEvent = current;
    v->songStart = origin;
    v->length = end;
    v->mode = anyEditable ? EditMode::editable : events.front()->mode;
    v->message = events.front()->message;           // (shown with no note in the whole track)
    v->ofReference = events.front()->ofReference;
    v->progress = 1.0f;
    auto& cv = v->curves;
    cv.start = 0.0;
    cv.step = step;
    const auto points = (size_t) std::ceil (end / step) + 1;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    for (auto* a : { &cv.reference, &cv.original, &cv.corrected, &cv.offset })
        a->assign (points, nan);
    cv.confidence.assign (points, 0.0f);
    for (const auto& e : events)
    {
        const double off = e->songStart - origin;
        offsets.push_back ({ e->eventId, off });
        v->eventSpans.push_back ({ off + e->lead, off + e->length });
        v->revision += e->revision;                 // (another one after an edit of any event)
        v->pending = v->pending || e->pending;
        v->areaMissed = v->areaMissed || e->areaMissed;
        if (e->eventId == current)
        {
            v->offBySeconds = e->offBySeconds;      // (the banner is about the shown event)
            v->reachSeconds = e->reachSeconds;
        }
        v->previewSerial = juce::jmax (v->previewSerial, e->previewSerial);
        for (int i = 0; i < (int) e->notes.size(); ++i)
        {
            auto n = e->notes[(size_t) i];
            shiftNote (n, off);
            v->notes.push_back (n);
            v->noteEvents.push_back (e->eventId);
            notes.push_back ({ e->eventId, i, off, e->editable() });
        }
        for (auto g : e->ghosts)
        {
            g.u0 += off;
            g.u1 += off;
            v->ghosts.push_back (g);
        }
        for (int i = 0; i < (int) e->protectedAreas.size(); ++i)
        {
            auto a = e->protectedAreas[(size_t) i];
            a.t0 += off;
            a.t1 += off;
            a.u0 += off;
            a.u1 += off;
            v->protectedAreas.push_back (a);
            v->areaEvents.push_back (e->eventId);
        }
        if (e->eventId == current)
            for (auto o : e->orphans)          // (the shown event's: the banner and [목록] are about it)
            {
                o.t0 += off;
                o.t1 += off;
                v->orphans.push_back (o);
            }
        const auto& ec = e->curves;
        if (ec.step > 0.0)
            for (size_t k = 0; k < ec.size(); ++k)
            {
                const auto km = (int64_t) std::llround ((ec.start + (double) k * ec.step + off) / step);
                if (km < 0 || km >= (int64_t) points)
                    continue;
                auto put = [&] (std::vector<float>& dst, const std::vector<float>& src)
                {
                    if (k < src.size() && std::isfinite (src[k]))
                        dst[(size_t) km] = src[k];
                };
                put (cv.reference, ec.reference);
                put (cv.original, ec.original);
                put (cv.corrected, ec.corrected);
                put (cv.offset, ec.offset);
                if (k < ec.confidence.size())
                    cv.confidence[(size_t) km] = juce::jmax (cv.confidence[(size_t) km], ec.confidence[k]);
            }
        if (e->eventId == current)
        {
            v->scale = e->scale;
            v->songKeys = e->songKeys;
            for (auto& k : v->songKeys)
                k.first += off;
            v->suggestions = e->suggestions;
            v->suggesting = e->suggesting;
            v->eventIndex = e->eventIndex;
            v->eventCount = e->eventCount;
        }
    }
    v->eventStarts = offsets;
    view = v;
}

bool TrackViewAdapter::sourceOf (int note, uint64_t& eventId, int& index) const
{
    if (note < 0 || note >= (int) notes.size())
        return false;
    eventId = notes[(size_t) note].eventId;
    index = notes[(size_t) note].index;
    return true;
}

EditCommand TrackViewAdapter::toModel (const EditCommand& c) const
{
    if (! active || view == nullptr)
        return c;
    using K = EditCommand::Kind;
    EditCommand m = c;
    auto offsetOf = [this] (uint64_t id)
    {
        for (const auto& o : offsets)
            if (o.first == id)
                return o.second;
        return 0.0;
    };
    switch (c.kind)
    {
        case K::notes:
        case K::correctPitch:
        case K::timeHandle:
        case K::split:
        case K::merge:
        case K::separation:
        {
            m.changes.clear();
            uint64_t only = 0;
            bool one = true;
            for (auto ch : c.changes)
            {
                if (ch.index < 0 || ch.index >= (int) notes.size()
                    || std::abs (view->notes[(size_t) ch.index].t0 - ch.t0) > kSameTime)
                    continue;                       // (not that note any more: never another one's edit)
                const auto& src = notes[(size_t) ch.index];
                if (! src.editable)
                    continue;                       // a note of an event that cannot be edited stays as it is
                ch.eventId = src.eventId;
                ch.index = src.index;
                ch.t0 -= src.offset;
                ch.t1 -= src.offset;
                ch.onsetOut -= src.offset;
                ch.endOut -= src.offset;
                for (auto& h : ch.timeHandles)
                {
                    h.first -= src.offset;
                    h.second -= src.offset;
                }
                if (only == 0)
                    only = src.eventId;
                else if (only != src.eventId)
                    one = false;
                m.changes.push_back (ch);
            }
            if (m.changes.empty())
                return {};
            const bool pairKind = c.kind == K::merge || c.kind == K::separation;
            if (pairKind && (! one || m.changes.size() != 2))
                return {};                          // two notes of two events are never merged or separated
            m.eventId = one ? only : 0;
            if (c.kind == K::split || pairKind)
            {
                m.time -= offsetOf (only);
                m.outTime -= offsetOf (only);
            }
            break;
        }
        case K::protect:
        case K::resetBoundaries:            // (of the selected notes: their event is known)
        {
            const uint64_t ev = c.eventId != 0 ? c.eventId : eventAt (*view, 0.5 * (c.u0 + c.u1));
            const double off = offsetOf (ev);
            m.t0 -= off;
            m.t1 -= off;
            m.u0 -= off;
            m.u1 -= off;
            m.eventId = ev;
            break;
        }
        case K::resizeArea:
        case K::unprotect:
        {
            // (its event and its index there: a preview can show fewer areas than there are, one joined with the next)
            const auto of = std::find_if (events.begin(), events.end(), [&c] (const auto& e) { return e->eventId == c.eventId; });
            if (of == events.end() || ! (*of)->editable())
                return {};
            const double off = offsetOf (c.eventId);
            m.t0 -= off;
            m.t1 -= off;
            m.u0 -= off;
            m.u1 -= off;
            break;
        }
        case K::resetEvent:             // the selected notes' event (NoteInspector::selectedRuns), else the shown one
            m.eventId = c.eventId != 0 ? c.eventId : currentEvent;
            break;
        case K::setScale:
        case K::clearOrphans:
            m.eventId = currentEvent;
            break;
        case K::none:
        case K::resetTrack:
            break;
    }
    return m;
}

void TrackViewAdapter::applyEdit (const EditCommand& c)
{
    // (orphans: the banner and its list are the shown event's, so [모두 지우기] clears that event's: toModel)
    const auto m = toModel (c);
    if (m.kind != EditCommand::Kind::none)
        model.applyEdit (m);
    else if (c.kind != EditCommand::Kind::none && onRefused)
        onRefused();                            // nothing of it could go to an event (the editor drops its preview)
}

void TrackViewAdapter::previewEdit (const EditCommand& c)
{
    const auto m = toModel (c);
    if (m.kind != EditCommand::Kind::none || c.kind == EditCommand::Kind::none)
        model.previewEdit (m);
    else
    {
        EditCommand drop;
        drop.serial = c.serial;
        model.previewEdit (drop);               // nothing of it is the model's: its preview goes
    }
}

bool TrackViewAdapter::attackRange (int note, EditNote& out)
{
    if (! active)
        return model.attackRange (note, out);
    if (note < 0 || note >= (int) notes.size() || notes[(size_t) note].eventId != currentEvent)
        return false;                           // the model answers for the event it shows
    return model.attackRange (notes[(size_t) note].index, out);
}

bool TrackViewAdapter::noteRoom (int note, EditNote& out)
{
    if (! active)
        return model.noteRoom (note, out);
    if (note < 0 || note >= (int) notes.size() || notes[(size_t) note].eventId != currentEvent)
        return false;                           // the model answers for the event it shows
    const auto& src = notes[(size_t) note];
    if (! model.noteRoom (src.index, out))
        return false;
    auto sh = [&src] (double& v) { if (std::isfinite (v) && std::abs (v) < 1.0e8) v += src.offset; };
    for (double* v : { &out.onsetMin, &out.onsetFree, &out.onsetMax, &out.endMin, &out.endFree, &out.endMax, &out.frontMin,
                       &out.frontMax, &out.backMin, &out.backMax })
        sh (*v);
    return true;
}

//==============================================================================
// 음정 맞춤 (F4)

namespace
{
    void stylePanelSlider (juce::Slider& s)
    {
        s.setSliderStyle (juce::Slider::LinearHorizontal);
        s.setTextBoxStyle (juce::Slider::NoTextBox, true, 0, 0);
        s.setRange (0.0, 100.0, 1.0);
    }

    void paintPanel (juce::Graphics& g, juce::Rectangle<float> r)
    {
        const auto& p = pal();
        g.setColour (juce::Colours::black.withAlpha (0.12f));
        g.fillRoundedRectangle (r.translated (0.0f, 2.0f), 8.0f);
        g.setColour (p.panel);
        g.fillRoundedRectangle (r.reduced (0.5f), 8.0f);
        g.setColour (p.accent.withAlpha (0.7f));
        g.drawRoundedRectangle (r.reduced (0.5f), 8.0f, 1.2f);
    }
}

namespace
{
    int labelWidth (const juce::Label& l) { return (int) std::ceil (textWidth (l.getText(), l.getFont())) + 8; }
    /** [적용] and [취소]. */
    int answerWidth (const juce::TextButton& b, float em) { return juce::jmax (64, buttonWidth (b.getButtonText(), em) + 8); }

    // the wide, low form of a panel: three rows (with the Simple view's letters they just fit the smallest window's note editor)
    constexpr int kLowMargin = 9;
    int lowRow (float em) { return lineOf (em) + 7; }
    int lowHeight (float em) { return 2 * kLowMargin + 3 * lowRow (em) + 2 * 4; }
    /** A panel's letters: the view's; in the low form the largest up to them with which it fits the room. */
    template <typename Panel>
    void fitLetters (Panel& panel, float& em, bool wide, juce::Rectangle<int> room, const std::function<void()>& setLetters)
    {
        setLetters();
        while (wide && em > kEm && (panel.wideWidth() > room.getWidth() || panel.wideHeight() > room.getHeight()))
        {
            em -= 1.0f;
            setLetters();
        }
    }
}

PitchMacroPanel::PitchMacroPanel (NoteEditorView& c)
    : targetChoice ({ ko (u8"반음"), ko (u8"스케일"), ko (u8"기준 음") }), scopeChoice ({ ko (u8"선택한 음"), ko (u8"모든 음") }),
      canvas (c)
{
    struct L { juce::Label* l; const char* text; bool bold; };
    for (const auto& x : { L { &title, u8"음정 맞춤", true }, L { &centreLabel, u8"음높이 가운데", false },
                           L { &driftLabel, u8"흔들림 줄이기", false }, L { &targetLabel, u8"맞출 곳", false },
                           L { &scopeLabel, u8"범위", false } })
    {
        styleText (*x.l, kEm, x.bold);
        x.l->setText (ko (x.text), juce::dontSendNotification);
    }
    styleText (centreValue, kEm, false, juce::Justification::centredRight);
    styleText (driftValue, kEm, false, juce::Justification::centredRight);
    styleText (countLabel, kEm);
    stylePanelSlider (centreSlider);
    stylePanelSlider (driftSlider);
    centreSlider.setValue (100.0, juce::dontSendNotification);
    driftSlider.setValue (0.0, juce::dontSendNotification);
    centreSlider.onValueChange = [this] { update(); };
    driftSlider.onValueChange = [this] { update(); };
    targetChoice.onChange = [this] (int) { update(); };
    scopeChoice.onChange = [this] (int) { update(); };
    includeEdited.setButtonText (ko (u8"손으로 고친 음도 포함"));
    includeEdited.setClickingTogglesState (true);
    includeEdited.onClick = [this] { update(); };
    applyButton.setButtonText (ko (u8"적용"));
    cancelButton.setButtonText (ko (u8"취소"));
    applyButton.onClick = [this] { close (true); };
    cancelButton.onClick = [this] { close (false); };
    setHint (centreSlider, ko (u8"음높이 가운데 — 각 음의 가운데 음높이를 맞출 곳으로 옮기는 정도 (100 % = 끝까지, 0 % = 그대로)"));
    setHint (driftSlider, ko (u8"흔들림 줄이기 — 음 안의 느린 흔들림을 줄이는 정도 (100 % = 곧게, 0 % = 그대로). 비브라토는 그대로"));
    setHint (targetChoice, ko (u8"맞출 곳 — 가장 가까운 반음 / 고른 스케일의 음 / 겹치는 기준 음 (없으면 반음)"));
    setHint (scopeChoice, ko (u8"범위 — 선택한 음만, 또는 이 이벤트의 모든 음"));
    setHint (includeEdited, ko (u8"손으로 고친 음도 포함 — 끄면 음높이·흔들림을 손으로 바꾼 음은 그대로 둡니다"));
    setHint (applyButton, ko (u8"적용 — 미리 보이는 결과를 한 단계로 적용합니다 (Ctrl+Z로 되돌림)"));
    setHint (cancelButton, ko (u8"취소 — 아무것도 바꾸지 않고 닫습니다"));
    for (auto [caption, control] : std::initializer_list<std::pair<juce::Label*, juce::Component*>> {
             { &centreLabel, &centreSlider }, { &centreValue, &centreSlider }, { &driftLabel, &driftSlider }, { &driftValue, &driftSlider },
             { &targetLabel, &targetChoice }, { &scopeLabel, &scopeChoice } })
        captionOf (*caption, *control);
    for (auto* l : { &title, &countLabel })
        l->setInterceptsMouseClicks (true, false);
    setHint (title, ko (u8"음정 맞춤 — 음들의 음높이 가운데와 흔들림을 한 번에 맞춥니다. 결과가 미리 보이고, [적용]을 눌러야 남습니다"));
    setHint (countLabel, ko (u8"[적용]을 누르면 바뀌는 음의 수"));
    for (auto* comp : std::initializer_list<juce::Component*> { &title, &centreLabel, &centreSlider, &centreValue, &driftLabel,
                                                               &driftSlider, &driftValue, &targetLabel, &targetChoice, &scopeLabel,
                                                               &scopeChoice, &includeEdited, &countLabel, &applyButton, &cancelButton })
        addAndMakeVisible (comp);
    noKeyboardFocus (*this);
    setMouseClickGrabsKeyboardFocus (false);
    setLetters();
    setSize (idealWidth(), idealHeight());
}

void PitchMacroPanel::setLarge (bool b)
{
    large = b;
    em = large ? kToolEm : kEm;
    setLetters();
    if (! isVisible())                          // (a hidden one keeps its own size: its parts always fit their texts)
        setSize (wide ? wideWidth() : idealWidth(), wide ? wideHeight() : idealHeight());
    resized();
}

void PitchMacroPanel::setLetters()
{
    // (the values are larger than the names by as much as in the rest of the Simple view)
    title.setFont (frameFont (em, true));
    for (auto* l : { &centreLabel, &driftLabel, &targetLabel, &scopeLabel })
        l->setFont (frameFont (em, large));
    for (auto* l : { &centreValue, &driftValue })
        l->setFont (frameFont (large ? em * kNoteEm / kToolEm : em, large));
    countLabel.setFont (frameFont (large ? juce::jmin (kMessageEm, em) : em));
    targetChoice.setChoiceEm (em);
    scopeChoice.setChoiceEm (em);
    for (auto* b : { &includeEdited, &applyButton, &cancelButton })
        setTextEm (*b, em);
}

int PitchMacroPanel::idealWidth() const
{
    const int choices = labelColumn() + juce::jmax (targetChoice.getIdealWidth(), scopeChoice.getIdealWidth());
    const int count = (int) std::ceil (textWidth (ko (u8"바뀌는 음이 없습니다"), countLabel.getFont())) + 12 + 2 * answerWidth (applyButton, em) + 6;
    return 28 + juce::jmax (312, juce::jmax (choices, count));
}

int PitchMacroPanel::idealHeight() const { return 20 + rowHeight() + 5 * (rowHeight() + 4) + 4 + rowHeight(); }

int PitchMacroPanel::rowHeight() const { return lineOf (large ? kNoteEm : kEm) + 7; }

int PitchMacroPanel::labelColumn() const
{
    int w = 0;
    for (auto* l : { &centreLabel, &driftLabel, &targetLabel, &scopeLabel })
        w = juce::jmax (w, labelWidth (*l));
    return w + 4;
}

int PitchMacroPanel::valueColumn() const { return (int) std::ceil (textWidth ("100 %", centreValue.getFont())) + 6; }

PitchMacro PitchMacroPanel::getMacro() const
{
    PitchMacro m;
    m.centrePct = centreSlider.getValue();
    m.driftReductionPct = driftSlider.getValue();
    m.target = (PitchMacro::Target) targetChoice.getSelected();
    m.includeEdited = includeEdited.getToggleState();
    m.selectionOnly = scopeChoice.getSelected() == 0;
    m.transition = transition;
    return m;
}

void PitchMacroPanel::setMacro (const PitchMacro& m)
{
    updating = true;
    centreSlider.setValue (juce::jlimit (0.0, 100.0, m.centrePct), juce::dontSendNotification);
    driftSlider.setValue (juce::jlimit (0.0, 100.0, m.driftReductionPct), juce::dontSendNotification);
    transition = m.transition;              // (no control of its own: kept as given)
    targetChoice.setSelected ((int) m.target);
    includeEdited.setToggleState (m.includeEdited, juce::dontSendNotification);
    scopeChoice.setSelected (m.selectionOnly ? 0 : 1);
    updating = false;
    update();
}

void PitchMacroPanel::open()
{
    const bool hasSelection = ! canvas.getSelection().empty();
    scopeChoice.buttons[0]->setEnabled (hasSelection);
    scopeChoice.setSelected (hasSelection ? 0 : 1);
    targetChoice.buttons[1]->setEnabled (canvas.hasScale());
    const auto* e = canvas.shownEdit();
    targetChoice.buttons[2]->setEnabled (e != nullptr && ! e->ghosts.empty());
    if (! targetChoice.buttons[targetChoice.getSelected()]->isEnabled())
        targetChoice.setSelected (0);
    setVisible (true);
    toFront (false);
    update();
}

void PitchMacroPanel::refreshFromModel()
{
    if (isVisible() && canvas.externalChangeCount() != changesSeen)
        update();
}

void PitchMacroPanel::update()
{
    if (updating || ! isVisible())
        return;
    changesSeen = canvas.externalChangeCount();
    const auto m = getMacro();
    centreValue.setText (juce::String (juce::roundToInt (m.centrePct)) + " %", juce::dontSendNotification);
    driftValue.setText (juce::String (juce::roundToInt (m.driftReductionPct)) + " %", juce::dontSendNotification);
    const auto cmd = canvas.pitchMacroCommand (m);
    changed = cmd.kind == EditCommand::Kind::none ? 0 : (int) cmd.changes.size();
    countLabel.setText (changed > 0 ? juce::String (changed) + ko (u8"음이 바뀝니다") : ko (u8"바뀌는 음이 없습니다"),
                        juce::dontSendNotification);
    applyButton.setEnabled (changed > 0);
    canvas.previewExternal (cmd);
    const auto& p = pal();
    for (auto* l : { &title, &centreLabel, &driftLabel, &targetLabel, &scopeLabel, &centreValue, &driftValue })
        l->setColour (juce::Label::textColourId, p.text);
    countLabel.setColour (juce::Label::textColourId, p.textDim);
    for (auto* sl : { &centreSlider, &driftSlider })
    {
        sl->setColour (juce::Slider::trackColourId, p.accent);
        sl->setColour (juce::Slider::backgroundColourId, p.panelLine);
        sl->setColour (juce::Slider::thumbColourId, p.accent);
    }
}

void PitchMacroPanel::close (bool apply)
{
    canvas.endExternal (apply && changed > 0);
    setVisible (false);
    if (onClosed)
        onClosed();
}

void PitchMacroPanel::setWide (bool w, juce::Rectangle<int> room)
{
    wide = w;
    em = large ? kToolEm : kEm;
    fitLetters (*this, em, wide, room, [this] { setLetters(); });
    resized();
}

int PitchMacroPanel::wideHeight() const { return lowHeight (em); }

int PitchMacroPanel::wideWidth() const
{
    // (large letters: the toggle stands in the first row, between the count and the answers)
    const int toggle = buttonWidth (includeEdited.getButtonText(), em);
    const int count = (int) std::ceil (textWidth (ko (u8"바뀌는 음이 없습니다"), countLabel.getFont())) + 8;
    const int head = labelWidth (title) + 8 + count + 8 + 2 * answerWidth (applyButton, em) + 6 + (large ? toggle + 14 : 0);
    const int sliders = 2 * (labelColumn() + 110 + valueColumn()) + 16;
    const int choices = labelWidth (targetLabel) + targetChoice.getIdealWidth() + 16 + labelWidth (scopeLabel)
                        + scopeChoice.getIdealWidth() + (large ? 0 : 16 + toggle);
    return 28 + juce::jmax (head, sliders, choices);
}

void PitchMacroPanel::resized()
{
    auto r = getLocalBounds().reduced (14, wide ? kLowMargin : 10);
    const int labelW = labelColumn(), valueW = valueColumn(), answerW = answerWidth (applyButton, em);
    if (wide)
    {
        // three rows: the title, the count, [적용] [취소] / the two amounts / the target, the scope, the toggle (with large letters it has
        // its place in the first row)
        const int rowH = lowRow (em), toggleW = buttonWidth (includeEdited.getButtonText(), em);
        auto row1 = r.removeFromTop (rowH);
        r.removeFromTop (4);
        auto row2 = r.removeFromTop (rowH);
        r.removeFromTop (4);
        auto row3 = r.removeFromTop (rowH);
        cancelButton.setBounds (row1.removeFromRight (answerW));
        row1.removeFromRight (6);
        applyButton.setBounds (row1.removeFromRight (answerW));
        if (large)
        {
            row1.removeFromRight (14);
            includeEdited.setBounds (row1.removeFromRight (toggleW));
        }
        title.setBounds (row1.removeFromLeft (labelWidth (title) + 8));
        countLabel.setBounds (row1.withTrimmedRight (8));
        const int colW = (row2.getWidth() - 16) / 2;
        auto a = row2.removeFromLeft (colW);
        row2.removeFromLeft (16);
        auto b = row2;
        centreLabel.setBounds (a.removeFromLeft (labelW));
        centreValue.setBounds (a.removeFromRight (valueW));
        centreSlider.setBounds (a.reduced (4, 2));
        driftLabel.setBounds (b.removeFromLeft (labelW));
        driftValue.setBounds (b.removeFromRight (valueW));
        driftSlider.setBounds (b.reduced (4, 2));
        targetLabel.setBounds (row3.removeFromLeft (labelWidth (targetLabel)));
        targetChoice.setBounds (row3.removeFromLeft (juce::jmin (row3.getWidth(), targetChoice.getIdealWidth())));
        row3.removeFromLeft (16);
        scopeLabel.setBounds (row3.removeFromLeft (labelWidth (scopeLabel)));
        scopeChoice.setBounds (row3.removeFromLeft (juce::jmin (row3.getWidth(), scopeChoice.getIdealWidth())));
        row3.removeFromLeft (16);
        if (! large)
            includeEdited.setBounds (row3.removeFromLeft (juce::jmin (row3.getWidth(), toggleW)));
        return;
    }
    const int rowH = rowHeight();
    title.setBounds (r.removeFromTop (rowH));
    auto line = [&r, rowH] { auto l = r.removeFromTop (rowH); r.removeFromTop (4); return l; };
    {
        auto l = line();
        centreLabel.setBounds (l.removeFromLeft (labelW));
        centreValue.setBounds (l.removeFromRight (valueW));
        centreSlider.setBounds (l.reduced (4, 2));
    }
    {
        auto l = line();
        driftLabel.setBounds (l.removeFromLeft (labelW));
        driftValue.setBounds (l.removeFromRight (valueW));
        driftSlider.setBounds (l.reduced (4, 2));
    }
    {
        auto l = line();
        targetLabel.setBounds (l.removeFromLeft (labelW));
        targetChoice.setBounds (l.removeFromLeft (juce::jmin (l.getWidth(), targetChoice.getIdealWidth())));
    }
    {
        auto l = line();
        scopeLabel.setBounds (l.removeFromLeft (labelW));
        scopeChoice.setBounds (l.removeFromLeft (juce::jmin (l.getWidth(), scopeChoice.getIdealWidth())));
    }
    auto l = line();
    includeEdited.setBounds (l.removeFromLeft (buttonWidth (includeEdited.getButtonText(), em)));
    auto bottom = r.removeFromBottom (rowH);
    cancelButton.setBounds (bottom.removeFromRight (answerW));
    bottom.removeFromRight (6);
    applyButton.setBounds (bottom.removeFromRight (answerW));
    countLabel.setBounds (bottom.withTrimmedRight (6));
}

void PitchMacroPanel::paint (juce::Graphics& g)
{
    paintPanel (g, getLocalBounds().toFloat());
}

//==============================================================================
// the key / scale chooser (F5)

ScaleChooser::ScaleChooser (NoteEditorView& c, EditorActions& a) : canvas (c), actions (a)
{
    struct L { juce::Label* l; const char* text; bool bold; };
    for (const auto& x : { L { &title, u8"스케일", true }, L { &keyLabel, u8"으뜸음", false }, L { &typeLabel, u8"종류", false },
                           L { &degreesLabel, u8"음", false } })
    {
        styleText (*x.l, kEm, x.bold);
        x.l->setText (ko (x.text), juce::dontSendNotification);
    }
    styleText (suggestionLabel, kEm);
    for (int k = 0; k < 12; ++k)
    {
        auto* b = keyButtons.add (new mouse::PushButton (keyName (k)));
        b->onClick = [this, k]
        {
            current.key = k;
            if (! current.isSet())
                current.type = EditScale::Type::major;
            refresh();
        };
        addAndMakeVisible (b);
        auto* d = degreeButtons.add (new mouse::PushButton (juce::String (k + 1)));
        d->onClick = [this, k]
        {
            if (k == 0)
                return;                                 // the tonic is always one
            current.customDegrees = (uint16_t) (current.degrees() ^ (1u << k));
            refresh();
        };
        addChildComponent (d);
    }
    for (int i = 0; i < 3; ++i)
    {
        auto* b = suggestionButtons.add (new mouse::PushButton());
        b->onClick = [this, i]
        {
            if (i < (int) seen.size())
            {
                current = seen[(size_t) i].scale;
                refresh();
            }
        };
        setHint (*b, ko (u8"찾은 조 — 숫자는 기준 음들과 이 조가 맞는 정도 (1에 가까울수록 잘 맞음). 누르면 이 조를 고릅니다 (적용을 눌러야 정해짐)"));
        addChildComponent (b);
    }
    typeButton.onClick = [this]
    {
        juce::Component::SafePointer<ScaleChooser> safe (this);
        createTypeMenu().showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&typeButton),
                                        [safe] (int r) { if (safe != nullptr && r > 0) safe->typeMenuChosen (r); });
    };
    suggestButton.setButtonText (ko (u8"기준에서 찾기"));
    suggestButton.onClick = [this]
    {
        actions.suggestScale();
        refreshFromModel();
    };
    noneButton.setButtonText (ko (u8"스케일 없음"));
    noneButton.onClick = [this]
    {
        current = {};
        refresh();
    };
    applyButton.setButtonText (ko (u8"적용"));
    cancelButton.setButtonText (ko (u8"취소"));
    applyButton.onClick = [this] { close (true); };
    cancelButton.onClick = [this] { close (false); };
    setHint (typeButton, ko (u8"종류 — 장조, 단조(자연·화성·가락), 선법, 반음계, 사용자 지정 (음을 직접 고름)"));
    setHint (suggestButton, ko (u8"기준에서 찾기 — 기준 트랙의 음들로 어울리는 조를 세 개까지 찾습니다 (첫째가 골라지고, 다른 것을 눌러 바꿀 수 있음)"));
    setHint (noneButton, ko (u8"스케일 없음 — 음 칸을 반음으로만 보여 주고, 맞춤 '스케일'은 반음처럼 됩니다"));
    setHint (applyButton, ko (u8"적용 — 고른 스케일을 정합니다 (음 칸의 음영, 맞춤 '스케일', 음정 맞춤에 쓰임; Ctrl+Z로 되돌림)"));
    setHint (cancelButton, ko (u8"취소 — 스케일을 바꾸지 않고 닫습니다"));
    const auto keyHint = ko (u8"으뜸음 — 음계가 시작하는 음을 고릅니다 (C = 도)"),
               degreeHint = ko (u8"음 — 사용자 지정 스케일에 넣을 음을 눌러 켜고 끕니다 (첫 음은 으뜸음이라 늘 켜져 있음)");
    for (auto* b : keyButtons)
        setHint (*b, keyHint);
    for (auto* b : degreeButtons)
        setHint (*b, degreeHint);
    captionOf (typeLabel, typeButton);
    captionOf (suggestionLabel, suggestButton);
    for (auto* l : { &title, &keyLabel, &degreesLabel })
        l->setInterceptsMouseClicks (true, false);
    setHint (title, ko (u8"스케일 — 지금 고른 조와 음계. 괄호 안의 센트는 기준 트랙의 조율이 어긋난 정도입니다"));
    setHint (keyLabel, keyHint);
    setHint (degreesLabel, degreeHint);
    for (auto* comp : std::initializer_list<juce::Component*> { &title, &keyLabel, &typeLabel, &typeButton, &suggestButton,
                                                               &suggestionLabel, &noneButton, &applyButton, &cancelButton })
        addAndMakeVisible (comp);
    addChildComponent (degreesLabel);
    noKeyboardFocus (*this);
    setMouseClickGrabsKeyboardFocus (false);
    setLetters();
    setSize (idealWidth(), idealHeight());
}

void ScaleChooser::setLarge (bool b)
{
    large = b;
    em = large ? kToolEm : kEm;
    setLetters();
    if (! isVisible())                          // (as the 음정 맞춤 panel)
        setSize (wide ? wideWidth() : idealWidth(), wide ? wideHeight() : idealHeight());
    resized();
}

void ScaleChooser::setLetters()
{
    title.setFont (frameFont (em, true));
    for (auto* l : { &keyLabel, &typeLabel, &degreesLabel })
        l->setFont (frameFont (em, large));
    suggestionLabel.setFont (frameFont (large ? juce::jmin (kMessageEm, em) : em));
    for (auto* set : { &keyButtons, &degreeButtons, &suggestionButtons })
        for (auto* b : *set)
            setTextEm (*b, em);
    for (auto* b : { &typeButton, &suggestButton, &noneButton, &applyButton, &cancelButton })
        setTextEm (*b, em);
}

int ScaleChooser::rowHeight() const { return lineOf (em) + 7; }
int ScaleChooser::keyWidth() const { return juce::jmax (30, (int) std::ceil (textWidth ("A#", frameFont (em, true))) + (wide ? 9 : 12)); }
int ScaleChooser::labelColumn() const { return juce::jmax (labelWidth (keyLabel), juce::jmax (labelWidth (typeLabel), labelWidth (degreesLabel))) + 6; }

int ScaleChooser::typeWidth() const
{
    int w = 0;
    for (int t = 1; t < EditScale::kNumTypes; ++t)
        w = juce::jmax (w, buttonWidth (scaleTypeName ((EditScale::Type) t), em));
    return w;
}

namespace
{
    juce::String suggestionText (const KeySuggestion& s) { return scaleName (s.scale) + " " + juce::String (s.score, 2); }
}

int ScaleChooser::suggestionWidth() const
{
    int w = 0;
    for (int k = 0; k < 12; ++k)
        for (auto t : { EditScale::Type::major, EditScale::Type::naturalMinor })
        {
            EditScale s;
            s.type = t;
            s.key = k;
            w = juce::jmax (w, buttonWidth (scaleName (s) + " -0.00", em));
        }
    return w;
}

int ScaleChooser::heightWith (bool degreesRow) const
{
    // the title, the keys, the type, (the custom degrees), 기준에서 찾기, the answers
    return 20 + rowHeight() + (degreesRow ? 4 : 3) * (rowHeight() + 4) + 8 + rowHeight();
}

int ScaleChooser::idealHeight() const { return heightWith (current.type == EditScale::Type::custom); }

int ScaleChooser::idealWidth() const
{
    const int keys = labelColumn() + 12 * (keyWidth() + 2) - 2;
    const int suggest = buttonWidth (suggestButton.getButtonText(), em) + 8 + 3 * suggestionWidth() + 2 * 4;
    return 28 + juce::jmax (keys, suggest);
}

juce::PopupMenu ScaleChooser::createTypeMenu() const
{
    juce::PopupMenu m;
    m.setLookAndFeel (&getLookAndFeel());
    for (int t = 1; t < EditScale::kNumTypes; ++t)
        m.addItem (t, scaleTypeName ((EditScale::Type) t), true, (int) current.type == t);
    return m;
}

void ScaleChooser::typeMenuChosen (int t)
{
    if (t <= 0 || t >= EditScale::kNumTypes || ! isVisible())
        return;                                     // (the panel closed while its menu was open)
    const auto before = current.degrees();
    current.type = (EditScale::Type) t;
    if (current.type == EditScale::Type::custom && before != 0)
        current.customDegrees = before;             // a custom scale starts from the one shown
    refresh();
}

void ScaleChooser::setScale (const EditScale& s)
{
    current = s;
    refresh();
}

void ScaleChooser::open()
{
    const auto* e = canvas.shownEdit();
    current = e != nullptr ? e->scale : EditScale();
    seen = e != nullptr ? e->suggestions : std::vector<KeySuggestion>();    // an older answer is offered, not chosen
    setVisible (true);
    toFront (false);
    refresh();
    refreshFromModel();
}

void ScaleChooser::close (bool apply)
{
    canvas.setPreviewScale (nullptr);
    const auto* e = canvas.shownEdit();
    if (apply && e != nullptr && current != e->scale)
    {
        EditCommand c;
        c.kind = EditCommand::Kind::setScale;
        c.scale = current;
        c.label = ko (u8"스케일");
        canvas.apply (c);
    }
    setVisible (false);
    if (onClosed)
        onClosed();
}

void ScaleChooser::refresh()
{
    const auto& p = pal();
    for (int k = 0; k < 12; ++k)
    {
        keyButtons[k]->setToggleState (current.isSet() && current.type != EditScale::Type::chromatic && current.key == k,
                                       juce::dontSendNotification);
        degreeButtons[k]->setToggleState ((current.degrees() >> k) & 1u, juce::dontSendNotification);
        degreeButtons[k]->setButtonText (keyName (current.key + k));
    }
    for (int i = 0; i < suggestionButtons.size(); ++i)
    {
        const bool have = i < (int) seen.size();
        suggestionButtons[i]->setButtonText (have ? suggestionText (seen[(size_t) i]) : juce::String());
        suggestionButtons[i]->setToggleState (have && seen[(size_t) i].scale == current, juce::dontSendNotification);
    }
    updateVisibility();
    const auto* e = canvas.shownEdit();
    const bool song = e != nullptr && ! e->songKeys.empty();        // (without a scale the notes go by the song's keys)
    noneButton.setButtonText (song ? ko (u8"곡의 조대로") : ko (u8"스케일 없음"));
    setHint (noneButton, song ? ko (u8"곡의 조대로 — 음계를 따로 정하지 않고 곡의 조를 따릅니다 (중간에 조가 바뀌면 음 칸도 그 자리에서 바뀜)")
                              : ko (u8"스케일 없음 — 음 칸을 반음으로만 보여 주고, 맞춤 '스케일'은 반음처럼 됩니다"));
    typeButton.setButtonText (current.isSet() ? scaleTypeName (current.type) : song ? ko (u8"곡의 조") : ko (u8"없음"));
    auto name = ko (u8"스케일 — ") + (song && ! current.isSet() ? ko (u8"곡의 조대로") : scaleName (current));
    if (current.isSet() && std::abs (current.tuningCents) >= 0.5)
        name << " (" << centsText (current.tuningCents) << ")";       // the reference's tuning
    title.setText (name, juce::dontSendNotification);
    for (auto* l : { &title, &keyLabel, &typeLabel, &degreesLabel })
        l->setColour (juce::Label::textColourId, p.text);
    suggestionLabel.setColour (juce::Label::textColourId, p.textDim);
    canvas.setPreviewScale (&current);
    resized();
    repaint();
    const bool custom = current.type == EditScale::Type::custom;
    if (custom != customRow)
    {
        customRow = custom;
        if (onLayoutChanged)
            onLayoutChanged();              // (the tall form grows or shrinks by the degrees' row)
    }
}

void ScaleChooser::refreshFromModel()
{
    if (! isVisible())
        return;
    const auto* e = canvas.shownEdit();
    const auto now = e != nullptr ? e->suggestions : std::vector<KeySuggestion>();
    auto same = [] (const std::vector<KeySuggestion>& a, const std::vector<KeySuggestion>& b)
    {
        if (a.size() != b.size())
            return false;
        for (size_t i = 0; i < a.size(); ++i)
            if (a[i].scale != b[i].scale || a[i].score != b[i].score)
                return false;
        return true;
    };
    if (! same (now, seen))
    {
        seen = now;
        if (seen.size() > 3)
            seen.resize (3);
        if (! seen.empty())
            current = seen.front().scale;           // a new answer: its best key chosen
        refresh();
    }
    juce::String text;
    if (e != nullptr && e->suggesting)
        text = ko (u8"기준 음에서 찾는 중…");
    // (the reference's own notes: its key is what is asked for)
    const bool canAsk = e != nullptr && ! e->noReference && (e->ofReference ? ! e->notes.empty() : ! e->ghosts.empty());
    suggestButton.setEnabled (canAsk && ! (e != nullptr && e->suggesting));
    if (! canAsk && text.isEmpty())
        text = ko (u8"기준 음이 없어 찾을 수 없습니다");
    suggestionLabel.setText (text, juce::dontSendNotification);
    updateVisibility();
    resized();
}

void ScaleChooser::setWide (bool w, juce::Rectangle<int> room)
{
    wide = w;
    em = large ? kToolEm : kEm;
    fitLetters (*this, em, wide, room, [this] { setLetters(); });
    updateVisibility();
    resized();
}

int ScaleChooser::wideHeight() const { return lowHeight (em); }

void ScaleChooser::updateVisibility()
{
    const bool custom = current.type == EditScale::Type::custom;
    for (auto* d : degreeButtons)
        d->setVisible (custom);
    degreesLabel.setVisible (custom);
    // the suggestion row (in the wide form it gives its place to the custom degrees): the answers, else the status
    const bool row = ! (wide && custom);
    suggestButton.setVisible (row);
    for (int i = 0; i < suggestionButtons.size(); ++i)
        suggestionButtons[i]->setVisible (row && i < (int) seen.size() && suggestionLabel.getText().isEmpty());
    suggestionLabel.setVisible (row && suggestionLabel.getText().isNotEmpty());
}

int ScaleChooser::wideWidth() const
{
    const int keys = labelWidth (keyLabel) + 12 * (keyWidth() + 2) + 16 + labelWidth (typeLabel) + typeWidth();
    const int head = (int) (260.0f * em / kEm) + 6 + buttonWidth (noneButton.getButtonText(), em) + 2 * (6 + answerWidth (applyButton, em));
    const int suggest = buttonWidth (suggestButton.getButtonText(), em) + 8 + 3 * suggestionWidth() + 2 * 4;
    return 28 + juce::jmax (keys, juce::jmax (head, suggest));
}

void ScaleChooser::resized()
{
    auto r = getLocalBounds().reduced (14, wide ? kLowMargin : 10);
    auto placeSuggestions = [this] (juce::Rectangle<int> l)
    {
        suggestButton.setBounds (l.removeFromLeft (buttonWidth (suggestButton.getButtonText(), em)));
        l.removeFromLeft (8);
        suggestionLabel.setBounds (l.withTrimmedRight (6));
        const int w = suggestionWidth();
        for (int i = 0; i < suggestionButtons.size(); ++i)
        {
            suggestionButtons[i]->setBounds (l.removeFromLeft (juce::jmin (w, l.getWidth())));
            l.removeFromLeft (4);
        }
    };
    const int answerW = answerWidth (applyButton, em), noneW = buttonWidth (noneButton.getButtonText(), em), keyW = keyWidth();
    if (wide)
    {
        // the title, [스케일 없음] [적용] [취소] / the keys, the type / 기준에서 찾기 and its answers, or the custom degrees
        auto row = [&r, rowH = lowRow (em)] { auto l = r.removeFromTop (rowH); r.removeFromTop (4); return l; };
        auto row1 = row(), row2 = row(), row3 = row();
        auto row4 = row3;
        cancelButton.setBounds (row1.removeFromRight (answerW));
        row1.removeFromRight (6);
        applyButton.setBounds (row1.removeFromRight (answerW));
        row1.removeFromRight (6);
        noneButton.setBounds (row1.removeFromRight (noneW));
        title.setBounds (row1.withTrimmedRight (8));
        keyLabel.setBounds (row2.removeFromLeft (labelWidth (keyLabel)));
        for (int k = 0; k < 12; ++k)
        {
            keyButtons[k]->setBounds (row2.removeFromLeft (keyW));
            row2.removeFromLeft (2);
        }
        row2.removeFromLeft (14);
        typeLabel.setBounds (row2.removeFromLeft (labelWidth (typeLabel)));
        typeButton.setBounds (row2.removeFromLeft (juce::jmin (row2.getWidth(), typeWidth())));
        placeSuggestions (row3);
        degreesLabel.setBounds (row4.removeFromLeft (labelWidth (keyLabel)));
        for (int k = 0; k < 12; ++k)
        {
            degreeButtons[k]->setBounds (row4.removeFromLeft (keyW));
            row4.removeFromLeft (2);
        }
        return;
    }
    const int rowH = rowHeight(), labelW = labelColumn();
    title.setBounds (r.removeFromTop (rowH));
    auto line = [&r, rowH] { auto l = r.removeFromTop (rowH); r.removeFromTop (4); return l; };
    {
        auto l = line();
        keyLabel.setBounds (l.removeFromLeft (labelW));
        for (int k = 0; k < 12; ++k)
        {
            keyButtons[k]->setBounds (l.removeFromLeft (keyW));
            l.removeFromLeft (2);
        }
    }
    {
        auto l = line();
        typeLabel.setBounds (l.removeFromLeft (labelW));
        typeButton.setBounds (l.removeFromLeft (typeWidth()));
    }
    if (current.type == EditScale::Type::custom)
    {
        auto l = line();
        degreesLabel.setBounds (l.removeFromLeft (labelW));
        for (int k = 0; k < 12; ++k)
        {
            degreeButtons[k]->setBounds (l.removeFromLeft (keyW));
            l.removeFromLeft (2);
        }
    }
    placeSuggestions (line());
    auto bottom = r.removeFromBottom (rowH);
    noneButton.setBounds (bottom.removeFromLeft (noneW));
    cancelButton.setBounds (bottom.removeFromRight (answerW));
    bottom.removeFromRight (6);
    applyButton.setBounds (bottom.removeFromRight (answerW));
}

void ScaleChooser::paint (juce::Graphics& g)
{
    paintPanel (g, getLocalBounds().toFloat());
}

//==============================================================================
namespace
{
    const char* const kSnapNames[] = { u8"반음", u8"반음·상대", u8"기준 음", u8"센트", u8"스케일" };
    constexpr int kP2Tools[] = { (int) EditTool::gain, (int) EditTool::formant };

    bool isP2Tool (int i) noexcept { return i == (int) EditTool::gain || i == (int) EditTool::formant; }
    uint32_t toolFeature (int i) noexcept
    {
        return i == (int) EditTool::gain ? feature::gain : i == (int) EditTool::formant ? feature::formant : 0u;
    }

    /** The scale button's text: "스케일: A 장조" / "스케일: 곡의 조" / "스케일: 없음" (not to be read as the 맞춤 choice 스케일 beside it). */
    juce::String scaleButtonText (const EditView* e)
    {
        const auto s = e != nullptr ? e->scale : EditScale();
        if (! s.isSet())
            return e != nullptr && ! e->songKeys.empty() ? ko (u8"스케일: 곡의 조") : ko (u8"스케일: 없음");
        if (s.type == EditScale::Type::custom)
            return ko (u8"스케일: ") + keyName (s.key) + " " + scaleTypeName (s.type);
        return ko (u8"스케일: ") + scaleName (s);
    }

    int moreButtonWidth()
    {
        int w = buttonWidth (ko (u8"더 보기"));
        for (int i : kP2Tools)
            w = juce::jmax (w, buttonWidth (toolName ((EditTool) i)));
        return w;
    }

    // the Simple view: the tools on the row and the row's height
    constexpr int kSimpleRowH = 34;
    bool isSimpleTool (int i) noexcept
    {
        return i == (int) EditTool::select || i == (int) EditTool::pitch || i == (int) EditTool::time || i == (int) EditTool::split;
    }
    int simpleMoreWidth()
    {
        int w = buttonWidth (ko (u8"더 보기"), kToolEm);
        for (int i = 0; i < kNumEditTools; ++i)
            if (! isSimpleTool (i))
                w = juce::jmax (w, buttonWidth (toolName ((EditTool) i), kToolEm));
        return w;
    }

    /** The least width of a choice: its buttons share the width by their texts, and every text keeps a little room. */
    int tightWidth (const ChoiceButtons& c)
    {
        const auto f = buttonFont (c);
        float sum = 0.0f, share = 0.0f;
        int shown = 0;
        for (const auto* b : c.buttons)
            if (b->isVisible())
            {
                const float w = textWidth (b->getButtonText(), f);
                sum += w + 20.0f;
                share = juce::jmax (share, (w + 7.0f) / (w + 20.0f));
                ++shown;
            }
        return (int) std::ceil (sum * share) + 4 * juce::jmax (0, shown - 1) + 2;
    }

    /** The event's place in the track ("2/5"): room for as many digits as the track's events need, for two at least. */
    int eventDigits (const EditView* e) { return juce::jmax (2, juce::String (e != nullptr ? e->eventCount : 0).length()); }
    int eventWidth (const juce::Label& l, const EditView* e)
    {
        const auto n = juce::String::repeatedString ("8", eventDigits (e));
        return (int) std::ceil (textWidth (n + "/" + n, l.getFont())) + 8;
    }
    /** The number of events changed so that the row is another one: other digits, or the arrows of the Simple view come or go. */
    bool otherEventRow (const EditView* a, const EditView* b)
    {
        const auto several = [] (const EditView* e) { return e != nullptr && e->eventCount > 1; };
        return several (a) != several (b) || eventDigits (a) != eventDigits (b);
    }
}

bool NoteEditorPanel::isInMenu (int tool) const noexcept { return simple ? ! isSimpleTool (tool) : isP2Tool (tool) && menuTools; }

NoteEditorPanel::NoteEditorPanel (EditorActions& a)
    : trackAdapter (a),
      snapChoice ({ ko (kSnapNames[0]), ko (kSnapNames[1]), ko (kSnapNames[2]), ko (kSnapNames[3]), ko (kSnapNames[4]) }),
      prevButton (IconButton::Icon::previous), nextButton (IconButton::Icon::next),
      zoomOutButton (IconButton::Icon::zoomOut), zoomInButton (IconButton::Icon::zoomIn), fitButton (IconButton::Icon::fit),
      closeButton (IconButton::Icon::close), canvas (trackAdapter), inspectorFold (IconButton::Icon::foldRight),
      inspectorPage ({ ko (u8"기본"), ko (u8"고급") }), inspector (canvas), pitchBox (inspector), macroPanel (canvas),
      scaleChooser (canvas, trackAdapter), actions (a)
{
    for (int i = 0; i < kNumEditTools; ++i)
    {
        auto* b = toolButtons.add (new mouse::PushButton (toolName ((EditTool) i)));
        b->setClickingTogglesState (false);
        b->onClick = [this, i] { canvas.setTool ((EditTool) i); };
        setHint (*b, toolHint ((EditTool) i));
        if (isP2Tool (i))
            addChildComponent (b);          // where the model takes it (ViewState::features) and the row has room
        else
            addAndMakeVisible (b);
    }
    styleText (snapLabel, kEm, true);
    snapLabel.setText (ko (u8"맞춤"), juce::dontSendNotification);
    styleText (eventLabel, kEm, false, juce::Justification::centred);
    styleText (bannerLabel, kEm, true);
    bannerLabel.setInterceptsMouseClicks (true, false);
    originalButton.setButtonText (ko (u8"원래 곡선"));
    originalButton.setClickingTogglesState (true);
    bannerButton.setButtonText (ko (u8"목록"));
    snapMenuButton.setButtonText (ko (u8"반음"));
    toolMoreButton.setButtonText (ko (u8"더 보기"));
    scaleButton.setButtonText (scaleButtonText (nullptr));
    macroButton.setButtonText (ko (u8"음정 맞춤"));
    snapChoice.buttons[(int) SnapMode::scale]->setVisible (false);  // with the scale feature only

    snapChoice.onChange = [this] (int i) { canvas.setSnap ((SnapMode) i); };
    snapMenuButton.onClick = [this]
    {
        juce::PopupMenu m;
        m.setLookAndFeel (&getLookAndFeel());
        const int modes = canvas.hasFeature (feature::scale) ? kNumSnapModes : kNumSnapModes - 1;
        for (int i = 0; i < modes; ++i)
            m.addItem (i + 1, ko (kSnapNames[i]), true, (int) canvas.getSnap() == i);
        juce::Component::SafePointer<NoteEditorPanel> safe (this);
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&snapMenuButton),
                         [safe] (int r) { if (safe != nullptr && r > 0) safe->canvas.setSnap ((SnapMode) (r - 1)); });
    };
    toolMoreButton.onClick = [this]
    {
        juce::Component::SafePointer<NoteEditorPanel> safe (this);
        createToolMenu().showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&toolMoreButton),
                                        [safe] (int r) { if (safe != nullptr && r > 0) safe->toolMenuChosen (r); });
    };
    scaleButton.onClick = [this] { openScaleChooser(); };
    macroButton.onClick = [this] { openPitchMacro(); };
    trackViewButton.setButtonText (ko (u8"트랙 보기"));
    trackViewButton.onClick = [this] { setTrackView (! isTrackView()); };
    inspectorPage.onChange = [this] (int i)
    {
        inspector.setPage (i);
        refreshInspectorTitle();
        fitInspector();
    };
    prevButton.onClick = [this] { actions.stepEvent (-1); };
    nextButton.onClick = [this] { actions.stepEvent (1); };
    zoomInButton.onClick = [this] { canvas.zoomTime (1.5, canvas.zoomAnchor()); };
    zoomOutButton.onClick = [this] { canvas.zoomTime (1.0 / 1.5, canvas.zoomAnchor()); };
    fitButton.onClick = [this] { canvas.fitEvent(); };
    originalButton.onClick = [this] { canvas.setShowOriginal (originalButton.getToggleState()); };
    closeButton.onClick = [this] { if (onClose) onClose(); };
    inspectorFold.onClick = [this] { setInspectorShown (! inspectorShown); };
    bannerButton.onClick = [this]
    {
        juce::Component::SafePointer<NoteEditorPanel> safe (this);
        createOrphanMenu().showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&bannerButton),
                                          [safe] (int r) { if (safe != nullptr) safe->orphanMenuChosen (r); });
    };

    canvas.onToolChanged = [this] { refreshToolbar(); };
    canvas.onSnapChanged = [this] { refreshToolbar(); };
    canvas.onViewChanged = [this] { refreshToolbar(); };
    canvas.onSelectionChanged = [this]
    {
        inspector.refresh();
        refreshInspectorTitle();
        fitInspector();
    };
    // during a drag the inspector shows the dragged values (the preview), not those before the drag
    canvas.onFeedbackChanged = [this]
    {
        if (canvas.isDragging())
            inspector.refresh();
    };
    canvas.summary = [this] { return isInspectorShown() ? juce::String() : inspector.summary(); };
    canvas.onModalEscape = [this] { closeOverlays(); };
    canvas.onResetEdits = [this] (bool track) { inspector.resetEdits (track); };
    inspector.onRefreshed = [this]
    {
        pitchBox.refresh();
        if (simple)
            pitchBox.setVisible (pitchBoxFits && inspector.hasSelection());
    };
    trackAdapter.onRefused = [this] { canvas.commitAnswered (EditAnswer::refused); };

    // the panels over the editor (modal: the shade under them takes every other click)
    addChildComponent (shade);
    for (auto* o : std::initializer_list<juce::Component*> { &macroPanel, &scaleChooser })
    {
        o->getProperties().set ("overlay", true);
        addChildComponent (o);
    }
    macroPanel.onClosed = [this]
    {
        shade.setVisible (false);
        canvas.setModal (false);
        refreshToolbar();
    };
    scaleChooser.onClosed = macroPanel.onClosed;
    scaleChooser.onLayoutChanged = [this] { placeOverlays(); };

    const auto snapHint = ko (u8"맞춤 — 음높이를 끌 때 맞출 곳: 반음 / 반음 단위로 옮기며 센트 유지 / 기준 음 / 1센트 단위 (Alt를 누르고 끌어도 1센트 단위, Shift: 천천히)");
    setHint (snapChoice, snapHint);
    setHint (snapMenuButton, snapHint);
    setHint (snapLabel, snapHint);
    setHint (*snapChoice.buttons[(int) SnapMode::scale], ko (u8"스케일 — 고른 스케일, 고르지 않았으면 곡의 조에서 가장 가까운 음에 맞춥니다 (조를 모르면 반음)"));
    snapLabel.setInterceptsMouseClicks (true, false);
    setHint (prevButton, ko (u8"이전 이벤트 — 이 트랙의 앞 이벤트를 편집합니다"));
    setHint (nextButton, ko (u8"다음 이벤트 — 이 트랙의 다음 이벤트를 편집합니다"));
    setHint (eventLabel, ko (u8"이 트랙에서 몇 번째 이벤트인지 — Studio One에서 이벤트를 고르면 그 이벤트가 열립니다"));
    eventLabel.setInterceptsMouseClicks (true, false);
    setHint (zoomInButton, ko (u8"시간 확대 (Ctrl+휠) — Z: 선택한 음에 맞춰 확대"));
    setHint (zoomOutButton, ko (u8"시간 축소 (Ctrl+휠) — H: 이벤트 전체 보기"));
    setHint (fitButton, ko (u8"전체 보기 (H) — 이벤트 전체가 보이게 맞춥니다"));
    setHint (originalButton, ko (u8"원래 곡선 (O) — 녹음된 그대로의 음높이를 회색으로 함께 보여 줍니다"));
    setHint (closeButton, ko (u8"음 편집 닫기 — 트랙 목록과 곡선 보기로 돌아갑니다 (위의 [음 편집]으로 다시 열기)"));
    setHint (bannerButton, ko (u8"목록 — 다시 붙이지 못한 편집을 보고 지웁니다"));
    setHint (toolMoreButton, ko (u8"더 보기 — 자리가 모자라 줄에 넣지 못한 도구와 기능 (볼륨·포먼트 도구, 스케일, 음정 맞춤, 트랙 보기)"));
    setHint (scaleButton, ko (u8"스케일 — 조와 음계를 고릅니다: 음계 밖의 음 칸이 어둡게 보이고, 맞춤 '스케일'과 음정 맞춤이 이 음들에 맞춥니다"));
    setHint (trackViewButton, ko (u8"트랙 보기 — 이 트랙의 이벤트를 곡의 시간 위에 모두 보여 줍니다 (끄면 고른 이벤트만). 어느 쪽에서도 편집할 수 있습니다"));
    setHint (macroButton, ko (u8"음정 맞춤 — 선택한 음(없으면 모든 음)의 음높이 가운데와 흔들림을 한 번에 맞춥니다 (미리 보고 적용)"));
    setHint (inspectorPage, ko (u8"속성 — 기본: 음높이·박자·흔들림·비브라토·강도 / 고급: 볼륨·포먼트·전환 속도·어택·디테일"));
    styleText (inspectorTitle, kEm, true);
    inspectorTitle.setInterceptsMouseClicks (true, false);
    setHint (inspectorTitle, ko (u8"고른 음의 수 — 속성의 값을 바꾸면 고른 음이 모두 바뀝니다 (Ctrl+A: 모든 음 고르기)"));

    for (auto* c : std::initializer_list<juce::Component*> {
             &snapLabel, &snapChoice, &prevButton, &eventLabel, &nextButton, &zoomOutButton, &zoomInButton, &fitButton,
             &originalButton, &closeButton, &canvas, &inspectorFold, &inspectorView, &inspectorTitle })
        addAndMakeVisible (c);
    for (auto* c : std::initializer_list<juce::Component*> { &bannerLabel, &bannerButton, &snapMenuButton, &toolMoreButton,
                                                             &scaleButton, &trackViewButton, &macroButton, &inspectorPage,
                                                             &pitchBox })
        addChildComponent (c);
    setLetters();
    // (hidden choices laid out at their own width all the same: their buttons always fit their text)
    inspectorPage.setSize (inspectorPage.getIdealWidth(), 26);
    pitchBox.setSize (pitchBox.getIdealWidth(), 26);
    inspectorView.setViewedComponent (&inspector, false);
    inspectorView.setScrollBarsShown (true, false);
    inspectorView.setScrollBarThickness (8);
    // the keyboard focus (DESIGN_edit 8.5): only the note view takes it; clicks on the toolbar, the banner or the
    // inspector leave it where it is (the parts are set again by the main view, which owns this panel)
    noKeyboardFocus (*this);
    setMouseClickGrabsKeyboardFocus (false);
    inspector.setMouseClickGrabsKeyboardFocus (false);
    originalButton.setToggleState (true, juce::dontSendNotification);
    setSize (680, 330);
    refreshToolbar();
}

NoteEditorPanel::~NoteEditorPanel() = default;

ModalShade::ModalShade()
{
    setInterceptsMouseClicks (true, false);
    getProperties().set ("overlay", true);
}

void ModalShade::paint (juce::Graphics& g)
{
    g.excludeClipRegion (clear);
    g.fillAll (pal().bg.withAlpha (0.45f));
}

void NoteEditorPanel::setState (const ViewState& s)
{
    const uint32_t featuresBefore = state.features;
    const bool otherRow = otherEventRow (state.edit.get(), s.edit.get());
    state = s;
    hasState = true;
    if (trackAdapter.isActive() && (s.features & feature::trackView) == 0)
    {
        trackAdapter.setActive (false);         // the model no longer offers it
        actions.setTrackView (false);
    }
    const bool bannerBefore = bannerLabel.isVisible(), listBefore = bannerButton.isVisible();
    const auto scaleTextBefore = scaleButton.getButtonText();
    showEdit();
    // a P2 tool or snap the model stopped offering
    if (isP2Tool ((int) canvas.getTool()) && ! canvas.hasFeature (toolFeature ((int) canvas.getTool())))
        canvas.setTool (EditTool::select);
    if (canvas.getSnap() == SnapMode::scale && ! canvas.hasFeature (feature::scale))
        canvas.setSnap (SnapMode::semitone);
    snapChoice.buttons[(int) SnapMode::scale]->setVisible (canvas.hasFeature (feature::scale));
    refreshToolbar();
    refreshBanner();
    inspector.refresh();
    refreshInspectorTitle();
    scaleChooser.refreshFromModel();
    if (bannerBefore != bannerLabel.isVisible() || listBefore != bannerButton.isVisible() || featuresBefore != s.features
        || scaleTextBefore != scaleButton.getButtonText() || otherRow)
        resized();
    else
        fitInspector();
}

void NoteEditorPanel::showEdit()
{
    NoteEditorView::Context ctx;
    ctx.noteColour = pal().accent;
    if (state.selectedTrack >= 0 && state.selectedTrack < (int) state.tracks.size() && state.tracks[(size_t) state.selectedTrack].hasColour)
        ctx.noteColour = state.tracks[(size_t) state.selectedTrack].colour;
    ctx.link = state.params.link;
    ctx.pitchAmount = state.params.pitchAmount;
    ctx.timingAmount = state.params.timingAmount;
    ctx.detailAmount = state.params.detail;
    ctx.features = state.features;
    ctx.canSeek = state.canSeek;
    const auto before = canvas.getEditPtr();
    std::shared_ptr<const EditView> shown = state.edit;
    const uint64_t currentBefore = trackAdapter.merged() != nullptr ? trackAdapter.current() : 0;
    if (trackAdapter.isActive())
    {
        // the track view: every event of the track merged (the event's own view until the model sends them)
        trackAdapter.setEvents (state.trackEdits, state.edit != nullptr ? state.edit->eventId : 0);
        if (trackAdapter.merged() != nullptr)
            shown = trackAdapter.merged();
    }
    canvas.setEdit (shown, ctx);
    // another event of the track was chosen (in the host, a new window): the track view goes there
    if (double u0 = 0.0, u1 = 0.0; trackAdapter.isActive() && shown != nullptr && shown == trackAdapter.merged()
                                   && trackAdapter.current() != currentBefore && trackAdapter.currentSpan (u0, u1))
        canvas.reveal (u0, u1);
    // the panels over the view belong to the event they were opened on
    if (shown == nullptr || before == nullptr || shown->eventId != before->eventId || shown->shownEvent != before->shownEvent)
        closeOverlays();
    macroPanel.refreshFromModel();
}

bool NoteEditorPanel::hasInspectorPages() const noexcept
{
    return canvas.hasFeature (feature::gain | feature::formant | feature::transition | feature::attack | feature::detail);
}

void NoteEditorPanel::fitInspector()
{
    if (! inspectorView.isVisible())
        return;
    const int w = inspectorView.getWidth(), h = inspectorView.getHeight();
    // the normal form where it fits the column, else the dense one; it scrolls only when even that is too tall
    const bool dense = inspector.idealHeight (w, false) > h;
    inspector.setDense (dense);
    const int needScroll = inspector.idealHeight (w, dense) > h ? 10 : 0;
    inspector.setSize (w - needScroll, inspector.idealHeight (w - needScroll, dense));
}

void NoteEditorPanel::setCompact (bool c)
{
    if (c == compact)
        return;
    compact = c;
    resized();
}

void NoteEditorPanel::setSimple (bool b)
{
    if (b == simple)
        return;
    simple = b;
    setLetters();
    setHint (toolMoreButton, simple ? ko (u8"더 보기 — 다른 도구(흔들림, 비브라토, 보호, 볼륨, 포먼트)와 맞춤, 스케일, 음정 맞춤, 트랙 보기, 원래 곡선")
                                    : ko (u8"더 보기 — 자리가 모자라 줄에 넣지 못한 도구와 기능 (볼륨·포먼트 도구, 스케일, 음정 맞춤, 트랙 보기)"));
    resized();
}

void NoteEditorPanel::setLetters()
{
    for (auto* t : toolButtons)
        setTextEm (*t, simple ? kToolEm : kEm);
    for (auto* t : { &toolMoreButton, &bannerButton })
        setTextEm (*t, simple ? kToolEm : kEm);
    for (auto* t : { &snapMenuButton, &scaleButton, &trackViewButton, &macroButton, &originalButton })
        setTextEm (*t, kEm);                                            // (in the Full view only)
    snapChoice.setChoiceEm (kEm);
    inspectorPage.setChoiceEm (kEm);
    eventLabel.setFont (frameFont (simple ? kToolEm : kEm));
    bannerLabel.setFont (frameFont (simple ? kMessageEm : kEm, true));
    pitchBox.setLarge (simple);
    canvas.setLarge (simple);
    macroPanel.setLarge (simple);
    scaleChooser.setLarge (simple);
}

void NoteEditorPanel::setInspectorShown (bool b)
{
    inspectorShown = b;
    resized();
    canvas.changedFromOutside();
}

void NoteEditorPanel::store (WindowState& w) const
{
    w.trackView = isTrackView();
    w.tool = (int) canvas.getTool();
    w.snap = (int) canvas.getSnap();
    w.showOriginal = canvas.isShowingOriginal();
    w.inspectorShown = inspectorShown;
    w.inspectorPage = inspector.getPage();
    w.inspectorLink = inspector.getOwnLink();
    w.places = canvas.getPlaces();
}

void NoteEditorPanel::restore (const WindowState& w)
{
    trackAdapter.setActive (w.trackView);
    canvas.setTool ((EditTool) juce::jlimit (0, kNumEditTools - 1, w.tool));
    canvas.setSnap ((SnapMode) juce::jlimit (0, kNumSnapModes - 1, w.snap));
    canvas.setShowOriginal (w.showOriginal);
    inspectorShown = w.inspectorShown;
    inspector.setPage (w.inspectorPage);
    inspectorPage.setSelected (inspector.getPage());
    inspector.setOwnLink (w.inspectorLink);
    canvas.setPlaces (w.places);
    refreshToolbar();
    resized();
}

void NoteEditorPanel::setTrackView (bool on)
{
    on = on && canvas.hasFeature (feature::trackView);
    if (on == trackAdapter.isActive())
        return;
    closeOverlays();
    if (canvas.isDragging())
        canvas.cancelGesture();
    trackAdapter.setActive (on);
    actions.setTrackView (on);
    showEdit();
    refreshToolbar();
    inspector.refresh();
    refreshInspectorTitle();
    fitInspector();
}

void NoteEditorPanel::openPitchMacro()
{
    if (! canvas.canEdit() || ! canvas.hasFeature (feature::correctPitch))
        return;
    closeOverlays();
    canvas.setModal (true);
    shade.setVisible (true);
    shade.toFront (false);
    macroPanel.open();
    macroPanel.toFront (false);
    placeOverlays();
    refreshToolbar();
}

void NoteEditorPanel::openScaleChooser()
{
    if (! canvas.canEdit() || ! canvas.hasFeature (feature::scale))
        return;
    closeOverlays();
    canvas.setModal (true);
    shade.setVisible (true);
    shade.toFront (false);
    scaleChooser.open();
    scaleChooser.toFront (false);
    placeOverlays();
    refreshToolbar();
}

void NoteEditorPanel::closeOverlays()
{
    if (macroPanel.isVisible())
        macroPanel.close (false);
    if (scaleChooser.isVisible())
        scaleChooser.close (false);
}

void NoteEditorPanel::placeOverlays()
{
    // over the top of the note view, centred on its lanes, where the view is high enough; else in the wide, low form
    // over the toolbar and the view (the compact layout). Never squeezed (a hidden one keeps its own size: its parts
    // always fit their texts)
    shade.setBounds (getLocalBounds());
    shade.clear = canvas.getBounds();
    const auto over = canvas.getBounds().reduced (6, 4), all = getLocalBounds().reduced (6, 4);
    const int cx = canvas.getX() + juce::roundToInt (canvas.plotArea().getCentreX());
    auto place = [&] (juce::Component& o, bool tall, int w, int h)
    {
        const auto area = tall ? over : all;
        const int x = juce::jlimit (area.getX(), juce::jmax (area.getX(), area.getRight() - w), cx - w / 2);
        o.setBounds (x, area.getY(), w, h);
    };
    if (macroPanel.isVisible())
    {
        macroPanel.setWide (false);
        const bool tall = over.getHeight() >= macroPanel.idealHeight() && over.getWidth() >= macroPanel.idealWidth();
        if (! tall)
            macroPanel.setWide (true, all);
        place (macroPanel, tall, tall ? macroPanel.idealWidth() : macroPanel.wideWidth(), tall ? macroPanel.idealHeight() : macroPanel.wideHeight());
    }
    if (scaleChooser.isVisible())
    {
        scaleChooser.setWide (false);
        const bool tall = over.getHeight() >= scaleChooser.heightWith (true) && over.getWidth() >= scaleChooser.idealWidth();
        if (! tall)
            scaleChooser.setWide (true, all);
        place (scaleChooser, tall, tall ? scaleChooser.idealWidth() : scaleChooser.wideWidth(),
               tall ? scaleChooser.idealHeight() : scaleChooser.wideHeight());
    }
}

juce::PopupMenu NoteEditorPanel::createToolMenu() const
{
    juce::PopupMenu m;
    m.setLookAndFeel (&getLookAndFeel());
    const bool editable = canvas.canEdit();
    if (simple)
    {
        for (int i = 0; i < kNumEditTools; ++i)
            if (! isSimpleTool (i) && (! isP2Tool (i) || canvas.hasFeature (toolFeature (i))))
                m.addItem (kMenuToolBase + i, toolName ((EditTool) i), editable, (int) canvas.getTool() == i);
        m.addSeparator();
        juce::PopupMenu snaps;
        snaps.setLookAndFeel (&getLookAndFeel());
        for (int i = 0; i < (canvas.hasFeature (feature::scale) ? kNumSnapModes : kNumSnapModes - 1); ++i)
            snaps.addItem (kMenuSnapBase + i, ko (kSnapNames[i]), true, (int) canvas.getSnap() == i);
        m.addSubMenu (ko (u8"맞춤: ") + ko (kSnapNames[(int) canvas.getSnap()]), snaps);
        m.addItem (kMenuOriginal, ko (u8"원래 곡선"), true, canvas.isShowingOriginal());
        m.addItem (kMenuFit, ko (u8"이벤트 전체 보기"));
    }
    else if (menuTools)
        for (int i : kP2Tools)
            if (canvas.hasFeature (toolFeature (i)))
                m.addItem (kMenuToolBase + i, toolName ((EditTool) i) + (i == (int) EditTool::gain ? " (G)" : " (F)"), editable,
                           (int) canvas.getTool() == i);
    if (menuScale || menuMacro || menuTrack)
    {
        if (m.getNumItems() > 0)
            m.addSeparator();
        const auto* e = canvas.getEditPtr().get();
        if (menuScale)
            m.addItem (kMenuScale, scaleButtonText (e) + ko (u8"…"), editable);
        if (menuMacro)
            m.addItem (kMenuMacro, ko (u8"음정 맞춤…"), editable);
        if (menuTrack)
            m.addItem (kMenuTrackView, ko (u8"트랙 보기"), true, isTrackView());
    }
    return m;
}

void NoteEditorPanel::toolMenuChosen (int r)
{
    if (r >= kMenuToolBase && r < kMenuToolBase + kNumEditTools)
        canvas.setTool ((EditTool) (r - kMenuToolBase));
    else if (r >= kMenuSnapBase && r < kMenuSnapBase + kNumSnapModes)
        canvas.setSnap ((SnapMode) (r - kMenuSnapBase));
    else if (r == kMenuOriginal)
        canvas.setShowOriginal (! canvas.isShowingOriginal());
    else if (r == kMenuFit)
        canvas.fitEvent();
    else if (r == kMenuScale)
        openScaleChooser();
    else if (r == kMenuMacro)
        openPitchMacro();
    else if (r == kMenuTrackView)
        setTrackView (! isTrackView());
}

void NoteEditorPanel::refreshInspectorTitle()
{
    auto text = inspector.title.getText();
    if (inspectorPage.isVisible())
    {
        // beside the page switch: the count only
        const auto n = canvas.getSelection().size();
        text = n == 0 ? juce::String() : juce::String ((int) n) + ko (u8"음");
    }
    inspectorTitle.setText (text, juce::dontSendNotification);
    inspectorTitle.setColour (juce::Label::textColourId, pal().text);
}

void NoteEditorPanel::refreshToolbar()
{
    const auto& p = pal();
    const bool editable = canvas.canEdit();
    const int tool = (int) canvas.getTool();
    for (int i = 0; i < toolButtons.size(); ++i)
    {
        toolButtons[i]->setToggleState (tool == i, juce::dontSendNotification);
        // without an editable event only selecting makes sense
        toolButtons[i]->setEnabled (editable || i == (int) EditTool::select);
    }
    // a tool that lives in the 더 보기 menu: the button names it while it is the tool
    const bool menuTool = isInMenu (tool);
    toolMoreButton.setButtonText (menuTool ? toolName ((EditTool) tool) : ko (u8"더 보기"));
    toolMoreButton.setToggleState (menuTool, juce::dontSendNotification);
    snapChoice.setSelected ((int) canvas.getSnap());
    snapMenuButton.setButtonText (ko (kSnapNames[(int) canvas.getSnap()]));
    const auto* own = canvas.getEditPtr().get();
    scaleButton.setButtonText (scaleButtonText (own));
    scaleButton.setEnabled (editable);
    scaleButton.setToggleState (scaleChooser.isVisible(), juce::dontSendNotification);
    macroButton.setEnabled (editable);
    macroButton.setToggleState (macroPanel.isVisible(), juce::dontSendNotification);
    trackViewButton.setToggleState (isTrackView(), juce::dontSendNotification);
    const auto* e = state.edit.get();
    const int count = e != nullptr ? e->eventCount : 0, index = e != nullptr ? e->eventIndex : 0;
    eventLabel.setText (count > 0 ? juce::String (index + 1) + "/" + juce::String (count) : ko (u8"—"), juce::dontSendNotification);
    prevButton.setEnabled (count > 0 && index > 0);
    nextButton.setEnabled (count > 0 && index + 1 < count);
    originalButton.setToggleState (canvas.isShowingOriginal(), juce::dontSendNotification);
    for (auto* l : { &snapLabel, &eventLabel })
        l->setColour (juce::Label::textColourId, p.text);
    inspectorFold.icon = inspectorShown ? IconButton::Icon::foldRight : IconButton::Icon::foldLeft;
    setHint (inspectorFold, inspectorShown ? ko (u8"속성 숨기기 — 음 편집 칸을 넓힙니다") : ko (u8"속성 보이기 — 선택한 음의 값과 강도를 보여 줍니다"));
    inspectorFold.repaint();
}

void NoteEditorPanel::refreshBanner()
{
    const auto* e = state.edit.get();
    const auto text = e != nullptr ? editBanner (*e) : juce::String();
    bannerLabel.setText (text, juce::dontSendNotification);
    bannerLabel.setVisible (text.isNotEmpty());
    const bool orphans = e != nullptr && e->editable() && ! e->applyFailed && ! e->orphans.empty();
    bannerButton.setVisible (orphans);
    if (e != nullptr)
    {
        const auto& p = pal();
        const bool bad = e->applyFailed || e->editsUnreadable || e->mode == EditMode::unavailable || ! e->orphans.empty();
        bannerLabel.setColour (juce::Label::textColourId, bad ? p.error : e->mode == EditMode::analysing ? p.busy : p.text);
        setHint (bannerLabel, editBannerHint (*e));
    }
}

std::vector<std::pair<juce::String, juce::Component*>> NoteEditorPanel::layoutParts()
{
    std::vector<std::pair<juce::String, juce::Component*>> v;
    for (int i = 0; i < toolButtons.size(); ++i)
        v.push_back ({ "tool " + toolName ((EditTool) i), toolButtons[i] });
    for (auto [n, c] : std::initializer_list<std::pair<const char*, juce::Component*>> {
             { "snap label", &snapLabel }, { "snap choice", &snapChoice }, { "snap menu", &snapMenuButton },
             { "previous event", &prevButton }, { "event", &eventLabel }, { "next event", &nextButton },
             { "zoom out", &zoomOutButton }, { "zoom in", &zoomInButton }, { "fit", &fitButton },
             { "original curve", &originalButton }, { "close", &closeButton }, { "banner", &bannerLabel },
             { "banner list", &bannerButton }, { "note view", &canvas }, { "inspector fold", &inspectorFold },
             { "inspector title", &inspectorTitle }, { "inspector", &inspectorView }, { "more", &toolMoreButton },
             { "scale", &scaleButton }, { "track view", &trackViewButton }, { "pitch macro", &macroButton },
             { "inspector page", &inspectorPage }, { "pitch box", &pitchBox } })
        v.push_back ({ n, c });
    return v;
}

int NoteEditorPanel::toolbarMinWidth() const
{
    int tools = 0, shown = 0;
    if (simple)
    {
        for (int i = 0; i < toolButtons.size(); ++i)
            if (isSimpleTool (i))
                tools += buttonWidth (toolButtons[i]->getButtonText(), kToolEm) - kSqueeze + (shown++ == 0 ? 0 : 4);
        return tools + 8 + simpleMoreWidth() - kSqueeze + 8 + kSimpleRowH;
    }
    for (int i = 0; i < toolButtons.size(); ++i)
        if (! isP2Tool (i))
            tools += buttonWidth (toolButtons[i]->getButtonText()) - kSqueeze + (shown++ == 0 ? 0 : 3);
    // the P2 parts can all go into the 더 보기 menu: its button is the only one they need
    const bool anyP2 = canvas.hasFeature (feature::gain | feature::formant | feature::scale | feature::correctPitch | feature::trackView);
    const int more = anyP2 ? moreButtonWidth() - kSqueeze + 6 : 0;
    if (! compact)
        return tools + more + 6 + 26;
    int snapMenuW = 0;
    for (const char* s : kSnapNames)
        snapMenuW = juce::jmax (snapMenuW, buttonWidth (ko (s)) - kSqueeze);
    return tools + more + 10 + snapMenuW + 10 + 26 + 2 + eventWidth (eventLabel, state.edit.get()) + 2 + 26 + 6 + 26;
}

void NoteEditorPanel::resized()
{
    auto r = getLocalBounds();
    // the inspector column: hidden in the compact layout, and while the toolbar would not fit next to it
    const bool room = r.getWidth() - kInspectorW - 8 >= toolbarMinWidth();
    inspectorNow = inspectorShown && ! compact && ! simple && room;
    const bool showInspector = inspectorNow;
    const bool pages = showInspector && hasInspectorPages();
    inspectorFold.setVisible (! compact && ! simple && room);
    inspectorTitle.setVisible (showInspector);
    inspectorView.setVisible (showInspector);
    inspectorPage.setVisible (pages);
    if (hasState && ! hasInspectorPages() && inspector.getPage() != 0)
    {
        inspector.setPage (0);
        inspectorPage.setSelected (0);
    }
    if (showInspector)
    {
        auto col = r.removeFromRight (kInspectorW);
        r.removeFromRight (8);
        auto head = col.removeFromTop (28);
        inspectorFold.setBounds (head.removeFromRight (26).reduced (0, 1));
        if (pages)
        {
            // 기본 | 고급 at the left of the head, the selection's count after it
            inspectorPage.setBounds (head.removeFromLeft (juce::jmin (head.getWidth(), inspectorPage.getIdealWidth())).reduced (0, 1));
            head.removeFromLeft (6);
            inspectorTitle.setBounds (head.withTrimmedRight (4));
        }
        else
            inspectorTitle.setBounds (head.withTrimmedLeft (8).withTrimmedRight (4));
        refreshInspectorTitle();
        col.removeFromTop (2);
        inspectorView.setBounds (col);
        fitInspector();
    }
    else if (! compact && ! simple && room)
    {
        auto strip = r.removeFromRight (26);
        r.removeFromRight (6);
        inspectorFold.setBounds (strip.removeFromTop (28).reduced (0, 1));
    }

    // toolbar: tools; snap; event; zoom; the original curve; close (optional parts dropped where there is no room)
    // (more: how much wider it gets where the row has room; group: those that go together)
    struct Item { juce::Component* c; int w; int gap; bool optional; int more = 0; int group = 0; };
    auto button = [] (juce::Component& c, int w, int gap, bool optional) { return Item { &c, w - kSqueeze, gap, optional, kSqueeze }; };
    const int rowH = simple ? kSimpleRowH : 28;
    auto total = [] (const std::vector<Item>& v, bool requiredOnly)
    {
        int t = 0;
        for (const auto& it : v)
            if (! requiredOnly || ! it.optional)
                t += it.w + it.gap;
        return t;
    };
    auto placeRow = [&] (juce::Rectangle<int> row, std::vector<Item> left, std::vector<Item> right)
    {
        // drop optional items, the last ones first, until everything fits
        for (;;)
        {
            if (total (left, false) + total (right, false) <= row.getWidth())
                break;
            auto drop = [] (std::vector<Item>& v)
            {
                for (int k = (int) v.size() - 1; k >= 0; --k)
                    if (v[(size_t) k].optional)
                    {
                        const int group = v[(size_t) k].group;
                        for (int i = k; i >= 0; --i)
                            if (i == k || (group != 0 && v[(size_t) i].group == group))
                            {
                                v[(size_t) i].c->setVisible (false);
                                v.erase (v.begin() + i);
                            }
                        return true;
                    }
                return false;
            };
            if (! drop (right) && ! drop (left))
                break;
        }
        // what is left over: wider buttons
        int growing = 0;
        for (const auto* v : { &left, &right })
            for (const auto& it : *v)
                growing += it.more > 0 ? 1 : 0;
        if (growing > 0)
        {
            const int each = juce::jmax (0, (row.getWidth() - total (left, false) - total (right, false)) / growing);
            for (auto* v : { &left, &right })
                for (auto& it : *v)
                    it.w += juce::jmin (each, it.more);
        }
        int x = row.getX();
        for (const auto& it : left)
        {
            x += it.gap;
            it.c->setBounds (x, row.getY(), it.w, row.getHeight());
            it.c->setVisible (true);
            x += it.w;
        }
        int xr = row.getRight();
        for (const auto& it : right)
        {
            xr -= it.w;
            it.c->setBounds (xr, row.getY(), it.w, row.getHeight());
            it.c->setVisible (true);
            xr -= it.gap;
        }
    };
    std::vector<Item> tools, p2tools;
    for (int i = 0; i < toolButtons.size(); ++i)
    {
        toolButtons[i]->setVisible (! isP2Tool (i));
        if (! isP2Tool (i))
            tools.push_back (button (*toolButtons[i], buttonWidth (toolButtons[i]->getButtonText()), i == 0 ? 0 : 3, false));
        else if (canvas.hasFeature (toolFeature (i)))
            p2tools.push_back (button (*toolButtons[i], buttonWidth (toolButtons[i]->getButtonText()), p2tools.empty() ? 8 : 3, false));
    }
    const bool fScale = canvas.hasFeature (feature::scale), fMacro = canvas.hasFeature (feature::correctPitch),
               fTrack = canvas.hasFeature (feature::trackView);
    const int snapW = snapChoice.getIdealWidth();
    const int eventW = eventWidth (eventLabel, state.edit.get());
    const int originalW = buttonWidth (originalButton.getButtonText());
    const int moreW = moreButtonWidth(), scaleW = buttonWidth (scaleButton.getButtonText());
    const int viewW = buttonWidth (trackViewButton.getButtonText()), macroW = buttonWidth (macroButton.getButtonText());
    int snapMenuW = 0;
    for (int i = 0; i < (fScale ? kNumSnapModes : kNumSnapModes - 1); ++i)
        snapMenuW = juce::jmax (snapMenuW, buttonWidth (ko (kSnapNames[i])));
    for (auto* c : std::initializer_list<juce::Component*> { &snapLabel, &snapChoice, &snapMenuButton, &zoomOutButton,
                                                             &zoomInButton, &fitButton, &originalButton, &toolMoreButton,
                                                             &scaleButton, &trackViewButton, &macroButton, &pitchBox })
        c->setVisible (false);
    // (a hidden choice keeps its own width: its buttons always fit their text)
    snapChoice.setSize (snapChoice.getIdealWidth(), rowH);
    if (simple)
    {
        std::vector<Item> left;
        for (int i = 0; i < toolButtons.size(); ++i)
        {
            toolButtons[i]->setVisible (isSimpleTool (i));
            if (isSimpleTool (i))
                left.push_back (button (*toolButtons[i], buttonWidth (toolButtons[i]->getButtonText(), kToolEm), left.empty() ? 0 : 4, false));
        }
        menuTools = ! p2tools.empty();
        menuScale = fScale;
        menuMacro = fMacro;
        menuTrack = fTrack;
        left.push_back (button (toolMoreButton, simpleMoreWidth(), 8, false));
        // which event of the track, the chosen note's name and cents, the zoom: in this order, where the row has room for them
        const auto* e = state.edit.get();
        const bool several = e != nullptr && e->eventCount > 1;
        for (auto* c : std::initializer_list<juce::Component*> { &prevButton, &eventLabel, &nextButton })
            c->setVisible (false);
        std::vector<Item> right { { &closeButton, rowH, 8, false }, { &fitButton, rowH, 4, true }, { &zoomInButton, rowH, 4, true, 0, 1 },
                                  { &zoomOutButton, rowH, 4, true, 0, 1 } };
        const int required = total (left, false) + total (right, true), boxW = pitchBox.getIdealWidth();
        // (closer together, with narrower arrows, before one of them has to go)
        const bool tight = required + 6 + (several ? 14 + 2 * (rowH + 2) + eventW : 0) + 14 + boxW > r.getWidth();
        const int apart = tight ? 6 : 14, arrowW = tight ? 28 : rowH;
        right.front().gap = tight ? 8 : 14;
        if (several && required + apart + 2 * (arrowW + 2) + eventW <= r.getWidth())
        {
            left.push_back ({ &prevButton, arrowW, apart, false });
            left.push_back ({ &eventLabel, eventW, 2, false });
            left.push_back ({ &nextButton, arrowW, 2, false });
        }
        pitchBoxFits = total (left, false) + total (right, true) + apart + boxW <= r.getWidth();
        if (pitchBoxFits)
            left.push_back ({ &pitchBox, boxW, apart, false });
        placeRow (r.removeFromTop (rowH), left, right);
        pitchBox.setVisible (pitchBoxFits && inspector.hasSelection());         // (nothing to say without a chosen note)
    }
    else if (compact)
    {
        // one row: every P2 part in the 더 보기 menu
        menuTools = ! p2tools.empty();
        menuScale = fScale;
        menuMacro = fMacro;
        menuTrack = fTrack;
        auto row = r.removeFromTop (rowH);
        auto left = tools;
        if (menuTools || menuScale || menuMacro || menuTrack)
            left.push_back (button (toolMoreButton, moreW, 6, false));
        left.push_back (button (snapMenuButton, snapMenuW, 10, false));
        left.push_back ({ &prevButton, 26, 10, false });
        left.push_back ({ &eventLabel, eventW, 2, false });
        left.push_back ({ &nextButton, 26, 2, false });
        left.push_back ({ &zoomOutButton, 26, 10, true, 0, 1 });
        left.push_back ({ &zoomInButton, 26, 3, true, 0, 1 });
        left.push_back ({ &fitButton, 26, 3, true });
        left.push_back (button (originalButton, originalW, 10, true));
        left.push_back ({ &pitchBox, pitchBox.getIdealWidth(), 14, true });
        placeRow (row, left, { { &closeButton, 26, 6, false } });
    }
    else
    {
        auto row1 = r.removeFromTop (rowH);
        r.removeFromTop (4);
        auto row2 = r.removeFromTop (rowH);
        // row 2: 맞춤 [snap] [scale]  [이벤트 | 트랙]  ◀ n/m ▶  [음정 맞춤] ... [-] [+] [whole event]. Where it is short, in turn:
        // the label goes (the choices explain themselves with the hint) and the choices close up, the snap choice becomes a menu (with
        // the label again where there is room), then 음정 맞춤, the view switch and the scale move into the 더 보기 menu (row 1)
        const int labelW = (int) std::ceil (textWidth (snapLabel.getText(), snapLabel.getFont())) + 6;
        std::vector<Item> left2, right2;
        auto row2Items = [&] (int stage, bool originalOnRow1)
        {
            left2.clear();
            const int apart = stage == 1 ? 8 : 16;
            if (stage == 0)
                left2.push_back ({ &snapChoice, snapW, 0, false });
            else if (stage == 1)
                left2.push_back ({ &snapChoice, tightWidth (snapChoice), 0, false, snapW - tightWidth (snapChoice) });
            else
                left2.push_back (button (snapMenuButton, snapMenuW, 0, false));
            if (fScale && stage < 5)
                left2.push_back (button (scaleButton, scaleW, 4, false));
            if (fTrack && stage < 4)
                left2.push_back (button (trackViewButton, viewW, apart, false));
            left2.push_back ({ &prevButton, 26, (fTrack && stage < 4) ? 8 : apart, false });
            left2.push_back ({ &eventLabel, eventW, 2, false });
            left2.push_back ({ &nextButton, 26, 2, false });
            if (fMacro && stage < 3)
                left2.push_back (button (macroButton, macroW, apart, false));
            right2 = { { &fitButton, 26, 3, true }, { &zoomInButton, 26, 3, true, 0, 1 }, { &zoomOutButton, 26, 10, true, 0, 1 } };
            if (! originalOnRow1)
                right2.insert (right2.begin(), button (originalButton, originalW, 10, true));
            if (stage != 1 && labelW + 4 + total (left2, false) + total (right2, false) <= row2.getWidth())
            {
                left2.front().gap = 4;
                left2.insert (left2.begin(), { &snapLabel, labelW, 0, true });
            }
        };
        auto chooseStage = [&] (bool originalOnRow1)
        {
            int stage = 0;
            for (;; ++stage)
            {
                row2Items (stage, originalOnRow1);
                // the choices with their label while everything else fits too; the later stages while the required parts fit
                const bool fits = stage == 0 ? left2.front().c == &snapLabel : total (left2, true) + total (right2, true) <= row2.getWidth();
                if (fits || stage == 5)
                    return stage;
            }
        };
        int stage = chooseStage (true);
        menuMacro = fMacro && stage >= 3;
        menuTrack = fTrack && stage >= 4;
        menuScale = fScale && stage >= 5;
        // row 1: the tools; the P2 tools beside them where they fit (else in the 더 보기 menu)
        std::vector<Item> left1 = tools;
        bool more = menuMacro || menuTrack || menuScale;
        menuTools = false;
        if (! p2tools.empty())
        {
            const int need = total (tools, true) + total (p2tools, true) + (more ? moreW - kSqueeze + 6 : 0) + 26 + 6;
            if (need <= row1.getWidth())
                left1.insert (left1.end(), p2tools.begin(), p2tools.end());
            else
                menuTools = more = true;
        }
        if (more)
            left1.push_back (button (toolMoreButton, moreW, 6, false));
        placeRow (row1, left1, { { &closeButton, 26, 6, false }, button (originalButton, originalW, 10, true) });
        const bool originalShown = originalButton.isVisible();
        if (! originalShown)
        {
            stage = chooseStage (false);         // the required parts are the same: the menu keeps what it has
            row2Items (stage, false);
        }
        placeRow (row2, left2, right2);
    }
    refreshToolbar();                       // the 더 보기 button names a P2 tool that lives in its menu
    r.removeFromTop (4);
    if (bannerLabel.isVisible())
    {
        auto row = r.removeFromTop (simple ? 26 : 22);
        bannerArea = row;
        if (bannerButton.isVisible())
            bannerButton.setBounds (row.removeFromRight (60));
        bannerLabel.setBounds (row.withTrimmedLeft (4).withTrimmedRight (6));
        r.removeFromTop (2);
    }
    canvas.setBounds (r);
    placeOverlays();
}

void NoteEditorPanel::paint (juce::Graphics& g)
{
    if (bannerLabel.isVisible())
    {
        const auto& p = pal();
        const auto b = bannerArea.toFloat();
        g.setColour ((state.edit != nullptr && (state.edit->applyFailed || ! state.edit->orphans.empty() || state.edit->editsUnreadable))
                         ? p.error.withAlpha (0.10f) : p.accent.withAlpha (0.10f));
        g.fillRoundedRectangle (b, 4.0f);
    }
}

juce::PopupMenu NoteEditorPanel::createOrphanMenu() const
{
    juce::PopupMenu m;
    m.setLookAndFeel (&getLookAndFeel());
    const auto* e = state.edit.get();
    listedEvent = e != nullptr ? e->eventId : 0;
    if (e == nullptr)
        return m;
    m.addSectionHeader (ko (u8"다시 붙이지 못한 편집 (적용되지 않음)"));
    int k = 0;
    for (const auto& o : e->orphans)
    {
        juce::StringArray what;
        if (o.set & prop::centre)                               what.add (ko (u8"음높이"));
        if (o.set & (prop::onsetOut | prop::endOut))            what.add (ko (u8"박자"));
        if (o.set & prop::drift)                                what.add (ko (u8"흔들림"));
        if (o.set & prop::vibrato)                              what.add (ko (u8"비브라토"));
        if (o.set & (prop::pitchStrength | prop::timingStrength)) what.add (ko (u8"강도"));
        if (o.set & (prop::gain | prop::mute))                  what.add (ko (u8"볼륨"));
        if (o.set & prop::formant)                              what.add (ko (u8"포먼트"));
        if (o.set & prop::transitionIn)                         what.add (ko (u8"전환 속도"));
        if (o.set & prop::attack)                               what.add (ko (u8"어택"));
        if (o.set & prop::detail)                               what.add (ko (u8"디테일"));
        m.addItem (100 + k++, secondsLabel (o.t0, 0.1) + " " + pitchText (o.centre) + ": " + what.joinIntoString (", "), false);
    }
    m.addSeparator();
    m.addItem (1, ko (u8"모두 지우기"));
    return m;
}

void NoteEditorPanel::orphanMenuChosen (int r)
{
    const auto openedOn = std::exchange (listedEvent, 0);
    if (r != 1)
        return;
    if (openedOn != 0 && (state.edit == nullptr || state.edit->eventId != openedOn))
    {
        canvas.showNotice (eventChangedText());
        return;
    }
    EditCommand c;
    c.kind = EditCommand::Kind::clearOrphans;
    c.label = ko (u8"붙지 못한 편집 지우기");
    canvas.apply (c);
}

} // namespace nazori::ui
