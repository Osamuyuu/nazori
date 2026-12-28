#include "EditorView.h"
#include "NoteEditorView.h"

#include <cmath>

namespace nazori::ui
{

namespace
{
    constexpr int kMenuThemeSakura = 1, kMenuThemeDark = 2, kMenuFollow = 5, kMenuShown = 6, kMenuScaleBase = 10;
    constexpr int kHeaderH = 58, kLowHeaderH = 46, kRowH = 102, kLowRowH = 96;     // (low: in a window lower than kCompactBelowHeight; a row that stands alone)
    constexpr int kSimpleTallH = 148, kSimpleLowH = 104;    // the Simple view's one row of controls
    // the letters' em sizes (frameFont); those of the Simple view's knobs: layoutSimpleControls
    constexpr float kControlEm = 14.0f, kSmallEm = 13.0f, kHintEm = 15.0f;
    constexpr int kSmallLine = 19;                          // a line of kSmallEm
    constexpr int kNoticeBarH = 32;

    /** One line in a wide window, else two: the longest hint does not fit one line of a narrower bar. */
    int hintBarHeight (int width) { return width >= kOneLineHints ? 30 : 2 * lineOf (kHintEm) + 4; }

    juce::String pct (double v) { return juce::String (juce::roundToInt (v * 100.0)) + " %"; }

    void styleLabel (juce::Label& l, float em, bool bold = false,
                     juce::Justification j = juce::Justification::centredLeft)
    {
        l.setFont (frameFont (em, bold));
        l.setMinimumHorizontalScale (1.0f);
        l.setJustificationType (j);
        l.setBorderSize ({ 0, 0, 0, 0 });
        l.setInterceptsMouseClicks (false, false);
    }

    float textWidth (const juce::String& s, const juce::Font& f)
    {
        return juce::GlyphArrangement::getStringWidth (f, s);
    }

