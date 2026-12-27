// The key of a song over time (조, and where it changes), found from the notes its voices sing.
//
// A song in one key is one span; a modulation starts another. The search looks at the song in frames of 0.1 s: how well the
// notes that sound there fit each of the 24 major and minor keys, with a price for changing the key, lower after a rest. The
// cheapest way through the song is the key map. The tuning of the song (how far its semitones lie from A = 440 Hz) is found
// with it: the one under which the notes make most sense.
//
// Measured on the melodies of 378 songs in one key of POP909 (Wang et al., ISMIR 2020), sung with an error of 25 / 40 cents,
// the last part of the song moved to another key: docs/harmony.md.
//
// Pitch in MIDI cents, time in seconds of any axis (the song's, or a take's). No exception leaves this module except
// std::bad_alloc.
#pragma once

#include "../dsp/Common.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace nazori::harmony
{

/** One sung note, as the key search reads it. */
struct KeyNote
{
    double t0 = 0.0, t1 = 0.0;          // seconds
    double cents = 0.0;                 // its pitch
    double weight = 1.0;                // 0..1: how steady it is (a glide says little about the key)
};

/** A stretch of the song in one key. A major key and its relative minor have the same seven notes: 'scale' is what the notes
    decide (reliably), 'minor' which of the two names fits better (a guess). */
struct KeySpan
{
    double t0 = 0.0, t1 = 0.0;          // [t0, t1); the first span starts at -infinity, the last ends at +infinity
    int scale = 0;                      // 0..11: the pitch class of the major key's tonic (C = 0; A minor has scale 0)
    bool minor = false;
    int other = -1;                     // the next best scale (-1: none), and how much better this one is (in nats; set by hand:
    double margin = 0.0;                // infinite)

    int tonic() const noexcept { return minor ? (scale + 9) % 12 : scale; }
    bool operator== (const KeySpan& o) const noexcept
    {
        return t0 == o.t0 && t1 == o.t1 && scale == o.scale && minor == o.minor && other == o.other && margin == o.margin;
    }
};

/** KeySpan::margin below this: worth a look, another scale would do nearly as well (pieces of 80 s of pop songs, half of them with a
    change: 1 in 3 of these is another scale, mostly one a fifth away, and 1 in 9 of the others). */
constexpr double kUnsureKey = 6.0;

struct KeyMap
{
    std::vector<KeySpan> spans;         // in order, without gaps; empty: nothing known
    double tuningCents = 0.0;           // the song's semitones lie at 100 n + tuningCents
    /** How much better these keys explain the notes than no key at all does (nats, a sum over them). Singing: some 5 for every
        second of it; speech stays around 0 however long it is. */
    double evidence = 0.0;

    bool empty() const noexcept { return spans.empty(); }
    /** The span t lies in, nullptr when nothing is known. */
    const KeySpan* at (double t) const noexcept;
    /** The same map on an axis that starts dt later: t -> t - dt. */
    KeyMap from (double dt) const;
    /** What a take between t0 and t1 needs of it, in the take's time: the spans that reach into it or lie less than 'pad' beside it,
        their borders to the millisecond. Takes that lie the same in the same keys get the same map, wherever in the song that is. */
    KeyMap window (double t0, double t1, double pad = 0.0) const;
    /** To the precision a song keeps it with, so that a map found again from a few notes more is mostly the same one: the tuning to
        1 cent, margins to half a nat (8 at most), the evidence to 4 nats (24 at most: more decides nothing), borders to the
        millisecond (a key that begins and ends in the same one is dropped). */
    KeyMap rounded() const;
    bool operator== (const KeyMap& o) const noexcept
    {
        return spans == o.spans && tuningCents == o.tuningCents && evidence == o.evidence;
    }
    bool operator!= (const KeyMap& o) const noexcept { return ! operator== (o); }
};

struct KeyConfig
{
    double frameS = 0.1;
    double sigmaC = 35.0;               // how far from its semitone a note is sung (standard deviation)
    double outlier = 0.02;              // the share of notes that say nothing
    double unitS = 0.25, longestS = 1.0;    // a note counts by its length: 1 per unitS, not more than longestS
    double change = 25.0;               // the price of another scale, in nats, and of the relative key
    double relative = 8.0;
    double restLoS = 0.25, restHiS = 1.0, rest = 0.6;   // after a rest the price falls to this share of it
    double tuningSigmaC = 12.0, tuningFloor = 5.0;      // songs are in tune with A = 440 Hz more often than not
};

/** The key map of these notes (any order; notes of several voices may sound together, the same pitch class at the same time counts
    once). False (out empty) when there is no usable note. */
bool findKeys (const std::vector<KeyNote>& notes, KeyMap& out, const KeyConfig& cfg = {});

/** The notes of several takes that sing the same song (in its time; the lead first) as one voice: a note of a later take counts only
    where none of those before it sings. So a line that was analysed twice, or doubled, counts once. */
std::vector<KeyNote> oneVoice (const std::vector<std::vector<KeyNote>>& takes);

/** Is this map as good as 'before' was (the same keys, borders within half a second, the tuning within 4 cents)? Then the song keeps
    the one it has. */
bool sameKeys (const KeyMap& before, const KeyMap& now) noexcept;

/** How much better a pitch fits a key (its semitones at 100 n + tuningCents) than none, in nats. */
double keyFit (const KeySpan&, double tuningCents, double cents) noexcept;

/** log P (pitch class | the key): how often the melodies and other voices of pop songs sing each degree. scale 0..11. */
double logShare (int scale, bool minor, int pitchClass) noexcept;
/** The same for a span of the map (with the share of its next best scale mixed in). */
double logShare (const KeySpan&, int pitchClass) noexcept;

/** Is the pitch class one of the seven notes of the scale? */
bool inScale (int scale, int pitchClass) noexcept;
/** The number of the semitone n counted in steps of the scale; a note between two degrees lies half a step above the lower one. */
double scaleSteps (int semitone, int scale) noexcept;

} // namespace nazori::harmony
