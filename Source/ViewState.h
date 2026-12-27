// What the editor shows (a plain struct) and what it can ask for (an interface). The editor's view is built only
// against these two, so tools/NazoriUiShot can render it with a fake model and no ARA host.
#pragma once

#include <juce_graphics/juce_graphics.h>

#include "../core/Archive.h"
#include "../core/Engine.h"

#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <vector>

namespace nazori::ui
{

enum class TrackState
{
    idle,           // reference (or nothing to do)
    reading,        // reading the audio
    analysing,      // 분석 중
    aligning,       // 정렬 중
    rendering,      // 렌더링 중
    done,           // 완료
    error,          // 오류
    noReference,    // a target with no reference audio under it
    waiting,        // waiting for the audio
    readError,      // 오류: the host's audio could not be read
    tooLong,        // 오류: the parts of the recording the events use are longer than the cache limit (it is not read)
    longEvent,      // 오류: an event is too long to be corrected on this computer (maxEventMinutes)
    memoryLimit,    // 오류: correcting an event would need more memory than one job may take
    refused         // 오류: the engine does not take an event's audio (channels, sample rate, length: refusedReason)
};

struct TrackView
{
    juce::String name;
    juce::Colour colour;
    bool hasColour = false;
    Role role = Role::target;           // reference or target
    bool automatic = false;             // chosen by the default rule (top track = reference), not by the user
    TrackState state = TrackState::idle;
    float progress = 0.0f;              // 0..1
    int numRegions = 0;
    bool sharedEvents = false;          // an event shares its audio with a track of the other role (one stored role)
    // the engine's take-level results of the finished target events (DESIGN.md 5: the take-level gate)
    int doneRegions = 0;                // finished events
    int gatedRegions = 0;               // ... the engine left unchanged (state not ok: the original plays)
    TakeState takeState = TakeState::ok;    // shown for the gated ones
    float matchedShare = std::numeric_limits<float>::quiet_NaN();   // 일치도 0..1 (NaN: not known)
    // content of a corrected event moved past its start / end and not played (seconds; the most of any event):
    // the row and the hint ask to extend the event
    float headLostSeconds = 0.0f, tailLostSeconds = 0.0f;
    // events further from the reference (seconds, + = before it: the furthest) than 최대 이동 (reachSeconds) lets the
    // correction move them: the row and the hint ask to move the event
    int offRegions = 0;
    float offBySeconds = 0.0f, reachSeconds = 0.25f;
    int uncoveredRegions = 0;           // events of a target with no reference under them (state: the others')
    // state longEvent: how many events are too long, and the length that would be corrected (whole minutes)
    int longRegions = 0, maxEventMinutes = 0;
    // state memoryLimit: the memory the largest refused event needs and the limit (GB), for the hint
    float memoryNeededGB = 0.0f, memoryLimitGB = 0.0f;
    // state refused: 1 channels, 2 sample rate, 3 length, 0 other (Source/SharedState.h RefusedReason)
    int refusedReason = 0;
    // notes of the track's events with manual edits (the row of a narrow track list: "완료 · 편집 12")
    int editedNotes = 0;
    // a target whose events have no reference under them, corrected by hand only (state noReference; DESIGN_edit 3.5):
    // the row says "기준 없음 · 수동 편집만"
    bool manualOnly = false;
    // a target's own share of the strengths (its row's 음정 / 박자 / 레벨), and the gain the level match gave its finished
    // events (their mean, dB)
    TrackMix mix;
    float levelDb = 0.0f;
    // how much of what its finished events sing lies an octave (or more) under / over the reference (NaN: not known)
    float octaveBelowShare = std::numeric_limits<float>::quiet_NaN(), octaveAboveShare = std::numeric_limits<float>::quiet_NaN();
    // a target as a harmony voice (docs/harmony.md; mix.harmony: what it was set to): how long it sings a harmony / a double, the
    // interval it sings most (steps of the scale: 2 = a third above, -5 = a sixth below; 0: none) and its share of the harmony, and
    // the events of which only the pitch was corrected (the reference does not reach them or sings something else)
    float harmonySeconds = 0.0f, doubleSeconds = 0.0f, harmonyShare = 0.0f;
    int harmonySteps = 0, pitchOnlyRegions = 0;
};

/** A stretch of the song in one key, up to the next one (ViewState::songKeys). */
struct SongKey
{
    double start = 0.0;                 // song time (seconds); the first one's: from the beginning on, whatever stands here
    int scale = 0;                      // the major key's tonic (C = 0); a minor key has its relative major's
    bool minor = false;
    bool unsure = false;                // another key would do nearly as well