    /** How far down (px) a text in the middle of an area has to go for the ink of its Hangul to be in the middle there: a font has it
        a little lower in its line (Malgun Gothic) or higher (that of a Mac). */
    int downToMiddle (const juce::Font& f)
    {
        juce::GlyphArrangement g;
        g.addLineOfText (f, ko (u8"박자"), 0.0f, 0.0f);         // (on a baseline at 0; up is negative)
        juce::Path ink;
        g.createPath (ink);
        return juce::roundToInt (0.5f * (f.getDescent() - f.getAscent()) - ink.getBounds().getCentreY());
    }
}

juce::String plainText (const juce::String& typed)
{
    juce::String out;
    for (auto p = typed.getCharPointer(); ! p.isEmpty();)
    {
        auto c = p.getAndAdvance();
        if (c >= 0xff01 && c <= 0xff5e)
            c = (juce::juce_wchar) (c - 0xfee0);
        else if (c == 0x2212 || (c >= 0x2010 && c <= 0x2015))                   // the minus sign, hyphens and dashes
            c = '-';
        else if (c == 0x3000 || c == 0x00a0 || c == 0x2009 || c == 0x202f)      // wide, no-break and thin spaces
            c = ' ';
        else if (c == 0x266f)
            c = '#';
        else if (c == 0x266d)
            c = 'b';
        out += c;
    }
    return out;
}

bool typedNumber (const juce::String& typed, double& value, double most)
{
    const auto text = plainText (typed);
    const int length = text.length();
    auto at = [&] (int k) { return k >= 0 && k < length ? text[k] : (juce::juce_wchar) 0; };
    auto isDigit = [&] (int k) { return at (k) >= '0' && at (k) <= '9'; };
    int i = 0;
    while (i < length && ! isDigit (i))
        ++i;
    if (i == length)
        return false;
    // in front of it: the point of ".5", the sign (also of "- 3")
    const int first = i;
    const bool pointFirst = at (i - 1) == '.' || at (i - 1) == ',';
    int before = pointFirst ? i - 2 : i - 1;
    while (at (before) == ' ' || at (before) == '+')
        --before;
    juce::String number (at (before) == '-' ? "-" : "");
    if (pointFirst)
        number += "0.";
    while (isDigit (i))
        number += at (i++);
    if (! pointFirst)
    {
        // groups of three digits: thousands where the value goes that far or a decimal point comes after them, else a decimal comma
        int end = i;
        if (i - first <= 3 && ! (i - first == 1 && at (first) == '0'))
            while ((at (end) == ',' || at (end) == ' ') && isDigit (end + 1) && isDigit (end + 2) && isDigit (end + 3) && ! isDigit (end + 4))
                end += 4;
        const bool pointAfter = at (end) == '.' && isDigit (end + 1);
        if (end > i && (pointAfter || most >= 1000.0))
            for (; i < end; ++i)
                if (isDigit (i))
                    number += at (i);
        if ((at (i) == '.' || at (i) == ',') && isDigit (i + 1))
        {
            number += '.';
            for (++i; isDigit (i); ++i)
                number += at (i);
        }
    }
    value = number.getDoubleValue();
    return true;
}

juce::String takeStateText (TakeState s)
{
    switch (s)
    {
        case TakeState::ok:                   return {};
        case TakeState::referenceMismatch:    return ko (u8"기준과 맞지 않아 원본 그대로 재생");
        case TakeState::referenceNotCovering: return ko (u8"기준이 덮지 않아 원본 그대로 재생");
        case TakeState::targetTooShort:       return ko (u8"이벤트가 너무 짧음 · 원본 그대로 재생");
        case TakeState::targetSilent:         return ko (u8"소리가 없음");
        case TakeState::midMixSilent:         return ko (u8"소리가 없음 (스테레오)");
        case TakeState::referenceSilent:      return ko (u8"기준 트랙에 소리가 없어 원본 그대로 재생");
        case TakeState::referenceTooNoisy:    return ko (u8"기준 트랙 잡음이 커서 원본 그대로 재생");
    }
    return {};
}

juce::String takeStateShortText (TakeState s)
{
    switch (s)
    {
        case TakeState::ok:                   return {};
        case TakeState::referenceMismatch:    return ko (u8"기준과 안 맞음 · 원본");
        case TakeState::referenceNotCovering: return ko (u8"기준 밖 · 원본");
        case TakeState::targetTooShort:       return ko (u8"이벤트가 너무 짧음");
        case TakeState::targetSilent:         return ko (u8"소리가 없음");
        case TakeState::midMixSilent:         return ko (u8"소리가 없음");
        case TakeState::referenceSilent:      return ko (u8"기준에 소리 없음 · 원본");
        case TakeState::referenceTooNoisy:    return ko (u8"기준 잡음 큼 · 원본");
    }
    return {};
}

juce::String takeStateHint (TakeState s)
{
    switch (s)
    {
        case TakeState::ok:
            return ko (u8"일치도 — 기준과 같은 내용으로 정렬된 소리의 비율입니다. 참고용이며, 낮아도 보정은 합니다");
        case TakeState::referenceMismatch:
            return ko (u8"기준과 맞지 않음 — 기준과 같은 내용으로 정렬된 소리가 너무 적어 보정하지 않고 원본 그대로 재생합니다");
        case TakeState::referenceNotCovering:
            return ko (u8"기준이 덮지 않음 — 이 이벤트의 소리가 기준 이벤트들이 있는 구간 밖에 있어 원본 그대로 재생합니다");
        case TakeState::targetTooShort:
            return ko (u8"이벤트가 너무 짧음 — 0.5초보다 짧아 기준과 맞는지 판단할 수 없어 원본 그대로 재생합니다");
        case TakeState::targetSilent:
            return ko (u8"소리가 없음 — 이 이벤트에는 분석할 소리가 없어 원본 그대로 재생합니다");
        case TakeState::midMixSilent:
            return ko (u8"소리가 없음 — 좌우를 섞은 소리에서 분석할 소리를 찾지 못해 원본 그대로 재생합니다 (잡음뿐이거나 좌우 위상이 반대일 수 있음)");
        case TakeState::referenceSilent:
            return ko (u8"기준 트랙에 소리가 없음 — 이 이벤트 소리의 앞뒤 6.5초 안에서 기준 트랙의 소리를 찾지 못해 보정하지 않고 원본 그대로 재생합니다");
        case TakeState::referenceTooNoisy:
            return ko (u8"기준 트랙 잡음이 큼 — 이 이벤트 소리의 4분의 1 넘게가 기준 트랙의 잡음에 묻혀 기준과 맞는지 판단할 수 없어 원본 그대로 재생합니다");
    }
    return {};
}

juce::String takeStateManualText (TakeState s)
{
    switch (s)
    {
        case TakeState::referenceMismatch:    return ko (u8"기준과 맞지 않아 자동 보정 안 함 · 수동 편집만 적용");
        case TakeState::referenceNotCovering: return ko (u8"기준이 덮지 않아 자동 보정 안 함 · 수동 편집만 적용");
        case TakeState::targetTooShort:       return ko (u8"이벤트가 너무 짧아 자동 보정 안 함 · 수동 편집만 적용");
        case TakeState::referenceSilent:      return ko (u8"기준 트랙에 소리가 없어 자동 보정 안 함 · 수동 편집만 적용");
        case TakeState::referenceTooNoisy:    return ko (u8"기준 트랙 잡음이 커서 자동 보정 안 함 · 수동 편집만 적용");
        case TakeState::ok:
        case TakeState::targetSilent:
        case TakeState::midMixSilent:         break;
    }
    return takeStateText (s);
}

juce::String takeStateManualShortText (TakeState s)
{
    switch (s)
    {
        case TakeState::referenceMismatch:    return ko (u8"기준과 안 맞음 · 수동 편집");
        case TakeState::referenceNotCovering: return ko (u8"기준 밖 · 수동 편집");
        case TakeState::targetTooShort:       return ko (u8"너무 짧음 · 수동 편집");
        case TakeState::referenceSilent:      return ko (u8"기준에 소리 없음 · 수동 편집");
        case TakeState::referenceTooNoisy:    return ko (u8"기준 잡음 큼 · 수동 편집");
        case TakeState::ok:
        case TakeState::targetSilent:
        case TakeState::midMixSilent:         break;
    }
    return takeStateShortText (s);
}

juce::String takeStateManualHint (TakeState s)
{
    switch (s)
    {
        case TakeState::referenceMismatch:
            return ko (u8"기준과 맞지 않음 — 기준과 같은 내용으로 정렬된 소리가 너무 적어 자동 보정은 하지 않고 손 편집만 적용합니다");
        case TakeState::referenceNotCovering:
            return ko (u8"기준이 덮지 않음 — 이 이벤트의 소리가 기준 이벤트들이 있는 구간 밖에 있어 자동 보정은 하지 않고 손 편집만 적용합니다");
        case TakeState::targetTooShort:
            return ko (u8"이벤트가 너무 짧음 — 0.5초보다 짧아 기준과 맞는지 판단할 수 없어 자동 보정은 하지 않고 손 편집만 적용합니다");
        case TakeState::referenceSilent:
            return ko (u8"기준 트랙에 소리가 없음 — 이 이벤트 소리의 앞뒤 6.5초 안에서 기준 트랙의 소리를 찾지 못해 손 편집만 적용합니다");
        case TakeState::referenceTooNoisy:
            return ko (u8"기준 트랙 잡음이 큼 — 이 이벤트 소리의 4분의 1 넘게가 기준 트랙 잡음에 묻혀 자동 보정 없이 손 편집만 적용합니다");
        case TakeState::ok:
        case TakeState::targetSilent:
        case TakeState::midMixSilent:         break;
    }
    return takeStateHint (s);
}

juce::String manualOnlyText() { return ko (u8"기준 없음 · 수동 편집만"); }

juce::String manualOnlyHint()
{
    return ko (u8"기준 없음 — 이 트랙의 이벤트 밑에 기준 이벤트가 없어 자동 보정은 없고, 음 편집에서 손으로 고친 것만 적용됩니다");
}

float fittingScale (float chosen, int width, int height) noexcept
{
    const float most = juce::jmin ((float) width / (float) kMinWidth, (float) height / (float) kMinHeight);
    return juce::jmax (0.2f, juce::jmin (chosen, most));        // (a window that has no size yet)
}

juce::Point<int> openingSize (int width, int height, juce::Rectangle<int> workArea) noexcept
{
    constexpr int kTitleBar = 80;
    return workArea.isEmpty() ? juce::Point<int> (width, height)
                              : juce::Point<int> (juce::jmin (width, workArea.getWidth()), juce::jmin (height, juce::jmax (200, workArea.getHeight() - kTitleBar)));
}

void noKeyboardFocus (juce::Component& root)
{
    for (auto* c : root.getChildren())
    {
        if (dynamic_cast<juce::Button*> (c) != nullptr || dynamic_cast<juce::Viewport*> (c) != nullptr
            || dynamic_cast<juce::Label*> (c) != nullptr)
        {
            c->setWantsKeyboardFocus (false);
            c->setMouseClickGrabsKeyboardFocus (false);
        }
        noKeyboardFocus (*c);
    }
}

bool hasLostContent (const TrackView& t)
{
    return t.headLostSeconds >= kLostShownSeconds || t.tailLostSeconds >= kLostShownSeconds;
}

juce::String lostText (const TrackView& t, bool shortForm)
{
    const bool head = t.headLostSeconds >= kLostShownSeconds, tail = t.tailLostSeconds >= kLostShownSeconds;
    if (! head && ! tail)
        return {};
    if (shortForm)
        return ko (u8"잘림");
    auto secs = [] (float v) { return juce::String (v, 2) + ko (u8"초"); };
    if (head && tail)
        return ko (u8"앞뒤 잘림");
    return head ? ko (u8"앞 ") + secs (t.headLostSeconds) + ko (u8" 잘림") : ko (u8"뒤 ") + secs (t.tailLostSeconds) + ko (u8" 잘림");
}

juce::String lostHint (const TrackView& t)
{
    const bool head = t.headLostSeconds >= kLostShownSeconds, tail = t.tailLostSeconds >= kLostShownSeconds;
    auto secs = [] (float v) { return juce::String (v, 2) + ko (u8"초"); };
    if (head && tail)
        return ko (u8"잘림 — 보정으로 이벤트 앞뒤 밖으로 옮겨진 소리(앞 ") + secs (t.headLostSeconds) + ko (u8", 뒤 ")
               + secs (t.tailLostSeconds) + ko (u8")는 재생되지 않습니다. 이벤트의 시작과 끝을 그만큼 늘리세요");
    if (head)
        return ko (u8"잘림 — 보정으로 이벤트 시작 앞으로 옮겨진 소리 ") + secs (t.headLostSeconds)
               + ko (u8"는 재생되지 않습니다. 이벤트 시작을 그만큼 앞으로 늘리세요");
    if (tail)
        return ko (u8"잘림 — 보정으로 이벤트 끝 뒤로 옮겨진 소리 ") + secs (t.tailLostSeconds)
               + ko (u8"는 재생되지 않습니다. 이벤트 끝을 그만큼 뒤로 늘리세요");
    return {};
}

void strokePieces (juce::Graphics& g, const juce::Path& path, const juce::PathStrokeType& stroke)
{
   #if JUCE_MAC
    juce::Path piece;
    using I = juce::Path::Iterator;
    for (I i (path); i.next();)
        switch (i.elementType)
        {
            case I::startNewSubPath:
                g.strokePath (piece, stroke);           // (nothing for an empty one)
                piece.clear();
                piece.startNewSubPath (i.x1, i.y1);
                break;
            case I::lineTo:      piece.lineTo (i.x1, i.y1); break;
            case I::quadraticTo: piece.quadraticTo (i.x1, i.y1, i.x2, i.y2); break;
            case I::cubicTo:     piece.cubicTo (i.x1, i.y1, i.x2, i.y2, i.x3, i.y3); break;
            case I::closePath:   piece.closeSubPath(); break;
        }
    g.strokePath (piece, stroke);
   #else
    g.strokePath (path, stroke);
   #endif
}

void strokeCurve (juce::Graphics& g, const juce::Path& path, float thickness, bool asBars)
{
    if (! asBars)
    {
        g.strokePath (path, juce::PathStrokeType (thickness, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        return;
    }
    const float px = 1.0f / juce::jlimit (1.0f, 4.0f, g.getInternalContext().getPhysicalPixelScaleFactor()), half = 0.5f * thickness;
    juce::RectangleList<float> bars;
    int column = 0;
    float top = 0.0f, bottom = 0.0f;                // where the line is in this column
    bool open = false;
    auto flush = [&]
    {
        if (! open)
            return;
        const float x = (float) column * px;
        if (bottom - top <= thickness)
            bars.addWithoutMerging ({ x, top - half, px, bottom - top + thickness });
        else                                        // steep: as wide as the line is thick (one by one: many tall ones in one list are slow)
            g.fillRect (juce::Rectangle<float> (thickness, bottom - top + half).withCentre ({ x + 0.5f * px, 0.5f * (top + bottom) }));
    };
    auto cover = [&] (int c, float y0, float y1)
    {
        if (! open || c != column)
        {
            flush();
            column = c;
            top = juce::jmin (y0, y1);
            bottom = juce::jmax (y0, y1);
            open = true;
            return;
        }
        top = juce::jmin (top, y0, y1);
        bottom = juce::jmax (bottom, y0, y1);
    };
    juce::Point<float> from;
    for (juce::Path::Iterator i (path); i.next();)
    {
        const juce::Point<float> to (i.x1, i.y1);
        if (i.elementType == juce::Path::Iterator::startNewSubPath)
        {
            flush();
            open = false;
            cover ((int) std::floor (to.x / px), to.y, to.y);
        }
        else if (i.elementType == juce::Path::Iterator::lineTo)
        {
            const int c0 = (int) std::floor (from.x / px), c1 = (int) std::floor (to.x / px);
            float y = from.y;
            for (int c = c0; c < c1; ++c)           // as far as each column's right edge
            {
                const float next = from.y + (to.y - from.y) * ((float) (c + 1) * px - from.x) / (to.x - from.x);
                cover (c, y, next);
                y = next;
            }
            cover (c1, y, to.y);
        }
        from = to;
    }
    flush();
    g.fillRectList (bars);
}

bool isFarOff (const TrackView& t) { return t.offBySeconds != 0.0f; }

juce::String offText (const TrackView& t, bool shortForm)
{
    if (! isFarOff (t))
        return {};
    juce::String s (std::abs (t.offBySeconds), 2);
    s << (t.offBySeconds > 0.0f ? ko (u8"초 빠름") : ko (u8"초 늦음"));
    if (! shortForm && t.offRegions > 1)
        s << ko (u8" (이벤트 ") << t.offRegions << ko (u8"개)");
    return s;
}

juce::String offHint (const TrackView& t)
{
    if (! isFarOff (t))
        return {};
    const auto by = juce::String (std::abs (t.offBySeconds), 2) + ko (u8"초");
    const bool early = t.offBySeconds > 0.0f;
    juce::String s = ko (u8"기준보다 ") + by + (early ? ko (u8" 빠름") : ko (u8" 늦음")) + ko (u8" — 최대 이동(")
                     + juce::String (juce::roundToInt (t.reachSeconds * 1000.0f)) + ko (u8" ms)까지만 옮겼습니다. 이벤트를 ") + by
                     + (early ? ko (u8" 뒤로 옮기세요") : ko (u8" 앞으로 옮기세요"));
    if (std::abs (t.offBySeconds) <= 0.5f)
        s << ko (u8" (또는 [전체]에서 최대 이동을 올리세요)");
    return s;
}

juce::String octaveText (const TrackView& t, bool shortForm)
{
    constexpr float kMost = 0.8f, kSome = 0.02f;
    if (t.octaveBelowShare >= kMost)
        return ko (u8"한 옥타브 아래");
    if (t.octaveAboveShare >= kMost)
        return ko (u8"한 옥타브 위");
    const bool below = t.octaveBelowShare >= kSome, above = t.octaveAboveShare >= kSome;    // (NaN: neither)
    if (! below && ! above)
        return {};
    return shortForm ? ko (u8"일부 옥타브 차이") : below && above ? ko (u8"일부 한 옥타브 위·아래")
                                                 : below ? ko (u8"일부 한 옥타브 아래") : ko (u8"일부 한 옥타브 위");
}

juce::String octaveHint (const TrackView& t)
{
    const auto what = octaveText (t, false);
    return what.isEmpty() ? juce::String()
                          : what + ko (u8" — 기준과 다른 옥타브로 부른 소리로 보고, 부른 옥타브 그대로 보정했습니다");
}

juce::String harmonyFound (const TrackView& t)
{
    const float all = t.harmonySeconds + t.doubleSeconds;
    if (! (all > 0.0f))
        return {};
    const float share = t.harmonySeconds / all;
    if (share < 0.1f)
        return ko (u8"더블");
    const auto what = t.harmonySteps != 0 ? intervalText (t.harmonySteps) : ko (u8"화음");
    return share < 0.75f ? ko (u8"일부 ") + what : what;
}

juce::String harmonyButtonText (const TrackView& t)
{
    if (t.mix.harmony == harmony::Mode::off)
        return ko (u8"더블");
    const auto found = t.state == TrackState::done ? harmonyFound (t) : juce::String();
    const bool set = t.mix.harmony == harmony::Mode::on;
    if (found.isEmpty() || (set && found == ko (u8"더블")))
        return set ? ko (u8"화음") : ko (u8"자동");
    return (set ? ko (u8"화음: ") : ko (u8"자동: ")) + found;
}

juce::String harmonyHint (const TrackView& t)
{
    if (t.mix.harmony == harmony::Mode::off)
        return ko (u8"더블 — 이 트랙을 기준과 같은 음으로 맞춥니다. 화음을 부른 트랙이면 눌러서 자동이나 화음을 고르세요");
    const auto found = harmonyFound (t);
    juce::String s = t.mix.harmony == harmony::Mode::on ? ko (u8"화음 — 이 트랙을 기준과 어울리는 화음으로 맞춥니다")
                                                        : ko (u8"자동 — 기준과 몇 도 차이로 부르는지 계산해, 더블은 기준 음에, 화음은 화음 음에 맞춥니다");
    if (t.state == TrackState::done && t.harmonySteps != 0 && t.harmonySeconds > 0.0f && found.isNotEmpty())
        s << ko (u8". 가장 많이 부른 간격은 ") << intervalText (t.harmonySteps) << " (" << juce::roundToInt (100.0f * t.harmonyShare) << " %)";
    if (t.state == TrackState::done && t.pitchOnlyRegions > 0)
        s << ko (u8". 기준이 없는 이벤트 ") << t.pitchOnlyRegions << ko (u8"개는 음정만 맞췄습니다");
    else if (t.state == TrackState::done && std::isfinite (t.matchedShare))
        s << ". " << shareText (t.matchedShare);
    return s + ko (u8". 누르면 바꿀 수 있습니다");
}

juce::String songKeyName (const SongKey& k)
{
    return keyName (k.tonic()) + (k.minor ? ko (u8" 단조") : ko (u8" 장조")) + (k.unsure ? "?" : "");
}

juce::String songTime (double seconds)
{
    const int s = (int) std::floor (std::abs (seconds) + 0.05);
    return (seconds < -0.5 ? "-" : "") + juce::String (s / 60) + ":" + juce::String (s % 60).paddedLeft ('0', 2);
}

juce::String shareText (float share)
{
    if (! std::isfinite (share))
        return {};
    return ko (u8"일치도 ") + juce::String (juce::roundToInt (juce::jlimit (0.0f, 1.0f, share) * 100.0f)) + "%";
}

namespace
{
    /** The done state of a target track: 완료, or the gated state of its events ("(1/3)" when not all are). */
    juce::String doneText (const TrackView& t, bool shortForm)
    {
        if (t.gatedRegions <= 0)
        {
            juce::String s = ko (u8"완료");
            if (isFarOff (t))
                s << ko (u8" · ") << offText (t, shortForm);
            else if (hasLostContent (t))
                s << ko (u8" · ") << lostText (t, shortForm);
            else if (const auto octave = octaveText (t, shortForm); octave.isNotEmpty())
                s << ko (u8" · ") << octave;
            if (t.uncoveredRegions > 0)
                s << (shortForm ? ko (u8" · 기준 없음 ") : ko (u8" · 기준 없는 이벤트 ")) << t.uncoveredRegions << ko (u8"개");
            return s;
        }
        // manual edits still apply where the automatic correction is off (DESIGN_edit 3.4): "원본 그대로" would be wrong
        const bool edits = t.editedNotes > 0;
        auto s = edits ? (shortForm ? takeStateManualShortText (t.takeState) : takeStateManualText (t.takeState))
                       : (shortForm ? takeStateShortText (t.takeState) : takeStateText (t.takeState));
        if (t.gatedRegions < t.doneRegions)
            s << " (" << t.gatedRegions << "/" << t.doneRegions << ")";
        return s;
    }

    juce::String stateTextWithoutSharing (const TrackView& t, bool shortForm = false)
    {
        const auto percent = juce::String (juce::roundToInt (t.progress * 100.0f)) + "%";
        if (t.role == Role::reference)
        {
            if (t.state == TrackState::readError)
                return ko (u8"기준 · 오류 — 오디오를 읽지 못함");
            if (t.state == TrackState::tooLong)
                return shortForm ? ko (u8"기준 · 오류 — 오디오가 너무 김") : ko (u8"기준 · 오류 — 오디오가 너무 길어 읽지 못함");
            // (an event of it that was edited, and plays its recording)
            const auto left = shortForm ? ko (u8"기준 · 편집 안 됨 — ") : ko (u8"기준 · 편집 반영 안 됨 — ");
            if (t.state == TrackState::longEvent)
                return left + ko (u8"이벤트가 너무 김");
            if (t.state == TrackState::memoryLimit)
                return left + ko (u8"메모리 부족");
            if (isErrorState (t.state))
                return left + ko (u8"오류");
            const auto edits = t.editedNotes > 0 ? ko (u8" · 편집 ") + juce::String (t.editedNotes) : juce::String();
            return (! t.automatic ? ko (u8"기준") : shortForm ? ko (u8"기준 (자동)") : ko (u8"기준 (자동: 맨 위 트랙)")) + edits;
        }
        switch (t.state)
        {
            case TrackState::idle:        return ko (u8"보정 대상");
            case TrackState::reading:     return ko (u8"분석 중 (오디오 읽는 중)");
            case TrackState::waiting:     return ko (u8"오디오 대기 중");
            case TrackState::analysing:   return ko (u8"분석 중 ") + percent;
            case TrackState::aligning:    return ko (u8"정렬 중 ") + percent;
            case TrackState::rendering:   return ko (u8"렌더링 중 ") + percent;
            case TrackState::done:        return doneText (t, shortForm);
            case TrackState::error:       return ko (u8"오류 — 설정을 바꾸면 다시 시도합니다");
            case TrackState::noReference: return t.manualOnly ? manualOnlyText() : ko (u8"겹치는 기준 오디오 없음");
            case TrackState::readError:   return ko (u8"오류 — 오디오를 읽지 못함");
            case TrackState::tooLong:     return shortForm ? ko (u8"오류 — 오디오가 너무 김") : ko (u8"오류 — 오디오가 너무 길어 읽지 못함");
            case TrackState::longEvent:
            {
                const auto what = t.longRegions < t.numRegions ? ko (u8"오류 — 너무 긴 이벤트 ") + juce::String (t.longRegions) + ko (u8"개")
                                                               : ko (u8"오류 — 이벤트가 너무 김");
                return shortForm ? what : what + ko (u8" · 원본 그대로 재생");
            }
            case TrackState::memoryLimit: return shortForm ? ko (u8"오류 — 메모리 부족")
                                                           : ko (u8"오류 — 메모리 부족 (이벤트를 나누세요)");
            case TrackState::refused:     return shortForm ? ko (u8"오류 — 처리할 수 없는 오디오")
                                                           : ko (u8"오류 — 처리할 수 없는 오디오 · 원본 그대로 재생");
        }
        return {};
    }
}

bool isErrorState (TrackState s)
{
    return s == TrackState::error || s == TrackState::readError || s == TrackState::tooLong || s == TrackState::longEvent
        || s == TrackState::memoryLimit || s == TrackState::refused;
}

juce::String errorHint (const TrackView& t)
{
    if (t.state == TrackState::tooLong)
        return ko (u8"오디오가 너무 김 — 한 녹음에서 쓰는 부분을 합친 길이가 한도를 넘어 읽지 못했고, 소리가 나지 않습니다. 안 쓰는 부분을 잘라 내세요");
    if (t.state == TrackState::longEvent)
        return ko (u8"이벤트가 너무 김 — 이 컴퓨터에서는 이벤트 하나를 ") + juce::String (t.maxEventMinutes)
               + ko (u8"분까지 보정합니다. 더 짧게 나누면 보정됩니다 (그때까지 원본 재생)");
    if (t.state == TrackState::memoryLimit)
    {
        // "메모리 부족 — 보정에 메모리가 약 17.6 GB 필요해 한도(약 15.8 GB)를 넘습니다. 이벤트를 짧게 나누면 ..."
        auto gb = [] (float v) { return ko (u8"약 ") + juce::String (v, 1) + " GB"; };
        juce::String s = ko (u8"메모리 부족 — 보정에 메모리가 ");
        s << (t.memoryNeededGB > 0.0f ? gb (t.memoryNeededGB) + ko (u8" 필요해 ") : ko (u8"너무 많이 필요해 "));
        s << (t.memoryLimitGB > 0.0f ? ko (u8"한도(") + gb (t.memoryLimitGB) + ko (u8")를 넘습니다. ") : ko (u8"한도를 넘습니다. "));
        return s + ko (u8"이벤트를 짧게 나누면 보정됩니다 (그때까지 원본 재생)");
    }
    if (t.state == TrackState::refused)
    {
        juce::String why;
        switch (t.refusedReason)
        {
            case 1:  why = ko (u8"채널이 64개를 넘습니다"); break;
            case 2:  why = ko (u8"샘플레이트가 1 kHz ~ 1536 kHz 밖입니다"); break;
            case 3:  why = ko (u8"길이가 3시간을 넘습니다"); break;
            default: why = ko (u8"엔진이 이 오디오를 받지 않습니다"); break;
        }
        return ko (u8"처리할 수 없는 오디오 — ") + why + ko (u8". 보정하지 않고 원본 그대로 재생합니다 (오디오를 바꾸면 다시 시도)");
    }
    return {};
}

juce::String uncoveredHint (const TrackView& t)
{
    return ko (u8"기준 없는 이벤트 — 겹치는 기준 오디오가 없는 이벤트 ") + juce::String (t.uncoveredRegions)
           + ko (u8"개는 자동으로 보정하지 않습니다 (손으로 한 편집은 적용됩니다)");
}

juce::String stateText (const TrackView& t)
{
    // "공유 이벤트": an event shares its audio with a track of the other role; ARA stores one role for both
    return stateTextWithoutSharing (t) + (t.sharedEvents ? ko (u8" · 공유 이벤트") : juce::String());
}

//==============================================================================
void GearButton::paintButton (juce::Graphics& g, bool over, bool down)
{
    const auto& p = pal();
    auto r = getLocalBounds().toFloat().reduced (1.0f);
    g.setColour (p.button.interpolatedWith (p.accent, down ? 0.3f : over ? 0.15f : 0.0f));
    g.fillRoundedRectangle (r, 5.0f);
    g.setColour (p.panelLine);
    g.drawRoundedRectangle (r, 5.0f, 1.0f);

    const auto c = r.getCentre();
    const float outer = r.getHeight() * 0.36f, inner = outer * 0.72f, hole = outer * 0.34f;
    juce::Path gear;
    constexpr int teeth = 8;
    for (int i = 0; i < teeth * 2; ++i)
    {
        const float a0 = juce::MathConstants<float>::twoPi * (float) i / (teeth * 2);
        const float a1 = juce::MathConstants<float>::twoPi * (float) (i + 1) / (teeth * 2);
        const float rad = (i % 2 == 0) ? outer : inner;
        const juce::Point<float> p0 (c.x + std::sin (a0) * rad, c.y - std::cos (a0) * rad);
        const juce::Point<float> p1 (c.x + std::sin (a1) * rad, c.y - std::cos (a1) * rad);
        if (i == 0)
            gear.startNewSubPath (p0);
        else
            gear.lineTo (p0);
        gear.lineTo (p1);
    }
    gear.closeSubPath();
    gear.addEllipse (c.x - hole, c.y - hole, hole * 2.0f, hole * 2.0f);
    gear.setUsingNonZeroWinding (false);
    g.setColour (p.text);
    g.fillPath (gear);
}

//==============================================================================
IconButton::IconButton (Icon i) : mouse::LeftOnly<juce::Button> ("icon"), icon (i) {}

void IconButton::paintButton (juce::Graphics& g, bool over, bool down)
{
    const auto& p = pal();
    const bool on = isEnabled();
    auto r = getLocalBounds().toFloat().reduced (0.5f);
    g.setColour (p.button.interpolatedWith (p.accent, down ? 0.3f : (over && on) ? 0.15f : 0.0f).withMultipliedAlpha (on ? 1.0f : 0.55f));
    g.fillRoundedRectangle (r, 5.0f);
    g.setColour (p.panelLine);
    g.drawRoundedRectangle (r, 5.0f, 1.0f);
    const auto c = r.getCentre();
    const float s = juce::jmin (r.getWidth(), r.getHeight()) * 0.5f;     // half the icon's box
    const float lw = juce::jmax (1.6f, s * 0.15f);
    g.setColour (on ? p.text : faded (p.text));
    const juce::PathStrokeType stroke (lw, juce::PathStrokeType::curved, juce::PathStrokeType::rounded);
    juce::Path path;
    auto arrowHead = [&path] (juce::Point<float> tip, juce::Point<float> dir, float size)
    {
        const auto n = juce::Point<float> (-dir.y, dir.x);
        path.addTriangle (tip, tip - dir * size + n * size * 0.7f, tip - dir * size - n * size * 0.7f);
    };
    switch (icon)
    {
        case Icon::undo:
        case Icon::redo:
        {
            // a curved arrow over the top: ↶ (undo) / ↷ (redo)
            const float sign = icon == Icon::undo ? 1.0f : -1.0f;
            const float rad = s * 0.48f;
            juce::Path arc;
            arc.addCentredArc (c.x, c.y + s * 0.12f, rad, rad, 0.0f, sign * juce::MathConstants<float>::halfPi * 1.15f,
                               -sign * juce::MathConstants<float>::halfPi, true);
            g.strokePath (arc, stroke);
            arrowHead ({ c.x - sign * rad, c.y + s * 0.12f + s * 0.34f }, { 0.0f, 1.0f }, s * 0.3f);
            g.fillPath (path);
            break;
        }
        case Icon::reset:
        {
            // ↺: most of a circle and its arrow head
            const float rad = s * 0.42f, a1 = juce::MathConstants<float>::twoPi * 0.92f;
            juce::Path arc;
            arc.addCentredArc (c.x, c.y, rad, rad, 0.0f, juce::MathConstants<float>::pi * 0.35f, a1, true);
            g.strokePath (arc, stroke);
            const juce::Point<float> end (c.x + rad * std::sin (a1), c.y - rad * std::cos (a1));
            arrowHead (end + juce::Point<float> (std::cos (a1), std::sin (a1)) * s * 0.22f,
                       { std::cos (a1), std::sin (a1) }, s * 0.3f);
            g.fillPath (path);
            break;
        }
        case Icon::previous:
        case Icon::next:
        {
            const float d = icon == Icon::next ? 1.0f : -1.0f;
            path.addTriangle (c.x + d * s * 0.32f, c.y, c.x - d * s * 0.24f, c.y - s * 0.38f, c.x - d * s * 0.24f, c.y + s * 0.38f);
            g.fillPath (path);
            break;
        }
        case Icon::minus:
        case Icon::plus:
            g.drawLine (c.x - s * 0.45f, c.y, c.x + s * 0.45f, c.y, lw);
            if (icon == Icon::plus)
                g.drawLine (c.x, c.y - s * 0.45f, c.x, c.y + s * 0.45f, lw);
            break;
        case Icon::play:
            path.addTriangle (c.x + s * 0.44f, c.y, c.x - s * 0.32f, c.y - s * 0.46f, c.x - s * 0.32f, c.y + s * 0.46f);
            g.fillPath (path);
            break;
        case Icon::stop:
            g.fillRect (juce::Rectangle<float> (s * 0.74f, s * 0.74f).withCentre (c));
            break;
        case Icon::zoomIn:
        case Icon::zoomOut:
        {
            const float rad = s * 0.36f;
            const juce::Point<float> lens (c.x - s * 0.1f, c.y - s * 0.1f);
            g.drawEllipse (lens.x - rad, lens.y - rad, rad * 2.0f, rad * 2.0f, lw);
            g.drawLine (lens.x + rad * 0.7f, lens.y + rad * 0.7f, c.x + s * 0.5f, c.y + s * 0.5f, lw * 1.3f);
            g.drawLine (lens.x - rad * 0.55f, lens.y, lens.x + rad * 0.55f, lens.y, lw);
            if (icon == Icon::zoomIn)
                g.drawLine (lens.x, lens.y - rad * 0.55f, lens.x, lens.y + rad * 0.55f, lw);
            break;
        }
        case Icon::fit:
            // |<->|: from one end to the other
            for (float d : { -1.0f, 1.0f })
            {
                g.drawLine (c.x + d * s * 0.6f, c.y - s * 0.36f, c.x + d * s * 0.6f, c.y + s * 0.36f, lw);
                arrowHead ({ c.x + d * s * 0.46f, c.y }, { d, 0.0f }, s * 0.26f);
            }
            g.drawLine (c.x - s * 0.24f, c.y, c.x + s * 0.24f, c.y, lw);
            g.fillPath (path);
            break;
        case Icon::close:
            g.drawLine (c.x - s * 0.3f, c.y - s * 0.3f, c.x + s * 0.3f, c.y + s * 0.3f, lw);
            g.drawLine (c.x - s * 0.3f, c.y + s * 0.3f, c.x + s * 0.3f, c.y - s * 0.3f, lw);
            break;
        case Icon::foldLeft:
        case Icon::foldRight:
        {
            // « / »
            const float d = icon == Icon::foldRight ? 1.0f : -1.0f;
            for (float off : { -0.2f, 0.18f })
            {
                juce::Path chevron;
                const float x = c.x + d * off * s;
                chevron.startNewSubPath (x - d * s * 0.2f, c.y - s * 0.32f);
                chevron.lineTo (x + d * s * 0.12f, c.y);
                chevron.lineTo (x - d * s * 0.2f, c.y + s * 0.32f);
                g.strokePath (chevron, stroke);
            }
            break;
        }
        case Icon::menu:
            path.addTriangle (c.x - s * 0.32f, c.y - s * 0.14f, c.x + s * 0.32f, c.y - s * 0.14f, c.x, c.y + s * 0.24f);
            g.fillPath (path);
            break;
    }
}

//==============================================================================
ChoiceButtons::ChoiceButtons (const juce::StringArray& labels)
{
    for (int i = 0; i < labels.size(); ++i)
    {
        auto* b = buttons.add (new mouse::PushButton (labels[i]));
        b->setClickingTogglesState (false);
        b->onClick = [this, i]
        {
            if (i == selected)
                return;
            setSelected (i);
            if (onChange)
                onChange (i);
        };
        addAndMakeVisible (b);
    }
    setSelected (0);
}

void ChoiceButtons::setSelected (int index)
{
    selected = juce::jlimit (0, juce::jmax (0, buttons.size() - 1), index);
    for (int i = 0; i < buttons.size(); ++i)
        buttons[i]->setToggleState (i == selected, juce::dontSendNotification);
}

void ChoiceButtons::setChoiceHeight (float h)
{
    setTextHeight (*this, h);
    for (auto* b : buttons)
        setTextHeight (*b, h);
}

void ChoiceButtons::setChoiceEm (float em)
{
    setTextEm (*this, em);
    for (auto* b : buttons)
        setTextEm (*b, em);
}

int ChoiceButtons::getIdealWidth() const
{
    // a hidden choice (one the model does not offer) takes no room
    const auto f = buttonFont (*this);
    int w = 0, shown = 0;
    for (auto* b : buttons)
        if (b->isVisible())
        {
            w += (int) std::ceil (textWidth (b->getButtonText(), f)) + 20;
            ++shown;
        }
    return w + juce::jmax (0, shown - 1) * 4;
}

void ChoiceButtons::resized()
{
    const auto f = buttonFont (*this);
    float total = 0.0f;
    int shown = 0;
    std::vector<float> want;
    for (auto* b : buttons)
    {
        want.push_back (b->isVisible() ? textWidth (b->getButtonText(), f) + 20.0f : 0.0f);
        total += want.back();
        shown += b->isVisible() ? 1 : 0;
    }
    const float gap = 4.0f;
    const float avail = (float) getWidth() - gap * (float) juce::jmax (0, shown - 1);
    float x = 0.0f;
    for (int i = 0; i < buttons.size(); ++i)
    {
        if (! buttons[i]->isVisible())
            continue;
        const float w = total > 0.0f ? avail * want[(size_t) i] / total : 0.0f;
        buttons[i]->setBounds (juce::roundToInt (x), 0, juce::roundToInt (w), getHeight());
        x += w + gap;
    }
}

//==============================================================================
ViewSwitch::ViewSwitch()
{
    simpleButton.setButtonText (ko (u8"간단히"));
    simpleButton.setConnectedEdges (juce::Button::ConnectedOnRight);
    fullButton.setConnectedEdges (juce::Button::ConnectedOnLeft);
    for (auto* b : { &simpleButton, &fullButton })
    {
        setTextEm (*b, kTextEm);
        addAndMakeVisible (b);
    }
    simpleButton.onClick = [this] { if (onChange) onChange (ViewMode::simple); };
    fullButton.onClick = [this] { if (onChange) onChange (ViewMode::full); };
    show (ViewMode::simple, 0);
}

void ViewSwitch::show (ViewMode v, int numHidden)
{
    simpleButton.setToggleState (v == ViewMode::simple, juce::dontSendNotification);
    fullButton.setToggleState (v == ViewMode::full, juce::dontSendNotification);
    fullButton.setButtonText (v == ViewMode::simple && numHidden > 0 ? ko (u8"전체 (") + juce::String (numHidden) + ")" : ko (u8"전체"));
}

int ViewSwitch::widthOf (const juce::String& s) const
{
    return (int) std::ceil (textWidth (s, frameFont (kTextEm, true))) + 22;
}

int ViewSwitch::getIdealWidth() const
{
    return widthOf (simpleButton.getButtonText()) + widthOf (ko (u8"전체 (") + juce::String (kMostHidden) + ")");
}

void ViewSwitch::resized()
{
    auto r = getLocalBounds();
    simpleButton.setBounds (r.removeFromLeft (widthOf (simpleButton.getButtonText())));
    fullButton.setBounds (r);
}

//==============================================================================
Knob::Knob (const juce::String& title, double min, double max, double step, double defaultValue,
            std::function<juce::String (double)> format, double typedUnit, const juce::String& captionText)
{
    label.setText (title, juce::dontSendNotification);
    styleLabel (label, kControlEm, false, juce::Justification::centred);
    addAndMakeVisible (label);
    caption.setText (captionText, juce::dontSendNotification);
    styleLabel (caption, kHintEm, false, juce::Justification::centred);
    addChildComponent (caption);
    slider.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
    slider.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 90, 20);
    slider.valueFromTextFunction = [this, typedUnit] (const juce::String& typed)
    {
        // "80", "80 %", "+2 st", "-12,5": the number in it; without one the value stays
        double number = 0.0;
        return typedNumber (typed, number) ? number / typedUnit : slider.getValue();
    };
    slider.setRange (min, max, step);
    slider.setValue (defaultValue, juce::dontSendNotification);
    slider.setDoubleClickReturnValue (true, defaultValue);
    slider.setRotaryParameters (juce::MathConstants<float>::pi * 1.25f, juce::MathConstants<float>::pi * 2.75f, true);
    slider.textFromValueFunction = std::move (format);
    slider.updateText();
    addAndMakeVisible (slider);
}

int Knob::largeWidth (const Large& f) const
{
    return juce::jmax (f.dial + 10 + f.boxW, (int) std::ceil (textWidth (caption.getText(), frameFont (f.caption))) + 4);
}

void Knob::setLarge (const Large* f)
{
    if (f == nullptr ? ! slider.large : slider.large && *f == form)
        return;
    form = f != nullptr ? *f : Large {};
    slider.large = f != nullptr;
    slider.valueEm = f != nullptr ? f->value : kControlEm;
    label.getProperties().set ("overlay", f != nullptr);        // (it lies in the free corner of the slider)
    label.setFont (frameFont (f != nullptr ? f->name : kControlEm, f != nullptr));
    label.setJustificationType (f != nullptr ? juce::Justification::centredLeft : juce::Justification::centred);
    caption.setFont (frameFont (f != nullptr ? f->caption : kHintEm));
    caption.setVisible (f != nullptr);
    resized();
    slider.lookAndFeelChanged();            // (makes the value's box again: another font, a border or none)
}

void Knob::resized()
{
    auto r = getLocalBounds();
    if (! slider.large)
    {
        label.setBounds (r.removeFromTop (20));
        slider.setBounds (r);
        return;
    }
    // the dial at the left, the name over the value's box beside it (both around the dial's middle), the caption under all
    caption.setBounds (r.removeFromBottom (form.captionRow()));
    const int nameH = form.nameRow(), x = (getWidth() - (form.dial + 10 + form.boxW)) / 2, right = x + form.dial + 10;
    const int top = (form.dial - nameH - 2 - form.boxH) / 2;
    label.setBounds (right, top, form.boxW, nameH);
    // (the slider leaves the name free: a drag on the dial or beside it turns it, a click on the box types)
    slider.dial = { 0, 0, form.dial, form.dial };
    slider.box = { form.dial + 10, top + nameH + 2, form.boxW, form.boxH };
    slider.setBounds (x, 0, form.dial + 10 + form.boxW, form.dial);
    slider.resized();                       // (the same size, another form)
}

bool Knob::isBeingDragged() const { return slider.isHeld(); }

//==============================================================================
namespace
{
    /** A number for each drag of a control: its values are one step of the history (one count for every window: the model
        tells the drags apart by it). */
    int nextGesture()
    {
        static int last = 0;
        return ++last;
    }
}

ShareBar::ShareBar (const juce::String& n) : name (n), down (downToMiddle (frameFont (kTextEm)))
{
    setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);        // (to the right or up: more, as the knobs)
    setTextBoxStyle (juce::Slider::NoTextBox, true, 0, 0);
    setRange (0.0, 1.0, 0.01);
    setValue (1.0, juce::dontSendNotification);
    setMouseDragSensitivity (100);
    setDoubleClickReturnValue (true, 1.0);
    setScrollWheelEnabled (false);          // (the wheel scrolls the list)
    setRepaintsOnMouseActivity (true);
    setWantsKeyboardFocus (false);
}

void ShareBar::show (double share, const juce::String& text)
{
    if (isHeld())
        return;
    setValue (share, juce::dontSendNotification);
    if (text != other)
    {
        other = text;
        repaint();
    }
}

void ShareBar::mouseDoubleClick (const juce::MouseEvent& e)
{
    if (mouse::isOther (e))
        return;
    if (onReset)
        onReset();
    else
        mouse::FineSlider::mouseDoubleClick (e);
}

std::vector<juce::String> ShareBar::texts() const
{
    if (other.isNotEmpty())
        return { other };
    return { name, pct (getValue()) };
}

void ShareBar::paint (juce::Graphics& g)
{
    const auto& p = pal();
    const auto r = getLocalBounds().toFloat().reduced (0.5f);
    const auto t = texts();
    const auto font = frameFont (kTextEm);
    const auto inside = getLocalBounds().reduced (6, 0).translated (0, down);       // (the letters' ink in the middle)
    // from where to where the texts go: the name at the left and the value at the right, or one text in the middle
    using Span = juce::Range<float>;
    const float first = textWidth (t.front(), font), last = textWidth (t.back(), font), middle = inside.toFloat().getCentreX();
    const auto left = t.size() > 1 ? Span::withStartAndLength ((float) inside.getX(), first) : Span::withStartAndLength (middle - 0.5f * first, first);
    const auto right = t.size() > 1 ? Span::withStartAndLength ((float) inside.getRight() - last, last) : left;
    g.setColour (p.button);
    g.fillRoundedRectangle (r, 4.0f);
    if (const float w = r.getWidth() * (float) getValue(); w >= 1.0f)
    {
        juce::Graphics::ScopedSaveState save (g);
        juce::Path shape;
        shape.addRoundedRectangle (r, 4.0f);
        g.reduceClipRegion (shape);
        g.setColour (p.accent.withAlpha (0.24f));
        g.fillRect (r.withWidth (w));
        // where the value is: the fill alone is too faint to read it off. Behind a text only the line's two ends show, above and
        // below the letters: a line in them reads as another digit
        g.setColour (p.accent);
        const auto line = r.withWidth (w).removeFromRight (2.5f);
        const Span across (line.getX() - 1.0f, line.getRight() + 1.0f);
        if (left.intersects (across) || right.intersects (across))
        {
            const auto ends = line.expanded (0.75f, 0.0f);
            g.fillRect (ends.withHeight (2.5f));
            g.fillRect (ends.withTop (r.getBottom() - 2.5f));
        }
        else
            g.fillRect (line);
    }
    g.setColour (isMouseOverOrDragging() ? p.accent : p.panelLine);
    g.drawRoundedRectangle (r, 4.0f, 1.0f);
    g.setColour (p.text);
    g.setFont (font);
    g.drawText (t.front(), inside, t.size() > 1 ? juce::Justification::centredLeft : juce::Justification::centred, false);
    if (t.size() > 1)
        g.drawText (t.back(), inside, juce::Justification::centredRight, false);
}

//==============================================================================
TrackRow::TrackRow()
    : pitchMix (ko (u8"음정")), timingMix (ko (u8"박자")), levelMix (ko (u8"레벨")), allMix (ko (u8"믹스"))
{
    refButton.setButtonText (ko (u8"기준"));
    targetButton.setButtonText (ko (u8"보정 대상"));
    refButton.onClick = [this] { if (onRole) onRole (Role::reference); };
    targetButton.onClick = [this] { if (onRole) onRole (Role::target); };
    styleLabel (nameLabel, kNameEm, true);
    styleLabel (statusLabel, kTextEm);
    styleLabel (shareLabel, kTextEm, false, juce::Justification::centredRight);
    setTextEm (refButton, kTextEm);
    setTextEm (targetButton, kTextEm);
    setTextEm (harmonyButton, kTextEm);
    addChildComponent (harmonyButton);                     // a target's
    harmonyButton.onClick = [this]
    {
        juce::Component::SafePointer<TrackRow> safe (this);
        createHarmonyMenu().showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&harmonyButton),
                                           [safe] (int r) { if (safe != nullptr) safe->harmonyMenuChosen (r); });
    };
    nameLabel.getProperties().set ("userText", true);      // the host's track name: may be cut off with "..."
    for (auto* c : std::initializer_list<juce::Component*> { &refButton, &targetButton, &nameLabel, &statusLabel })
        addAndMakeVisible (c);
    addChildComponent (shareLabel);                        // only for targets whose share is known
    const std::pair<ShareBar*, void (*) (TrackMix&, double, const TrackMix&)> bars[] = {
        { &pitchMix, [] (TrackMix& m, double v, const TrackMix&) { m.pitch = v; } },
        { &timingMix, [] (TrackMix& m, double v, const TrackMix&) { m.timing = v; } },
        { &levelMix, [] (TrackMix& m, double v, const TrackMix&) { m.level = v; } },
        { &allMix, [] (TrackMix& m, double v, const TrackMix& from)
          {
              const double top = juce::jmax (from.pitch, from.timing, from.level);
              auto part = [&] (double x) { return top > 0.0 ? 0.01 * juce::roundToInt (100.0 * v * x / top) : v; };
              m.pitch = part (from.pitch);
              m.timing = part (from.timing);
              m.level = part (from.level);
          } } };
    for (const auto& [bar, set] : bars)
    {
        addChildComponent (bar);
        bar->onDragStart = [this]
        {
            gesture = nextGesture();
            dragged = view.mix;
        };
        bar->onValueChange = [this, b = bar, put = set]
        {
            put (view.mix, b->getValue(), dragged);
            if (onMix)
                onMix (view.mix, (b == &allMix ? ko (u8"트랙 믹스") : b->name + ko (u8" 믹스")), gesture);
        };
        bar->onDragEnd = [this] { showMix(); };
    }
    allMix.setDoubleClickReturnValue (false, 1.0);         // (its value is the largest of the three)
    allMix.onReset = [this]
    {
        const auto was = view.mix;
        view.mix = TrackMix();
        view.mix.epoch = was.epoch;
        view.mix.harmony = was.harmony;
        if (onMix)
            onMix (view.mix, ko (u8"트랙 믹스"), nextGesture());
        showMix();
    };
    setHint (allMix, ko (u8"믹스 — 이 트랙에만 적용: 100 % = 보정한 소리, 0 % = 원래 소리 (더블클릭 = 100 %, 음정·박자·레벨을 따로 조절하려면 목록을 넓히세요)"));
    setHint (pitchMix, ko (u8"음정 믹스 — 이 트랙에만 적용: 100 % = 음정 강도 그대로, 0 % = 원래 음정 (더블클릭 = 100 %)"));
    setHint (timingMix, ko (u8"박자 믹스 — 이 트랙에만 적용: 100 % = 박자 강도 그대로, 0 % = 원래 박자 (더블클릭 = 100 %)"));
    setHint (refButton, ko (u8"이 트랙을 기준으로 — 다른 모든 트랙이 이 트랙의 음정·박자를 따라갑니다 (기준은 하나)"));
    setHint (targetButton, ko (u8"이 트랙을 보정 대상으로 — 기준 트랙을 따라 음정·박자가 보정됩니다"));
    setHint (*this, selectHint());
}

