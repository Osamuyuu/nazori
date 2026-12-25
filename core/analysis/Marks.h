// Pitch marks: C++ port of the Python reference proto/nazori/marks.py (DESIGN.md section 3.2). One mark per glottal
// period in the voiced spans of an F0 track: anchor at the most negative sample of the best frame, then
// cross-correlation steps right and left, each pulled towards the position where the fundamental's phase (integrated
// from the F0 track) is one more cycle on from the anchor's. Jumps of the track inside a span: a short stretch that the
// waveform does not need is bridged first (_continuous_contour); over a jump that stays the step takes whichever of the
// two periods the waveform repeats at (_step_jump) and the phase pull starts from a new reference. See marks.py for the
// full description; every function in Marks.cpp names the Python function it mirrors.
//
// The low-pass filter, the lag refinement and the interpolator settings come from f0.DEFAULT_CONFIG, as in marks.py
// (F0Config defaults here), whatever config the track was made with. Spans are processed in parallel (each span's
// marks are computed alone, in the Python's order, then all are sorted), so the result does not depend on threads.
// Nothing here throws; a track that does not fit the audio is refused (checkMarksArgs) instead of read past its end.
//
// Iteration 2b (oracle_2b/nazori/marks.py, reports/f0.md 7.9 "Marks"): the period check (MarkConfig::periodCheck):
// per span, marks that follow a third / quarter of the period the waveform repeats at are found (_period_flags /
// _flag_runs / _period_runs, the renderer's correlation measure _ncc_peak) and the span is marked again with its F0
// plateau lowered by 1200 log2 (k) cents (_period_fix_span); the fixes are reported (MarksInfo) and foldPeriodFixes
// applies them to the track (analysis.analyse does, before the features).
#pragma once

#include "F0.h"

#include <cstdint>
#include <vector>

namespace nazori::analysis
{

/** marks.MarkConfig with the same defaults. */
struct MarkConfig
{
    double periodsPerWindow = 2.0;   // periods_per_window: correlation template length (periods), centred on the mark
    double search = 0.12;            // search: next mark searched within (1 +- search) * local period
    double minCorr = 0.3;            // min_corr: weaker best correlation -> use the F0-predicted period
    double phaseLock = 0.6;          // phase_lock: weight of the pull towards the fundamental-phase position
    double shareLo = 0.02;           // share_lo: pull x 0 where the fundamental's energy share is below this ...
    double shareHi = 0.08;           // share_hi: ... x 1 above this (linear in between)
    // ---- period check (Iteration 2b, reports/f0.md 7.2 / 7.6): marks that follow a third / quarter of the waveform's
    // period (the track on the 3rd / 4th harmonic) are found and the span is marked again. false = Iteration 2a.
    bool periodCheck = true;         // period_check
    std::vector<int> pcKs { 3, 4 };  // pc_ks (tuple): the sub-multiples checked, in this order (k < 1 is ignored)
    double pcRMin = 0.85;            // pc_r_min: a mark is flagged k if r (k gaps) >= this ...
    double pcR1Max = 0.98;           // pc_r1_max: ... r (1 gap) < this ...
    double pcRatio = 0.25;           // pc_ratio: ... and 1 - r (k gaps) < this * (1 - r (j gaps)) for every j < k
    int pcMinRun = 10;               // pc_min_run: runs of >= this many marks (majority over +-3 marks) ...
    double pcMinRunS = 0.020;        // pc_min_run_s: ... and >= this long are re-marked, ...
    double pcExtMinShare = 0.5;      // pc_ext_min_share: ... if this share of the plateau's marks is flagged
    double pcPlateauCents = 100.0;   // pc_plateau_cents: the F0 stretch corrected: frames within this of the median
    // ---- jumps of the track inside a span (adjacent frames more than 400 cents apart): what is bridged
    int jumpSpike = 3;               // jump_spike: a stretch of at most this many frames between neighbours on one level
    double jumpSegS = 0.060;         // jump_seg_s: ... and one up to this long whose waveform repeats at the
                                     // neighbours' period ...
    double jumpMargin = 0.15;        // jump_margin: ... nearly (within this correlation) as well as at its own
};

/** Every scalar field of MarkConfig under its Python name (pc_ks, a tuple, excluded: the parity tool passes it as an
    array), as visitF0Config does. */
template <typename Visitor>
void visitMarkConfig (MarkConfig& c, Visitor&& fn)
{
    fn ("periods_per_window", c.periodsPerWindow); fn ("search", c.search); fn ("min_corr", c.minCorr);
    fn ("phase_lock", c.phaseLock); fn ("share_lo", c.shareLo); fn ("share_hi", c.shareHi);
    fn ("period_check", c.periodCheck); fn ("pc_r_min", c.pcRMin); fn ("pc_r1_max", c.pcR1Max);
    fn ("pc_ratio", c.pcRatio); fn ("pc_min_run", c.pcMinRun); fn ("pc_min_run_s", c.pcMinRunS);
    fn ("pc_ext_min_share", c.pcExtMinShare); fn ("pc_plateau_cents", c.pcPlateauCents);
    fn ("jump_spike", c.jumpSpike); fn ("jump_seg_s", c.jumpSegS); fn ("jump_margin", c.jumpMargin);
}

/** An inclusive frame range [k0, k1] of consecutive voiced frames. */
struct VoicedSpan
{
    int64_t k0 = 0, k1 = 0;
};

/** Per-span details of pitchMarksFrac (parity only): the span's frames, its anchor frame (highest periodicity x RMS)
    and anchor mark (unpadded samples), and how many marks the span produced. */
struct MarksDebug
{
    /** Input, parity only: if set, used for 2 ^ x in marks._period_at instead of std::pow (2.0, x). numba compiles
        the Python's `2.0 ** x` to the OS runtime's exp2 (ucrtbase.dll), which differs from this build's pow in the
        last bit for ~0.05 % of arguments; the parity tool passes that exp2 here to show the marks then agree bit for
        bit. Not used by the plug-in. */
    double (*exp2Override) (double) = nullptr;
    /** The same for the `2.0 ** x` of the plain Python in marks._contour_corr (the OS runtime's pow). */
    double (*powOverride) (double, double) = nullptr;

