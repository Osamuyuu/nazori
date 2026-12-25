// Declarations shared by the render port's .cpp files (namespace nazori::render::detail; not API).
// Each function names the render.py function it mirrors; see Render.h for the module overview.
#pragma once

#include "Render.h"
#include "../dsp/Numeric.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace nazori::render::detail
{

constexpr double kPi = 3.141592653589793;       // math.pi / np.pi
constexpr double kInf = std::numeric_limits<double>::infinity();
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

/** render.rhu: floor (v + 0.5) (round half up). */
inline double rhuD (double v) noexcept { return std::floor (v + 0.5); }
inline int64_t rhu (double v) noexcept { return (int64_t) std::floor (v + 0.5); }

/** int (v) of the numba kernels for an integral-valued double: the value itself inside int64, and the x86-64
    "integer indefinite" INT64_MIN for anything else (NaN, +-inf, beyond 2^63), which is what numba's conversion
    (cvttsd2si) gives the oracle there. A plain C++ cast is undefined for those. */
inline int64_t numbaInt (double v) noexcept
{
    return (v >= -9223372036854775808.0 && v < 9223372036854775808.0) ? (int64_t) v
                                                                         : std::numeric_limits<int64_t>::min();
}

/** Python's (and numba's) max (a, b) and min (a, b): the first argument unless the second is greater / smaller, so a NaN
    in second place is passed over. */
inline double pyMax (double a, double b) noexcept { return b > a ? b : a; }
inline double pyMin (double a, double b) noexcept { return b < a ? b : a; }

/** pow as the Python calls it (np.power / float **): the debug hook (OS runtime pow) or std::pow. */
struct PowFn
{
    double (*fn) (double, double) = nullptr;
    double operator() (double a, double b) const noexcept { return fn != nullptr ? fn (a, b) : std::pow (a, b); }
};
/** atan2 likewise (RenderDebug::atan2Fn). */
struct Atan2Fn
{
    double (*fn) (double, double) = nullptr;
    double operator() (double y, double x) const noexcept { return fn != nullptr ? fn (y, x) : std::atan2 (y, x); }
};

//==============================================================================
// TimeMap (render.TimeMap)
struct TimeMap
{
    std::vector<double> p, q;
    int64_t nRepaired = 0;

    /** TimeMap._eval for one value: np.interp, slope-1 extrapolation outside the knots. */
    static double eval (double v, const std::vector<double>& xs, const std::vector<double>& ys) noexcept
    {
        const size_t n = xs.size();
        const double out = dsp::npInterp (v, xs.data(), ys.data(), n);
        if (v < xs[0])
            return ys[0] + (v - xs[0]);
        if (v > xs[n - 1])
            return ys[n - 1] + (v - xs[n - 1]);
        return out;
    }
    double fwd (double v) const noexcept { return eval (v, p, q); }
    double inv (double v) const noexcept { return eval (v, q, p); }
    /** TimeMap.seg_slopes: diff (q) / diff (p). */
    std::vector<double> segSlopes() const;
};

/** TimeMap.from_plan. firstIndex: the grid index of the plan's first point (a plan cut out of a longer one, on that
    one's axes: RenderInput::TakeAxes). */
TimeMap timeMapFromPlan (const PlanView& plan, double sr, int64_t firstIndex = 0);

//==============================================================================
// numba kernels (RenderKernels.cpp)

/** render._bessel_i0 (power series). */
double besselI0Series (double x) noexcept;
/** render._fd_taps (taps has 2 * half values). */
void fdTaps (double mu, int half, double beta, double* taps) noexcept;
/** render.sinc_table (half * Q + 2 values). */
std::vector<double> sincTable (int half, double beta, int Q);

/** A set of grains / frames for the OLA kernels (absolute coordinates, as the Python passes them). */
struct Grains
{
    std::vector<double> src, dst, lw, rw, gain, rate;
    size_t size() const noexcept { return dst.size(); }
};

/** Channel buffers of an OLA source: N samples each, index 0 = source position x0 (render.py's xc, x0). */
struct Channels
{
    std::vector<const double*> in;
    int64_t N = 0;
    int64_t x0 = 0;
};

/** The Hann half-window of the OLA kernels at d = q - dst (rising half-width L before the centre, falling R after). */
inline double hannHalf (double d, double L, double R) noexcept
{
    if (d < 0.0)
        return L > 0.0 ? 0.5 * (1.0 + std::cos (kPi * d / L)) : 0.0;
    return R > 0.0 ? 0.5 * (1.0 + std::cos (kPi * d / R)) : (d == 0.0 ? 1.0 : 0.0);
}

/** render._read_shifted: v[i] = x (m0 + i + mu), i = 0 .. n - 1, of one channel xr (0 outside its N samples): a copy when
    exact (mu = 0), else with the 2 * half taps of fdTaps (mu). */
void readShifted (const double* xr, int64_t N, int64_t m0, int64_t n, bool exact, const double* taps, int half,
                  double* v) noexcept;

/** Work arrays of the grain kernels below, for one thread. */
struct GrainWork
{
    std::vector<double> taps, w, v;
};

/** render._ola on one block: the G grains in order into y[c][q - o0], q = o0 .. o0 + M - 1. */
void olaBlock (const Channels& x, double* const* y, int numChannels, int64_t M, int64_t o0, const double* src,
               const double* dst, const double* lw, const double* rw, const double* gain, int64_t G, int half, double beta,
               GrainWork& work);

/** render._ola_formant on one block: one resampled grain. */
void olaFormantGrain (const Channels& x, double* const* y, int numChannels, int64_t M, int64_t o0, double src, double dst,
                      double lw, double rw, double rate, double gain, const std::vector<double>& table, int Q, int half,
                      GrainWork& work);

enum class OlaKind { fd, lin, rate };

/** How olaRun writes its layer. Default: accumulated straight into y (y is the layer's own zeroed buffer, e.g. the
    voiced layer). mix: the layer of each 8,192-sample output chunk is accumulated in a zeroed scratch block (the
    same additions in the same order as a full-length buffer would receive) and mixed into y as soon as the chunk is
    complete: y[c][i] = y[c][i] + weight[i] * layer[c][i] (weight null: y[c][i] += layer[c][i]) for EVERY sample of
    the window, also where no grain reaches (the layer is 0.0 there), as the Python's y = V + w_N * N and y += LF.
    So the N and LF layers need no buffers of the window's length. joinAt / joinRho (both or none): render._join_power on
    the layer before it is mixed, the frame centres qk and the similarity of the two frames at each join. */
struct OlaMix
{
    bool on = false;
    const double* weight = nullptr;    // M values (output position o0 + i), or null
    const std::vector<double>* joinAt = nullptr;
    const std::vector<double>* joinRho = nullptr;
};

/** render._ola / _ola_lin / _ola_rate into y[c][i] (i = q - o0, M samples), the grains in order; split over output
    ranges with up to numThreads threads (each sample still receives the grains in their order: bit-identical to the
    sequential kernel). half / beta: _ola's fractional delay; table / Q / half: _ola_rate's. fd: g.src are positions
    (x.x0 comes off as a whole number); lin, rate: indices into x (the Python adds the context's length before the call),
    x.x0 is not read. False if cancelled or if an allocation failed in any thread (y is then incomplete; the caller tells
    the two apart by the cancel flag). */
bool olaRun (OlaKind kind, const Channels& x, double* const* y, int numChannels, int64_t M, int64_t o0,
             const Grains& g, int half, double beta, const std::vector<double>* table, int Q,
             const analysis::RunOptions& run, const OlaMix& mix = {});

/** num[l] = sum ref[m] y[l + m], en[l] = sum y[l + m]^2 over m = 0 .. n - 1, for l = 0 .. L - 1, each sum in the order of m
    from 0.0: the lag correlations of _similarity, _repeat_lag and _splice_positions. */
void lagSums (const double* ref, const double* y, int64_t n, int64_t L, double* num, double* en) noexcept;

/** render._splice_positions. shift: positions are rounded as this much later ones (a region render: the take sample of
    xm[0], RenderInput::TakeAxes); 0 = the Python's. */
std::vector<double> splicePositions (const double* xm, int64_t N, const std::vector<double>& nNom,
                                     const std::vector<double>& rate, const std::vector<double>& hop, double pFirst,
                                     int64_t D, double tol, double shift = 0.0);

/** render._select_grains. protectedGrains has K + 1 values. */
std::vector<int64_t> selectGrains (const std::vector<double>& want, const std::vector<uint8_t>& protectedGrains,
                                   double hyst, int64_t K, int64_t rampN);

/** render._window_power: the power sums e of xm[a .. a + n - 1] and d of its first difference. */
void windowPower (const double* xm, int64_t N, int64_t a, int64_t n, double& e, double& d) noexcept;

/** The scalar arguments of render._wsola_positions. */
struct WsolaRule
{
    int64_t D = 0;          // search range +-
    double dSlow = 0.0;     // D_slow
    int64_t sSlow = 0;      // S_slow
    int64_t B = 0;          // half the window of _steady_reach
    double tol = 1.0;       // its power ratio
};

/** render._wsola_positions: out and rho. The positions (pNom, out) lie on the axis on which xm[0] is x0. Chain segments
    that start at a frame the search does not touch are independent and may run on separate threads (the chain's state is
    fully determined there). False if cancelled or if an allocation failed in a worker (out is then incomplete). */
bool wsolaPositions (const double* xm, int64_t x0, int64_t N, const std::vector<double>& pNom,
                     const std::vector<uint8_t>& searchable, const std::vector<uint8_t>& slow,
                     const std::vector<int64_t>& hop, const WsolaRule& rule, std::vector<double>& out,
                     std::vector<double>& rho, const analysis::RunOptions& run);

/** render._thomas. */
std::vector<double> thomas (const std::vector<double>& a, const std::vector<double>& b, const std::vector<double>& c,
                            const std::vector<double>& d);

/** render._ncc_lags into r (lagHi - lagLo + 1 values). */
void nccLags (const double* xm, int64_t N, int64_t m0, int64_t h, int64_t lagLo, int64_t lagHi, double* r) noexcept;

/** render._ncc_peak. */
double nccPeak (const double* xm, int64_t N, int64_t m0, int64_t h, double lag) noexcept;

/** render._mark_periodicity: r1, r2, rh (NaN for the last two marks and where nothing is computable). */
void markPeriodicity (const double* xm, int64_t N, const double* a, int64_t n, std::vector<double>& r1,
                      std::vector<double>& r2, std::vector<double>& rh);

/** render._refine_span: refined marks of one span (m has K + 1 values), written to out moved by shift (a region render:
    the take sample of xm[0], RenderInput::TakeAxes; one rounding with the refinement, as in the take's full render). */
void refineSpan (const double* xm, int64_t N, const double* m, int64_t n, double reg, double maxDev, double* out,
                 double shift = 0.0);

//==============================================================================
// marks (RenderMarks.cpp)

/** render._local_median_gap. */
std::vector<double> localMedianGap (const std::vector<double>& g, double lim);

/** render.split_spans: (i0, i1) inclusive index ranges with at least 3 marks. */
std::vector<std::pair<int64_t, int64_t>> splitSpans (const std::vector<double>& m, double sr, double maxPeriodS,
                                                     double splitRatio);

/** The render's voiced_frac closure (voicing frames + hop in samples). */
struct VoicedFrac
{
    const uint8_t* vf = nullptr;
    int64_t nvf = 0;
    double hopSmp = 0.0;
    bool valid() const noexcept { return vf != nullptr && nvf > 0; }
    double operator() (double lo, double hi) const noexcept;
};

/** render.repair_mark_gaps; returns the number inserted (m is replaced). */
int64_t repairMarkGaps (std::vector<double>& m, double sr, const RenderOptions& opts, const VoicedFrac& vfrac,
                        bool integer);

/** render._flag_runs: runs [a, b) of the majority-smoothed flags with b - a >= minLen. */
std::vector<std::pair<int64_t, int64_t>> flagRuns (const std::vector<uint8_t>& flag, const std::vector<uint8_t>& valid,
                                                   int64_t minLen, int64_t w = 3);

struct HalfRun { int64_t b0, b1; double med; };
/** render._half_runs. */
std::vector<HalfRun> halfRuns (const double* a, int64_t K1, const std::vector<uint8_t>& fh,
                               const std::vector<uint8_t>& valid, const RenderOptions& opts);

/** The half / double / no-periodicity flags of check_span_marks from r1, r2, rh. */
void markFlags (const std::vector<double>& r1, const std::vector<double>& r2, const std::vector<double>& rh,
                const RenderOptions& opts, std::vector<uint8_t>& valid, std::vector<uint8_t>& fh,
                std::vector<uint8_t>& fd, std::vector<uint8_t>* fx);

/** render.check_span_marks: keep per mark, status, reason. */
MarkStatus checkSpanMarks (const double* xm, int64_t N, const double* a, int64_t K1, const RenderOptions& opts,
                           std::vector<uint8_t>& keep, std::string& reason);

/** The marks and spans as render() / octave_spans() prepare them (LF split done by the caller: xm is the region's
    mono high band). */
struct PreparedMarks
{
    std::vector<double> mk;                                  // after np.unique / floor / repair (samples of x)
    std::vector<double> mf;                                  // refined (or mk), on the take's axis (RenderInput::TakeAxes)
    std::vector<std::pair<int64_t, int64_t>> spans;          // validated by the voicing
    int64_t nInserted = 0;
};
/** False if cancelled or if an allocation failed in a worker of the refinement (pm is then incomplete). */
bool prepareMarks (const RenderInput& in, const double* xm, int64_t n, double sr, const RenderOptions& opts,
                   const VoicedFrac& vfrac, PreparedMarks& pm, const analysis::RunOptions& run);

//==============================================================================
// marks past a span's end (RenderExtend.cpp)

/** One hold of extend_spans: over the input positions u0 .. u1 a plan curve goes from its value at p0 to the one at p1. */
struct Hold { double u0, u1, p0, p1; };

/** render.extend_spans: marks (those of the spans alone), spans, holds, and the numbers of holes closed and marks added.
    xm[0] is the position x0, take-wide positions as everywhere; stops: sorted intervals no mark enters; bursts: sorted
    positions. False if cancelled or if an allocation failed in a worker. */
bool extendSpans (const double* xm, int64_t x0, int64_t N, std::vector<double>& mf,
                  std::vector<std::pair<int64_t, int64_t>>& spans, const std::vector<std::pair<double, double>>& stops,
                  const std::vector<int64_t>& bursts, double sr, const RenderOptions& opts, const PowFn& pw,
                  std::vector<Hold>& holds, int64_t& joined, int64_t& added, const analysis::RunOptions& run);

//==============================================================================
// the voiced layer (RenderVoiced.cpp, its harmonics in RenderHarmonics.cpp)

/** render._Harmonics: the harmonics of one span's source marks. Of every mark only its own K are stored (the Python's
    arrays are 0 beyond them): mark i's start at off[i]. */
struct Harmonics
{
    std::vector<int64_t> K, off;                    // per mark (off: one more, the total)
    std::vector<double> rot, noise;                 // per mark
    std::vector<double> gate, lev, arc;             // per mark and harmonic
    std::vector<std::vector<double>> Hr, Hi;        // per channel: per mark and harmonic
    bool none() const noexcept { return K.empty(); }
};

/** out = C arrays of n zeros. (Not assign (C, vector (n)): its model would be one array more than estimateRenderBytes counts.) */
inline void zeros (std::vector<std::vector<double>>& out, int C, int64_t n)
{
    out.resize ((size_t) C);
    for (std::vector<double>& c : out)
        c.assign ((size_t) n, 0.0);
}

/** One processed voiced span: render._render_span's arguments, then what it derives from them before its blocks. */
struct VoicedSpan
{
    std::vector<double> a;                          // the source marks
    std::vector<int64_t> idx;                       // per grain: its source mark (index into a)
    std::vector<double> s, L, R, gain, ratio;       // per grain: synthesis mark, half-widths, gain, pitch ratio
    std::vector<double> rho;                        // per grain: formant ratio (P2); empty = None
    double fadeIn = 0.0, fadeOut = 0.0;
    // derived (renderSpans)
    bool twoBand = false, fresh = false;
    double left = 0.0, right = 0.0;                 // the widest output half-widths
    int64_t half = 0;                               // reach of the fractional reading, source samples
    std::vector<double> src, cell;                  // a[idx]; the source of each grain's cell (empty: src)
    std::vector<double> reachL, reachR;             // source samples read on each side of them
    std::vector<double> cen, hw;                    // twoBand: the joins of the cells
    std::vector<int64_t> KJ;                        // harmonics: how many at each synthesis mark
    Harmonics hm;

    size_t size() const noexcept { return s.size(); }
    /** Output half-widths of grain j (L / rho, R / rho). */
    double outL (size_t j) const noexcept { return rho.empty() ? L[j] : L[j] / rho[j]; }
    double outR (size_t j) const noexcept { return rho.empty() ? R[j] : R[j] / rho[j]; }
    /** Source harmonics per output harmonic. */
    double rr (size_t j) const noexcept { return rho.empty() ? ratio[j] : ratio[j] / rho[j]; }
    double cellSrc (size_t j) const noexcept { return cell.empty() ? src[j] : cell[j]; }
    /** The first output position of the span and the one after its last, whole numbers (not finite: the Python raises). */
    double first() const noexcept;
    double last() const noexcept;
};

/** render._overlap_gains (of the output half-widths). */
void overlapGains (VoicedSpan& v);

/** The voiced spans into y (zeroed, M samples per channel from position o0): what render () gets from one _render_span
    call per span, in span order. The harmonic models are made first (all spans at once, they stay in 'spans'), then the
    output in parallel blocks. xHi: the high band with its context. False if cancelled or if an allocation failed in a
    worker. */
bool renderSpans (std::vector<VoicedSpan>& spans, const Channels& xHi, double* const* y, int64_t M, int64_t o0, double sr,
                  const RenderOptions& opts, const PowFn& pw, const analysis::RunOptions& run, RenderDebug* dbg);

/** What render._harm_model works out per mark before its analysis. */
struct HarmMarks
{
    std::vector<double> PL, PR;                     // period before / after each mark
    std::vector<uint8_t> use;
    std::vector<int64_t> m, nHf;                    // marks averaged on each side, harmonics below hf_split_hz
    std::vector<double> cr, ci;                     // _harm_analyse's direction of the phase steps
};

/** render._harm_model in five steps. harmStart: the numbers of harmonics, the marks in use, the arrays; false if the period
    leaves no room for two harmonics (None). harmAnalyse: render._harm_analyse of the marks b .. e - 1 (each mark needs only
    its neighbours: any split gives the same). harmDelay: the noise of marks not in use, render._harm_delay. harmArcs /
    harmArcSides: render._harm_arcs, first each mark's own arcs (any split), then the side each one keeps from the mark
    before. */
bool harmStart (const VoicedSpan& v, int numChannels, double sr, const RenderOptions& opts, Harmonics& hm, HarmMarks& mk);
void harmAnalyse (const Channels& x, const std::vector<double>& a, int64_t b, int64_t e, double sr,
                  const RenderOptions& opts, double step, Harmonics& hm, HarmMarks& mk);
void harmDelay (const std::vector<double>& a, double sr, const RenderOptions& opts, const Atan2Fn& at2, Harmonics& hm,
                const HarmMarks& mk) noexcept;
void harmArcs (Harmonics& hm, const Atan2Fn& at2, int64_t b, int64_t e) noexcept;
void harmArcSides (Harmonics& hm) noexcept;

/** Amplitudes of the harmonics 1 .. K at one mark: re[c * K + k - 1] (channel c, harmonic k). */
struct HarmRow
{
    int64_t K = 0;
    std::vector<double> re, im;
    void reset (int numChannels, int64_t k);
};

/** Work arrays of the harmonic synthesis, for one thread. */
struct HarmWork
{
    std::vector<double> h, cr, ci, nci, er, ei, acc;      // harmPeriod
    std::vector<double> s, d, X, g, ga, lv, vv, Y;        // harmWanted
};

/** One period of render._harm_add: y (index 0 = position o0, M samples) += the harmonics between the marks p0 and p1 with
    amplitudes going from A to B. */
void harmPeriod (double* const* y, int numChannels, int64_t M, int64_t o0, double p0, double p1, const HarmRow& A,
                 const HarmRow& B, HarmWork& work);

/** The scalar arguments of render._harm_wanted, made once per render. */
struct WantedRule
{
    double dip = 0.0, reach = 1.0, gmax = 1.0;
};
WantedRule wantedRule (const RenderOptions& opts, const PowFn& pw);

/** render._harm_wanted for one grain: the amplitudes W of the output harmonics 1 .. kj, from the source mark i, with rr
    source harmonics per output harmonic. */
void harmWanted (const Harmonics& hm, int numChannels, int64_t i, double rr, int64_t kj, const WantedRule& rule,
                 HarmWork& work, HarmRow& W);

//==============================================================================
// signal helpers (RenderMap.cpp)

/** render.lf_part of one channel (in place: x becomes the LF part). Polls cancel every 2^20 samples (the result is
    incomplete once it reads true; the caller checks the flag). */
void lfPart (std::vector<double>& x, double sr, double fHz, const std::atomic<bool>* cancel = nullptr);

/** render.detect_bursts. exclude: (lo, hi) intervals. classes optional (null = None). emptyClasses (optional) is
    set where the Python raises IndexError: classes given but empty (non-null, numClasses 0) and the detector gets as
    far as reading them (n >= 64 and at least 16 frames); the result is then empty. levelRefDb: the level the
    threshold burst_rel_db is relative to (RenderInput::burstLevelRefDb; NaN = max (e_db), the Python's). ownLevelDb
    (optional) receives max (e_db) once the frames exist (left as it is when the detector returns before). */
std::vector<int64_t> detectBursts (const double* xm, int64_t n, double sr,
                                   const std::vector<std::pair<double, double>>& exclude, const int8_t* classes,
                                   int64_t numClasses, double classHopS, const RenderOptions& opts,
                                   const std::atomic<bool>* cancel = nullptr, bool* emptyClasses = nullptr,
                                   double levelRefDb = kNaN, double* ownLevelDb = nullptr);

/** render._pulse_before for the first mark at xm[c] (rounded) of a span whose first period is P samples. */
bool pulseBefore (const double* xm, int64_t N, int64_t c, double P, double rMin) noexcept;

/** A span's first mark and first period: an entry of render.rigidise's firsts. */
struct FirstMark
{
    double m = 0.0, period = 0.0;
};

/** render.side_fraction. */
double sideFraction (double m) noexcept;

/** render.rigidise: effective map, islands, monotone fixes. All positions are the take's (min (lim_l, b): the rigid stretch
    in front of a first mark ends at the take's start, not at a sub-take's). firsts: in the order of their marks. */
TimeMap rigidise (const TimeMap& tm, const std::vector<int64_t>& bursts,
                  const std::vector<std::pair<double, double>>& voicedIv, double sr, const RenderOptions& opts,
                  const std::vector<FirstMark>& firsts, std::vector<IslandInfo>& islands, int64_t& nFix);

/** render._raised_cos_ramp for one value. */
inline double raisedCosRamp (double x) noexcept
{
    // np.clip (x, 0, 1) then 0.5 * (1 + cos (pi * x))
    x = x < 0.0 ? 0.0 : (x > 1.0 ? 1.0 : x);
    return 0.5 * (1.0 + std::cos (kPi * x));
}

/** The voicing frames as render builds them (voicing_frames, or F0Track.voiced ()), used only when a track is
    present. Empty = no voicing (None, or an empty array). */
std::vector<uint8_t> voicingFrames (const RenderInput& in);

/** The checks of the optional arrays render () and octaveSpans () share: a negative count, or a null pointer with a
    positive count (marks, the F0 track, voicing frames; classes for render). Null if usable, else the reason. */
const char* checkArrays (const RenderInput& in, bool withClasses) noexcept;

/** One sample of the take as the Python's xc holds it: float64, a non-finite sample read as 0. */
inline double takeSample (const AudioView& x, int c, int64_t i) noexcept
{
    const double v = x.at (c, i);
    return std::isfinite (v) ? v : 0.0;
}

/** render._as_audio / ctx checks and the float64 copies of the context with non-finite samples zeroed: pre, post.
    The take itself is not copied (the band split reads it; takeSample gives xc's values). Returns the error text or
    empty. */
std::string prepareAudio (const RenderInput& in, std::vector<std::vector<double>>& pre,
                          std::vector<std::vector<double>>& post);

/** xe = [pre, xc, post] per channel (xc: the take with non-finite samples zeroed, counted in nNonfinite) and the high
    band (xe - lf_part (xe)) and LF band of it; xm = the mono mix of the region's high band, left empty for one
    channel (then the mix is hiE[0] from index pre size on). lfOut may be null (octave_spans). False if cancelled or
    if an allocation failed in a worker (the outputs are then incomplete). */
bool splitBands (const AudioView& x, const std::vector<std::vector<double>>& pre,
                 const std::vector<std::vector<double>>& post, double sr, const RenderOptions& opts,
                 std::vector<std::vector<double>>& hiE, std::vector<std::vector<double>>* lfE,
                 std::vector<double>& xm, int64_t& nNonfinite, const analysis::RunOptions& run);

} // namespace nazori::render::detail