    int tonic() const noexcept { return minor ? (scale + 9) % 12 : scale; }
    bool operator== (const SongKey& o) const noexcept
    {
        return start == o.start && scale == o.scale && minor == o.minor && unsure == o.unsure;
    }
};

//==============================================================================
// The note editor (DESIGN_edit.md 8.8): what it shows of the selected event (EditView) and what it asks the model to
// do (EditCommand). Phase E2 fills EditView from the engine (JobResult notes, ghosts, edit report) and turns the
// commands into the document's edit state; tools/NazoriUiShot fills them by hand.
//
// Times: t* = input (take) time, seconds from the take's start: a note's identity, never changed by moving it
// (DESIGN_edit 4.1, 5.3); u* = output time, seconds from the event's start in the song: where it plays. Pitches in
// MIDI cents (6900 = A4).

/** Note properties: the bits of DESIGN_edit 5.2 NoteProp with the same values, so the adapter copies them as they are. */
namespace prop
{
    constexpr uint32_t centre = 1, drift = 2, vibrato = 4, onsetOut = 8, endOut = 16, timingStrength = 32,
                       pitchStrength = 64, detail = 128, transitionIn = 256, attack = 512, gain = 1024,
                       formant = 2048, mute = 4096,
                       // a flag (no value): the 음정 맞춤 macro wrote this note's pitch pins, so the note does not count
                       // as tuned by hand and the macro may process it again; a pitch pin set by hand clears it
                       // (proto edit.py PROP_BITS / correct_pitch_command)
                       macroPitch = 8192;
    /** What the P1 editor sets (2.2: E3-E7). */
    constexpr uint32_t editable = centre | drift | vibrato | onsetOut | endOut | timingStrength | pitchStrength;
    /** The P2 properties (2.3: F1 gain and mute, F2 formant, F3 transition into the note, F6 attack, F7 디테일): the
        inspector's 고급 page. A reset of a note's properties takes its pinned ones of these too. */
    constexpr uint32_t advanced = detail | transitionIn | attack | gain | formant | mute;
    constexpr uint32_t all = editable | advanced | macroPitch;
}

/** The P2 parts of the note editor the model takes (DESIGN_edit 2.3; ViewState::features). The adapter sets each as
    the document controller learns it (phase E4); a part the model does not take is not shown (its key goes to the
    host), so no edit is made that the model would drop. */
namespace feature
{
    constexpr uint32_t gain = 1, formant = 2, transition = 4, timeHandles = 8, attack = 16, detail = 32,
                       correctPitch = 64, scale = 128, trackView = 256;
    constexpr uint32_t all = gain | formant | transition | timeHandles | attack | detail | correctPitch | scale | trackView;
}

/** P2 ranges (DESIGN_edit 10.1 / 2.3; the names and values of proto edit.py ComposeConfig, reports/edit.md 11). */
namespace range
{
    constexpr double gainMinDb = -60.0, gainMaxDb = 12.0;
    constexpr double formantMaxCents = 700.0;
    constexpr double transitionMin = 0.25, transitionMax = 4.0;    // κ, the transition into a note: 25 - 400 %
    constexpr double attackMin = 0.5, attackMax = 2.0;             // α, the attack speed: 50 - 200 % (the renderer's
                                                                   // stretch range)
    /** κ < 1 widens the transition only up to either note's middle: the speed it reaches about (the medians measured on
        94 legato steps of public recordings where the speed acts, 2026-12-24: 25 % -> 0.41, 50 % -> 0.59; a quarter of
        them stay above 0.77 / 0.93), log-linear in between; 1 and faster as asked. (The engine gives no per-boundary
        limit.) */
    inline double reachedTransition (double kappa) noexcept
    {
        if (! (kappa < 1.0))
            return kappa;
        const double x = std::log2 (std::max (kappa, transitionMin));  // -2 .. 0
        const double y = x < -1.0 ? std::log2 (0.41) + (x + 2.0) * (std::log2 (0.59) - std::log2 (0.41))
                                  : std::log2 (0.59) * -x;
        return std::pow (2.0, y);
    }
}

/** The key and scale of the note grid (2.3 F5): lanes shaded by scale degree, the 스케일 snap, the 음정 맞춤 target. */
struct EditScale
{
    enum class Type : uint8_t
    {
        none = 0, major, naturalMinor, harmonicMinor, melodicMinor, dorian, phrygian, lydian, mixolydian, locrian,
        chromatic, custom
    };
    static constexpr int kNumTypes = 12;
    Type type = Type::none;
    int key = 0;                            // the tonic's pitch class (0 = C)
    uint16_t customDegrees = 0x0001;        // custom: bit d = the note d semitones above the tonic (bit 0: the tonic)
    double tuningCents = 0.0;               // the grid of the snap targets shifted by this (-50 .. 50: the reference's
                                            // tuning, from 기준에서 찾기; proto scale_snap's tuning_cents)

