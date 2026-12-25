// The time map of the elastic method: C++ port of timemap.py (its docstring describes the fit, its limits and what was
// measured for them). align.fit_map turns the DTW path of every phrase into the dense map tau (t) = t + D (t): one
// robust least-squares fit of the displacement D on the 5 ms nodes of the feature grid, solved by an interior point
// method in a handful of iterations of linear cost, then smoothed inside runs of cells of one kind. Not part of the API.
//
// Parity (tools/parity/check_align.py): solveChain, smoothRuns and fitMap are the same arithmetic in the same order as
// the Python (numba loops: sequential sums), so the iterations, D and tau are the Python's bit for bit.
#pragma once

#include "AlignInternal.h"

namespace nazori::aligner::detail
{

// timemap.py constants
constexpr double kSolverStart = 10.0;       // SOLVER_START: mean complementarity at the start
constexpr double kSolverTol = 1e-10;        // SOLVER_TOL: ... at which solveChain stops
constexpr int kSolverMaxIter = 60;          // SOLVER_MAX_ITER: a guard (the two fits of a real map: at most 41)

/** Kinds of cells (smoothRuns works inside runs of one kind): timemap.RIGID, SILENCE, LONG_UNVOICED, SOUND, RELEASED. */
enum CellKind : int8_t { kCellRigid = -1, kCellSilence = 0, kCellLongUnvoiced = 1, kCellSound = 2, kCellReleased = 3 };

/** timemap.solve_chain: what it returns. */
struct ChainSolution
{
    std::vector<double> D;                  // K values
    int iterations = 0;
    double mu = 0.0, residual = 0.0;        // mean complementarity, largest residual
};

/** timemap.solve_chain (node, a, w, lam, lo, hi, K, delta, tol, max_iter): node / a / w one entry per datum (at least
    one), lam / lo / hi one per cell (K - 1). 'cancel' is polled every iteration (false: cancelled, out unusable). */
bool solveChain (const std::vector<int64_t>& node, const std::vector<double>& a, const std::vector<double>& w,
                 const std::vector<double>& lam, const std::vector<double>& lo, const std::vector<double>& hi, size_t K,
                 double delta, double tol, int maxIter, ChainSolution& out, const std::atomic<bool>* cancel = nullptr);

/** timemap._smooth_runs (x, kind, half); 'cancel' is polled once per run and every 4096 cells (false: cancelled). */
bool smoothRuns (const std::vector<double>& x, const std::vector<int8_t>& kind, int64_t half, std::vector<double>& out,
                 const std::atomic<bool>* cancel = nullptr);

/** The statistics of timemap.fit_map (align's map_stats). */
struct MapStats
{
    int64_t iterations = 0, releasedRuns = 0, consonantRuns = 0;
};

/** timemap.fit_map (classes, hop_s, path, evidence, kappa, phrases, n_grid, slope_limits, cfg, protect): tau on the
    1 ms grid of nGrid points, kept = 1 per 1 ms cell of a consonant / short breath that was kept rigid. False when the
    Python returns None (no phrase has a displacement), or when cancelled (the caller tells the two apart by polling
    'cancel' itself). The caller has checked what the Python raises for: slopeLo < 1 < slopeHi and a hop that is an even
    multiple of kMapStepS (fitMapHop). */
bool fitMap (const std::vector<int8_t>& classes, double hopS, const std::vector<double>& path,
             const std::vector<uint8_t>& evidence, const std::vector<double>& kappa,
             const std::vector<PhraseInfo>& phrases, int64_t nGrid, double slopeLo, double slopeHi,
             const AlignConfig& cfg, bool protect, std::vector<double>& tau, std::vector<uint8_t>& kept, MapStats& stats,
             const std::atomic<bool>* cancel = nullptr);

/** fit_map's 1 ms cells per 5 ms cell (sub); 0 for a hop that is not an even multiple of kMapStepS (it raises). */
int64_t fitMapHop (double hopS) noexcept;

} // namespace nazori::aligner::detail