/** What the bars show, and which of them. */
void TrackRow::showMix()
{
    const auto& m = view.mix;
    pitchMix.show (m.pitch);
    timingMix.show (m.timing);
    levelMix.show (m.level);
    auto percent = [] (double x) { return juce::String (juce::roundToInt (100.0 * x)); };
    const auto one = percent (m.pitch), two = percent (m.timing), three = percent (m.level);
    const auto dot = ko (u8"·");
    allMix.show (juce::jmax (m.pitch, m.timing, m.level), one == two && two == three ? juce::String() : one + dot + two + dot + three);
    for (auto* b : { &pitchMix, &timingMix, &levelMix })
        b->setVisible (hasMix() && ! narrow);
    allMix.setVisible (hasMix() && narrow);
    const auto by = view.state == TrackState::done && std::abs (view.levelDb) >= 0.05f
                        ? ko (u8" · 지금 평균 ") + (view.levelDb > 0.0f ? "+" : "") + juce::String (view.levelDb, 1) + " dB" : juce::String();
    setHint (levelMix, ko (u8"레벨 믹스 — 이 트랙에만 적용: 100 % = 레벨 맞춤 그대로, 0 % = 원래 크기 (더블클릭 = 100 %)") + by);
}

juce::PopupMenu TrackRow::createHarmonyMenu() const
{
    juce::PopupMenu m;
    m.setLookAndFeel (&getLookAndFeel());
    const auto mode = view.mix.harmony;
    const auto found = mode == harmony::Mode::automatic && view.state == TrackState::done ? harmonyFound (view) : juce::String();
    m.addItem (kHarmonyAuto, ko (u8"자동 — 기준과 비교해서 정하기") + (found.isNotEmpty() ? " (" + found + ")" : juce::String()), true,
               mode == harmony::Mode::automatic);
    m.addItem (kHarmonyDouble, ko (u8"더블 — 기준과 같은 음에 맞추기"), true, mode == harmony::Mode::off);
    m.addItem (kHarmonyVoice, ko (u8"화음 — 기준과 어울리는 음에 맞추기"), true, mode == harmony::Mode::on);
    return m;
}

void TrackRow::harmonyMenuChosen (int r)
{
    if (r < kHarmonyAuto || r > kHarmonyVoice || ! hasMix())
        return;
    const auto wanted = r == kHarmonyDouble ? harmony::Mode::off : r == kHarmonyVoice ? harmony::Mode::on : harmony::Mode::automatic;
    if (wanted == view.mix.harmony)
        return;
    view.mix.harmony = wanted;
    if (onMix)
        onMix (view.mix, ko (u8"더블·화음 선택"), nextGesture());
    update (view, selected);
}

juce::String TrackRow::selectHint() { return ko (u8"트랙을 누르면 오른쪽에 그 트랙의 음정·박자 곡선이 나옵니다"); }

juce::String narrowStateText (const TrackView& t)
{
    const auto percent = juce::String (juce::roundToInt (t.progress * 100.0f)) + "%";
    if (t.role == Role::reference)
        return isErrorState (t.state) ? ko (u8"기준 · 오류")
               : t.editedNotes > 0 ? ko (u8"기준 · 편집 ") + juce::String (t.editedNotes)
               : t.automatic ? ko (u8"기준 (자동)") : ko (u8"기준");
    switch (t.state)
    {
        case TrackState::idle:        return ko (u8"보정 대상");
        case TrackState::reading:     return ko (u8"분석 중");
        case TrackState::waiting:     return ko (u8"대기 중");
        case TrackState::analysing:   return ko (u8"분석 ") + percent;
        case TrackState::aligning:    return ko (u8"정렬 ") + percent;
        case TrackState::rendering:   return ko (u8"렌더링 ") + percent;
        case TrackState::done:
            if (t.gatedRegions > 0)
                return t.editedNotes > 0 ? ko (u8"수동 편집 ") + juce::String (t.editedNotes)
                       : t.gatedRegions < t.doneRegions ? ko (u8"일부 원본") : ko (u8"원본 재생");
            if (isFarOff (t))
                return offText (t, true);
            if (hasLostContent (t))
                return ko (u8"완료 · 잘림");
            if (t.editedNotes > 0)
                return ko (u8"완료 · 편집 ") + juce::String (t.editedNotes);
            if (const auto octave = octaveText (t, true); octave.isNotEmpty())
                return octave.startsWith (ko (u8"일부")) ? ko (u8"옥타브 차이") : octave;     // (the row is too narrow for the rest)
            if (t.harmonySteps != 0 && t.mix.harmony != harmony::Mode::off && t.harmonySeconds >= t.doubleSeconds)
                return ko (u8"완료 · ") + intervalText (t.harmonySteps);
            return ko (u8"완료");
        case TrackState::noReference:
            if (t.manualOnly)
                return t.editedNotes > 0 ? ko (u8"수동 편집 ") + juce::String (t.editedNotes) : ko (u8"수동 편집만");
            return ko (u8"기준 없음");
        case TrackState::error:
        case TrackState::readError:
        case TrackState::tooLong:
        case TrackState::longEvent:
        case TrackState::memoryLimit:
        case TrackState::refused:     return ko (u8"오류");
    }
    return {};
}

void TrackRow::setNarrow (bool n)
{
    if (narrow == n)
        return;
    narrow = n;
    refButton.setVisible (! n);
    targetButton.setVisible (! n);
    update (view, selected);
}

void TrackRow::update (const TrackView& v, bool sel)
{
    const auto mix = view.mix;
    view = v;
    selected = sel;
    for (const auto* b : { &pitchMix, &timingMix, &levelMix, &allMix })
        if (b->isHeld())
            view.mix = mix;                 // (the drag's own, whatever the state of a moment ago says)
    showMix();
    nameLabel.setText (v.name.isNotEmpty() ? v.name : ko (u8"(이름 없는 트랙)"), juce::dontSendNotification);
    fullStatus = stateText (v);
    shortStatus = stateTextWithoutSharing (v, true) + (v.sharedEvents ? ko (u8" · 공유") : juce::String());
    if (narrow)
        fullStatus = shortStatus = narrowStateText (v);
    const bool showShare = ! narrow && v.role == Role::target && v.state == TrackState::done && std::isfinite (v.matchedShare);
    shareLabel.setText (showShare ? shareText (v.matchedShare) : juce::String(), juce::dontSendNotification);
    shareLabel.setVisible (showShare);
    harmonyButton.setVisible (! narrow && v.role == Role::target);
    harmonyButton.setButtonText (harmonyButtonText (view));
    setHint (harmonyButton, harmonyHint (view));
    refButton.setToggleState (v.role == Role::reference, juce::dontSendNotification);
    targetButton.setToggleState (v.role == Role::target, juce::dontSendNotification);
    const auto& p = pal();
    nameLabel.setColour (juce::Label::textColourId, p.text);
    shareLabel.setColour (juce::Label::textColourId, p.textDim);
    const bool isError = isErrorState (v.state);
    const bool gated = v.role == Role::target && v.state == TrackState::done && v.gatedRegions > 0;
    const bool off = v.role == Role::target && v.state == TrackState::done && isFarOff (v);
    const bool lost = v.role == Role::target && v.state == TrackState::done && hasLostContent (v);
    const bool uncovered = v.role == Role::target && v.state == TrackState::done && v.uncoveredRegions > 0;
    const auto error = errorHint (v);
    const bool manualOnly = v.role == Role::target && v.state == TrackState::noReference && v.manualOnly;
    const auto octave = v.role == Role::target && v.state == TrackState::done ? octaveHint (v) : juce::String();
    statusLabel.setColour (juce::Label::textColourId,
                           isError ? p.error
                           : gated || off || lost ? p.busy
                           : v.state == TrackState::done ? p.ok
                           : (v.state == TrackState::analysing || v.state == TrackState::aligning
                              || v.state == TrackState::rendering || v.state == TrackState::reading) ? p.busy
                           : p.textDim);
    // the row's hint (its labels let the mouse through to the row): why the original plays for an error or a gated
    // state, what was cut at an event edge, which events are not corrected, what 일치도 means when it is shown, else
    // how to see the curves
    setHint (*this, error.isNotEmpty() ? error
                    : gated ? (v.editedNotes > 0 ? takeStateManualHint (v.takeState) : takeStateHint (v.takeState))
                    : off ? offHint (v) : lost ? lostHint (v) : uncovered ? uncoveredHint (v) : manualOnly ? manualOnlyHint()
                    : octave.isNotEmpty() ? octave
                    : showShare ? takeStateHint (TakeState::ok) : selectHint());
    if (narrow && error.isEmpty() && ! gated && ! off && ! lost)
    {
        // the narrow row shows a short status: its hint names the track's full state (and the share)
        const bool share = v.role == Role::target && v.state == TrackState::done && std::isfinite (v.matchedShare);
        setHint (*this, nameLabel.getText() + ": " + stateText (v) + (share ? ko (u8" · ") + shareText (v.matchedShare) : juce::String())
                            + ko (u8" — 누르면 이 트랙의 이벤트를 편집합니다"));
    }
    resized();
    repaint();
}

