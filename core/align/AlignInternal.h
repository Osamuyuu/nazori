// Internal pieces of the alignment port shared by Align.cpp (main flow, path processing, confidence), AlignKernels.cpp
// (the numba kernels of align.py), AlignMap.cpp (the Soens map) and TimeMap.cpp (timemap.py). Not part of the API.
#pragma once

#include "Align.h"

#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace nazori::aligner::detail
{

constexpr double kInf = 1e30;                                       // align.INF
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kMapStepS = 0.001;                                 // common.MAP_STEP_S
constexpr double kOctaveFromC = 900.0;                              // align.OCTAVE_FROM_C
constexpr int64_t kMoveStep = 3, kMovesMin = 10;                    // align.MOVE_STEP, MOVES_MIN
constexpr int64_t kAlikeMin = 10;                                   // align.ALIKE_MIN
constexpr double kAlikeShare = 0.3;                                 // align.ALIKE_SHARE
constexpr int64_t kSharpFrom = 3, kSharpTo = 6;                     // align.SHARP_FROM, SHARP_TO
constexpr int64_t kSharpAvg = 2;                                    // align.SHARP_AVG

/** align._iround: round half up, floor (x + 0.5). */
inline int64_t iround (double x) noexcept { return (int64_t) std::floor (x + 0.5); }

/** np.clip (x, lo, hi) for scalars: minimum (maximum (x, lo), hi); a NaN x passes through. */
inline double npClip (double x, double lo, double hi) noexcept
{
    if (std::isnan (x))
        return x;
    const double a = x > lo ? x : lo;
    return a < hi ? a : hi;
}

/** Python's (and numba's) min (a, b) and max (a, b): a unless b is strictly smaller / larger. */
inline double pyMin (double a, double b) noexcept { return b < a ? b : a; }
inline double pyMax (double a, double b) noexcept { return b > a ? b : a; }

/** The cells of a Python slice a[start:stop] (step 1) of a sequence of length n: a negative bound counts from the
    end (n + bound), then both are clipped to [0, n]; the slice is [first, second) (empty if second <= first). */
inline std::pair<int64_t, int64_t> pySlice (int64_t start, int64_t stop, int64_t n) noexcept
{
    auto norm = [n] (int64_t v) {
        if (v < 0)
            v += n;
        return v < 0 ? (int64_t) 0 : (v > n ? n : v);
    };
    return { norm (start), norm (stop) };
}

/** Python integer floor division a // b (b > 0 here). */
inline int64_t floorDiv (int64_t a, int64_t b) noexcept
{
    const int64_t q = a / b;
    return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}

/** align._runs: [(start, end_exclusive)] of the true runs of a mask. */
std::vector<std::pair<int64_t, int64_t>> runs (const std::vector<uint8_t>& mask);

/** The arrays the numba kernels read for one take (align._pack): unit-norm envelope rows, onset, energy, voiced
    (int8), semitones, slope, classes. Non-finite envelope / onset / energy values are read as 0. */
struct Packed
{
    size_t n = 0, nEnv = 0, nOn = 0;
    std::vector<double> env, onset, energy, semitones, slope;
    std::vector<int8_t> voiced, classes;
};
Packed pack (const analysis::Features& f);

/** align._weights (cfg, use_pitch, voicing, slope) */
struct Weights
{
    double w[10];
};
Weights makeWeights (const AlignConfig& cfg, bool usePitch, bool voicing = true, bool slope = true) noexcept;

/** align._cost on a target / reference pair of packed takes. */
struct CostModel
{
    const Packed* t = nullptr;
    const Packed* r = nullptr;
    Weights w {};
    double poff = 0.0;

    double cost (int64_t i, int64_t j) const noexcept;
};

/** True when the optional cancel flag is set (align ()'s 'cancel'). */
inline bool isCancelled (const std::atomic<bool>* c) noexcept { return c != nullptr && c->load (std::memory_order_relaxed); }

/** align._dtw_band (target rows i0 .. i1; row i on the reference columns lo[i] .. hi[i]); the path is returned in pi /
    pj, the total cost as the return value (kInf with an empty path). 'cancel' is polled every 256 rows; once set, kInf
    and an empty path are returned. */
double dtwBand (const int64_t* lo, const int64_t* hi, int64_t i0, int64_t i1, int64_t M, const CostModel& cm,
                double wDiag, double wSide, double penV, double penO, double penS, double skip, const int64_t* centre,
                double priorW, const int8_t* gapT, const int8_t* gapR, double gap, std::vector<int64_t>& pi,
                std::vector<int64_t>& pj, const std::atomic<bool>* cancel = nullptr);

/** align._lag_scan ('cancel' polled every 16 lags; the result is then incomplete and must not be used) */
std::vector<double> lagScan (const std::vector<int64_t>& rows, const int64_t* centre, int64_t Ls, int64_t M,
                             const CostModel& cm, double cap, const std::atomic<bool>* cancel = nullptr);

/** align._row_sums: the sums, over the rows with at least minFrames sounding reference frames in reach, of the cost on
    the path and of the 5 % quantile and the median of the frame's costs. */
struct RowSums
{
    double path = 0.0, q05 = 0.0, q50 = 0.0;
};
RowSums rowSums (const std::vector<int64_t>& rows, const std::vector<int64_t>& cols, int64_t half, int64_t step,
                 int64_t minFrames, const CostModel& cm);

/** align._moved_ratio (at least one row) */
double movedRatio (const std::vector<int64_t>& rows, const std::vector<int64_t>& cols, int64_t lo, int64_t hi,
                   const CostModel& cm) noexcept;

/** align._melody_fit: (misfit of the path, smallest misfit of the path moved as a whole). */
std::pair<double, double> melodyFit (const std::vector<int64_t>& rows, const std::vector<int64_t>& cols, int64_t lo,
                                     int64_t hi, const std::vector<double>& stT, const std::vector<double>& stR,
                                     double interval, double cap, int64_t minPairs) noexcept;

/** align._alike (the unit envelopes of p; frames ascending) */
double alike (const Packed& p, const std::vector<int64_t>& frames, int64_t lo, int64_t hi);

/** align._sharpness (one value per target frame) */
std::vector<double> sharpness (const std::vector<int64_t>& rows, const std::vector<int64_t>& cols, const CostModel& cm);

/** align._smooth_contour: (smoothed, slope per frame) of a pitch contour with NaN gaps. */
void smoothContour (const std::vector<double>& st, int64_t half, int64_t bridge, std::vector<double>& out,
                    std::vector<double>& slope);

/** align._long_run_share of the path points first .. last - 1 */
double longRunShare (const std::vector<int64_t>& pi, const std::vector<int64_t>& pj, size_t first, size_t last,
                     const std::vector<uint8_t>& skip, int64_t runMin) noexcept;

/** align._subframe */
std::vector<double> subframe (const std::vector<int64_t>& rows, const std::vector<int64_t>& jrep, int64_t half,
                              const CostModel& cm);

/** align._tricube (tt sorted, half-width L s); out must hold n values. */
void tricube (const double* tt, const double* dd, size_t n, double L, double* out) noexcept;

/** align._clamp_fwd_bwd */
std::vector<double> clampFwdBwd (const std::vector<double>& target, const double* lo, const double* hi, double dt,
                                 int64_t g0, int64_t g1);

/** align._phrase_displacement: the wanted displacement per frame of every phrase (the Soens map's input). */
std::vector<double> phraseDisplacement (const std::vector<double>& path, const std::vector<uint8_t>& evid,
                                        const std::vector<PhraseInfo>& phrases);

/** align._map_soens; false when it returns None. fixes = cells the final guard had to fix. */
bool mapSoens (const std::vector<double>& dstar, const std::vector<PhraseInfo>& phrases, int64_t nGrid, double hf,
               const AlignConfig& cfg, std::vector<double>& tau, int64_t& fixes);

/** align._grid_ratio: R = hop / MAP_STEP_S if that is a whole number >= 1, else 0. */
int64_t gridRatio (double hf) noexcept;

} // namespace nazori::aligner::detail