    bool isSet() const noexcept { return type != Type::none; }
    /** The 12-bit pitch-class set (bit p = pitch class p, C = 0), proto scale_mask; chromatic without a scale. */
    uint16_t mask() const noexcept
    {
        if (! isSet())
            return (uint16_t) 0x0FFF;
        const uint32_t d = degrees();
        const int k = ((key % 12) + 12) % 12;
        return (uint16_t) (((d << k) | (d >> (12 - k))) & 0x0FFFu);
    }
    /** Bit d set for each degree d semitones above the tonic. */
    uint16_t degrees() const noexcept
    {
        switch (type)
        {
            case Type::none:          return 0;
            case Type::major:         return (uint16_t) 0x0AB5;    // 0 2 4 5 7 9 11
            case Type::naturalMinor:  return (uint16_t) 0x05AD;    // 0 2 3 5 7 8 10
            case Type::harmonicMinor: return (uint16_t) 0x09AD;    // 0 2 3 5 7 8 11
            case Type::melodicMinor:  return (uint16_t) 0x0AAD;    // 0 2 3 5 7 9 11
            case Type::dorian:        return (uint16_t) 0x06AD;    // 0 2 3 5 7 9 10
            case Type::phrygian:      return (uint16_t) 0x05AB;    // 0 1 3 5 7 8 10
            case Type::lydian:        return (uint16_t) 0x0AD5;    // 0 2 4 6 7 9 11
            case Type::mixolydian:    return (uint16_t) 0x06B5;    // 0 2 4 5 7 9 10
            case Type::locrian:       return (uint16_t) 0x056B;    // 0 1 3 5 6 8 10
            case Type::chromatic:     return (uint16_t) 0x0FFF;
            case Type::custom:        return (uint16_t) ((customDegrees | 1u) & 0x0FFFu);
        }
        return 0;
    }
    /** Is MIDI note 'midi' one of the scale's notes (false without a scale)? */
    bool contains (int midi) const noexcept
    {
        const int d = (((midi - key) % 12) + 12) % 12;
        return (degrees() >> d) & 1u;
    }
    /** The nearest scale note to 'cents' (MIDI cents) on the semitone grid shifted by tuningCents (proto scale_snap:
        ties go up); the nearest semitone without a scale. A non-finite input comes back unchanged. */
    double nearest (double cents) const noexcept
    {
        if (! std::isfinite (cents))
            return cents;
        const uint16_t m = mask();
        auto in = [m] (int s) { return ((m >> (((s % 12) + 12) % 12)) & 1u) != 0; };
        const double x = (cents - tuningCents) / 100.0;
        int lo = (int) std::floor (x), hi = (int) std::ceil (x);
        while (! in (lo))
            --lo;
        while (! in (hi))
            ++hi;
        return tuningCents + 100.0 * ((x - lo) < (hi - x) ? lo : hi);
    }
    bool operator== (const EditScale& o) const noexcept
    {
        return type == o.type
               && (type == Type::none
                   || (key == o.key && std::abs (tuningCents - o.tuningCents) < 1.0e-9
                       && (type != Type::custom || degrees() == o.degrees())));
    }
    bool operator!= (const EditScale& o) const noexcept { return ! operator== (o); }
};

/** The 음정 맞춤 macro (2.3 F4, Melodyne's Correct Pitch; the parameters of proto edit.py correct_pitch_command): each
    note's centre moved toward its target by centrePct, its drift (the slow wandering inside the note) reduced by
    driftReductionPct, optionally a transition speed on the notes after a soft separation. The editor computes every
    note's new pins (EditCommand::changes) from these, with prop::macroPitch on the notes not tuned by hand; they are
    pins like any other (DESIGN_edit 7.5). */
struct PitchMacro
{
    /** 반음 (scale_snap on the chromatic grid) / 스케일 (the event's scale) / 기준 음 (the ghost overlapping the note
        most in output time, else the scale's note, else the semitone). Every grid is shifted by the scale's tuning. */
    enum class Target : uint8_t { semitone = 0, scale, ghost };
    double centrePct = 100.0;               // 0 .. 100 (centre_pct)
    double driftReductionPct = 0.0;         // 0 .. 100 (drift_reduction_pct)
    Target target = Target::semitone;
    bool includeEdited = false;             // 손으로 고친 음도 포함 (include_edited): a note with a centre, drift or
                                            // vibrato pin not written by the macro is left alone by default
    bool selectionOnly = true;              // the selection (else every note of the event: selection None)
    double transition = std::numeric_limits<double>::quiet_NaN();  // κ on the notes after a soft separation (NaN: none)
};

/** One answer of 기준에서 찾기 (2.3 F5, owner decision 2026-12-23: the best three are offered, the first chosen):
    proto suggest_key's ranking entries; score: the Pearson correlation of the reference's pitch-class profile with
    the key's profile (-1 .. 1). The scale is major or natural minor, its tuning the reference's. */
struct KeySuggestion
{
    EditScale scale;
    double score = 0.0;
};

/** Why a note's free room ends on one side (decision 5): what the hint says when a drag is clamped there. */
enum class RoomLimit : uint8_t
{
    none = 0,               // no neighbour on that side (the event's edge, or the map's own limit)
    neighbourFull = 1,      // the unedited neighbour stretched / shrank as far as its stretch limits allow (saturated)
    neighbourPinned = 2,    // the neighbour's timing is edited (pinned): it is never moved
    stretch = 3,            // a stretch: the note itself cannot get longer / shorter (its voiced steps' 0.5 - 2 x)
    held = 4                // a protected area or a note with its own timing strength lies there: it would begin to give way
};
static_assert ((int) RoomLimit::none == (int) RoomKind::none && (int) RoomLimit::neighbourFull == (int) RoomKind::neighbourFull
                   && (int) RoomLimit::neighbourPinned == (int) RoomKind::neighbourPinned
                   && (int) RoomLimit::stretch == (int) RoomKind::stretch && (int) RoomLimit::held == (int) RoomKind::held,
               "ui::RoomLimit has nazori::RoomKind's values (setNoteRoom copies them)");

/** One note of the selected event: DESIGN_edit 5.1 plus what the editor needs to draw and clamp it. */
struct EditNote
{
    double t0 = 0.0, t1 = 0.0;              // voiced span, input time (identity)
    double u0 = 0.0, u1 = 0.0;              // voiced span, output time: final (what plays)
    double autoU0 = 0.0, autoU1 = 0.0;      // ... of the automatic layer (the inspector's 박자 / 길이 are relative to it)
    double leadIn = 0.0, tail = 0.0;        // attached consonant / breath before u0 / after u1 (seconds): moved with the
                                            // note, never pitch-shifted (drawn hatched)
    double centre = 0.0;                    // final centre (cents)
    double autoCentre = 0.0;                // centre of the automatic layer
    double originalCentre = 0.0;            // the recording's centre
    uint32_t pinned = 0;                    // prop:: bits the user edited; the others follow the automatic layer (4.3)
    double driftPct = 100.0, vibratoPct = 100.0;            // when pinned: % of the RECORDING's drift / vibrato, 0..200
    double driftStartPct = 100.0, vibratoStartPct = 100.0;  // where a first edit starts: the % that best matches the
                                                            // current curve (4.3, least squares; the model computes it)
    double pitchStrength = 1.0, timingStrength = 1.0;       // when pinned: per-note strength 0..1 (else the knobs)
    bool softBefore = false, softAfter = false;             // legato with the previous / next note (soft separation)
    bool splitBefore = false;               // the separation before it is a split of the user's: one sung note goes on across it
    // F3: a transition speed INTO this note changes something. The model clears it at a legato join whose pitch the
    // composition cannot reshape (no clear step from the one note to the other): the mark there says so
    bool transitionWorks = true;
    // the place / the length set by hand was not reached (by more than 10 ms): the notes beside it left less room
    bool placeMissed = false, lengthMissed = false;
    double centreMissed = 0.0;              // cents: the centre set by hand was not reached (0: by less than one can hear)
    bool strengthMissed = false;            // the note's own timing strength was not kept (by more than 10 ms): a note beside it needs room
    // EditView::pending: how far from centre, u0 and u1 the edits on their way put the note. An arrow key goes on from
    // there (a held key repeats every 33 ms, a render takes 0.1 s and more: steps from the notes shown would be lost)
    double aheadCents = 0.0, aheadOnset = 0.0, aheadEnd = 0.0;
    uint8_t origin = 0;                     // 0 automatic boundaries, 1 made by a user split, 2 by a user merge
    bool muted = false;                     // P2 (drawn as an outline only)
    // P2 values when pinned (DESIGN_edit 2.3 / 5.2; unpinned: 0 dB, 0 cents, the automatic transition and attack, the
    // knob's 디테일): gain -60..+12 dB, formant -700..+700 cents, the transition INTO this note from its legato
    // predecessor and the attack as speeds 0.25..4 (100 % = as recorded), 디테일 0..1
    double gainDb = 0.0, formantCents = 0.0, transitionIn = 1.0, attack = 1.0, detail = 0.0;
    std::vector<std::pair<double, double>> timeHandles;     // F6: (take time, output time) inside the note, sorted
    // how much of the pitch correction the note got: 1, or 0 in a phrase under which the reference has too little sound; and
    // the cents it stays from the reference's pitch at full strength (isDoubtful)
    double autoWeight = 1.0, autoLeftCents = 0.0;
    double levelDb = 0.0;                   // F9: the recording's level of the note against the event's loudest (<= 0)
    // a harmony's note (docs/harmony.md): the interval from the reference's note in steps of the scale (0: the same note), whether
    // the reference rests there, and whether another semitone is nearly as likely
    bool harmony = false, harmonyAlone = false, harmonyUnsure = false;
    int harmonySteps = 0;
    // (F6, owner decision 2026-12-23) the attack speeds the composition can meet on this note (the renderer's slope
    // limit and the rigid transient: proto reports/edit.md 11.3), from the model like the free room: NaN = not known
    // (the editor asks EditorActions::attackRange for the notes its inspector shows, and assumes 0.5 - 2 meanwhile);
    // [1, 1]: the note takes no attack anchor (its attack cannot change);
    // attackMin > attackMax (+inf / -inf): computed, no speed is placed as asked (범위 없음)
    double attackMin = std::numeric_limits<double>::quiet_NaN(), attackMax = std::numeric_limits<double>::quiet_NaN();
    // Free room in output time, the unedited neighbours released (owner decision 5, DESIGN_edit 7.4 / 8.3):
    // u0 may go to [onsetMin, onsetMax], u1 to [endMin, endMax]. onsetFree / endFree: how far the facing side reaches
    // without changing the neighbour (a gap absorbs the move); beyond it, up to onsetMin / endMax, the adjacent
    // unedited note on that side makes room (its near edge moves, its far-side anchor stays). onsetMax / endMin are
    // the trailing sides (a legato neighbour stretches after the note; a gap simply grows). Beyond the limits a drag
    // is clamped and *Why says why. The ±1 s rule from the automatic onset (DESIGN_edit 10.1) is the editor's own.
    double onsetMin = -1.0e9, onsetFree = -1.0e9, onsetMax = 1.0e9;
    double endMin = -1.0e9, endFree = 1.0e9, endMax = 1.0e9;
    RoomLimit onsetMinWhy = RoomLimit::none, onsetMaxWhy = RoomLimit::none;
    RoomLimit endMinWhy = RoomLimit::none, endMaxWhy = RoomLimit::none;
    // Free room of a stretch (DESIGN_edit 8.2 front / back edge: one edge moves, the other stays where it plays), from
    // the engine (NoteRoom::onsetEarliest ...): u0 alone may go to [frontMin, frontMax], u1 alone to [backMin,
    // backMax], the note's own 0.5 - 2 x included (why stretch). All four at +-1e9: not known (the editor then uses
    // the room above and its own 0.5 - 2 x rule).
    double frontMin = -1.0e9, frontMax = 1.0e9, backMin = -1.0e9, backMax = 1.0e9;
    RoomLimit frontMinWhy = RoomLimit::none, frontMaxWhy = RoomLimit::none;
    RoomLimit backMinWhy = RoomLimit::none, backMaxWhy = RoomLimit::none;
};

/** A note whose free room was not filled keeps the defaults above (the model fills it on short takes only; the editor
    then asks EditorActions::noteRoom for the notes it moves). A filled room never has all four facing limits at
    these exact values: the engine's limits are output times (or +-infinity where nothing limits the move). */
inline bool hasNoteRoom (const EditNote& n) noexcept
{
    return ! (n.onsetMin == -1.0e9 && n.onsetFree == -1.0e9 && n.endFree == 1.0e9 && n.endMax == 1.0e9);
}

/** The stretch limits (frontMin ... backMax) are filled (see EditNote). */
inline bool hasEdgeRoom (const EditNote& n) noexcept
{
    return ! (n.frontMin == -1.0e9 && n.frontMax == 1.0e9 && n.backMin == -1.0e9 && n.backMax == 1.0e9);
}

/** The view's free room of one note (every room field of EditNote) from the engine's (nazori::NoteRoom, noteFreeRoom),
    the mapping phase E1 specified plus the engine's stretch limits:
      a move of the whole note (onset and end by the same amount, the neighbours' side):
        onsetFree = ownEarliest, onsetMin = releasedEarliest (earlier: the previous note's side; why earliestWhy);
        endFree = ownLatest + (u1 - u0), endMax = releasedLatest + (u1 - u0) (later: the next note's; why latestWhy);
      the trailing sides of a block of notes moving together (its first note's onset moving later pulls the previous
      note's side, its last note's end moving earlier the next note's): onsetMax = onsetLatest, endMin = endEarliest
      where a neighbour ends those (onsetLatestWhy / endEarliestWhy); where the note's own stretch ends them the side
      is not known: no limit here (+-1e9; the whole-note limits above already hold one note's);
      a stretch (one edge moves, the other stays): frontMin / frontMax = onsetEarliest / onsetLatest, backMin /
      backMax = endEarliest / endLatest, with their RoomKind (stretch: the note's own 0.5 - 2 x).
    RoomKind and RoomLimit have the same values. n.u0 and n.u1 must be set. The limits come out ordered around the
    note (onsetMin <= onsetFree <= u0 <= onsetMax, endMin <= u1 <= endFree <= endMax, frontMin <= u0 <= frontMax,
    backMin <= u1 <= backMax); a NaN limit counts as none. The editor adds the +-1 s rule itself (DESIGN_edit 10.1). */
inline void setNoteRoom (EditNote& n, const NoteRoom& room) noexcept
{
    const double len = n.u1 - n.u0;
    auto low = [] (double v, double at)         // at or before 'at' (NaN: no limit)
    {
        return std::isnan (v) ? -std::numeric_limits<double>::infinity() : v < at ? v : at;
    };
    auto high = [] (double v, double at)        // at or after 'at'
    {
        return std::isnan (v) ? std::numeric_limits<double>::infinity() : v > at ? v : at;
    };
    auto limit = [] (RoomKind k) { return (RoomLimit) (uint8_t) k; };
    // the whole note; the released room is never smaller than the own room
    n.onsetFree = low (room.ownEarliest, n.u0);
    n.onsetMin = low (room.releasedEarliest, n.onsetFree);
    n.endFree = high (room.ownLatest + len, n.u1);
    n.endMax = high (room.releasedLatest + len, n.endFree);
    n.onsetMinWhy = limit (room.earliestWhy);
    n.endMaxWhy = limit (room.latestWhy);
    // the trailing sides of a block: known where a neighbour (not the note's own stretch) ends the edge
    const bool beforeKnown = room.onsetLatestWhy != RoomKind::stretch, afterKnown = room.endEarliestWhy != RoomKind::stretch;
    n.onsetMax = beforeKnown ? high (room.onsetLatest, n.u0) : 1.0e9;
    n.onsetMaxWhy = beforeKnown ? limit (room.onsetLatestWhy) : RoomLimit::none;
    n.endMin = afterKnown ? low (room.endEarliest, n.u1) : -1.0e9;
    n.endMinWhy = afterKnown ? limit (room.endEarliestWhy) : RoomLimit::none;
    // the stretches
    n.frontMin = low (room.onsetEarliest, n.u0);
    n.frontMax = high (room.onsetLatest, n.u0);
    n.backMin = low (room.endEarliest, n.u1);
    n.backMax = high (room.endLatest, n.u1);
    n.frontMinWhy = limit (room.onsetEarliestWhy);
    n.frontMaxWhy = limit (room.onsetLatestWhy);
    n.backMinWhy = limit (room.endEarliestWhy);
    n.backMaxWhy = limit (room.endLatestWhy);
}

/** A note of the reference in the target's OUTPUT time (where the reference sings), centre + K (DESIGN_edit 5.1, 6). */
struct EditGhost
{
    double u0 = 0.0, u1 = 0.0;
    double centre = 0.0;
};

/** A protected area (automatic correction off, DESIGN_edit 7.3): input span (its identity) and output span (drawn). */
struct EditArea
{
    double t0 = 0.0, t1 = 0.0, u0 = 0.0, u1 = 0.0;
};

/** An edit the model could not bind to a note of the current analysis (DESIGN_edit 5.3): kept, listed, never applied. */
struct EditOrphan
{
    double t0 = 0.0, t1 = 0.0;              // the note's input span when it was edited
    double centre = 0.0;                    // the recording's centre then
    uint32_t set = 0;                       // its prop:: bits
};

/** The curves of the selected event in OUTPUT time on one uniform grid (NaN: unvoiced / none). */
struct EditCurves
{
    double start = 0.0, step = 0.005;       // output time of point 0, spacing (seconds)
    std::vector<float> reference;           // the reference's pitch where it sings, + K (inside the ghosts)
    std::vector<float> original;            // the recording's pitch where its content now plays
    std::vector<float> corrected;           // the final pitch (what plays)
    std::vector<float> offset;              // 박자 띠: timing still between the result and the reference (seconds, + = the reference is later)
    std::vector<float> confidence;          // 박자 띠: the alignment's confidence 0..1