void TrackRow::paint (juce::Graphics& g)
{
    const auto& p = pal();
    auto r = getLocalBounds().toFloat().reduced (1.0f, 2.0f);
    g.setColour (selected ? p.accent.withAlpha (0.12f) : p.panel);
    g.fillRoundedRectangle (r, 5.0f);
    g.setColour (selected ? p.accent : p.panelLine);
    g.drawRoundedRectangle (r, 5.0f, 1.0f);
    // the track's colour
    g.setColour (view.hasColour ? view.colour : p.textDim);
    g.fillRoundedRectangle (r.withWidth (6.0f).reduced (0.0f, 4.0f).translated (4.0f, 0.0f), 2.0f);
    // progress of a target's work
    const bool busy = view.state == TrackState::analysing || view.state == TrackState::aligning
                      || view.state == TrackState::rendering || view.state == TrackState::reading;
    if (view.role == Role::target && (busy || view.state == TrackState::done))
    {
        const auto bar = juce::Rectangle<float> (14.0f, r.getBottom() - 6.0f, r.getWidth() - 22.0f, 3.0f);
        g.setColour (p.well);
        g.fillRect (bar);
        g.setColour (view.state == TrackState::done ? p.ok : p.busy);
        g.fillRect (bar.withWidth (bar.getWidth() * juce::jlimit (0.0f, 1.0f, view.state == TrackState::done ? 1.0f : view.progress)));
    }
}

void TrackRow::resized()
{
    const int w = getWidth();
    if (narrow)
    {
        const int up = hasMix() ? 2 : 0;
        nameLabel.setBounds (16, 6 - up, juce::jmax (10, w - 16 - 6), 24 - up);
        statusLabel.setBounds (16, 32 - 3 * up, juce::jmax (10, w - 16 - 6), 18);
        allMix.setBounds (15, 45, juce::jmax (10, w - 15 - 6), 20);
        statusLabel.setText (fullStatus, juce::dontSendNotification);
        return;
    }
    const int barW = juce::jmax (10, (w - 15 - 8 - 2 * 6) / 3);
    for (int i = 0; i < 3; ++i)
        (i == 0 ? pitchMix : i == 1 ? timingMix : levelMix).setBounds (15 + i * (barW + 6), 55, barW, 20);
    const int targetW = 92, refW = 58, gap = 6;
    targetButton.setBounds (w - 8 - targetW, 6, targetW, 26);
    refButton.setBounds (targetButton.getX() - gap - refW, 6, refW, 26);
    nameLabel.setBounds (16, 6, juce::jmax (10, refButton.getX() - 8 - 16), 24);
    // the status line; at its right end the harmony button and before it the share, where they leave room: the button for an error's
    // whole text, the share for the short status, or for the whole one where that tells of a problem (the button's hint has the share)
    const auto font = frameFont (kTextEm);
    const int lineY = hasMix() ? 34 : 32;
    const int fullW = (int) std::ceil (textWidth (fullStatus, font)), shortW = (int) std::ceil (textWidth (shortStatus, font));
    int right = w - 8;
    if (hasMix())
    {
        const int buttonW = (int) std::ceil (textWidth (harmonyButton.getButtonText(), buttonFont (harmonyButton))) + 16;
        const bool room = right - buttonW - 8 - 16 >= (isErrorState (view.state) ? fullW : shortW);
        harmonyButton.setVisible (room);
        if (room)
        {
            harmonyButton.setBounds (right - buttonW, 33, buttonW, 20);
            right = harmonyButton.getX() - 8;
        }
    }
    if (shareLabel.getText().isNotEmpty())
    {
        const int shareW = (int) std::ceil (textWidth (shareLabel.getText(), font)) + 4;
        const bool whole = view.gatedRegions > 0 && right - 16 >= fullW;
        const bool room = right - shareW - 8 - 16 >= (whole ? fullW : shortW);
        shareLabel.setVisible (room);
        if (room)
        {
            shareLabel.setBounds (right - shareW, lineY, shareW, 18);
            right = shareLabel.getX() - 8;
        }
    }
    const int statusW = juce::jmax (10, right - 16);
    statusLabel.setBounds (16, lineY, statusW, 18);
    statusLabel.setText (fullW <= statusW ? fullStatus : shortStatus, juce::dontSendNotification);
}

void TrackRow::mouseDown (const juce::MouseEvent& e)
{
    if (onSelect && ! mouse::isOther (e))
        onSelect();
}

//==============================================================================
TrackList::TrackList()
{
    title.setText (ko (u8"트랙 — 기준 1개, 나머지는 보정 대상"), juce::dontSendNotification);
    styleLabel (title, kSmallEm, true);
    emptyLabel.setText (ko (u8"Nazori가 들어간 이벤트가 아직 없습니다.\n기준 이벤트와 보정할 이벤트에 함께 넣으세요."),
                        juce::dontSendNotification);
    styleLabel (emptyLabel, kControlEm, false, juce::Justification::centred);
    addAndMakeVisible (title);
    addAndMakeVisible (emptyLabel);
    viewport.setViewedComponent (&content, false);
    viewport.setScrollBarsShown (true, false);
    viewport.setScrollBarThickness (8);
    addAndMakeVisible (viewport);
    addChildComponent (foldButton);         // only next to the note editor
    foldButton.onClick = [this] { if (onFold) onFold(); };
    setHint (*this, ko (u8"트랙 목록 — 기준은 하나이고, 나머지는 그 트랙의 음정·박자를 따라갑니다. 목록을 넓히면 [기준]을 다른 트랙으로 바꿀 수 있습니다"));
}

void TrackList::setTracks (const std::vector<TrackView>& tracks, int selected)
{
    while (rows.size() > (int) tracks.size())
        rows.removeLast();
    while (rows.size() < (int) tracks.size())
    {
        const int index = rows.size();
        auto* row = rows.add (new TrackRow());
        row->onRole = [this, index] (Role r) { if (onRole) onRole (index, r); };
        row->onSelect = [this, index] { if (onSelect) onSelect (index); };
        row->onMix = [this, index] (const TrackMix& m, const juce::String& what, int g) { if (onMix) onMix (index, m, what, g); };
        row->setNarrow (narrow);
        noKeyboardFocus (*row);
        content.addAndMakeVisible (row);
    }
    for (int i = 0; i < rows.size(); ++i)
        rows[i]->update (tracks[(size_t) i], i == selected);
    emptyLabel.setVisible (tracks.empty());
    if (selected != selectedRow)
    {
        selectedRow = selected;
        toShow = true;
    }
    resized();
}

bool TrackList::isInView (int row) const
{
    return juce::isPositiveAndBelow (row, rows.size()) && viewport.getViewArea().getVerticalRange().contains (rows[row]->getBounds().getVerticalRange());
}

void TrackList::setEditorMode (bool f, bool n, bool o)
{
    if (f == foldable && n == narrow && o == over)
        return;
    foldable = f;
    narrow = n;
    over = o;
    getProperties().set ("overlay", over);
    foldButton.setVisible (foldable);
    foldButton.icon = narrow ? IconButton::Icon::foldRight : IconButton::Icon::foldLeft;
    setHint (foldButton, narrow ? ko (u8"트랙 목록 넓히기 — [기준] / [보정 대상] 버튼과 전체 상태를 보여 줍니다")
                                : ko (u8"트랙 목록 좁히기 — 음 편집 칸을 넓힙니다"));
    title.setText (narrow ? ko (u8"트랙") : ko (u8"트랙 — 기준 1개, 나머지는 보정 대상"), juce::dontSendNotification);
    for (auto* r : rows)
        r->setNarrow (narrow);
    foldButton.repaint();
    resized();
}

void TrackList::paint (juce::Graphics& g)
{
    const auto& p = pal();
    title.setColour (juce::Label::textColourId, p.text);
    emptyLabel.setColour (juce::Label::textColourId, p.textDim);
    if (over)                   // (it hides what is behind it, and has an edge)
    {
        g.fillAll (p.bg);
        g.setColour (p.accent);
        g.fillRect (getLocalBounds().removeFromRight (2));
    }
    g.setColour (p.panel.withAlpha (0.6f));
    g.fillRoundedRectangle (getLocalBounds().toFloat().withTrimmedTop (26.0f).withTrimmedRight (over ? 4.0f : 0.0f), 6.0f);
}

void TrackList::resized()
{
    const bool wasInView = isInView (selectedRow);
    if (const int now = viewport.getViewPositionY(); now != placedTop)
        restTop = now;                  // (the user scrolled since)
    auto r = getLocalBounds().withTrimmedRight (over ? 4 : 0);
    auto head = r.removeFromTop (22);
    if (foldable)
        foldButton.setBounds (head.removeFromRight (26));
    title.setBounds (head.withTrimmedLeft (4));
    r.removeFromTop (4);
    viewport.setBounds (r);
    emptyLabel.setBounds (r.reduced (8));
    int height = 0;
    for (const auto* row : rows)
        height += row->idealHeight();
    const int w = r.getWidth() - (height > r.getHeight() ? viewport.getScrollBarThickness() + 2 : 0);
    content.setSize (juce::jmax (0, w), height);
    int y = 0;
    for (auto* row : rows)
    {
        row->setBounds (0, y, w, row->idealHeight());
        y += row->idealHeight();
    }
    // the list stays where the user scrolled it; the selected track is brought into view when it is newly selected, and stays there when
    // the size or the rows change (back at the size of before, the list is where it was)
    int top = restTop;
    if ((toShow || wasInView) && juce::isPositiveAndBelow (selectedRow, rows.size()) && viewport.getViewHeight() > 0)
    {
        const auto row = rows[selectedRow]->getBounds();
        const int seen = viewport.getViewHeight();
        if (row.getY() < top || row.getHeight() > seen)
            top = row.getY();
        else if (row.getBottom() > top + seen)
            top = row.getBottom() - seen;
        if (std::exchange (toShow, false))
            restTop = top;
    }
    viewport.setViewPosition (0, top);
    placedTop = viewport.getViewPositionY();
}

//==============================================================================
PlayheadLine::PlayheadLine (EditorActions& a) : actions (a)
{
    setInterceptsMouseClicks (false, false);
    getProperties().set ("overlay", true);          // (it lies over the view's drawing: the layout tests know)
    startTimer (kIdleMs);
}

void PlayheadLine::update()
{
    double told = 0.0;
    bool plays = false;
    const bool wasKnown = known, wasPlaying = playing, wasInView = isInView();
    known = actions.playPosition (told, plays);
    const double now = clock();
    if (known)
    {
        if (plays && wasKnown && wasPlaying)
        {
            const double dt = juce::jmax (0.0, now - lastMs), on = shown + dt * 0.001, off = told - on;
            shown = std::abs (off) > kJumpSeconds ? told : on + off * (1.0 - std::exp (-dt / kLeanMs));
        }
        else
            shown = told;
        playing = plays;
    }
    else
        playing = false;
    lastMs = now;
    if (playing != wasPlaying)
    {
        startTimer (playing ? fastMs : kIdleMs);
        if (isInView())
            moveTo (std::numeric_limits<float>::quiet_NaN());       // (it is drawn otherwise while the host plays)
    }
    viewMoved();
    if (playing && ! isInView() && (wasInView || ! wasPlaying) && onLeft)
        onLeft (shown);
}

void PlayheadLine::viewMoved()
{
    float at = known && xForSongTime ? xForSongTime (shown) : std::numeric_limits<float>::quiet_NaN();
    if (! (at >= 0.0f && at <= (float) getWidth()))
        at = std::numeric_limits<float>::quiet_NaN();
    moveTo (at);
}

void PlayheadLine::moveTo (float newX)
{
    const bool was = std::isfinite (x), is = std::isfinite (newX);
    if (was == is && (! is || std::abs (newX - x) < 0.35f))
        return;
    for (const float at : { x, newX })
        if (std::isfinite (at))
        {
            repaint ((int) std::floor (at) - 6, 0, 14, getHeight());
            ++numRepaints;
        }
    x = newX;
}

void PlayheadLine::paint (juce::Graphics& g)
{
    if (! isInView())
        return;
    g.setColour (pal().text.withAlpha (playing ? 0.95f : 0.6f));
    const float w = playing ? 2.0f : 1.5f, left = x - 0.5f * w;
    // (at rest on whole pixels: between two of them the line would be fainter)
    g.fillRect (juce::Rectangle<float> (playing ? left : std::round (left), 0.0f, w, (float) getHeight()));
    if (rulerTop >= 0.0f)
    {
        juce::Path head;
        head.addTriangle (x - 5.0f, rulerTop, x + 5.0f, rulerTop, x, rulerTop + 7.0f);
        g.fillPath (head);
    }
}

//==============================================================================
CurveView::CurveView (EditorActions& a) : playhead (a), actions (a)
{
    playhead.fastMs = 33;
    addAndMakeVisible (playhead);
    playhead.xForSongTime = [this] (double s) -> float
    {
        if (curves == nullptr || curves->empty() || ! std::isfinite (songStart))
            return std::numeric_limits<float>::quiet_NaN();
        const double length = (double) juce::jmax<size_t> (1, curves->size() - 1) * curves->step;
        return (float) ((s - songStart - curves->start) / length * (double) playhead.getWidth());
    };
    setHint (*this, ko (u8"음정·박자 곡선 — 파랑/진한 색: 기준, 회색: 원래, 강조색: 보정 결과. 아래 띠: 기준과의 박자 차이 (위 = 늦춤, 아래 = 당김), 배경이 진할수록 정렬을 믿을 수 있음"));
}