    // outputs (anchorK / anchorM: the span's first marking, on _continuous_contour's contour; spanCount: the marks the
    // span contributes, after the period check; bridged: the stretches _continuous_contour replaced)
    std::vector<int64_t> spanK0, spanK1, anchorK, spanCount, bridged;
    std::vector<double> anchorM;
    /** Period check, per span (C++ only, to explain a disagreement): 1 if the check ran (period_check and at least
        pc_min_run + 4 marks), the runs _period_runs found on the first marks, the stretches recorded, and whether the
        second marking was kept (then the span's fixes are in MarksInfo). */
    std::vector<int64_t> pcChecked, pcRuns, pcStretches, pcKept;
};

/** marks.voiced_spans: runs of F0Track::voiced () frames. Allocates (may throw std::bad_alloc). */
std::vector<VoicedSpan> voicedSpans (const F0Track& track);

/** Why pitchMarksFrac / pitchMarks refuse these arguments (AnalysisStatus::invalidArgument), or nullptr if they
    accept them. On top of checkTrackArgs' checks of the audio and sr (fmin / fmax are not used here):
      - the track's f0Cents, voicingProb and periodicity have one length;
      - hopS is finite and > 0, and hopS * round (sr) is finite;
      - the track fits the audio: no voiced frame (F0Track::voiced) lies past the audio's last frame centre, i.e.
        k <= floor (numSamples / round (sr) / hopS + 1e-9) (f0._n_frames with the track's hop; a track made from
        this audio always fits). Unvoiced frames past the end are allowed (the Python ignores them), and so is any
        track when numSamples is 0 (the Python returns no marks before looking at the track).
    A track whose voiced frames run past the audio (e.g. archived for a source that has since become shorter) is
    undefined in the Python: its anchor search reads outside the padded signal (docs/port_f0.md section 7). */
const char* checkMarksArgs (const double* const* channels, int numChannels, int64_t numSamples, double sr,
                            const F0Track& track) noexcept;

/** One stretch the marks' period check re-marked (an entry (t0_s, t1_s, k) of marks.pitch_marks_frac's
    info['period_fixes'], Iteration 2b): the first / last frame centre of the corrected F0 plateau (seconds of the
    take) and the sub-multiple k (3 or 4) of the waveform's period the old marks had followed there. */
struct PeriodFix
{
    double t0 = 0.0, t1 = 0.0;
    int64_t k = 0;
};

/** marks.pitch_marks_frac's info dict. */
struct MarksInfo
{
    std::vector<PeriodFix> periodFixes;     // 'period_fixes', in the order the Python appends them (span by span)
};

/** marks.pitch_marks_frac (x, sr, f0track, config, info): fractional mark positions (samples at the source rate),
    sorted. channels / numChannels / numSamples as in trackF0 (the mid is analysed; the layout check is
    f0.mono_checked's). info (optional) receives the period fixes. On any status other than ok, marks (and
    info->periodFixes) are empty. */
AnalysisStatus pitchMarksFrac (const double* const* channels, int numChannels, int64_t numSamples, double sr,
                               const F0Track& track, std::vector<double>& marks, const MarkConfig& config = {},
                               const RunOptions& run = {}, MarksDebug* debug = nullptr,
                               MarksInfo* info = nullptr) noexcept;

/** marks.fold_period_fixes (track, fixes) in place: the F0 of the frames floor (t0 / hop + 0.5) .. floor (t1 / hop +
    0.5) of every fix (clamped to the track) lowered by 1200 log2 (k) cents, the F0 the re-marked stretch was marked
    with; NaN (unvoiced) stays NaN, voicing and periodicity are unchanged. No fixes: the track is not touched.
    analysis.analyse applies it after the marks and before the features (Iteration 2b integration). */
void foldPeriodFixes (F0Track& track, const std::vector<PeriodFix>& fixes) noexcept;

/** marks.pitch_marks: the fractional marks rounded with floor (m + 0.5), sorted and unique; info as pitchMarksFrac. */
AnalysisStatus pitchMarks (const double* const* channels, int numChannels, int64_t numSamples, double sr,
                           const F0Track& track, std::vector<int64_t>& marks, const MarkConfig& config = {},
                           const RunOptions& run = {}, MarksInfo* info = nullptr) noexcept;

/** pitch_marks from already computed fractional marks (np.unique (np.floor (m + 0.5).astype (int64))). */
std::vector<int64_t> roundMarks (const std::vector<double>& marksFrac);

} // namespace nazori::analysis