    size_t size() const noexcept { return corrected.size(); }
    double end() const noexcept { return start + step * (double) corrected.size(); }
};

/** Takes the strays out of a pitch curve before it is drawn (never out of the analysis): a run of less than about 50 ms,
    alone, more than seven semitones from what is sung just before and just after it, is the hum inside a consonant, not a
    pitch anybody hears. 'noteAt (t0, t1, cents)': a note of this pitch is shown there; its line stays. */
template <typename NoteAt>
void hideStrays (std::vector<float>& v, double start, double step, NoteAt&& noteAt)
{
    constexpr double longest = 0.045, reach = 0.3;      // seconds, between the run's first and last point; to its neighbours
    constexpr float away = 700.0f;                      // cents
    const float none = std::numeric_limits<float>::quiet_NaN();
    const size_t n = v.size();
    float last = none;                                  // the end of the run before (of those that stay)
    size_t lastEnd = 0;
    for (size_t a = 0; a < n;)
    {
        if (! std::isfinite (v[a]))
        {
            ++a;
            continue;
        }
        size_t b = a, next = 0;
        while (b < n && std::isfinite (v[b]))
            ++b;
        for (next = b; next < n && ! std::isfinite (v[next]);)
            ++next;
        const bool before = std::isfinite (last) && (double) (a - lastEnd) * step < reach;
        const bool after = next < n && (double) (next - b) * step < reach;
        const float mid = v[a + (b - a) / 2];
        if ((double) (b - a - 1) * step < longest && (before || after) && (! before || std::abs (mid - last) > away)
            && (! after || std::abs (mid - v[next]) > away) && ! noteAt (start + (double) a * step, start + (double) b * step, mid))
            std::fill (v.begin() + (std::ptrdiff_t) a, v.begin() + (std::ptrdiff_t) b, none);
        else
        {
            last = v[b - 1];
            lastEnd = b;
        }
        a = next;
    }
}

enum class EditMode : uint8_t
{
    editable = 0,       // the notes can be edited
    analysing,          // the event is analysed: no notes yet (분석이 끝나면 편집할 수 있습니다)
    readOnly,           // its edits come from a newer Nazori (DESIGN_edit 5.4): shown, not editable
    unavailable         // the event cannot be analysed (an error state of its track; EditView::message says why)
};

/** The note editor's event (DESIGN_edit 8.8). */
struct EditView
{
    uint64_t eventId = 0;                   // which event (another one: the view fits it)
    int eventIndex = 0, eventCount = 0;     // its place among the selected track's events (이전 / 다음)
    double length = 0.0;                    // the event's length (output time, seconds), its lead included
    double songStart = 0.0;                 // the view's time 0 in song time (the ruler's labels)
    double lead = 0.0;                      // the event starts here: its take does up to 20 ms earlier (TakeSamples)
    bool areaMissed = false;                // a protected area's timing gave way (by more than 10 ms) to a note placed beside it
    EditMode mode = EditMode::editable;
    TakeState takeState = TakeState::ok;    // not ok: the automatic layer is gated (identity), manual edits still apply (3.4)
    bool noReference = false;               // a target without a reference under it: manual edits only, no ghosts (3.5)
    bool ofReference = false;               // an event of the reference track: manual edits only, which the targets follow
    bool shared = false;                    // its audio modification is shared by a copy: edits apply to both (decision 3)
    bool applyFailed = false;               // the last region / full render of an edit failed: the previous audio plays
    bool editsUnreadable = false;           // the stored edits could not be read and are ignored (5.4)
    bool automaticPending = false;          // compare 자동: its render is being made (8.6)
    bool pending = false;                   // the newest committed edits are still being rendered: the notes are those before
    float progress = 0.0f;                  // analysing: 0..1
    float headLostSeconds = 0.0f, tailLostSeconds = 0.0f;   // content moved past the event's edges (7.8)
    float offBySeconds = 0.0f, reachSeconds = 0.25f;        // as TrackView's, of this event
    juce::String message;                   // unavailable: why; analysing: what it waits for
    std::vector<EditNote> notes;            // sorted by u0, not overlapping
    std::vector<EditGhost> ghosts;          // sorted by u0
    std::vector<EditArea> protectedAreas;   // sorted, disjoint
    std::vector<EditOrphan> orphans;
    EditCurves curves;
    uint64_t revision = 0;                  // bumped by every committed change of the event's edits
    uint32_t previewSerial = 0;             // the preview command this view already shows composed (0: none)
    // F5: the key / scale set for the note grid (none: none), and the model's answer to EditorActions::suggestScale
    // ("기준에서 찾기": from the reference's notes, proto ghost_key's ranking)
    EditScale scale;
    // the song's keys in this view's output time, each from 'first' on (the first one's: from the beginning on), as this event
    // sings them (transposed: with it); empty: not known. The grid's scale where none is set
    std::vector<std::pair<double, EditScale>> songKeys;
    std::vector<KeySuggestion> suggestions; // the best first, at most three (empty: not asked, or none found)
    bool suggesting = false;                // asked, no answer yet
    // the track view (F8; the editor's merged view of every event of the track): each event's output span in this view, the
    // event (its eventId) of each note and of each protected area, where each event begins in this view (its eventId, seconds)
    // and the event the host shows (the banner, its list and 이 이벤트 are about it); all empty in an event's own view
    std::vector<std::pair<double, double>> eventSpans;
    std::vector<uint64_t> noteEvents, areaEvents;
    std::vector<std::pair<uint64_t, double>> eventStarts;
    uint64_t shownEvent = 0;