void CurveView::setCanSeek (bool b)
{
    if (b == canSeek)
        return;
    canSeek = b;
    setMouseCursor (b ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
    setHint (*this, b ? ko (u8"곡선 — 파랑/진한 색: 기준, 회색: 원래, 강조색: 보정 결과, 아래 띠: 박자 차이. 누르거나 끌면 재생바가 그리로 가고, 두 번 누르면 거기서부터 재생")
                      : ko (u8"음정·박자 곡선 — 파랑/진한 색: 기준, 회색: 원래, 강조색: 보정 결과. 아래 띠: 기준과의 박자 차이 (위 = 늦춤, 아래 = 당김), 배경이 진할수록 정렬을 믿을 수 있음"));
}

void CurveView::seekTo (float px, bool play)
{
    if (! canSeek || curves == nullptr || curves->empty() || ! std::isfinite (songStart) || playhead.getWidth() <= 0)
        return;
    const double length = (double) juce::jmax<size_t> (1, curves->size() - 1) * curves->step;
    const double part = juce::jlimit (0.0, 1.0, (double) (px - (float) playhead.getX()) / (double) playhead.getWidth());
    actions.setPlayPosition (juce::jmax (0.0, songStart + curves->start + part * length));
    if (play)
        actions.setPlaying (true);
}

void CurveView::resized() { playhead.setBounds (getLocalBounds().reduced (10)); }

void CurveView::setKeys (const std::vector<SongKey>& k)
{
    if (k == keys)
        return;
    keys = k;
    repaint();
}

void CurveView::setData (std::shared_ptr<const Curves> c, const juce::String& empty, double maxShift, double start)
{
    const bool moved = start != songStart && ! (std::isnan (start) && std::isnan (songStart));
    if (c == source && empty == emptyText && maxShift == maxShiftMs && ! moved)
        return;
    songStart = start;
    if (c != source)
    {
        curves = nullptr;
        if (c != nullptr)
        {
            auto shown = std::make_shared<Curves> (*c);
            for (auto* line : { &shown->reference, &shown->target, &shown->corrected })
                hideStrays (*line, shown->start, shown->step, [] (double, double, float) { return false; });
            curves = std::move (shown);
        }
        source = std::move (c);
    }
    emptyText = empty;
    maxShiftMs = maxShift;
    playhead.viewMoved();
    repaint();
}

void CurveView::paint (juce::Graphics& g)
{
    const auto& p = pal();
    auto area = getLocalBounds().toFloat();
    g.setColour (p.panel);
    g.fillRoundedRectangle (area, 6.0f);
    g.setColour (p.panelLine);
    g.drawRoundedRectangle (area.reduced (0.5f), 6.0f, 1.0f);
    lastPointsDrawn = 0;

    auto finiteRange = [] (const std::vector<float>& v, float& lo, float& hi)
    {
        for (float x : v)
            if (std::isfinite (x))
            {
                lo = juce::jmin (lo, x);
                hi = juce::jmax (hi, x);
            }
    };
    float lo = 1.0e9f, hi = -1.0e9f;
    if (curves != nullptr)
    {
        finiteRange (curves->reference, lo, hi);
        finiteRange (curves->target, lo, hi);
        finiteRange (curves->corrected, lo, hi);
    }
    if (curves == nullptr || curves->empty() || lo > hi)
    {
        g.setColour (p.textDim);
        g.setFont (frameFont (kControlEm));
        g.drawFittedText (emptyText, getLocalBounds().reduced (24, 6), juce::Justification::centred, 4, 1.0f);
        return;
    }

    auto plot = area.reduced (10.0f);
    auto shiftStrip = plot.removeFromBottom (34.0f);
    plot.removeFromBottom (6.0f);

    // y: cents, at least an octave span, padded
    const float mid = 0.5f * (lo + hi);
    const float span = juce::jmax (600.0f, hi - lo + 300.0f);
    lo = mid - span * 0.5f;
    hi = mid + span * 0.5f;
    auto yOf = [&] (float cents) { return plot.getBottom() - (cents - lo) / (hi - lo) * plot.getHeight(); };

    // grid: semitones faint, octaves stronger
    for (int c = (int) std::ceil (lo / 100.0f) * 100; c <= (int) hi; c += 100)
    {
        g.setColour (c % 1200 == 0 ? p.panelLine : p.grid);
        g.drawHorizontalLine (juce::roundToInt (yOf ((float) c)), plot.getX(), plot.getRight());
    }

    const auto& cv = *curves;
    const size_t n = cv.size();
    const double t0 = cv.start, t1 = cv.start + (double) juce::jmax<size_t> (1, n - 1) * cv.step;
    const int columns = juce::jmax (1, (int) plot.getWidth());
    auto xOf = [&] (double t) { return (float) ((t - t0) / (t1 - t0)); };

    // the song's keys: a line where one begins, and its name (under the curves)
    lastKeyLines = lastKeyNames = 0;
    if (! keys.empty() && std::isfinite (songStart))
    {
        const auto font = frameFont (kSmallEm, true);
        float free = plot.getX();                                       // up to where a name stands
        for (size_t i = 0; i < keys.size(); ++i)
        {
            const double from = i == 0 ? -1.0e9 : keys[i].start - songStart;
            const double to = i + 1 < keys.size() ? keys[i + 1].start - songStart : 1.0e9;
            if (to <= t0 || from >= t1)
                continue;
            float x = plot.getX();
            if (from > t0)
            {
                x += xOf (from) * plot.getWidth();
                g.setColour (p.accent.withAlpha (0.8f));
                g.drawVerticalLine (juce::roundToInt (x), plot.getY(), plot.getBottom());
                ++lastKeyLines;
            }
            const auto text = songKeyName (keys[i]);
            const float w = textWidth (text, font) + 6.0f;
            if (x + 6.0f < free || x + 6.0f + w > plot.getRight())
                continue;                                               // (no room: the header has them all)
            g.setColour (p.text);
            g.setFont (font);
            g.drawText (text, juce::Rectangle<float> (x + 6.0f, plot.getY() + 1.0f, w, 18.0f), juce::Justification::centredLeft, false);
            free = x + 6.0f + w + 4.0f;
            ++lastKeyNames;
        }
    }

    // min / max per pixel column (at most one vertical stroke per column and curve), broken at unvoiced gaps that
    // span at least one whole column (a gap inside one column is narrower than a pixel)
    // mask (optional): only the points where it is set are drawn (the others count as gaps)
    auto drawCurve = [&] (const std::vector<float>& v, bool shifted, juce::Colour colour, float thickness,
                          const std::vector<uint8_t>* mask = nullptr)
    {
        juce::Path path;
        int col = -1;
        float cMin = 0.0f, cMax = 0.0f;
        bool have = false, open = false, gap = false;
        auto flush = [&]
        {
            if (! have)
                return;
            const float x = plot.getX() + (float) col + 0.5f;
            if (! open)
            {
                path.startNewSubPath (x, yOf (cMax));
                open = true;
            }
            else
                path.lineTo (x, yOf (cMax));
            if (cMin != cMax)
                path.lineTo (x, yOf (cMin));
            ++lastPointsDrawn;
            have = false;
        };
        for (size_t k = 0; k < v.size(); ++k)
        {
            const float y = v[k];
            if (! std::isfinite (y) || (mask != nullptr && (k >= mask->size() || (*mask)[k] == 0)))
            {
                gap = true;
                continue;
            }
            // the corrected pitch sits where the plan puts the content: t + applied (0 while the plan is the identity)
            const double t = cv.start + (double) k * cv.step + (shifted && k < cv.applied.size() ? (double) cv.applied[k] : 0.0);
            const int c = juce::jlimit (0, columns - 1, (int) (xOf (t) * (float) columns));
            if (have && c == col)
            {
                cMin = juce::jmin (cMin, y);
                cMax = juce::jmax (cMax, y);
                gap = false;
                continue;
            }
            flush();
            if (gap && c > col + 1)
                open = false;          // a visible gap: start a new piece
            gap = false;
            col = c;
            cMin = cMax = y;
            have = true;
        }
        flush();
        g.setColour (colour);
        strokeCurve (g, path, thickness);
    };
    // the corrected curve only on the spans where it differs from the original (pitch shifted or moved), one point
    // more on each side so a span joins the original it leaves; elsewhere (everywhere while the engine's plan is the
    // identity) it is the original, which stays visible in its own colour
    std::vector<uint8_t> differs (cv.corrected.size(), 0);
    size_t nDiffer = 0;
    for (size_t k = 0; k < cv.corrected.size(); ++k)
    {
        const float c = cv.corrected[k], o = k < cv.target.size() ? cv.target[k] : c;
        const bool d = (std::isfinite (c) != std::isfinite (o)) || (std::isfinite (c) && c != o)
                       || (k < cv.applied.size() && cv.applied[k] != 0.0f);
        if (d)
        {
            for (size_t j = (k > 0 ? k - 1 : 0); j <= k + 1 && j < differs.size(); ++j)
                differs[j] = 1;
            ++nDiffer;
        }
    }
    drawCurve (cv.target, false, p.target, 2.0f);
    drawCurve (cv.reference, false, p.reference, 2.2f);
    lastCorrectedDrawn = false;
    lastCorrectedPoints = 0;
    if (nDiffer > 0)
    {
        const int before = lastPointsDrawn;
        drawCurve (cv.corrected, true, p.corrected, 2.4f, &differs);
        lastCorrectedPoints = lastPointsDrawn - before;
        lastCorrectedDrawn = lastCorrectedPoints > 0;
    }

    // timing strip: the alignment's displacement (how far the target is from the reference, ms, +-maxShift), on a
    // background shaded by the alignment's confidence per pixel column (the strongest in the column); where the plan
    // moves the content (applied, 0 while it is the identity) a line in the corrected colour over it
    g.setColour (p.well);
    g.fillRoundedRectangle (shiftStrip, 3.0f);
    lastShadedColumns = 0;
    if (! cv.confidence.empty())
    {
        std::vector<float> colConf ((size_t) columns, 0.0f);
        auto columnOf = [&] (size_t k) { return juce::jlimit (0, columns, (int) (xOf (cv.start + (double) k * cv.step) * (float) columns)); };
        for (size_t k = 0; k < cv.confidence.size(); ++k)
        {
            const float v = cv.confidence[k];
            if (! (v > 0.0f))
                continue;
            // a point reaches to the next one (a short event in a wide window has fewer points than columns: no stripes)
            const int c = juce::jmin (columns - 1, columnOf (k)), end = juce::jmin (columns, juce::jmax (c + 1, columnOf (k + 1)));
            for (int i = c; i < end; ++i)
                colConf[(size_t) i] = juce::jmax (colConf[(size_t) i], juce::jmin (1.0f, v));
        }
        // runs of columns with the same shade (quantised to 16 steps) are filled as one rectangle
        int c0 = 0;
        while (c0 < columns)
        {
            const int q = juce::roundToInt (colConf[(size_t) c0] * 16.0f);
            int c1 = c0 + 1;
            while (c1 < columns && juce::roundToInt (colConf[(size_t) c1] * 16.0f) == q)
                ++c1;
            if (q > 0)
            {
                g.setColour (p.accent.withAlpha (0.03f + 0.17f * (float) q / 16.0f));
                g.fillRect (juce::Rectangle<float> (plot.getX() + (float) c0, shiftStrip.getY() + 1.0f, (float) (c1 - c0),
                                                    shiftStrip.getHeight() - 2.0f));
                lastShadedColumns += c1 - c0;
            }
            c0 = c1;
        }
    }
    g.setColour (p.panelLine);
    g.drawHorizontalLine (juce::roundToInt (shiftStrip.getCentreY()), shiftStrip.getX(), shiftStrip.getRight());
    lastStripLines = 0;
    lastStripPoints = 0;
    // min / max per pixel column, like the pitch curves, so a short excursion stays visible in a long window
    auto strokeStrip = [&] (const std::vector<float>& v, juce::Colour colour, float thickness)
    {
        juce::Path d;
        const float half = shiftStrip.getHeight() * 0.5f - 2.0f;
        const float scale = (float) (1000.0 / juce::jmax (1.0, maxShiftMs));
        auto yOfShift = [&] (float s) { return shiftStrip.getCentreY() - juce::jlimit (-1.0f, 1.0f, s * scale) * half; };
        int col = -1;
        float vMin = 0.0f, vMax = 0.0f;
        bool have = false, started = false;     // (juce::Path::isEmpty () stays true after a lone startNewSubPath)
        auto flush = [&]
        {
            if (! have)
                return;
            const float x = plot.getX() + (float) col + 0.5f;
            if (! started)
                d.startNewSubPath (x, yOfShift (vMax));
            else
                d.lineTo (x, yOfShift (vMax));
            if (vMin != vMax)
                d.lineTo (x, yOfShift (vMin));
            started = true;
            ++lastStripPoints;
            have = false;
        };
        for (size_t k = 0; k < v.size(); ++k)
        {
            if (! std::isfinite (v[k]))
                continue;
            const int c = juce::jlimit (0, columns - 1, (int) (xOf (cv.start + (double) k * cv.step) * (float) columns));
            if (have && c == col)
            {
                vMin = juce::jmin (vMin, v[k]);
                vMax = juce::jmax (vMax, v[k]);
                continue;
            }
            flush();
            col = c;
            vMin = vMax = v[k];
            have = true;
        }
        flush();
        g.setColour (colour);
        g.strokePath (d, juce::PathStrokeType (thickness));
        if (started)
            ++lastStripLines;
    };
    if (! cv.displacement.empty())
        strokeStrip (cv.displacement, p.textDim, 2.0f);
    bool anyApplied = false;
    for (float a : cv.applied)
        anyApplied = anyApplied || (std::isfinite (a) && a != 0.0f);
    if (anyApplied)
        strokeStrip (cv.applied, p.corrected, 2.0f);
}

//==============================================================================
juce::PopupMenu createSettingsMenu (juce::LookAndFeel& look, float currentScale, int follow, float shownScale)
{
    const auto cur = currentTheme();
    juce::PopupMenu m;
    m.setLookAndFeel (&look);
    m.addSectionHeader ("Theme");
    m.addItem (kMenuThemeSakura, "Sakura", true, cur == ThemeId::Sakura);
    m.addItem (kMenuThemeDark, "Dark", true, cur == ThemeId::Dark);
    m.addSeparator();
    m.addSectionHeader ("UI Scale");
    for (int i = 0; i < (int) std::size (kScales); ++i)
        m.addItem (kMenuScaleBase + i, juce::String (juce::roundToInt (kScales[i] * 100.0f)) + " %", true,
                   std::abs (currentScale - kScales[i]) < 0.01f);
    if (shownScale > 0.0f && shownScale < currentScale - 0.005f)
        m.addItem (kMenuShown, ko (u8"창 크기에 맞춰 ") + juce::String (juce::roundToInt (shownScale * 100.0f)) + ko (u8" %로 표시 중"), false, false);
    if (follow >= 0)
    {
        m.addSeparator();
        m.addItem (kMenuFollow, ko (u8"재생 위치 따라가기"), true, follow == 1);
    }
    return m;
}

void settingsMenuChosen (ThemeManager& theme, int r)
{
    if (r == kMenuThemeSakura)      theme.setTheme (ThemeId::Sakura);
    else if (r == kMenuThemeDark)   theme.setTheme (ThemeId::Dark);
    else if (r == kMenuFollow)      theme.setFollowPlayback (! theme.getFollowPlayback());
    else if (r >= kMenuScaleBase && r < kMenuScaleBase + (int) std::size (kScales))
        theme.setScale (kScales[r - kMenuScaleBase]);
}

//==============================================================================
int HintBar::maxLines() const { return juce::jmax (1, getHeight() / lineOf (kHintEm)); }

juce::StringArray HintBar::linesOf (const juce::String& text) const
{
    const auto letters = getFont();
    juce::StringArray lines;
    juce::String line;
    for (const auto& word : juce::StringArray::fromTokens (text, " ", {}))
    {
        const auto longer = line.isEmpty() ? word : line + " " + word;
        if (line.isNotEmpty() && textWidth (longer, letters) > (float) getWidth())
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

bool HintBar::fits (const juce::String& text) const
{
    const auto lines = linesOf (text);
    for (const auto& line : lines)
        if (textWidth (line, getFont()) > (float) getWidth())
            return false;
    return lines.size() <= maxLines();
}

void HintBar::paint (juce::Graphics& g)
{
    auto lines = linesOf (getText());
    if (lines.isEmpty())
        return;
    // (what does not fit, a long name of a track in it, ends in "...")
    for (const int most = maxLines(); lines.size() > most;)
    {
        const auto last = lines[lines.size() - 1];
        lines.remove (lines.size() - 1);
        lines.set (lines.size() - 1, lines[lines.size() - 1] + " " + last);
    }
    g.setColour (findColour (juce::Label::textColourId));
    g.setFont (getFont());
    const int h = lineOf (kHintEm);
    int y = (getHeight() - h * lines.size()) / 2;
    for (const auto& line : lines)
    {
        g.drawText (line, 0, y, getWidth(), h, juce::Justification::centredLeft, true);
        y += h;
    }
}

//==============================================================================
MainView::MainView (EditorActions& a)
    : curveView (a),
      timingKnob (ko (u8"박자 강도"), 0.0, 1.0, 0.01, 1.0, pct, 100.0, ko (u8"기준 박자에 얼마나 맞출지")),
      pitchKnob (ko (u8"음정 강도"), 0.0, 1.0, 0.01, 1.0, pct, 100.0, ko (u8"기준 음정에 얼마나 맞출지")),
      levelKnob (ko (u8"레벨 맞춤"), 0.0, 1.0, 0.01, 1.0, pct, 100.0, ko (u8"기준 크기에 얼마나 맞출지")),
      detailKnob (ko (u8"디테일"), 0.0, 1.0, 0.01, 0.0, pct, 100.0),
      transposeKnob (ko (u8"조옮김"), -12.0, 12.0, 1.0, 0.0,
                     [] (double v) { const int s = juce::roundToInt (v); return (s > 0 ? "+" : "") + juce::String (s) + " st"; }),
      fineKnob (ko (u8"미세 조율"), -100.0, 100.0, 1.0, 0.0,
                [] (double v) { const int s = juce::roundToInt (v); return (s > 0 ? "+" : "") + juce::String (s) + " cent"; }),
      maxShiftKnob (ko (u8"최대 이동"), 20.0, 500.0, 1.0, 250.0, [] (double v) { return juce::String (juce::roundToInt (v)) + " ms"; }),
      timingTolKnob (ko (u8"박자 허용 오차"), 0.0, 100.0, 1.0, 15.0, [] (double v) { return juce::String (juce::roundToInt (v)) + " ms"; }),
      pitchTolKnob (ko (u8"음정 허용 오차"), 0.0, 50.0, 1.0, 10.0, [] (double v) { return juce::String (juce::roundToInt (v)) + " cent"; }),
      octaveChoice ({ ko (u8"자동"), ko (u8"그대로") }),
      matchChoice ({ ko (u8"전부"), ko (u8"유니즌만") }),
      flexChoice ({ ko (u8"좁게"), ko (u8"보통"), ko (u8"넓게") }),
      compareChoice ({ ko (u8"원본"), ko (u8"자동"), ko (u8"최종") }),
      undoButton (IconButton::Icon::undo), redoButton (IconButton::Icon::redo), playButton (IconButton::Icon::play),
      actions (a)
{
    // the note editor (DESIGN_edit 8): hidden until the model has an event for it; laid out even while hidden
    notePanel = std::make_unique<NoteEditorPanel> (a);
    addChildComponent (*notePanel);
    for (auto* c : std::initializer_list<juce::Component*> { &compareChoice, &undoButton, &redoButton, &openEditorButton, &playButton })
        addChildComponent (c);
    playButton.onClick = [this]
    {
        double at = 0.0;
        bool plays = false;
        actions.setPlaying (! (actions.playPosition (at, plays) && plays));
    };
    compareChoice.setSize (compareChoice.getIdealWidth(), 34);
    compareChoice.onChange = [this] (int i) { actions.setCompareMode (i); };
    undoButton.onClick = [this] { notePanel->canvas.showNotice ({}); actions.undo(); takeKeys(); };
    redoButton.onClick = [this] { notePanel->canvas.showNotice ({}); actions.redo(); takeKeys(); };
    addAndMakeVisible (historyKeys);
    historyKeys.onKey = [this] (const juce::KeyPress& k) { return historyKey (k); };
    notePanel->canvas.onApplied = [this] { takeKeys(); };
    openEditorButton.setButtonText (ko (u8"음 편집"));
    openEditorButton.onClick = [this] { setNoteEditorOpen (true); };
    notePanel->onClose = [this] { setNoteEditorOpen (false); };
    notePanel->canvas.followsPlayback = [this] { return theme->getFollowPlayback(); };
    trackList.onFold = [this]
    {
        auto& wide = listHasRoom ? listExpanded : listOver;
        wide = ! wide;
        resized();
    };
    setHint (compareChoice, ko (u8"원본 / 자동 / 최종 (1 / 2 / 3) — 녹음 그대로 / 자동 보정만 / 자동 보정과 손 편집을 함께 들려줍니다"));
    setHint (openEditorButton, ko (u8"음 편집 — 고른 이벤트의 음을 손으로 고치는 편집 화면을 엽니다"));

    titleLabel.setText ("Nazori", juce::dontSendNotification);
    styleLabel (titleLabel, 19.5f, true);
    styleLabel (subtitleLabel, kSmallEm);
    subtitleLabel.setInterceptsMouseClicks (true, false);   // hovered: its hint (an engine that corrects nothing yet)
    styleLabel (statusLabel, kSmallEm, true);
    statusLabel.setInterceptsMouseClicks (true, false);     // hovered: its hint (a gated state explained)
    compareButton.setButtonText (ko (u8"원본 듣기 (A/B)"));
    compareButton.setClickingTogglesState (true);
    compareButton.onClick = [this] { actions.setCompare (compareButton.getToggleState()); };

    for (auto* l : { &legendRef, &legendTarget, &legendCorrected })
        styleLabel (*l, kSmallEm, true, juce::Justification::centredRight);
    legendRef.setText (ko (u8"— 기준"), juce::dontSendNotification);
    legendTarget.setText (ko (u8"— 원래"), juce::dontSendNotification);
    legendCorrected.setText (ko (u8"— 보정"), juce::dontSendNotification);

    mainTitle.setText (ko (u8"기본"), juce::dontSendNotification);
    advancedTitle.setText (ko (u8"고급"), juce::dontSendNotification);
    styleLabel (mainTitle, kSmallEm, true);
    styleLabel (advancedTitle, kSmallEm, true);
    octaveLabel.setText (ko (u8"옥타브"), juce::dontSendNotification);
    matchLabel.setText (ko (u8"매칭"), juce::dontSendNotification);
    flexLabel.setText (ko (u8"늘이기 범위"), juce::dontSendNotification);
    protectLabel.setText (ko (u8"자음·숨 보호"), juce::dontSendNotification);
    for (auto* l : { &octaveLabel, &matchLabel, &flexLabel, &protectLabel })
        styleLabel (*l, kControlEm, false, juce::Justification::centred);

    linkButton.setButtonText (ko (u8"연동"));
    linkButton.setClickingTogglesState (true);
    protectButton.setClickingTogglesState (true);
    rowToggle.setButtonText (ko (u8"고급 >"));
    rowToggle.onClick = [this]
    {
        showAdvanced = ! showAdvanced;
        resized();
    };

    // the Simple view
    viewSwitch.onChange = [this] (ViewMode v) { theme->setView (v); };
    editButton.setButtonText (ko (u8"음 편집"));
    editButton.onClick = [this] { setNoteEditorOpen (! editorOpen); };
    listenButton.setToggleState (true, juce::dontSendNotification);
    listenButton.onClick = [this]
    {
        if (showsNoteEditor())
            actions.setCompareMode (2);
        else
            actions.setCompare (false);
    };
    linkCaption.setText (ko (u8"함께 움직이기"), juce::dontSendNotification);
    editCaption.setText (ko (u8"음을 하나씩 손으로 고치기"), juce::dontSendNotification);
    for (auto* l : { &linkCaption, &editCaption })
        styleLabel (*l, kHintEm, false, juce::Justification::centred);
    for (auto* c : std::initializer_list<juce::Component*> { &editButton, &listenButton, &keyButton, &linkCaption, &editCaption })
        addChildComponent (c);

    styleLabel (hintLabel, kHintEm);
    styleLabel (versionLabel, kSmallEm, false, juce::Justification::centredRight);
    versionLabel.setText (juce::String (JucePlugin_Name) + " " + JucePlugin_VersionString, juce::dontSendNotification);
    for (auto* b : { &compareButton, &linkButton, &protectButton, &rowToggle, &editButton, &openEditorButton, &listenButton, &keyButton })
        setTextEm (*b, kControlEm);
    for (auto* c : { &compareChoice, &octaveChoice, &matchChoice, &flexChoice })
        c->setChoiceEm (kControlEm);

    for (auto* c : std::initializer_list<juce::Component*> {
             &titleLabel, &subtitleLabel, &statusLabel, &compareButton, &viewSwitch, &gearButton, &trackList, &curveView,
             &legendRef, &legendTarget, &legendCorrected, &mainTitle, &advancedTitle,
             &timingKnob, &linkButton, &pitchKnob, &levelKnob, &detailKnob, &octaveLabel, &octaveChoice, &transposeKnob, &fineKnob,
             &matchLabel, &matchChoice, &maxShiftKnob, &timingTolKnob, &pitchTolKnob, &flexLabel, &flexChoice,
             &protectLabel, &protectButton, &hintLabel, &versionLabel })
        addAndMakeVisible (c);
    addChildComponent (rowToggle);      // only in the compact layout

    // edits
    auto knobEdit = [this] (Knob& k, std::function<void (Params&, double)> set)
    {
        auto nextStep = [this, &k]
        {
            const double now = clock();
            if (gestureKnob != &k || now - gestureMs > kGestureMs || gesture == 0)
            {
                gesture = nextGesture();
                gestureStart = shown;
            }
            gestureKnob = &k;
            gestureMs = now;
        };
        auto held = std::make_shared<bool> (false);
        k.slider.onDragStart = [nextStep, held] { nextStep(); *held = true; };
        k.slider.onDragEnd = [this, held] { *held = false; gestureMs = clock(); };
        k.slider.onValueChange = [this, &k, set, nextStep, held]
        {
            if (! *held)
                nextStep();
            Params p = shown;
            set (p, k.slider.getValue());
            sendParams (p, k.label.getText(), gesture);
        };
    };
    // linked: the other knob goes as far as this one, counted from where both were when the drag (or the turn of the wheel) began:
    // it may wait at its end for a while, and the difference is still there on the way back
    knobEdit (timingKnob, [this] (Params& p, double v)
    {
        if (p.link)
            p.pitchAmount = juce::jlimit (0.0, 1.0, gestureStart.pitchAmount + (v - gestureStart.timingAmount));
        p.timingAmount = v;
    });
    knobEdit (pitchKnob, [this] (Params& p, double v)
    {
        if (p.link)
            p.timingAmount = juce::jlimit (0.0, 1.0, gestureStart.timingAmount + (v - gestureStart.pitchAmount));
        p.pitchAmount = v;
    });
    knobEdit (levelKnob, [] (Params& p, double v) { p.levelAmount = v; });
    knobEdit (detailKnob, [] (Params& p, double v) { p.detail = v; });
    knobEdit (transposeKnob, [] (Params& p, double v) { p.transpose = juce::roundToInt (v); });
    knobEdit (fineKnob, [] (Params& p, double v) { p.fineCents = v; });
    knobEdit (maxShiftKnob, [] (Params& p, double v) { p.maxShiftMs = v; });
    knobEdit (timingTolKnob, [] (Params& p, double v) { p.timingTolMs = v; });
    knobEdit (pitchTolKnob, [] (Params& p, double v) { p.pitchTolCents = v; });
    linkButton.onClick = [this] { Params p = shown; p.link = linkButton.getToggleState(); sendParams (p, linkButton.getButtonText()); };
    protectButton.onClick = [this] { Params p = shown; p.protect = protectButton.getToggleState(); sendParams (p, protectLabel.getText()); };
    octaveChoice.onChange = [this] (int i) { Params p = shown; p.octave = i == 1 ? OctaveMode::keep : OctaveMode::automatic; sendParams (p, octaveLabel.getText()); };
    matchChoice.onChange = [this] (int i) { Params p = shown; p.matchMode = i == 1 ? MatchMode::unisonOnly : MatchMode::all; sendParams (p, matchLabel.getText()); };
    flexChoice.onChange = [this] (int i) { Params p = shown; p.flexibility = (Flexibility) i; sendParams (p, flexLabel.getText()); };

    trackList.onRole = [this] (int i, Role r) { actions.setTrackRole (i, r); };
    trackList.onSelect = [this] (int i) { actions.selectTrack (i); };
    trackList.onMix = [this] (int i, const TrackMix& m, const juce::String& what, int step)
    {
        actions.setTrackMix (i, m, what, step);
        takeKeys();
    };
    keyButton.onClick = [this]
    {
        juce::Component::SafePointer<MainView> safe (this);
        createKeyMenu().showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&keyButton),
                                       [safe] (int r) { if (safe != nullptr) safe->keyMenuChosen (r); });
    };
    gearButton.onClick = [this]
    {
        juce::Component::SafePointer<MainView> safe (this);
        createSettingsMenu().showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&gearButton),
                                            [safe] (int r) { if (safe != nullptr) safe->settingsMenuChosen (r); });
    };

    // hint bar texts (Windows key names; a Mac shows Cmd / Option)
    const auto dbl = ko (u8" (더블클릭 = 기본값)"), typed = ko (u8" (더블클릭 = 기본값, 숫자를 누르면 입력)");
    setHint (viewSwitch.simpleButton, ko (u8"간단히 — 자주 쓰는 것만 크게 보여 줍니다. 다른 설정은 그대로 남아 있습니다"));
    setHint (compareButton, ko (u8"A/B — 켜 두면 보정 전 원본을 들려줍니다. 설정과 결과는 그대로 남습니다"));
    setHint (timingKnob, ko (u8"박자 강도 — 0 % = 박자를 그대로, 100 % = 기준 박자에 맞춤 (최대 이동까지)") + typed);
    setHint (pitchKnob, ko (u8"음정 강도 — 0 % = 음정을 그대로, 100 % = 기준 음정에 맞춤") + typed);
    setHint (levelKnob, ko (u8"레벨 맞춤 — 0 % = 녹음한 크기 그대로, 100 % = 구절마다 기준 트랙의 크기에 맞춤") + typed);
    setHint (linkButton, ko (u8"연동 — 켜면 박자 강도와 음정 강도가 같은 만큼 함께 움직입니다"));
    setHint (detailKnob, ko (u8"디테일 — 0 % = 내 비브라토와 잔떨림은 그대로, 100 % = 기준의 비브라토까지 옮겨옴") + dbl);
    setHint (octaveChoice, ko (u8"옥타브 — 자동 = 기준과 가장 가까운 옥타브에 맞춤, 그대로 = 옥타브를 옮기지 않음"));
    setHint (transposeKnob, ko (u8"조옮김 — 기준이 다른 키일 때, 옥타브를 맞춘 뒤 반음 단위로 더 옮김: +7 = 기준보다 7반음 위 (-12 ~ +12)") + dbl);
    setHint (fineKnob, ko (u8"미세 조율 — 보정된 음정 전체를 센트 단위로 올리거나 내림 (-100 ~ +100, 100센트 = 반음). 음 하나만 옮기려면 음 편집의 [센트]") + dbl);
    setHint (matchChoice, ko (u8"매칭 — 전부 = 7반음까지 차이를 보정, 유니즌만 = 1반음 넘는 차이(화음·애드리브)는 그대로 둠"));
    setHint (maxShiftKnob, ko (u8"최대 이동 — 박자를 옮기는 한계 (20 ~ 500 ms)") + dbl);
    setHint (timingTolKnob, ko (u8"박자 허용 오차 T — T/2보다 작은 어긋남은 그대로, 1.5 T보다 크면 끝까지 맞춤, 그 사이는 부드럽게 (0 = 끔)") + dbl);
    setHint (pitchTolKnob, ko (u8"음정 허용 오차 T — T/2보다 작은 음정 차이는 그대로, 1.5 T보다 크면 끝까지 맞춤, 그 사이는 부드럽게 (0 = 끔)") + dbl);
    setHint (flexChoice, ko (u8"늘이기 범위 — 모음을 늘이고 줄일 수 있는 폭 (좁게 0.8~1.25배 / 보통 0.67~1.5배 / 넓게 0.5~2배)"));
    setHint (protectButton, ko (u8"자음·숨 보호 — 켜면 자음, 짧은 숨, 소리 시작 30 ms는 늘이지 않고 옮기기만 합니다 (긴 숨은 가운데만 늘어남)"));
    setHint (rowToggle, ko (u8"창이 낮을 때: 기본 설정과 고급 설정을 번갈아 보여 줍니다"));
    setHint (legendRef, ko (u8"기준 — 기준 트랙의 음정 (화음을 부른 곳에서는 화음 간격만큼 옮긴 음정)"));
    setHint (legendTarget, ko (u8"원래 — 고른 트랙을 녹음한 그대로의 음정"));
    setHint (legendCorrected, ko (u8"보정 — 고른 트랙을 보정한 뒤의 음정 (원래와 다른 곳만 그립니다)"));
    setHint (mainTitle, ko (u8"기본 — 기준에 얼마나 맞출지, 옥타브와 조옮김"));
    setHint (advancedTitle, ko (u8"고급 — 박자를 옮기는 한계, 그대로 두는 오차, 늘이는 범위와 보호, 맞출 음의 범위"));
    // a name or a few words beside a control say what the control says
    for (const auto& [text, control] : { std::pair<juce::Label*, juce::Component*> { &octaveLabel, &octaveChoice }, { &matchLabel, &matchChoice },
                                         { &flexLabel, &flexChoice }, { &protectLabel, &protectButton }, { &linkCaption, &linkButton } })
        setHint (*text, control->getProperties()["hint"].toString());
    for (auto* l : { &legendRef, &legendTarget, &legendCorrected, &mainTitle, &advancedTitle, &octaveLabel, &matchLabel, &flexLabel, &protectLabel,
                     &linkCaption, &editCaption })
        l->setInterceptsMouseClicks (true, false);          // (hovered: its hint)

    // the keyboard focus: the note view takes it (a click in it); a click anywhere else leaves it where it is, but for
    // changes: after one the window has it (takeKeys)
    noKeyboardFocus (*this);
    setMouseClickGrabsKeyboardFocus (false);

    theme->addChangeListener (this);
    lastScale = shownScale = theme->getScale();
    refreshGearHint();
    // the Simple view opens on the curves, 음 편집 a click away; the full one on the note editor, as it always did (after that
    // the window keeps what is open, whichever view it shows)
    editorOpen = theme->getView() == ViewMode::full;
    setSize (kDefaultWidth, kDefaultHeight);
    applyTheme();
    refreshControls();
    showView();
    refreshStatus();
    hintLabel.setText (hintFor (nullptr), juce::dontSendNotification);
    startTimerHz (10);
}

