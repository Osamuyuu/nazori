// Note segmentation (DESIGN_edit.md section 6): C++ port of proto/nazori/edit.py prepare_segmentation /
// finish_segmentation (segment_notes), ghost_notes, span_centre / centre_weights / span_grid, folded_cents_at,
// grid_size. Each function names its Python twin; the module docstring of edit.py describes every rule.
//
// Parity (tools/parity/check_edit.py, docs/edit.md): the same arithmetic in the same order (np.median = npMedian,
// np.sum / np.mean = the pairwise npSum / npMean, np.interp = npInterp, floor (x + 0.5) roundings, stable sorts), so
// every boundary, flag and attachment is the Python's bit for bit; the note centres go through plan.hann_per_run
// (np.convolve: OpenBLAS in numpy) and agree within 1e-8 c.
//
// No exception leaves this module except std::bad_alloc; invalid arguments make the functions return false with a
// message.
#pragma once

#include "EditTypes.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace nazori::edit
{

/** edit.SegConfig: section 6 constants with the Python's defaults (the calibrated ones of reports/edit.md). */
struct SegConfig
{
    double bridgeGapS = 0.030;          // bridge_gap_s          step 1
    double bridgeCents = 150.0;         // bridge_cents
    double bridgeSideS = 0.030;         // bridge_side_s
    double minRunS = 0.050;             // min_run_s
    double attachGapS = 0.030;          // attach_gap_s
    double medianS = 0.090;             // median_s              step 2
    double vibMedianS = 0.250;          // vib_median_s
    int64_t vibCrossings = 4;           // vib_crossings
    double vibSpacingLoS = 0.055;       // vib_spacing_lo_s
    double vibSpacingHiS = 0.135;       // vib_spacing_hi_s
    double vibRmsC = 15.0;              // vib_rms_c
    double vibMinS = 0.400;             // vib_min_s
    double pitchLagS = 0.030;           // pitch_lag_s           step 3 (a)
    double pitchCandC = 60.0;           // pitch_cand_c
    double pitchLevel = 0.5;            // pitch_level           step 5
    bool reartOn = true;                // reart_on              step 3 (b)
    double reartMad = 3.0;              // reart_mad
    double reartDip = 0.08;             // reart_dip
    double reartWinS = 0.030;           // reart_win_s
    double mergeTolS = 0.020;           // merge_tol_s           step 3 (c)
    double dpClipC = 150.0;             // dp_clip_c             step 4
    double lambdaPitch = 600.0;         // lambda_pitch
    double lambdaReart = 0.0;           // lambda_reart
    double minSegS = 0.060;             // min_seg_s
    double leadInMaxS = 0.200;          // lead_in_max_s         step 6
    double tailMaxS = 0.150;            // tail_max_s
    double sepTolS = 0.020;             // sep_tol_s             step 7
    double centreLpS = 0.450;           // centre_lp_s           step 8
    double centreTaper = 0.15;          // centre_taper
    double centreELo = 0.05;            // centre_e_lo
    double centreEHi = 1.5;             // centre_e_hi

    /** Every field as (Python name, value): bools 0 / 1. */
    std::vector<std::pair<std::string, double>> fields() const;
    /** Sets the field with this Python name; false (and *error) for an unknown name or an unusable value. */
    bool set (const std::string& pythonName, double value, std::string* error = nullptr);
    /** The values the segmentation accepts: finite, durations in [0, 1e3] s, vibCrossings in [1, 1e6]. */
    bool valid (std::string* why = nullptr) const;
};

/** What the segmentation reads of an analysis (common.Analysis; non-owning views that must outlive the call). */
struct SegInput
{
    // the F0 track (2.5 ms frames)
    double f0HopS = 0.0025;
    const double* f0Cents = nullptr;            // NaN unvoiced
    const double* voicingProb = nullptr;
    size_t numF0Frames = 0;
    // the features (10 ms frames)
    double featureHopS = 0.010;
    size_t numFrames = 0;
    const uint8_t* voiced = nullptr;            // features.voiced (0 / 1)
    const double* semitones = nullptr;          // features.semitones (NaN unvoiced)
    const int8_t* classes = nullptr;            // features.classes (dsp::FrameClass)
    const double* energy = nullptr;             // features.energy
    const double* onset = nullptr;              // features.onset: numFrames x 3, row-major
    // the length (the plan grid's size)
    double durationS = 0.0;                     // Analysis.duration_s (0: numSamples / sampleRate, as grid_size)
    int64_t numSamples = 0;
    double sampleRate = 0.0;
};

/** edit.grid_size: floor (duration / step + 1e-9) + 1 grid points (duration_s, else n_samples / sr). 0 when the
    duration is not finite and non-negative. */
size_t gridSize (const SegInput& in, double step = dsp::kMapStepS) noexcept;

/** Debug output of the segmentation (for the parity tool): the runs and candidates of prepare_segmentation. */
struct SegDebug
{
    struct Run
    {
        int64_t a = 0, b = 0;                   // 10 ms frames [a, b)
        double t0 = 0.0, t1 = 0.0, lead = 0.0, tail = 0.0;
    };
    struct Candidate
    {
        int64_t run = 0, pos = 0, kind = 0;     // kind 1 pitch, 2 re-articulation (K_*)
        double v1 = 0.0, v2 = 0.0, v3 = 0.0;
    };
    std::vector<Run> runs;
    std::vector<Candidate> candidates;           // r.cands of every run, in order
    std::vector<double> L;                      // the contour L of every run (NaN outside the runs), 10 ms
};

/** edit.kept_spans: the spans [t0, t1) of the note edits (canonical order), segmentNotes' keep: they stay whole
    notes. May throw std::bad_alloc. */
std::vector<std::pair<double, double>> keptSpans (const TakeEdits& edits);

/** edit.segment_notes (an, octave_spans, boundaries, config, keep) = finish_segmentation (prepare_segmentation (...)).
    octaveSpans: render.octave_spans () of the take (may be empty). keep: keptSpans of the take's edits; without them an
    edit can lie beside the note it was made for. cancel (optional) is polled in the search for the notes and never
    changes a result otherwise. False (out untouched) for unusable input (hops not finite and positive, missing arrays,
    an octave span whose period makes math.log2 see 0: the Python raises ValueError there), an invalid config or when
    cancelled ("segmentation: cancelled"). A split whose time is not finite is left out (the Python raises).
    May throw std::bad_alloc. */
bool segmentNotes (const SegInput& in, const std::vector<planner::OctaveSpan>& octaveSpans,
                   const std::vector<BoundaryEdit>& boundaries, const std::vector<std::pair<double, double>>& keep,
                   NoteList& out, std::string* error = nullptr, const SegConfig& config = {},
                   const std::atomic<bool>* cancel = nullptr, SegDebug* debug = nullptr);

/** edit.ghost_notes: the reference's notes (no edits) in the target's output time: u = reference time -
    tgtOffsetInRefS, centre + kCents (Plan's K_cents). Same failures as segmentNotes. */
bool ghostNotes (const SegInput& reference, const std::vector<planner::OctaveSpan>& refOctaveSpans,
                 double tgtOffsetInRefS, double kCents, std::vector<GhostNote>& out, std::string* error = nullptr,
                 const SegConfig& config = {});

//==============================================================================
// Shared with the composition (Compose.cpp)

/** edit.span_grid: k0 = round (t0 / step), k1 = round (t1 / step) (half up), both clipped to [0, n]. */
void spanGrid (double t0, double t1, double step, size_t n, int64_t& k0, int64_t& k1) noexcept;

/** edit.centre_weights: Tukey taper (centre_taper each end, raised cosine of x = (t_k - t0) / (t1 - t0)) times the
    energy clipped to [centre_e_lo, centre_e_hi], over grid points k0 .. k1 - 1. eLocal[i] = the energy at grid point
    k0 + i; w receives k1 - k0 values. */
void centreWeights (const double* eLocal, double step, double t0, double t1, int64_t k0, int64_t k1,
                    const SegConfig& cfg, double* w);

/** edit.span_centre over [t0, t1) of x (n grid points; NaN = unvoiced): the weighted mean of the per-span Hann LP
    (plan.hann_per_run over the span's voiced points, window n_window (centre_lp_s, step)). e1Local: the energy at
    the grid points k0 .. k1 - 1 of span_grid (t0, t1). NaN when the span holds no voiced point. May throw
    std::bad_alloc. */
double spanCentre (const double* x, size_t n, const double* e1Local, double step, double t0, double t1,
                   const SegConfig& cfg);

/** plan.hann_per_run (x, valid, n) in O(N) instead of O(N n): per run of valid points the window sums of x' = x - x[a]
    (a = the run's first point) and of x' cos (phi m), x' sin (phi m) (phi = 2 pi / (n + 1), m local to the run) from
    compensated (Kahan) prefix sums, w (j) = 0.5 - 0.5 cos (phi (j + 1)) expanded with the cosine addition theorem, the
    truncated weight sums from prefix sums of w; y = x[a] + num' / den. NaN outside the runs. Not the Python's
    arithmetic (numpy sums with OpenBLAS ddot): agrees within about 1e-11 of the values' magnitude (measured in
    check_edit.py through every note centre and decomposition: <= 1e-8 c). n odd >= 1. May throw std::bad_alloc. */
struct HannTables;
void hannPerRunFast (const double* x, const uint8_t* valid, size_t N, int64_t n, double* y,
                     HannTables* tables = nullptr);

/** Tables and scratch of hannPerRunFast, kept between calls (the per-note calls of a segmentation or composition):
    the weights' prefix sums for n and cos / sin (phi m) up to the longest run seen. The values do not depend on what
    was computed before. */
struct HannTables
{
    int64_t n = 0;
    std::vector<double> W, cm, sm;
    std::vector<double> sums;                   // prefix sums and compensations of x', x' cos, x' sin, six per point
};

/** The 10 ms frame of grid point g: clip ((2 g + R) // (2 R), 0, nFrames - 1), R = round (featHop / stepForR)
    (plan.slope_bounds / edit.grid_energy). */
int64_t frameOfGridPoint (int64_t g, int64_t R, size_t nFrames) noexcept;

/** edit.folded_cents_at: plan._cents_at of the F0 track with the octave spans folded into its frames, at the times t.
    May throw std::bad_alloc. */
std::vector<double> foldedCentsAt (double f0HopS, const double* f0Cents, size_t numF0Frames, const double* t, size_t nt,
                                   const std::vector<planner::OctaveSpan>& spans);

/** True when one of the spans would make the Python's math.log2 (1 / (P * 440)) raise (a period so long that the
    argument is 0): the functions above refuse such spans as plan.fold_octave_spans raises there. */
bool octaveSpanUnusable (const std::vector<planner::OctaveSpan>& spans) noexcept;

} // namespace nazori::edit