    bool editable() const noexcept { return mode == EditMode::editable; }
    /** The song's key at an output time (none: not known). */
    EditScale songKeyAt (double u) const
    {
        const EditScale* s = songKeys.empty() ? nullptr : &songKeys.front().second;
        for (const auto& k : songKeys)
            if (k.first <= u)
                s = &k.second;
        return s != nullptr ? *s : EditScale();
    }
};

/** One note's part of an edit: values for the bits in 'set', the bits in 'reset' back to automatic (following). */
struct NoteChange
{
    int index = -1;                         // EditView::notes index when the command was made
    double t0 = 0.0, t1 = 0.0;              // the note's input span (its identity, DESIGN_edit 5.3)
    uint32_t set = 0, reset = 0;            // prop:: bits
    double centre = 0.0;                    // cents (absolute)
    double driftPct = 100.0, vibratoPct = 100.0;
    double onsetOut = 0.0, endOut = 0.0;    // output time (absolute)
    double pitchStrength = 1.0, timingStrength = 1.0;
    // P2 (EditNote's meaning and ranges)
    double gainDb = 0.0, formantCents = 0.0, transitionIn = 1.0, attack = 1.0, detail = 0.0;
    std::vector<std::pair<double, double>> timeHandles;     // Kind::timeHandle: the note's handles after the change
    uint64_t eventId = 0;                   // the track view (F8): the event of this note (EditView::eventId; 0: the
                                            // event of the command)
};

/** A note the automatic correction left as it was sung because the reference has little sound there, by enough to hear. */
/** A harmony's note that may be meant to be another semitone, as long as its pitch is not set by hand. */
inline bool isUnsure (const EditNote& n) noexcept
{
    return n.harmony && n.harmonyUnsure && (n.pinned & prop::centre) == 0 && ! n.muted;
}

inline bool isDoubtful (const EditNote& n) noexcept
{
    return n.autoWeight < 0.9 && std::abs (n.autoLeftCents) >= 15.0 && (n.pinned & prop::centre) == 0
           && ! ((n.pinned & prop::pitchStrength) != 0 && n.pitchStrength <= 0.0);
}

/** [기준에 맞추기]: the note's own strengths become 100 %. Where the automatic correction left it alone there is nothing for
    them to act on: such a note gets the reference's pitch as its own. */
inline void matchReference (NoteChange& ch, const EditNote& n) noexcept
{
    ch.set |= prop::pitchStrength | prop::timingStrength;
    ch.pitchStrength = ch.timingStrength = 1.0;
    if (isDoubtful (n))
    {
        ch.set |= prop::centre;
        ch.centre = n.autoCentre + n.autoLeftCents;
    }
}

/** What the note editor asks the model to do (applyEdit: one undo step; previewEdit: while dragging). */
struct EditCommand
{
    enum class Kind : uint8_t
    {
        none = 0,           // previewEdit: drop the preview (a cancelled drag, or one that ended where it started)
        notes,              // 'changes'
        split,              // split the note changes[0] at 'time' (input; 'outTime' = where it was clicked)
        merge,              // merge the two notes changes[0], changes[1] at the separation 'time'
        separation,         // make the separation between changes[0] and changes[1] soft or hard ('soft')
        protect,            // a new protected area [t0, t1] (input) = [u0, u1] (output)
        resizeArea,         // protected area 'area' becomes [t0, t1] = [u0, u1]
        unprotect,          // remove protected area 'area'
        resetBoundaries,    // remove the user's splits / merges inside [t0, t1] (input)
        resetEvent,         // every edit of the event
        resetTrack,         // every edit of every event of the selected track
        clearOrphans,       // delete the event's orphaned edits
        correctPitch,       // 음정 맞춤 (F4): 'changes' hold every note's new centre / drift pins, 'macro' how they came
        setScale,           // the key / scale of the note grid becomes 'scale' (F5)
        timeHandle          // the time handles of each note in 'changes' become its timeHandles (F6; empty: none); the
                            // note's onset and end are pinned where they play when they were not (proto
                            // time_handle_command: the handles warp the inside, the ends stay)
    };
    Kind kind = Kind::none;
    std::vector<NoteChange> changes;
    double time = 0.0, outTime = 0.0;
    bool soft = false;
    int area = -1;                          // resizeArea, unprotect: its index in its event (in the track view too: eventId)
    double t0 = 0.0, t1 = 0.0, u0 = 0.0, u1 = 0.0;
    uint32_t serial = 0;                    // rising: each preview (a drop too) a new one; a drag's final command
                                            // carries its newest preview's serial (the model ends that preview)
    juce::String label;                     // the undo step's name (음높이, 박자 ...)
    PitchMacro macro;                       // correctPitch
    EditScale scale;                        // setScale
    uint64_t eventId = 0;                   // the track view (F8): the event a command of one event is for (0: the shown
                                            // one); notes carry their own (NoteChange::eventId)