MainView::~MainView()
{
    stopTimer();
    theme->removeChangeListener (this);
}

void MainView::sendParams (const Params& p, const juce::String& what, int step)
{
    shown = p.clamped();
    refreshControls();
    actions.changeParams (shown, what, step);
    takeKeys();
}

void MainView::takeKeys()
{
    auto* focused = juce::Component::getCurrentlyFocusedComponent();
    if (isShowing() && (focused == nullptr || ! (focused == this || isParentOf (focused))))
        historyKeys.grabKeyboardFocus();
}

bool MainView::historyKey (const juce::KeyPress& k)
{
    const auto mods = k.getModifiers();
    int code = k.getKeyCode();
    if (code >= 'a' && code <= 'z')
        code -= 'a' - 'A';
    const bool deletes = code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey;
    if (! mods.isCommandDown() || mods.isAltDown() || ! (code == 'Z' || code == 'Y' || deletes))
        return false;
    if (showsNoteEditor())
        return notePanel->canvas.keyCommand (k);
    if (deletes)
        return false;                           // (no edits are shown)
    if (code == 'Y' || mods.isShiftDown())
        actions.redo();
    else
        actions.undo();
    return true;
}

void MainView::setState (const ViewState& s)
{
    const bool dragging = timingKnob.isBeingDragged() || pitchKnob.isBeingDragged() || levelKnob.isBeingDragged() || detailKnob.isBeingDragged()
                          || transposeKnob.isBeingDragged() || fineKnob.isBeingDragged() || maxShiftKnob.isBeingDragged()
                          || timingTolKnob.isBeingDragged() || pitchTolKnob.isBeingDragged();
    const bool seekBefore = state.canSeek;
    state = s;
    hasState = true;
    if (! dragging)
    {
        if (! (s.params == shown))
            gesture = 0;                // (changed elsewhere, taken back: the next turn of a knob begins from there)
        shown = s.params;
    }
    compareButton.setToggleState (s.compare, juce::dontSendNotification);
    trackList.setTracks (s.tracks, s.selectedTrack);
    juce::String empty;
    if (s.engineIsStub)
        empty = ko (u8"지금 들어 있는 엔진은 시험용 자리표시자입니다: 분석을 하지 않고 소리를 그대로 통과시킵니다.\n"
                    u8"실제 엔진이 들어오면 여기에 기준·원래·보정 음정과 박자 이동이 그려집니다.");
    else if (s.selectedTrack < 0 || s.selectedTrack >= (int) s.tracks.size() || s.tracks[(size_t) s.selectedTrack].role != Role::target)
        empty = ko (u8"보정 대상 트랙을 누르면 기준·원래·보정 음정과 박자 이동이 여기에 그려집니다.");
    else if (const auto now = s.tracks[(size_t) s.selectedTrack].state; isErrorState (now) || now == TrackState::noReference)
        empty = ko (u8"이 트랙에는 그릴 분석 결과가 없습니다.");             // (no job will bring any)
    else
        empty = ko (u8"아직 분석 결과가 없습니다 (작업이 끝나면 그려집니다).");
    curveView.setData (s.curves, empty, s.params.maxShiftMs, s.curvesSongStart);
    curveView.setKeys (s.songKeys);
    refreshControls();
    notePanel->setState (s);
    refreshEditorHeader();
    refreshEditButton();
    refreshPlayButton();
    curveView.setCanSeek (s.canSeek);
    if (seekBefore != s.canSeek || showsNoteEditor() != notePanel->isVisible()
        || openEditorButton.isVisible() != (! simple && ! showsNoteEditor() && s.edit != nullptr) || listenButton.isVisible() != (simple && listensToOther()))
        resized();
    refreshStatus();
    refreshKeyButton();
}

bool MainView::showsNoteEditor() const noexcept { return state.edit != nullptr && editorOpen; }

bool MainView::listensToOther() const noexcept { return showsNoteEditor() ? state.compareMode != 2 : state.compare; }

void MainView::setNoteEditorOpen (bool b)
{
    editorOpen = b;
    resized();
    repaint();
    if (onNoteEditorOpenChanged)
        onNoteEditorOpenChanged (b);
}

WindowState MainView::getWindowState() const
{
    WindowState w;
    w.noteEditorOpen = editorOpen;
    w.advancedRow = showAdvanced;
    w.listExpanded = listExpanded;
    notePanel->store (w);
    return w;
}

void MainView::setWindowState (const WindowState& w)
{
    editorOpen = w.noteEditorOpen;
    showAdvanced = w.advancedRow;
    listExpanded = w.listExpanded;
    notePanel->restore (w);
    resized();
}

void MainView::refreshEditorHeader()
{
    compareChoice.setSelected (juce::jlimit (0, 2, state.compareMode));
    undoButton.setEnabled (state.canUndo);
    redoButton.setEnabled (state.canRedo);
    const auto own = ko (u8" · Nazori에서 바꾼 것만 되돌립니다 (Studio One의 실행 취소와 따로)");
    setHint (undoButton, ko (u8"실행 취소 (Ctrl+Z)") + (state.undoLabel.isNotEmpty() ? ": " + state.undoLabel : juce::String()) + own);
    setHint (redoButton, ko (u8"다시 실행 (Ctrl+Shift+Z)") + (state.redoLabel.isNotEmpty() ? ": " + state.redoLabel : juce::String()) + own);
}

void MainView::setShownScale (float s)
{
    if (juce::exactlyEqual (s, shownScale))
        return;
    shownScale = s;
    refreshGearHint();
}

void MainView::refreshGearHint()
{
    auto percent = [] (float s) { return juce::String (juce::roundToInt (s * 100.0f)) + " %"; };
    const float chosen = theme->getScale();
    setHint (gearButton, ko (u8"설정 — 테마(Sakura / Dark), 화면 배율, 재생 위치 따라가기")
                             + (shownScale < chosen - 0.005f ? ko (u8". 고른 배율 ") + percent (chosen) + ko (u8"는 이 창보다 커서 ") + percent (shownScale) + ko (u8"로 보입니다")
                                                             : juce::String()));
}

void MainView::refreshPlayButton()
{
    double at = 0.0;
    bool plays = false;
    const bool stops = state.canSeek && actions.playPosition (at, plays) && plays;
    playButton.icon = stops ? IconButton::Icon::stop : IconButton::Icon::play;
    const auto text = stops ? ko (u8"정지 — 재생을 멈춥니다 (Studio One의 Space와 같음)")
                            : ko (u8"재생 — 재생바가 있는 곳부터 재생합니다 (Studio One의 Space와 같음). 재생바는 시간 눈금을 누르거나 끌어 옮깁니다");
    if (playButton.getProperties()["hint"].toString() == text)
        return;
    setHint (playButton, text);
    playButton.repaint();
}

juce::String MainView::songKeysText (float room) const
{
    const auto& keys = state.songKeys;
    if (keys.empty())
        return {};
    const auto font = buttonFont (keyButton);
    const auto head = state.songKeysByHand ? ko (u8"조(직접 정함): ") : ko (u8"조: ");
    auto upTo = [&] (size_t n)
    {
        juce::String s = head + songKeyName (keys[0]);
        for (size_t i = 1; i < n; ++i)
            s << ko (u8" → ") << songTime (keys[i].start) << " " << songKeyName (keys[i]);
        if (n < keys.size())
            s << ko (u8" … ") << (int) keys.size() - 1 << ko (u8"번 바뀜");
        return s;
    };
    for (size_t n = keys.size(); n > 1; --n)
        if (const auto s = upTo (n); textWidth (s, font) <= room)
            return s;
    return upTo (1);
}

void MainView::refreshKeyButton()
{
    const bool shows = ! state.songKeys.empty() && ! state.engineIsStub && ! keyArea.isEmpty();
    keyButton.setVisible (shows);
    subtitleLabel.setVisible (! shows && ! listenButton.isVisible());
    if (! shows)
        return;
    const auto text = songKeysText ((float) keyArea.getWidth() - 22.0f);
    keyButton.setButtonText (text);
    keyButton.setBounds (keyArea.withWidth (juce::jmin (keyArea.getWidth(), (int) std::ceil (textWidth (text, buttonFont (keyButton))) + 22)));
    juce::String all;
    for (size_t i = 1; i < state.songKeys.size() && i <= 6; ++i)
        all << (i > 1 ? ", " : "") << songTime (state.songKeys[i].start) << " " << songKeyName (state.songKeys[i]);
    if (state.songKeys.size() > 7)
        all << ko (u8" …");
    setHint (keyButton, (state.songKeysByHand ? ko (u8"곡의 조 — 직접 정한 조") : ko (u8"곡의 조 — 트랙들이 부른 음으로 찾은 조"))
                            + (all.isEmpty() ? ko (u8"이고, 중간에 바뀌지 않습니다") : ko (u8"이고, 바뀌는 곳은 ") + all + ko (u8"입니다"))
                            + ko (u8". 화음 트랙은 이 조에 맞춰 보정합니다. 누르면 고칠 수 있습니다"));
}

namespace
{
    /** 12 major and 12 minor keys beside each other. */
    juce::PopupMenu keyChoices (juce::LookAndFeel& look, int base, const SongKey* now)
    {
        juce::PopupMenu m;
        m.setLookAndFeel (&look);
        for (int c = 0; c < 24; ++c)
        {
            if (c == 12)
                m.addColumnBreak();
            const bool minor = c >= 12;
            const int tonic = c % 12;
            m.addItem (base + c, keyName (tonic) + (minor ? ko (u8" 단조") : ko (u8" 장조")), true,
                       now != nullptr && now->minor == minor && now->tonic() == tonic);
        }
        return m;
    }
    SongKey keyOfChoice (int c, double start)
    {
        SongKey k;
        k.start = start;
        k.minor = c >= 12;
        k.scale = k.minor ? (c - 12 + 3) % 12 : c;      // (its relative major)
        return k;
    }
}

juce::PopupMenu MainView::createKeyMenu() const
{
    auto& look = getLookAndFeel();
    juce::PopupMenu m;
    m.setLookAndFeel (&look);
    keyMenuKeys = state.songKeys;
    m.addSectionHeader (state.songKeysByHand ? ko (u8"곡의 조 (직접 정함)") : ko (u8"곡의 조 (자동으로 찾음)"));
    for (int i = 0; i < (int) keyMenuKeys.size() && i < 60; ++i)
    {
        const auto& k = keyMenuKeys[(size_t) i];
        const int base = kKeyBase + i * kKeyStride;
        auto choices = keyChoices (look, base, &k);
        if (i > 0)
        {
            juce::PopupMenu one;
            one.setLookAndFeel (&look);
            one.addItem (base + kKeyRemove, ko (u8"여기서 바꾸지 않기 (앞의 조가 이어짐)"));
            one.addSeparator();
            one.addSubMenu (ko (u8"다른 조로"), choices);
            choices = std::move (one);
        }
        m.addSubMenu ((i == 0 ? ko (u8"처음부터: ") : songTime (k.start) + ko (u8"부터: ")) + songKeyName (k), choices);
    }
    bool playing = false;
    keyMenuTime = 0.0;
    if (double at = 0.0; actions.playPosition (at, playing) && std::isfinite (at) && at > 0.0)
    {
        keyMenuTime = std::round (at * 100.0) / 100.0;
        m.addSeparator();
        m.addSubMenu (ko (u8"재생 위치(") + songTime (keyMenuTime) + ko (u8")부터 다른 조로"), keyChoices (look, kKeyHere, nullptr));
    }
    m.addSeparator();
    m.addItem (kKeyFind, ko (u8"자동으로 다시 찾기"), state.songKeysByHand, false);
    return m;
}

void MainView::keyMenuChosen (int r)
{
    auto keys = keyMenuKeys;
    if (r == kKeyFind)
        actions.findSongKeys();
    else if (r >= kKeyHere && r < kKeyHere + 24 && keyMenuTime > 0.0 && ! keys.empty())
    {
        size_t i = 0;                                   // from there to the next change
        while (i + 1 < keys.size() && keys[i + 1].start <= keyMenuTime + 0.05)
            ++i;
        const auto k = keyOfChoice (r - kKeyHere, keyMenuTime);
        if (i > 0 && std::abs (keys[i].start - keyMenuTime) <= 0.05)
            keys[i] = k;
        else
            keys.insert (keys.begin() + (std::ptrdiff_t) i + 1, k);
        actions.setSongKeys (keys, ko (u8"조 바뀌는 곳 넣기"));
    }
    else if (r >= kKeyBase)
    {
        const auto i = (size_t) ((r - kKeyBase) / kKeyStride);
        const int c = (r - kKeyBase) % kKeyStride;
        if (i >= keys.size() || c > kKeyRemove || (c == kKeyRemove && i == 0))
            return;
        if (c == kKeyRemove)
            keys.erase (keys.begin() + (std::ptrdiff_t) i);
        else
            keys[i] = keyOfChoice (c, keys[i].start);
        actions.setSongKeys (keys, c == kKeyRemove ? ko (u8"조 바뀌는 곳 지우기") : ko (u8"곡의 조"));
    }
    else
        return;
    takeKeys();
}

void MainView::refreshControls()
{
    timingKnob.slider.setValue (shown.timingAmount, juce::dontSendNotification);
    pitchKnob.slider.setValue (shown.pitchAmount, juce::dontSendNotification);
    levelKnob.slider.setValue (shown.levelAmount, juce::dontSendNotification);
    detailKnob.slider.setValue (shown.detail, juce::dontSendNotification);
    transposeKnob.slider.setValue (shown.transpose, juce::dontSendNotification);
    fineKnob.slider.setValue (shown.fineCents, juce::dontSendNotification);
    maxShiftKnob.slider.setValue (shown.maxShiftMs, juce::dontSendNotification);
    timingTolKnob.slider.setValue (shown.timingTolMs, juce::dontSendNotification);
    pitchTolKnob.slider.setValue (shown.pitchTolCents, juce::dontSendNotification);
    linkButton.setToggleState (shown.link, juce::dontSendNotification);
    protectButton.setToggleState (shown.protect, juce::dontSendNotification);
    protectButton.setButtonText (shown.protect ? ko (u8"켬") : ko (u8"끔"));
    octaveChoice.setSelected (shown.octave == OctaveMode::keep ? 1 : 0);
    matchChoice.setSelected (shown.matchMode == MatchMode::unisonOnly ? 1 : 0);
    flexChoice.setSelected ((int) shown.flexibility);
    refreshSwitch();
}

