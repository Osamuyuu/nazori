// Which notes of a take are a harmony of the reference (코러스: a third above, a sixth below ...), which semitone each of them
// is meant to be, and the pitch the correction follows there.
//
// A double sings the reference's notes; it is pulled to them as before. A harmony voice sings notes of its own that go with
// them. Whether a line is one or the other is decided line by line from the interval between the two voices (a double is a
// unison or an octave most of the time); a wrong note inside a double stays a wrong note of the double. Speech, and whatever else
// has no pitch of the song's keys, is neither, and so is a line of its own (an ad-lib, a held "ooh") as long as nothing else on the
// track is a harmony: both are left as a double is.
//
// For the notes of a harmony the intended semitone is the most likely one given four things: how near it is to what was sung, the
// key of the song there (Keys.h), the interval it makes with the reference's note, and the number of scale steps between the
// voices in the notes before and after. What the correction follows then is
//   - the reference's own pitch, moved by the interval, where the note is sung with one of its notes, syllable by syllable (its
//     bends and drifts are followed as in a double);
//   - a line: the centre of the reference's note, moved by the interval, where it sounds at the same time but sings something
//     else; the semitone itself (on the tuning of the song), where the reference rests or changes its note meanwhile.
//
// The measurements behind the constants: docs/harmony.md. No exception leaves this module except std::bad_alloc.
#pragma once

#include "Keys.h"

#include "../edit/EditTypes.h"

#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

namespace nazori::harmony
{

/** What a track is taken for. */
enum class Mode : uint8_t
{
    off = 0,                            // a double: every note belongs to the reference's (all there was before 1.3)
    automatic = 1,                      // decided line by line; what is not sung in a key is never a harmony
    on = 2                              // a harmony voice throughout
};

constexpr int kNoSemitone = std::numeric_limits<int>::min();
/** engine::harmonyAt: here the reference is followed as by a double. */
constexpr double kAsEver = std::numeric_limits<double>::infinity();

/** One note of the take. */
struct HarmonyNote
{
    double t0 = 0.0, t1 = 0.0;          // take time (its span in the note list)
    double sung = std::numeric_limits<double>::quiet_NaN();     // its pitch as recorded: the middle of its contour, octave slips
                                                                // of the pitch track put right (cents)
    double listed = 0.0;                // edit::Note::centre, which such slips can pull away
    double interval = std::numeric_limits<double>::quiet_NaN();     // how far from the reference it is sung (cents; NaN: alone)
    double seconds = 0.0;               // of it that is voiced
    bool harmony = false;               // it belongs to a harmony line (false: a double's note, or nothing to say)
    bool line = false;                  // it follows a line (below), not the reference's own bends
    int semitone = kNoSemitone;         // what it is meant to be (a harmony's note)
    int reference = kNoSemitone;        // the semitone of the reference's note it is sung against (none: the reference rests)
    int steps = 0;                      // from there in steps of the scale: 2 = a third above, -5 = a sixth below, 7 = an octave above
    double follow = 0.0;                // cents added to the reference's pitch; line: the pitch itself
    double wanted = std::numeric_limits<double>::quiet_NaN();   // the pitch it is corrected to (the centre of what it follows)
    double margin = 0.0;                // how much more likely than the next semitone (nats)
    bool passing = false;               // too short or too unsteady to have a pitch of its own: it goes with the notes beside it

    /** Worth a look: another semitone is nearly as likely. (Of 2,722 notes of real voices 1 in 8 is one of these, and 2 of 3 of
        the wrong ones; of the others 1 in 40 is wrong.) */
    bool isUnsure() const noexcept { return harmony && ! passing && margin < 3.0; }
};

/** The harmony of a take. */
struct Harmony
{
    std::vector<HarmonyNote> notes;     // one per note of the take's list, in order
    KeyMap keys;                        // the key map it was made with, in take time
    double harmonySeconds = 0.0;        // notes of a harmony / of a double that were compared with the reference
    double doubleSeconds = 0.0;
    /** The most sung interval of the harmony lines, in steps of the scale (0: none), and its share of their time. */
    int mainSteps = 0;
    double mainShare = 0.0;
    double onTopCents = 0.0;            // the transposition and the fine tuning, which come on top (set by the engine)
    /** Another key map could lead to another correction, with this prior. False: a double through and through, whatever the song's
        keys. (With another prior it can still be a harmony: every take of a track that sings one is decided anew.) */
    bool dependsOnKeys = false;