    bool isEmpty() const noexcept
    {
        return kind == Kind::none
               || ((kind == Kind::notes || kind == Kind::correctPitch || kind == Kind::timeHandle) && changes.empty());
    }
};

/** At most one preview per interval to the model (the adapter between the editor and the document, DESIGN_edit 3.1 /
    10.2: while dragging, the region is re-rendered at most 10 times per second). The newest preview wins: one that
    comes too soon waits and goes out when its time comes (the last one of a drag is never lost); a drop
    (Kind::none) goes out at once and discards a waiting preview, as a commit does (clear). Times in ms of any clock. */
class PreviewThrottle
{
public:
    explicit PreviewThrottle (double intervalMs = 100.0) noexcept : interval (intervalMs) {}

    /** A new preview at 'now': true = send it now; false = it waits (due () gives it when its time comes). */
    bool offer (const EditCommand& c, double now)
    {
        if (c.kind == EditCommand::Kind::none)
        {
            clear();
            return true;
        }
        if (now - lastSent >= interval)
        {
            lastSent = now;
            pending = false;
            return true;
        }
        waiting = c;
        pending = true;
        return false;
    }
    /** The waiting preview, when its time has come (then it counts as sent). */
    bool due (double now, EditCommand& out)
    {
        if (! pending || now - lastSent < interval)
            return false;
        out = waiting;
        pending = false;
        lastSent = now;
        return true;
    }
    /** Milliseconds until the waiting preview is due (0: now), -1 when none waits. */
    double wait (double now) const noexcept
    {
        if (! pending)
            return -1.0;
        const double left = interval - (now - lastSent);
        return left > 0.0 ? left : 0.0;
    }
    bool hasWaiting() const noexcept { return pending; }
    /** The waiting preview now, whatever its time (a commit is about to end it); false when none waits. */
    bool take (EditCommand& out)
    {
        if (! pending)
            return false;
        out = waiting;
        pending = false;
        return true;
    }
    /** A drop or a commit: a waiting preview is discarded. */
    void clear() noexcept { pending = false; }

private:
    double interval, lastSent = -1.0e18;
    bool pending = false;
    EditCommand waiting;
};

struct ViewState
{
    bool araBound = true;               // false: loaded as an ordinary insert -> the notice view
    std::vector<TrackView> tracks;      // in track order
    int selectedTrack = -1;             // whose curves are shown
    bool hasReference = false;
    Params params;
    bool compare = false;               // A/B: the original plays instead of the correction
    bool bounceIncomplete = false;      // a bounce had to use uncorrected audio somewhere
    bool engineIsStub = false;          // the engine is the pass-through placeholder (test builds only)
    std::shared_ptr<const Curves> curves;   // of the selected track (nullptr: none yet)
    double curvesSongStart = std::numeric_limits<double>::quiet_NaN();     // song time of their time 0 (NaN: not known)
    bool canSeek = false;                   // the host takes a play position (EditorActions::setPlayPosition)
    // the song's keys in order (empty: not known yet, or nothing is sung), and whether they were set by hand
    std::vector<SongKey> songKeys;
    bool songKeysByHand = false;
    // the note editor (DESIGN_edit 8): the selected event (nullptr: none selected -> the curve view as before)
    std::shared_ptr<const EditView> edit;
    int compareMode = 2;                // 0 원본 (= compare), 1 자동, 2 최종 (8.6)
    bool canUndo = false, canRedo = false;      // Nazori's own edit history (5.5)
    juce::String undoLabel, redoLabel;          // the steps Ctrl+Z / Ctrl+Shift+Z would undo / redo
    // P2 (DESIGN_edit 2.3): the parts the model takes (feature::), and for the track view (F8) every event of the
    // selected track in song order (empty: no track view); the event of 'edit' is one of them
    uint32_t features = 0;
    std::vector<std::shared_ptr<const EditView>> trackEdits;
    // the track that was chosen as the reference has no event left (then hasReference is false), and its name
    bool referenceIsEmpty = false;
    juce::String emptyReference;
};

/** What the model did with a committed edit. */
enum class EditAnswer
{
    applied,                    // one undo step; the event's next EditView has it
    unchanged,                  // everything was as asked already (a reset of what is not edited): no step, no new view
    refused,                    // not possible now: the event was just trimmed or is gone, unknown note, read-only edits
    notStorable,                // the song could not store the recording's edits with it (edit::encodeBlob): not made
    tooNear                     // a split too near to an end of its note in the recording's time: not made
};

/** EditView::eventId of the track view's merged view (never an event's). */
constexpr uint64_t kTrackViewId = 0x7472616b56696577ull;

/** How a Nazori window was set up when it closed, for the next one. A host with an ARA editor per event (Studio One) closes
    the window and opens another one at every click on another event: that one goes on as this one was. Kept with the
    document while it is open, not saved. */
struct WindowState
{
    /** Where the user had scrolled and zoomed the note view of an event to. */
    struct Place { double start = 0.0, pxPerSec = 100.0, topCents = 7200.0; float laneHeight = 14.0f; };