juce::StringArray MainView::hiddenSettings() const
{
    // the settings of the pitch act while a track is corrected in pitch at all, those of the timing likewise; a note edited by
    // hand may have a strength of its own
    bool targets = false, pitch = false, timing = false;
    for (const auto& t : state.tracks)
        if (t.role == Role::target)
        {
            targets = true;
            pitch = pitch || shown.pitchAmount * t.mix.pitch > 0.0 || t.editedNotes > 0;
            timing = timing || shown.timingAmount * t.mix.timing > 0.0 || t.editedNotes > 0;
        }
    if (! targets)
    {
        pitch = shown.pitchAmount > 0.0;
        timing = shown.timingAmount > 0.0;
    }
    const Params usual;
    juce::StringArray out;
    auto knob = [&out] (bool acts, const Knob& k, double value, double standard)
    {
        if (acts && value != standard)
            out.add (k.label.getText() + " " + const_cast<KnobSlider&> (k.slider).getTextFromValue (value));
    };
    auto choice = [&out] (bool acts, const juce::Label& name, const juce::String& value) { if (acts) out.add (name.getText() + " " + value); };
    knob (pitch, detailKnob, shown.detail, usual.detail);
    choice (pitch && shown.octave != usual.octave, octaveLabel, octaveChoice.buttons[shown.octave == OctaveMode::keep ? 1 : 0]->getButtonText());
    knob (pitch, transposeKnob, shown.transpose, usual.transpose);
    knob (pitch, fineKnob, shown.fineCents, usual.fineCents);
    knob (timing, maxShiftKnob, shown.maxShiftMs, usual.maxShiftMs);
    knob (timing, timingTolKnob, shown.timingTolMs, usual.timingTolMs);
    knob (pitch, pitchTolKnob, shown.pitchTolCents, usual.pitchTolCents);
    choice (timing && shown.flexibility != usual.flexibility, flexLabel, flexChoice.buttons[(int) shown.flexibility]->getButtonText());
    choice ((pitch || timing) && shown.protect != usual.protect, protectLabel, shown.protect ? ko (u8"켬") : ko (u8"끔"));
    choice (pitch && shown.matchMode != usual.matchMode, matchLabel, matchChoice.buttons[shown.matchMode == MatchMode::unisonOnly ? 1 : 0]->getButtonText());
    return out;
}

void MainView::refreshSwitch()
{
    const auto changed = hiddenSettings();
    viewSwitch.show (theme->getView(), changed.size());
    if (changed.isEmpty())
    {
        setHint (viewSwitch.fullButton, ko (u8"전체 — 모든 설정을 보여 줍니다 (디테일, 옥타브, 조옮김, 미세 조율, 최대 이동, 허용 오차, 매칭 …)"));
        return;
    }
    setHint (viewSwitch.fullButton, ko (u8"전체에서 바꾼 설정 ") + juce::String (changed.size()) + ko (u8"개: ") + changed.joinIntoString (", "));
}

juce::String MainView::statusText (int level) const
{
    if (state.tracks.empty())
        return ko (u8"Nazori가 들어간 이벤트가 아직 없습니다");
    juce::String refName;
    bool automatic = false;
    int targets = 0, done = 0, errors = 0, busy = 0, gatedTracks = 0, lostTracks = 0;
    int longTracks = 0, memoryTracks = 0, refusedTracks = 0, gatedEvents = 0, doneEvents = 0;
    float progress = 0.0f;
    bool readProblem = false, gatedEdits = false, gatedMixed = false;
    TakeState gatedState = TakeState::ok;
    const TrackView* offTrack = nullptr;
    for (const auto& t : state.tracks)
    {
        if (t.role == Role::reference)
        {
            refName = t.name.isNotEmpty() ? t.name : ko (u8"(이름 없음)");
            if (level >= 2 && refName.length() > 12)
                refName = refName.substring (0, 11) + juce::String::fromUTF8 (u8"…");
            automatic = t.automatic;
            readProblem = t.state == TrackState::readError || t.state == TrackState::tooLong;
            if (! readProblem && isErrorState (t.state))        // (its edits cannot be made)
            {
                ++errors;
                longTracks += t.state == TrackState::longEvent ? 1 : 0;
                memoryTracks += t.state == TrackState::memoryLimit ? 1 : 0;
                refusedTracks += t.state == TrackState::refused ? 1 : 0;
            }
            continue;
        }
        ++targets;
        if (t.state == TrackState::done)
        {
            gatedEvents += t.gatedRegions;
            doneEvents += t.doneRegions;
        }
        if (t.state == TrackState::done && t.gatedRegions > 0)
        {
            // the engine left this track's events (or some) unchanged: the first such state is named (with its
            // manual edits: they still apply there)
            if (gatedTracks++ == 0)
            {
                gatedState = t.takeState;
                gatedEdits = t.editedNotes > 0;
            }
            else if (t.takeState != gatedState)
                gatedMixed = true;
        }
        if (offTrack == nullptr && t.state == TrackState::done && isFarOff (t))
            offTrack = &t;
        if (t.state == TrackState::done && hasLostContent (t))
            ++lostTracks;
        if (t.state == TrackState::longEvent)
            ++longTracks;
        if (t.state == TrackState::memoryLimit)
            ++memoryTracks;
        if (t.state == TrackState::refused)
            ++refusedTracks;
        if (t.state == TrackState::done) ++done;
        else if (isErrorState (t.state)) ++errors;
        else if (t.state == TrackState::analysing || t.state == TrackState::aligning || t.state == TrackState::rendering
                 || t.state == TrackState::reading || t.state == TrackState::waiting)
        {
            ++busy;
            progress += t.progress;
        }
    }
    // where the header has little room: when something is the matter with a track the reference's name goes first (the list
    // shows it), then the edits and the count, and what to do about it last
    const bool matter = errors > 0 || readProblem || gatedTracks > 0 || offTrack != nullptr || lostTracks > 0;
    const int nameGoes = matter ? 1 : 4, countGoes = matter ? 4 : 5;
    const bool brief = level >= (matter ? 5 : 1);
    juce::String s;
    if (simple)
    {
        // (listenButton says what is heard)
    }
    else if (showsNoteEditor())
    {
        // the note editor's compare (DESIGN_edit 8.6)
        if (state.compareMode == 0)
            s << ko (u8"원본 재생 중 · ");
        else if (state.compareMode == 1)
            s << (state.edit != nullptr && state.edit->automaticPending ? ko (u8"자동 보정만 (준비 중) · ")
                                                                        : ko (u8"자동 보정만 재생 중 · "));
    }
    else if (state.compare)
        s << ko (u8"원본 재생 중 (A/B) · ");
    if (! state.hasReference && state.referenceIsEmpty)
    {
        auto name = state.emptyReference.isNotEmpty() ? state.emptyReference : ko (u8"(이름 없음)");
        if (level >= 1 && name.length() > 12)
            name = name.substring (0, 11) + juce::String::fromUTF8 (u8"…");
        const auto named = ko (u8"기준 트랙(") + name + ko (u8")이 비어 ");
        s << (level >= 5 ? ko (u8"기준 트랙이 비어 있음 · 원본 재생")
              : level == 4 ? named + ko (u8"있음 · 원본 재생")
              : level == 3 ? named + ko (u8"있음 — 다른 [기준]을 고르세요")
              : level == 2 ? named + ko (u8"있습니다 — 다른 트랙에서 [기준]을 누르세요")
                           : named + ko (u8"있습니다 — 이벤트를 넣거나 다른 트랙에서 [기준]을 누르세요"));
    }
    else if (! state.hasReference || refName.isEmpty())
        s << (level >= 4 ? ko (u8"기준 트랙이 없습니다") : ko (u8"기준 트랙이 없습니다 — 트랙 목록에서 [기준]을 누르세요"));
    else
    {
        const auto reference = ko (u8"기준: ") + refName + (automatic ? ko (u8" (자동)") : juce::String()) + ko (u8" · ");
        const auto count = ko (u8"보정 대상 ") + juce::String (targets) + ko (u8"개");
        s << (level >= nameGoes ? juce::String() : reference) << count;
        // the selected track's manual edits (DESIGN_edit 8.1: "Double L 12음 편집")
        if (state.selectedTrack >= 0 && state.selectedTrack < (int) state.tracks.size())
        {
            const auto& sel = state.tracks[(size_t) state.selectedTrack];
            if (sel.editedNotes > 0 && level < 3)
                s << " · " << (level >= 2 ? juce::String() : sel.name + " ") << sel.editedNotes << ko (u8"음 편집");
        }
        if (errors > 0 && longTracks == errors)
            s << (brief ? ko (u8" · 이벤트가 너무 김") : ko (u8" · 이벤트가 너무 김 (원본 재생)"));
        else if (errors > 0 && memoryTracks == errors)
            s << (brief ? ko (u8" · 메모리 부족") : ko (u8" · 메모리 부족 (이벤트를 나누세요)"));
        else if (errors > 0 && refusedTracks == errors)
            s << (brief ? ko (u8" · 처리 불가 오디오") : ko (u8" · 처리할 수 없는 오디오 (원본 재생)"));
        else if (errors > 0)
            s << ko (u8" · 오류 ") << errors;
        else if (readProblem)
            s << ko (u8" · 오류: 기준 오디오");
        else if (busy > 0)
            s << ko (u8" · 작업 중 ") << juce::roundToInt (100.0f * progress / (float) busy) << "%";
        else if (targets > 0 && done == targets && gatedTracks == 0)
            s << ko (u8" · 완료");
        if (gatedTracks > 0 && errors == 0 && ! readProblem)
        {
            // which track it is shows in the list; here: what happened, and to how many events if not to all of them
            const bool some = gatedEvents < doneEvents;
            auto what = gatedEdits ? (brief ? takeStateManualShortText (gatedState) : takeStateManualText (gatedState))
                                   : (brief ? takeStateShortText (gatedState) : takeStateText (gatedState));
            if (some && ! brief)
            {
                if (gatedMixed)                                     // (one sentence for several reasons: each row and event says its own)
                    what = ko (u8"원본 그대로 재생");
                else if (what.startsWith (ko (u8"이벤트가 ")))      // "이벤트 4개 중 1개는 너무 짧음"
                    what = what.substring (5);
                what = ko (u8"이벤트 ") + juce::String (doneEvents) + ko (u8"개 중 ") + juce::String (gatedEvents) + ko (u8"개는 ") + what;
            }
            s << " · " << what;
            if (some && brief)
                s << " (" << gatedEvents << "/" << doneEvents << ")";
            else if (! some && gatedTracks > 1)
                s << ko (u8" (트랙 ") << gatedTracks << ko (u8"개)");
        }
        else if (offTrack != nullptr && errors == 0 && ! readProblem)
            s << (brief ? ko (u8" · ") + offText (*offTrack, true) : ko (u8" · 기준보다 ") + offText (*offTrack, true) + ko (u8": 이벤트를 옮기세요"));
        else if (lostTracks > 0 && errors == 0 && ! readProblem)
            s << (brief ? ko (u8" · 잘림") : ko (u8" · 이벤트 밖으로 잘린 소리 있음"));
        if (level >= countGoes && s.contains (count + ko (u8" · ")))
            s = s.replaceFirstOccurrenceOf (count + ko (u8" · "), {});
    }
    if (state.bounceIncomplete)
        s << (level >= 1 ? ko (u8" · 주의: 바운스가 완전하지 않음") : ko (u8" · 주의: 바운스에 보정 안 된 구간이나 빈 구간이 있었습니다"));
    return s;
}

void MainView::refreshStatus()
{
    // the test engine of a test build (NAZORI_ENGINE=stub ...) says that it corrects nothing
    const auto what = state.engineIsStub ? ko (u8"기준 트랙을 따라 음정·박자를 맞춥니다 · 시험용 엔진 (소리 그대로)") : ko (u8"기준 트랙을 따라 음정·박자를 맞춥니다");
    subtitleLabel.setText (subtitleLabel.getWidth() <= 0 || textWidth (what, frameFont (kSmallEm)) <= (float) subtitleLabel.getWidth() ? what
                               : state.engineIsStub ? ko (u8"시험용 엔진 (소리 그대로)") : ko (u8"기준 트랙에 음정·박자를 맞춥니다"),
                           juce::dontSendNotification);
    subtitleLabel.getProperties().remove ("hint");
    // the longest form that fits the label (the gated state shortened, then the reference's name)
    juce::String text = statusText (0);
    const auto font = frameFont (kSmallEm, true);
    for (int level = 1; level <= 5 && statusLabel.getWidth() > 0 && textWidth (text, font) > (float) statusLabel.getWidth(); ++level)
        text = statusText (level);
    statusLabel.setText (text, juce::dontSendNotification);
    const bool emptyReference = ! state.hasReference && state.referenceIsEmpty && ! state.tracks.empty();
    statusLabel.setColour (juce::Label::textColourId, state.bounceIncomplete ? pal().error : emptyReference ? pal().busy : pal().text);
    // the status line explains in the hint bar: a bounce that was not complete, an error, a gated state, content cut at
    // an event edge (else the general hint)
    bool gated = false, gatedEdits = false;
    TakeState gs = TakeState::ok;
    const TrackView* lostTrack = nullptr;
    const TrackView* offTrack = nullptr;
    juce::String error;                 // of the first track with one
    for (const auto& t : state.tracks)
    {
        if (error.isEmpty())
            error = errorHint (t);
        if (t.role != Role::target || t.state != TrackState::done)
            continue;
        if (! gated && t.gatedRegions > 0)
        {
            gated = true;
            gs = t.takeState;
            gatedEdits = t.editedNotes > 0;
        }
        if (lostTrack == nullptr && hasLostContent (t))
            lostTrack = &t;
        if (offTrack == nullptr && isFarOff (t))
            offTrack = &t;
    }
    if (state.bounceIncomplete)
        setHint (statusLabel, ko (u8"바운스 주의 — 보정이 끝나지 않았거나 오디오를 읽지 못한 이벤트가 있어, 그 부분은 원본이나 무음으로 들어갔습니다"));
    else if (emptyReference)
        setHint (statusLabel, ko (u8"기준 트랙이 비어 있음 — 기준으로 고른 트랙에 이벤트가 없어 보정하지 않고 원본을 재생합니다. 그 트랙에 Nazori를 넣은 이벤트를 두거나 다른 트랙에서 [기준]을 누르세요"));
    else if (error.isNotEmpty())
        setHint (statusLabel, error);
    else if (gated)
        setHint (statusLabel, gatedEdits ? takeStateManualHint (gs) : takeStateHint (gs));
    else if (offTrack != nullptr)
        setHint (statusLabel, offHint (*offTrack));
    else if (lostTrack != nullptr)
        setHint (statusLabel, lostHint (*lostTrack));
    else
        setHint (statusLabel, ko (u8"상태 — 기준 트랙, 보정 대상의 수와 지금 하고 있는 일을 보여 줍니다"));
}

void MainView::resized()
{
    const int W = juce::jmax (getWidth(), kMinWidth), H = juce::jmax (getHeight(), kMinHeight);
    // a low window (Studio One's edit panel): one row of controls at a time, switched with rowToggle; with the note
    // editor already below the default height (the editor and its inspector get the room). The Simple view has one row
    // always, a lower one where the notes or the curves need the room
    compact = H < kCompactBelowHeight;
    oneRow = ! simple && (compact || (showsNoteEditor() && H < kEditorBothRowsHeight));
    const int headerH = compact ? kLowHeaderH : kHeaderH, barH = hintBarHeight (W);
    simpleTall = simple && H - headerH - barH - kSimpleTallH >= (showsNoteEditor() ? 450 : 250);
    const int controlsH = simple ? (simpleTall ? kSimpleTallH : kSimpleLowH) : oneRow ? kLowRowH + 4 : 2 * kRowH + 14;

    headerArea = { 0, 0, W, headerH };
    barArea = { 0, H - barH, W, barH };
    controlsArea = { 0, H - barH - controlsH, W, controlsH };

    // the note editor (DESIGN_edit 8.1) replaces the curve view; the header gets 원본 / 자동 / 최종 and undo / redo
    const bool editor = showsNoteEditor();
    const int buttonsY = (headerH - 34) / 2;
    gearButton.setBounds (W - 16 - 34, buttonsY, 34, 34);
    const int switchW = viewSwitch.getIdealWidth();
    viewSwitch.setBounds (gearButton.getX() - 10 - switchW, buttonsY, switchW, 34);
    const int choicesRight = viewSwitch.getX() - 12;
    compareButton.setVisible (! editor);
    compareChoice.setVisible (editor);
    undoButton.setVisible (editor);
    redoButton.setVisible (editor);
    int headerRight = 0;
    if (! editor)
    {
        const int cw = juce::jmax (140, (int) std::ceil (textWidth (compareButton.getButtonText(), buttonFont (compareButton))) + 28);
        compareButton.setBounds (choicesRight - cw, buttonsY, cw, 34);
        headerRight = compareButton.getX();
    }
    else
    {
        redoButton.setBounds (choicesRight - 34, buttonsY, 34, 34);
        undoButton.setBounds (redoButton.getX() - 4 - 34, buttonsY, 34, 34);
        const int cw = compareChoice.getIdealWidth();
        compareChoice.setBounds (undoButton.getX() - 12 - cw, buttonsY, cw, 34);
        headerRight = compareChoice.getX();
    }
    playButton.setVisible (state.canSeek);
    playButton.setBounds (headerRight - 12 - 34, buttonsY, 34, 34);
    if (state.canSeek)
        headerRight = playButton.getX();
    // (a header full of buttons in a narrow window: the texts begin closer to the name)
    const int textX = headerRight - 12 - 136 < 280 ? 108 : 136, textW = headerRight - 12 - textX;
    titleLabel.setBounds (16, buttonsY - 1, textX - 24, 36);
    subtitleLabel.setBounds (textX, compact ? 3 : 8, textW, kSmallLine);
    keyArea = { textX - 6, compact ? 1 : 5, textW + 6, compact ? 22 : 24 };     // (its letters begin where the status' do)
    statusLabel.setBounds (textX, compact ? 24 : 31, textW, kSmallLine);
    // the Simple view: what is heard, if it is not the result, stands lit in the header, and a click ends it
    const bool other = simple && listensToOther();
    listenButton.setVisible (other);
    subtitleLabel.setVisible (! other);
    if (other)
    {
        const auto what = ! editor || state.compareMode == 0 ? ko (u8"원본 듣는 중") : ko (u8"자동 보정만 듣는 중");
        const auto font = buttonFont (listenButton);
        juce::String text = what + ko (u8" — 누르면 끕니다");
        if (textWidth (text, font) + 22.0f > (float) textW)
            text = what;
        listenButton.setButtonText (text);
        listenButton.setBounds (textX, compact ? 1 : 5, juce::jmin (textW, (int) std::ceil (textWidth (text, font)) + 24), compact ? 22 : 24);
        keyArea.setLeft (listenButton.getRight() + 8);
        if (keyArea.getWidth() < 160)
            keyArea = {};
        setHint (listenButton, what + ko (u8" — 지금 나는 소리는 보정된 결과가 아닙니다. 누르면 보정된 소리로 돌아갑니다"));
    }

    // body
    auto body = juce::Rectangle<int> (12, headerH + 4, W - 24, controlsArea.getY() - headerH - (compact ? 8 : 12));
    for (auto* c : std::initializer_list<juce::Component*> { &legendRef, &legendTarget, &legendCorrected, &curveView })
        c->setVisible (! editor);
    notePanel->setVisible (editor);
    if (editor)
    {
        // the track list folds to a strip (DESIGN_edit 8.1); wide again it stands beside the editor while the editor's toolbar still
        // fits there, else it lies over the editor's left part until it is folded back
        notePanel->setCompact (compact);
        notePanel->setSimple (simple);
        const int wideW = juce::jlimit (320, 440, W * 36 / 100);
        listHasRoom = body.getWidth() - wideW - 10 >= notePanel->toolbarMinWidth() + 34;
        listOver = listOver && ! listHasRoom;
        const bool wide = listHasRoom ? listExpanded : listOver;
        trackList.setEditorMode (true, ! wide, listOver);
        const auto strip = body.removeFromLeft (wide && ! listOver ? wideW : 132);
        trackList.setBounds (strip.withWidth (wide ? wideW : strip.getWidth()));
        body.removeFromLeft (10);
        notePanel->setBounds (body);
        openEditorButton.setVisible (false);
    }
    else
    {
        listOver = false;
        trackList.setEditorMode (false, false);
        const int listW = juce::jlimit (320, 440, W * 36 / 100);
        trackList.setBounds (body.removeFromLeft (listW));
        body.removeFromLeft (12);
        auto legend = body.removeFromTop (22);
        legendCorrected.setBounds (legend.removeFromRight (64));
        legendTarget.setBounds (legend.removeFromRight (64));
        legendRef.setBounds (legend.removeFromRight (64));
        // an event the user closed the note editor on: the button that opens it again
        openEditorButton.setVisible (state.edit != nullptr && ! simple);
        openEditorButton.setBounds (legend.getX(), legend.getY(),
                                    (int) std::ceil (textWidth (openEditorButton.getButtonText(), buttonFont (openEditorButton))) + 24, 23);
        body.removeFromTop (4);
        curveView.setBounds (body);
    }

    if (simple)
        layoutSimpleControls (W);
    else
        layoutFullControls (W);

    const int versionW = (int) std::ceil (textWidth (versionLabel.getText(), versionLabel.getFont())) + 4;
    versionLabel.setBounds (barArea.withTrimmedRight (12).removeFromRight (versionW));
    hintLabel.setBounds (barArea.withTrimmedLeft (16).withRight (versionLabel.getX() - 12));
    historyKeys.setBounds (0, H - 1, 1, 1);      // (last in the order the focus goes: the note view comes first)
    refreshSwitch();        // the list in its hint and the status text's form depend on the room
    refreshStatus();
    refreshKeyButton();
}

