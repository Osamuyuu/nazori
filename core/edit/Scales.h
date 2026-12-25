// Scales, scale snap and key suggestion of the note editor (DESIGN_edit.md 8.3, P2 F5 "기준에서 찾기"): C++ port of
// proto/nazori/edit.py SCALES, scale_mask, scale_snap, snap_centre, KEY_PROFILES, estimate_tuning,
// pitch_class_profile, suggest_key, segment_contour, note_stability and ghost_key. Each function names its Python twin.
//
// Pitch in MIDI cents; a pitch class is the MIDI semitone mod 12 (C = 0); a 12-bit set has bit p for pitch class p.
//
// Parity (tools/parity/check_edit.py, part p2keys): masks, snaps and the pitch-class profile bit for bit; the tuning
// and the correlations within 1e-9 (numpy's vectorised sin / cos against the CRT's); the stabilities go through
// plan.hann_per_run (np.convolve) and agree within 1e-9.
//
// No exception leaves this module except std::bad_alloc.
#pragma once

#include "EditTypes.h"
#include "Notes.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace nazori::edit
{

/** edit.CHROMATIC_MASK: every pitch class. */
constexpr uint32_t kChromaticMask = 0xFFF;

/** One scale of edit.SCALES: pitch classes relative to the tonic. */
struct ScaleInfo
{
    const char* name;                   // the Python key: "major", "natural_minor", ...
    int count;
    int degrees[12];
};

/** edit.SCALES in its order: major, natural_minor, harmonic_minor, melodic_minor (ascending), ionian, dorian, phrygian,
    lydian, mixolydian, aeolian, locrian, chromatic. */
size_t scaleCount() noexcept;
const ScaleInfo& scaleAt (size_t index) noexcept;
/** The scale with this Python name, nullptr if none. */
const ScaleInfo* findScale (const char* name) noexcept;

/** edit.scale_mask: the 12-bit pitch-class set of a scale on a tonic (pitch class 0-11; any integer, taken mod 12).
    The custom form takes any pitch classes relative to the tonic (custom sets; tonic 0 = absolute pitch classes). */
uint32_t scaleMask (int tonic, const ScaleInfo& scale) noexcept;
uint32_t scaleMask (int tonic, const int* relative, size_t count) noexcept;
/** By name; 0 for an unknown name. */
uint32_t scaleMask (int tonic, const char* scaleName) noexcept;

/** edit.scale_snap: the nearest pitch (MIDI cents) whose pitch class is in mask, on the semitone grid shifted by
    tuningCents; ties go up (as floor (x + 0.5)); an empty mask or a non-finite input: cents unchanged. */
double scaleSnap (double cents, uint32_t mask = kChromaticMask, double tuningCents = 0.0) noexcept;

/** The snap modes of a centre drag / double-click (DESIGN_edit 8.3). */
enum class SnapMode : uint8_t
{
    semitone = 0,       // 반음 (with a scale set: its degrees): scaleSnap
    relative = 1,       // 반음·상대: keeps start's offset from its own snap position
    ghost = 2,          // 기준 음: the ghost note's centre, else as semitone
    free = 3            // 자유: whole cents
};

/** edit.snap_centre. ghostCentre / start: NaN = none (the Python's None). */
double snapCentre (double cents, SnapMode mode, uint32_t mask = kChromaticMask, double tuningCents = 0.0,
                   double ghostCentre = std::numeric_limits<double>::quiet_NaN(),
                   double start = std::numeric_limits<double>::quiet_NaN()) noexcept;

/** edit.KEY_PROFILES: Krumhansl & Kessler's probe-tone ratings and Temperley's Kostka-Payne profiles (values as in
    MuseScore's keyfinder.cpp), index = scale degree in semitones above the tonic, [0] major, [1] minor. */
enum class KeyProfile : uint8_t
{
    krumhansl = 0,
    temperley = 1
};
/** edit.DEFAULT_KEY_PROFILE (chosen on the calibration split, reports/edit.md 11.3). */
constexpr KeyProfile kDefaultKeyProfile = KeyProfile::temperley;
/** edit.STABILITY_C: the drift RMS (c) at which a note's weight halves (noteStability). */
constexpr double kStabilityC = 12.5;
const std::array<std::array<double, 12>, 2>& keyProfile (KeyProfile profile) noexcept;

/** edit.PITCH_CLASS_NAMES ("C", "C#", ... "B"); pc taken mod 12. */
const char* pitchClassName (int pc) noexcept;
/** "<tonic name> major" / "<tonic name> minor" (the Python's name field). May throw std::bad_alloc. */
std::string keyName (int tonic, int mode);

/** edit.estimate_tuning: the tuning offset of a set of notes (cents, (-50, 50]): the weighted circular mean of the
    centres modulo 100 c over the entries with a finite centre and a finite weight > 0; 0 when there is none or the
    offsets spread evenly (resultant <= 1e-9 of the weight). */
double estimateTuning (const double* centres, const double* weights, size_t n) noexcept;

/** edit.pitch_class_profile: 12 bins, the weights summed (in order) by the nearest pitch class of (centre - tuning)
    (floor (x + 0.5) mod 12) over the entries with a finite centre and a finite weight > 0. */
std::array<double, 12> pitchClassProfile (const double* centres, const double* weights, size_t n,
                                          double tuningCents = 0.0) noexcept;

/** One key of a suggestion. */
struct KeyCandidate
{
    double score = 0.0;                 // the Pearson correlation of the profile with the key's (-1 .. 1)
    int tonic = 0;                      // pitch class 0-11
    int mode = 0;                       // 0 major, 1 minor (edit.KEY_MODES)
    uint32_t mask = 0;                  // the key's scale: major or natural_minor (scaleMask)
};

/** edit.suggest_key's dict: the best key, its tuning and score, and (owner decision 2026-12-23: the editor shows the
    best three with their scores, not one answer) the top three of the ranking. */
struct KeySuggestion
{
    int tonic = 0, mode = 0;
    double tuningCents = 0.0;           // the tuning the profile was made with (estimateTuning, or the given one)
    double score = 0.0;
    uint32_t mask = 0;
    std::array<KeyCandidate, 3> top {};              // ranking[0 .. 3)
    std::vector<KeyCandidate> ranking;               // all 24, best first; ties: lower tonic, major first
    std::array<double, 12> pcp {};                   // the pitch-class profile
};

/** edit.suggest_key: the key whose profile correlates best (Pearson) with the pitch-class profile of the notes (24 keys:
    12 tonics x major / minor). tuningCents NaN: estimateTuning. False (out untouched) without a usable note or for a
    flat profile (the Python's None). May throw std::bad_alloc. */
bool suggestKey (const double* centres, const double* weights, size_t n, KeySuggestion& out,
                 KeyProfile profile = kDefaultKeyProfile,
                 double tuningCents = std::numeric_limits<double>::quiet_NaN());

/** edit.segment_contour: the folded recording in cents (c1) and the 10 ms energy (e1) on the 1 ms grid of the take, as
    segmentation step 8 reads them (gridSize (take) points). False (and *error) for unusable input. May throw
    std::bad_alloc. */
bool segmentContour (const SegInput& take, const std::vector<planner::OctaveSpan>& octaveSpans,
                     std::vector<double>& c1, std::vector<double>& e1, std::string* error = nullptr);

/** edit.note_stability: per note 1 / (1 + (rms / stabilityC)^2), rms = the centre-weighted RMS of the note's slow
    contour (step 8's per-note Hann LP) about its centre: steady notes (vibrato included) ~1, glides and scoops less;
    1 for a note without a voiced point or weight. stabilityC NaN or <= 0: all 1 (the Python's None). Empty with
    unusable input. May throw std::bad_alloc. */
std::vector<double> noteStability (const SegInput& take, const std::vector<planner::OctaveSpan>& octaveSpans,
                                   const std::vector<Note>& notes, const SegConfig& cfg = {},
                                   double stabilityC = kStabilityC);

/** edit.ghost_key (기준에서 찾기): suggestKey of the ghost notes, weights = duration (u1 - u0) x stability
    (noteStability of the reference's notes in the same order; nullptr = 1). May throw std::bad_alloc. */
bool ghostKey (const std::vector<GhostNote>& ghosts, const std::vector<double>* stability, KeySuggestion& out,
               KeyProfile profile = kDefaultKeyProfile,
               double tuningCents = std::numeric_limits<double>::quiet_NaN());

} // namespace nazori::edit