    bool noteEditorOpen = true, advancedRow = false, listExpanded = false, trackView = false;
    int tool = 0, snap = 0;                     // EditTool, SnapMode
    bool showOriginal = true, inspectorShown = true;
    int inspectorPage = 0;
    int inspectorLink = -1;                     // its own 연동 (0 / 1); -1: as the knobs'
    std::map<uint64_t, Place> places;           // per event (EditView::eventId); an event not in it is shown as a whole
};

class EditorActions
{
public:
    virtual ~EditorActions() = default;
    virtual void setTrackRole (int trackIndex, Role role) = 0;   // Role::reference or Role::target
    /** A track's own share of the strengths, as a step of the history ('what', 'gesture': as changeParams). */
    virtual void setTrackMix (int /*trackIndex*/, const TrackMix&, const juce::String& /*what*/, int /*gesture*/) {}
    /** The song's keys from now on ('what': the step's name in the history), and: found by the model again. */
    virtual void setSongKeys (const std::vector<SongKey>&, const juce::String& /*what*/) {}
    virtual void findSongKeys() {}
    virtual void setParams (const Params&) = 0;
    /** setParams as a step of Nazori's own history (undo): 'what' names it; the values of one drag of a knob (the same
        'gesture', not 0) are one step. */
    virtual void changeParams (const Params& p, const juce::String& /*what*/, int /*gesture*/) { setParams (p); }
    virtual void setCompare (bool) = 0;
    virtual void selectTrack (int trackIndex) = 0;