/** One row: the three strengths, large, 연동 between the first two (and tied to them), 음 편집 at the right. */
void MainView::layoutSimpleControls (int W)
{
    for (auto* c : std::initializer_list<juce::Component*> { &detailKnob, &octaveLabel, &octaveChoice, &transposeKnob, &fineKnob, &maxShiftKnob,
                                                             &timingTolKnob, &pitchTolKnob, &flexLabel, &flexChoice, &protectLabel, &protectButton,
                                                             &matchLabel, &matchChoice, &mainTitle, &advancedTitle, &rowToggle })
        c->setVisible (false);
    for (auto* c : std::initializer_list<juce::Component*> { &timingKnob, &linkButton, &pitchKnob, &levelKnob, &linkCaption, &editButton, &editCaption })
        c->setVisible (true);

    // (em sizes: names 18, values 20, captions 15 at least)
    const Knob::Large form = ! simpleTall ? Knob::Large { 66, 90, 32, 18.0f, 20.0f, 15.0f }
                             : W < kWideControls ? Knob::Large { 86, 96, 36, 18.0f, 21.0f, 15.0f } : Knob::Large { 92, 104, 38, 19.0f, 22.0f, 15.5f };
    for (auto* k : { &timingKnob, &pitchKnob, &levelKnob })
        k->setLarge (&form);
    const auto captionFont = frameFont (form.caption);
    for (auto* l : { &linkCaption, &editCaption })
        l->setFont (captionFont);
    for (auto* b : { &linkButton, &editButton })
        setTextEm (*b, form.name);
    auto widthFor = [&captionFont] (const juce::TextButton& b, const juce::Label& under, int around)
    {
        return juce::jmax ((int) std::ceil (textWidth (b.getButtonText(), buttonFont (b))) + around,
                           (int) std::ceil (textWidth (under.getText(), captionFont)) + 4);
    };
    constexpr int shares = 8;
    const int avail = W - 32;
    int knobW = 0, linkW = 0, editW = 0, all = 0;
    for (const bool brief : { false, true })            // (the longer words, unless the letters are too wide for them here)
    {
        timingKnob.caption.setText (brief ? ko (u8"기준 박자에 맞추기") : ko (u8"기준 박자에 얼마나 맞출지"), juce::dontSendNotification);
        pitchKnob.caption.setText (brief ? ko (u8"기준 음정에 맞추기") : ko (u8"기준 음정에 얼마나 맞출지"), juce::dontSendNotification);
        levelKnob.caption.setText (brief ? ko (u8"기준 크기에 맞추기") : ko (u8"기준 크기에 얼마나 맞출지"), juce::dontSendNotification);
        editCaption.setText (brief ? ko (u8"음을 손으로 고치기") : ko (u8"음을 하나씩 손으로 고치기"), juce::dontSendNotification);
        knobW = juce::jmax (timingKnob.largeWidth (form), pitchKnob.largeWidth (form), levelKnob.largeWidth (form));
        linkW = widthFor (linkButton, linkCaption, 28);
        editW = juce::jmax (150, widthFor (editButton, editCaption, 60));
        all = 3 * knobW + linkW + editW;
        if (all + 6 * 4 <= avail)
            break;
    }
    // the room left over: between the parts, more before the level and before 음 편집 (they stand for themselves); in a wide
    // window the row stays together in the middle
    const int gap = juce::jlimit (4, 46, (avail - all) / shares);
    const int y = controlsArea.getY() + (controlsArea.getHeight() - form.height()) / 2, middle = y + form.dial / 2;
    int x = 16 + (avail - all - shares * gap) / 2 + gap;
    timingKnob.setBounds (x, y, knobW, form.height());
    x += knobW + gap;
    const int linkButtonW = linkW - 8, linkH = simpleTall ? 36 : 32;
    linkButton.setBounds (x + 4, middle - linkH / 2, linkButtonW, linkH);
    linkCaption.setBounds (x, y + form.dial + 4, linkW, form.captionRow());
    const int lineFrom = timingKnob.getX() + timingKnob.slider.getRight();
    linkLines[0] = { lineFrom, middle - 1, linkButton.getX() - lineFrom, 2 };
    x += linkW + gap;
    pitchKnob.setBounds (x, y, knobW, form.height());
    linkLines[1] = { linkButton.getRight(), middle - 1, x + pitchKnob.slider.getX() + 6 - linkButton.getRight(), 2 };     // (up to the arc)
    x += knobW + 2 * gap;
    levelKnob.setBounds (x, y, knobW, form.height());
    x += knobW + 2 * gap;
    const int editH = simpleTall ? 48 : 40;
    editButton.setBounds (x, middle - editH / 2, editW, editH);
    editCaption.setBounds (x, y + form.dial + 4, editW, form.captionRow());
    refreshEditButton();
}

void MainView::refreshEditButton()
{
    const bool possible = state.edit != nullptr, open = showsNoteEditor();
    editButton.setEnabled (possible);
    editButton.setToggleState (open, juce::dontSendNotification);
    setHint (editButton, ! possible ? ko (u8"음 편집 — 지금은 고칠 이벤트가 없습니다. 트랙 목록에서 이벤트가 있는 트랙을 고르세요")
                         : open ? ko (u8"음 편집 닫기 — 음정·박자 곡선으로 돌아갑니다. 고친 음은 그대로 남습니다")
                                : ko (u8"음 편집 — 고른 트랙의 음을 하나씩 손으로 고칩니다 (음높이, 박자, 길이 …)"));
    setHint (editCaption, editButton.getProperties()["hint"].toString());
}

void MainView::layoutFullControls (int W)
{
    for (auto* c : std::initializer_list<juce::Component*> { &linkCaption, &editButton, &editCaption })
        c->setVisible (false);
    for (auto* k : { &timingKnob, &pitchKnob, &levelKnob })
        k->setLarge (nullptr);
    setTextEm (linkButton, kControlEm);

    // controls: two rows of knobs and choices
    auto place = [] (juce::Component& c, int& x, int y, int w, int h) { c.setBounds (x, y, w, h); x += w; };
    const bool tight = W < kWideControls;
    const int knobW = tight ? 90 : 104, knobH = (oneRow ? kLowRowH : kRowH) - 6, gap = tight ? 8 : 16;
    const int row1 = controlsArea.getY() + (oneRow ? 5 : 6), row2 = oneRow ? row1 : row1 + kRowH + 4;
    const int middle = oneRow ? 30 : 36;                    // (the buttons and choices: beside the dials)
    const bool mainRow = ! oneRow || ! showAdvanced, advancedRow = ! oneRow || showAdvanced;
    for (auto* c : std::initializer_list<juce::Component*> { &timingKnob, &linkButton, &pitchKnob, &levelKnob, &detailKnob, &octaveLabel,
                                                             &octaveChoice, &transposeKnob, &fineKnob })
        c->setVisible (mainRow);
    for (auto* c : std::initializer_list<juce::Component*> { &maxShiftKnob, &timingTolKnob, &pitchTolKnob, &flexLabel,
                                                             &flexChoice, &protectLabel, &protectButton, &matchLabel, &matchChoice })
        c->setVisible (advancedRow);
    mainTitle.setVisible (! oneRow);
    advancedTitle.setVisible (! oneRow);
    rowToggle.setVisible (oneRow);
    rowToggle.setButtonText (showAdvanced ? ko (u8"< 기본") : ko (u8"고급 >"));
    rowToggle.setBounds (12, row1 + middle, 56, 30);
    mainTitle.setBounds (14, row1, 44, 20);
    advancedTitle.setBounds (14, row2, 44, 20);

    const int left = oneRow ? 70 : 66;                      // (behind the toggle, behind the rows' titles)
    int x = left;
    place (timingKnob, x, row1, knobW, knobH);
    x += 4;
    linkButton.setBounds (x, row1 + middle + 1, 58, 28);
    x += 58 + 4;
    place (pitchKnob, x, row1, knobW, knobH);
    x += 8;
    place (levelKnob, x, row1, knobW, knobH);
    x += 8;
    place (detailKnob, x, row1, knobW, knobH);
    x += gap;
    const int octW = juce::jmax (octaveChoice.getIdealWidth(), 120);
    octaveLabel.setBounds (x, row1, octW, 20);
    octaveChoice.setBounds (x, row1 + middle, octW, 30);
    x += octW + gap;
    place (transposeKnob, x, row1, knobW, knobH);
    place (fineKnob, x, row1, knobW, knobH);

    x = left;
    place (maxShiftKnob, x, row2, knobW, knobH);
    x += 8;
    place (timingTolKnob, x, row2, knobW + 16, knobH);
    x += 8;
    place (pitchTolKnob, x, row2, knobW + 16, knobH);
    x += 16;
    const int flexW = juce::jmax (flexChoice.getIdealWidth(), 180);
    flexLabel.setBounds (x, row2, flexW, 20);
    flexChoice.setBounds (x, row2 + middle, flexW, 30);
    x += flexW + 16;
    protectLabel.setBounds (x, row2, 110, 20);
    protectButton.setBounds (x + 25, row2 + middle, 60, 30);
    x += 110 + gap;
    const int matchW = juce::jmax (matchChoice.getIdealWidth(), 150);
    matchLabel.setBounds (x, row2, matchW, 20);
    matchChoice.setBounds (x, row2 + middle, matchW, 30);
}

void MainView::paint (juce::Graphics& g)
{
    const auto& p = pal();
    g.fillAll (p.bg);
    g.setColour (p.header);
    g.fillRect (headerArea);
    g.setColour (p.panelLine);
    g.drawHorizontalLine (headerArea.getBottom() - 1, 0.0f, (float) getWidth());
    g.setColour (p.panel.withAlpha (0.55f));
    g.fillRoundedRectangle (controlsArea.toFloat().reduced (8.0f, 2.0f), 6.0f);
    if (simple)
    {
        // 연동 and the two knobs that move together
        g.setColour (shown.link ? p.accent : p.panelLine);
        for (const auto& line : linkLines)
            g.fillRect (line);
    }
    g.setColour (p.bar);
    g.fillRect (barArea);
}

void MainView::changeListenerCallback (juce::ChangeBroadcaster*)
{
    if ((theme->getView() == ViewMode::simple) != simple)
        showView();
    refreshSwitch();                    // (the count on it: only while the Simple view is shown)
    applyTheme();
    if (theme->getScale() != lastScale)
    {
        lastScale = shownScale = theme->getScale();     // (the window says if it has to be drawn smaller: setShownScale)
        refreshGearHint();
        if (onScaleChanged)
            onScaleChanged (lastScale);
    }
}

void MainView::showView()
{
    // (a number that is being typed is taken, as if the user had clicked elsewhere)
    for (auto* k : { &timingKnob, &pitchKnob, &levelKnob, &detailKnob, &transposeKnob, &fineKnob, &maxShiftKnob, &timingTolKnob, &pitchTolKnob })
        k->slider.hideTextBox (false);
    simple = theme->getView() == ViewMode::simple;
    notePanel->setSimple (simple);
    resized();
    noKeyboardFocus (*this);            // (the knobs' value boxes were made again)
    repaint();
}

void MainView::applyTheme()
{
    const auto& p = pal();
    if (auto* lf = dynamic_cast<NazoriLookAndFeel*> (&getLookAndFeel()))
        lf->applyPalette (p);
    sendLookAndFeelChange();
    noKeyboardFocus (*this);            // (a look-and-feel change makes the knobs' value boxes again)
    for (auto* l : { &titleLabel, &subtitleLabel, &statusLabel, &mainTitle, &advancedTitle, &octaveLabel, &matchLabel,
                     &flexLabel, &protectLabel })
        l->setColour (juce::Label::textColourId, p.text);
    for (auto* k : { &timingKnob, &pitchKnob, &levelKnob, &detailKnob, &transposeKnob, &fineKnob, &maxShiftKnob, &timingTolKnob, &pitchTolKnob })
    {
        k->label.setColour (juce::Label::textColourId, p.text);
        k->caption.setColour (juce::Label::textColourId, p.textDim);
    }
    for (auto* l : { &linkCaption, &editCaption })
        l->setColour (juce::Label::textColourId, p.textDim);
    subtitleLabel.setColour (juce::Label::textColourId, p.textDim);
    // what is heard is not the result: red, wherever that shows
    for (auto* b : { static_cast<juce::TextButton*> (&compareButton), static_cast<juce::TextButton*> (&listenButton), compareChoice.buttons[0], compareChoice.buttons[1] })
    {
        b->setColour (juce::TextButton::buttonOnColourId, p.listenOn);
        b->setColour (juce::TextButton::textColourOnId, p.listenOnText);
    }
    legendRef.setColour (juce::Label::textColourId, p.reference);
    legendTarget.setColour (juce::Label::textColourId, p.target);
    legendCorrected.setColour (juce::Label::textColourId, p.corrected);
    hintLabel.setColour (juce::Label::textColourId, p.barText);
    versionLabel.setColour (juce::Label::textColourId, p.barText.withAlpha (0.85f));
    trackList.setTracks (state.tracks, state.selectedTrack);
    if (notePanel != nullptr && hasState)
        notePanel->setState (state);    // its colours come from the palette
    refreshStatus();
    repaint();
}

juce::PopupMenu MainView::createSettingsMenu() const
{
    return ui::createSettingsMenu (getLookAndFeel(), theme->getScale(), theme->getFollowPlayback() ? 1 : 0, shownScale);
}

void MainView::settingsMenuChosen (int r) { ui::settingsMenuChosen (*theme, r); }

juce::String MainView::defaultHint()
{
    return ko (u8"컨트롤 위에 마우스를 올리면 설명이 여기에 나옵니다");
}

juce::String MainView::simpleHint()
{
    return ko (u8"기준 트랙의 박자, 음정, 크기에 다른 트랙을 맞춥니다. 얼마나 맞출지는 노브 세 개로 정하세요");
}

juce::String MainView::hintFor (juce::Component* c) const
{
   #if JUCE_MAC
    const bool mac = true;
   #else
    const bool mac = false;
   #endif
    for (auto* x = c; x != nullptr && x != this; x = x->getParentComponent())
    {
        const auto& props = x->getProperties();
        if (props.contains ("hint"))
            return keyNames (props["hint"].toString(), mac);
    }
    return simple ? simpleHint() : defaultHint();
}

void MainView::timerCallback()
{
    // what the note editor has to say about the last edit goes first (the mouse may be over the inspector, the button that
    // was pressed or outside the window by then); else the text of what is under the mouse
    const auto notice = showsNoteEditor() ? notePanel->canvas.getNotice() : juce::String();
    auto* under = juce::Desktop::getInstance().getMainMouseSource().getComponentUnderMouse();
    hintLabel.setText (notice.isNotEmpty() ? notice
                                           : hintFor (under != nullptr && (under == this || isParentOf (under)) ? under : nullptr),
                       juce::dontSendNotification);
}

std::vector<std::pair<juce::String, juce::Component*>> MainView::layoutParts()
{
    std::vector<std::pair<juce::String, juce::Component*>> v {
        { "title", &titleLabel }, { "subtitle", &subtitleLabel }, { "status", &statusLabel },
        { "compare", &compareButton }, { "view switch", &viewSwitch }, { "gear", &gearButton }, { "listen mark", &listenButton },
        { "song keys", &keyButton },
        { "link caption", &linkCaption }, { "note edit button", &editButton }, { "note edit caption", &editCaption }, { "track list", &trackList }, { "curve view", &curveView },
        { "legend reference", &legendRef }, { "legend target", &legendTarget }, { "legend corrected", &legendCorrected },
        { "row title main", &mainTitle }, { "row title advanced", &advancedTitle },
        { "timing knob", &timingKnob }, { "link", &linkButton }, { "pitch knob", &pitchKnob }, { "level knob", &levelKnob },
        { "detail knob", &detailKnob },
        { "octave label", &octaveLabel }, { "octave choice", &octaveChoice }, { "transpose knob", &transposeKnob },
        { "fine tune knob", &fineKnob },
        { "match label", &matchLabel }, { "match choice", &matchChoice }, { "max shift knob", &maxShiftKnob },
        { "timing tol knob", &timingTolKnob }, { "pitch tol knob", &pitchTolKnob }, { "flex label", &flexLabel },
        { "flex choice", &flexChoice }, { "protect label", &protectLabel }, { "protect", &protectButton },
        { "hint bar", &hintLabel }, { "version", &versionLabel }, { "row toggle", &rowToggle },
        { "compare modes", &compareChoice }, { "undo", &undoButton }, { "redo", &redoButton }, { "play", &playButton },
        { "open note editor", &openEditorButton }, { "note editor", notePanel.get() } };
    return v;
}

//==============================================================================
NoticeView::NoticeView()
{
    titleLabel.setText (ko (u8"Nazori는 ARA 이벤트 FX로 넣어야 동작합니다"), juce::dontSendNotification);
    styleLabel (titleLabel, 19.0f, true);
    bodyLabel.setText (keyNames (ko (u8"지금은 일반 인서트(채널 효과)로 들어가 있어서 소리를 바꾸지 않고 그대로 통과시킵니다.\n\n"
                           u8"Studio One에서 쓰는 법\n"
                           u8"1. 기준이 될 이벤트와 보정할 이벤트를 함께 선택합니다.\n"
                           u8"2. 선택한 이벤트를 오른쪽 클릭 → 이벤트 FX → Nazori를 누릅니다.\n"
                           u8"    브라우저의 Nazori를 선택한 이벤트 위로 끌어다 놓아도 됩니다 (Alt 없이).\n"
                           u8"3. Nazori 창의 트랙 목록에서 [기준] 트랙을 고르면 나머지 트랙이 그 음정·박자를 따라갑니다.\n\n"
                           u8"Alt를 누른 채 끌어다 놓으면 채널 인서트가 됩니다 (지금 이 상태).")),
                       juce::dontSendNotification);
    styleLabel (bodyLabel, kHintEm, false, juce::Justification::topLeft);
    styleLabel (hintLabel, kHintEm);
    styleLabel (versionLabel, kSmallEm, false, juce::Justification::centredRight);
    hintLabel.setText (ko (u8"이벤트 FX로 넣으면 이 창 대신 트랙 목록과 설정이 나옵니다"), juce::dontSendNotification);
    versionLabel.setText (juce::String (JucePlugin_Name) + " " + JucePlugin_VersionString, juce::dontSendNotification);
    for (auto* c : std::initializer_list<juce::Component*> { &titleLabel, &bodyLabel, &hintLabel, &versionLabel, &gearButton })
        addAndMakeVisible (c);
    setHint (gearButton, ko (u8"설정 — 테마(Sakura / Dark), 화면 배율"));
    gearButton.onClick = [this]
    {
        juce::Component::SafePointer<NoticeView> safe (this);
        createSettingsMenu (getLookAndFeel(), theme->getScale(), -1, shownScale)
            .showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&gearButton),
                            [safe] (int r) { if (safe != nullptr) settingsMenuChosen (*safe->theme, r); });
    };
    theme->addChangeListener (this);
    lastScale = theme->getScale();
    setSize (kDefaultWidth, kDefaultHeight);
    applyTheme();
}

NoticeView::~NoticeView() { theme->removeChangeListener (this); }

void NoticeView::paint (juce::Graphics& g)
{
    const auto& p = pal();
    g.fillAll (p.bg);
    const int H = juce::jmax (getHeight(), kMinHeight);
    g.setColour (p.bar);
    g.fillRect (0, H - kNoticeBarH, juce::jmax (getWidth(), kMinWidth), kNoticeBarH);
}

void NoticeView::resized()
{
    const int W = juce::jmax (getWidth(), kMinWidth), H = juce::jmax (getHeight(), kMinHeight);
    gearButton.setBounds (W - 16 - 34, 12, 34, 34);
    titleLabel.setBounds (24, 12, gearButton.getX() - 24 - 12, 34);
    bodyLabel.setBounds (24, 58, W - 48, H - kNoticeBarH - 58 - 6);
    hintLabel.setBounds (16, H - kNoticeBarH, W - 16 - 150 - 12, kNoticeBarH);
    versionLabel.setBounds (W - 12 - 150, H - kNoticeBarH, 150, kNoticeBarH);
}

void NoticeView::changeListenerCallback (juce::ChangeBroadcaster*)
{
    applyTheme();
    if (onScaleChanged && theme->getScale() != lastScale)
        onScaleChanged (theme->getScale());
    lastScale = theme->getScale();
}

void NoticeView::applyTheme()
{
    const auto& p = pal();
    if (auto* lf = dynamic_cast<NazoriLookAndFeel*> (&getLookAndFeel()))
        lf->applyPalette (p);
    sendLookAndFeelChange();
    titleLabel.setColour (juce::Label::textColourId, p.text);
    bodyLabel.setColour (juce::Label::textColourId, p.text);
    hintLabel.setColour (juce::Label::textColourId, p.barText);
    versionLabel.setColour (juce::Label::textColourId, p.barText.withAlpha (0.85f));
    repaint();
}

std::vector<std::pair<juce::String, juce::Component*>> NoticeView::layoutParts()
{
    return { { "notice title", &titleLabel }, { "notice body", &bodyLabel }, { "gear", &gearButton },
             { "hint bar", &hintLabel }, { "version", &versionLabel } };
}

} // namespace nazori::ui