    bool any() const noexcept { return harmonySeconds > 0.0; }
};

struct Input
{
    double step = 0.001;                // the grid of target time: point k at k * step
    size_t size = 0;
    const double* target = nullptr;     // the take's pitch there (known octave errors put right; NaN: unvoiced)
    const double* reference = nullptr;  // the reference's pitch at 'with', as it sounds after its own edits (NaN: none there)
    const double* with = nullptr;       // the reference time that sounds together with the point
    const uint8_t* matched = nullptr;   // 1 = the same syllable of both (null: everywhere)
    const std::vector<edit::Note>* notes = nullptr;             // the take's notes
    const std::vector<edit::Note>* referenceNotes = nullptr;    // the reference's (reference time); their centres are not read
    const KeyMap* keys = nullptr;       // in take time; empty: every semitone is as likely
    Mode mode = Mode::automatic;
    /** What the rest of the track says about a line that has no reference under it: > 0 a harmony, < 0 a double (nats). */
    double prior = 0.0;
};

struct Config
{
    // double or harmony
    double doubleSigmaC = 45.0, doubleOther = 0.07;             // a double's notes: near the reference, some of them wrong
    double harmonySigmaC = 35.0, harmonyOther = 0.05;
    double changeLegato = 9.0, changeRest = 4.5, restS = 0.25;  // the price of a change between two notes / over a rest
    /** A harmony has to be sung in the keys of the song (keyFit). What it takes to believe in one falls with what the key map
        knows: at 0 nats of KeyMap::evidence 'entry', 'perNat' less for each (more for each below), not below 'entryLeast'. */
    double entry = 8.0, perNat = 0.4, entryLeast = 3.0;
    double sameWords = 0.45, otherWords = 0.6;                  // for and against, per 0.25 s sung with / beside the reference's syllables
    double songNats = 20.0;                                     // (the same words are for it in a song only, KeyMap::evidence: speech
                                                                // is doubled, too)
    double leastCover = 0.4;                                    // share of a note that has the reference under it, to compare
    double moved = 60.0;                                        // a note of the reference is elsewhere where it is this far from its centre
    // the semitone
    double sigmaC = 26.0;
    double wInterval = 0.5, wSteps = 0.5, stepsMax = 3.0;
    double floorShare = 0.004;                                  // no pitch class is less likely than this in any key
    double shrink = 8.0;                                        // notes it takes to believe the singer's own offset by half
    double passingS = 0.080, steadyC = 70.0, steadyShare = 0.4; // a bound note that is shorter, or less of it than this lies this
                                                                // near to its middle, only passes
    // what is followed
    double together = 0.6;                                      // share of a note that is sung with one of the reference's
    double tuningDead = 10.0;                                   // a tuning up to this far off A = 440 is the singers', not the song's
};

/** Everything about the harmony of a take. follow and governs (optional): per grid point the pitch the correction follows where
    'governs' is not 0 (1: with the reference's bends, 2: a line; NaN: nothing to follow there), as planner::HarmonyFollow has
    them; both empty when no note is a harmony. */
Harmony findHarmony (const Input& in, std::vector<double>* follow, std::vector<uint8_t>* governs, const Config& cfg = {});

/** The middle of a note's contour (cents, NaN where unvoiced): the median, its ends counting less (a scoop, the way to the next
    note), after the octave slips of the pitch track are put right in v. NaN without a value. steady (optional): the share of it
    that lies within 'range' cents of the middle. */
double middleOf (std::vector<double>& v, double range = 0.0, double* steady = nullptr);

/** How far the semitones of a song with this tuning (KeyMap::tuningCents) lie from A = 440 Hz: nothing up to Config::tuningDead. */
double tuningOfSong (double tuningCents, const Config& cfg = {}) noexcept;

/** What the key search reads of a take's notes (stability: edit::noteStability of them; empty = 1). dt is added to the times. */
void addKeyNotes (std::vector<KeyNote>& out, const std::vector<edit::Note>& notes, const std::vector<double>& stability, double dt = 0.0);

} // namespace nazori::harmony