    // the note editor (DESIGN_edit 8.8); empty until the adapter implements them (phase E2)
    virtual void applyEdit (const EditCommand&) {}     // a committed edit: one undo step
    virtual void previewEdit (const EditCommand&) {}   // while dragging, no undo step; Kind::none drops the preview
    virtual void undo() {}
    virtual void redo() {}
    virtual void setCompareMode (int) {}               // 0 원본, 1 자동, 2 최종
    virtual void stepEvent (int) {}                    // -1: the previous, +1: the next event of the selected track
    /** The free room of note 'note' of the shown event (EditView::notes order) into out.onset* / end* and the *Why
        fields, when EditView did not fill it (hasNoteRoom false: long takes; the model computes it on request, a few
        ms). The editor asks for the notes a time move or stretch is about to move. false: not known (the editor then
        clamps by its own rules only). */
    virtual bool noteRoom (int /*note*/, EditNote& /*out*/) { return false; }
    /** 기준에서 찾기 (F5): asks the model for the key / scale of the reference's notes; its answer comes in
        EditView::suggestions, the best three (EditView::suggesting meanwhile). */
    virtual void suggestScale() {}
    /** The attack speeds note 'note' of the shown event can reach (F6), into out.attackMin / attackMax, when EditView
        did not fill them (NaN): computed now, about the cost of noteRoom. false: not known. */
    virtual bool attackRange (int /*note*/, EditNote& /*out*/) { return false; }
    /** The editor shows the track view (F8) or not: while it does, the model fills ViewState::trackEdits (every event of
        the selected track, in song order). */
    virtual void setTrackView (bool) {}

    // the host's transport (PlayheadLine asks about 30 times a second)
    /** Where the host plays, in song time (seconds); 'playing' false: it is stopped there. false: not known. */
    virtual bool playPosition (double& /*songSeconds*/, bool& /*playing*/) { return false; }
    /** Asks the host to go on (or start) from this song time. false: this host takes no such request. */
    virtual bool setPlayPosition (double /*songSeconds*/) { return false; }
    /** Asks the host to start (from its play position) or to stop. false: this host takes no such request. */
    virtual bool setPlaying (bool /*play*/) { return false; }
};

} // namespace nazori::ui
