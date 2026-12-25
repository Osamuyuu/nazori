// Main flow of the alignment port: mirrors align.align, _align_take and _match in align.py step by step (the numbered
// steps below are the Python's), plus its helpers _prior_alignment, _phrases, _pitch_offset, _near_interval,
// _smooth_pitch, _dead_columns, _uncovered_rows, _rows_in_holes, _correlation, _phrase_evidence, _cut, _support,
// _run_rows, _island_rows, _pileup_unmatch and _gap_flags. The kernels are in AlignKernels.cpp, the elastic time map in
// TimeMap.cpp, the Soens map in AlignMap.cpp.
#include "AlignInternal.h"
#include "TimeMap.h"

#include "../dsp/Common.h"
#include "../dsp/Numeric.h"

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <string_view>

namespace nazori::aligner
{

namespace
{
    // The fields of AlignConfig under their Python names (align.AlignConfig), in declaration order per type.
    struct DoubleField { const char* name; double AlignConfig::* d; };
    struct IntField { const char* name; int64_t AlignConfig::* i; int64_t least; };      // least value align () accepts
    constexpr int64_t kAny = -AlignConfig::kMaxCount;
    constexpr DoubleField kDoubleFields[] = {
        { "coarse_band_s", &AlignConfig::coarseBandS }, { "fine_band_s", &AlignConfig::fineBandS },
        { "w_env", &AlignConfig::wEnv }, { "w_onset", &AlignConfig::wOnset }, { "w_energy", &AlignConfig::wEnergy },
        { "w_voicing", &AlignConfig::wVoicing }, { "w_pitch", &AlignConfig::wPitch },
        { "pitch_cap_st", &AlignConfig::pitchCapSt }, { "w_slope", &AlignConfig::wSlope },
        { "slope_cap", &AlignConfig::slopeCap }, { "sil_cost", &AlignConfig::silCost },
        { "w_silmis", &AlignConfig::wSilmis }, { "pitch_smooth_s", &AlignConfig::pitchSmoothS },
        { "pitch_bridge_s", &AlignConfig::pitchBridgeS }, { "w_diag", &AlignConfig::wDiag },
        { "w_side", &AlignConfig::wSide }, { "pen_voiced", &AlignConfig::penVoiced },
        { "pen_other", &AlignConfig::penOther }, { "pen_silence", &AlignConfig::penSilence },
        { "edge_s", &AlignConfig::edgeS }, { "skip_cost", &AlignConfig::skipCost }, { "gap_cost", &AlignConfig::gapCost },
        { "gap_min_s", &AlignConfig::gapMinS }, { "max_run_s", &AlignConfig::maxRunS },
        { "island_max_s", &AlignConfig::islandMaxS }, { "island_jump_s", &AlignConfig::islandJumpS },
        { "prior_cost_per_s", &AlignConfig::priorCostPerS }, { "near_lag_s", &AlignConfig::nearLagS },
        { "near_min_share", &AlignConfig::nearMinShare }, { "lag_scan_s", &AlignConfig::lagScanS },
        { "lag_scan_ratio", &AlignConfig::lagScanRatio }, { "lag_scan_min_sound_s", &AlignConfig::lagScanMinSoundS },
        { "lag_scan_cap", &AlignConfig::lagScanCap }, { "band_edge_s", &AlignConfig::bandEdgeS },
        { "band_edge_max_share", &AlignConfig::bandEdgeMaxShare },
        { "pitch_mode_min_share", &AlignConfig::pitchModeMinShare },
        { "phrase_merge_gap_s", &AlignConfig::phraseMergeGapS }, { "phrase_min_s", &AlignConfig::phraseMinS },
        { "conf_half_s", &AlignConfig::confHalfS }, { "conf_moved_s_lo", &AlignConfig::confMovedLoS },
        { "conf_moved_s_hi", &AlignConfig::confMovedHiS }, { "conf_bias", &AlignConfig::confBias },
        { "conf_contrast", &AlignConfig::confContrast }, { "conf_ratio", &AlignConfig::confRatio },
        { "conf_runs", &AlignConfig::confRuns }, { "conf_sound", &AlignConfig::confSound },
        { "conf_onset", &AlignConfig::confOnset }, { "conf_melody", &AlignConfig::confMelody },
        { "conf_melody_own", &AlignConfig::confMelodyOwn }, { "conf_melody_st", &AlignConfig::confMelodySt },
        { "conf_one_sound_lo", &AlignConfig::confOneSoundLo }, { "conf_one_sound_hi", &AlignConfig::confOneSoundHi },
        { "conf_mid", &AlignConfig::confMid }, { "conf_scale", &AlignConfig::confScale },
        { "conf_shift", &AlignConfig::confShift }, { "disp_window_s", &AlignConfig::dispWindowS },
        { "support_range_lo", &AlignConfig::supportLo }, { "support_range_hi", &AlignConfig::supportHi },
        { "neighbour_shift_s", &AlignConfig::neighbourShiftS }, { "trusted_conf", &AlignConfig::trustedConf },
        { "rigid_conf", &AlignConfig::rigidConf }, { "stray_conf", &AlignConfig::strayConf },
        { "stray_s", &AlignConfig::strayS }, { "stray_max_s", &AlignConfig::strayMaxS },
        { "stray_gain", &AlignConfig::strayGain }, { "map_weight", &AlignConfig::mapWeight },
        { "map_kappa_min", &AlignConfig::mapKappaMin }, { "map_delta_s", &AlignConfig::mapDeltaS },
        { "map_stiff_silence", &AlignConfig::mapStiffSilence }, { "map_stiff_released", &AlignConfig::mapStiffReleased },
        { "map_release_s", &AlignConfig::mapReleaseS }, { "map_block_weight", &AlignConfig::mapBlockWeight },
        { "map_smooth_s", &AlignConfig::mapSmoothS }, { "long_unvoiced_s", &AlignConfig::longUnvoicedS },
        { "long_unvoiced_edge_s", &AlignConfig::longUnvoicedEdgeS },
        { "long_unvoiced_slope_lo", &AlignConfig::longUnvoicedSlopeLo },
        { "long_unvoiced_slope_hi", &AlignConfig::longUnvoicedSlopeHi },
        { "silence_slope_min", &AlignConfig::silenceSlopeMin }, { "silence_slope_max", &AlignConfig::silenceSlopeMax },
        { "soens_window_s", &AlignConfig::soensWindowS }, { "soens_beta", &AlignConfig::soensBeta },
        { "noise_mask", &AlignConfig::noiseMask },
    };
    constexpr IntField kIntFields[] = {
        { "pileup_min_rows", &AlignConfig::pileupMinRows, kAny },
        { "subframe_half_frames", &AlignConfig::subframeHalfFrames, kAny },
        { "min_pitch_pairs", &AlignConfig::minPitchPairs, kAny }, { "conf_step", &AlignConfig::confStep, 1 },
        { "conf_min_frames", &AlignConfig::confMinFrames, 1 }, { "conf_rows", &AlignConfig::confRows, 1 },
        { "conf_moved_rows", &AlignConfig::confMovedRows, 1 }, { "conf_run_min", &AlignConfig::confRunMin, kAny },
    };

    /** A duration field: Python name ending in "_s" (they become frame / cell counts through _iround); also the two
        halves of a tuple of durations. */
    bool isSeconds (const char* name) noexcept
    {
        const std::string_view n (name);
        auto ends = [n] (std::string_view e) { return n.size() >= e.size() && n.substr (n.size() - e.size()) == e; };
        return ends ("_s") || ends ("_s_lo") || ends ("_s_hi");
    }

    bool doubleOk (const char* name, double v) noexcept
    {
        return std::isfinite (v) && (! isSeconds (name) || (v >= 0.0 && v <= AlignConfig::kMaxSeconds));
    }

    bool intOk (const IntField& f, double v) noexcept
    {
        return std::isfinite (v) && v == std::floor (v) && v >= (double) f.least && v <= (double) AlignConfig::kMaxCount;
    }
}

bool AlignConfig::set (const std::string& name, double v) noexcept
{
    for (const auto& f : kDoubleFields)
        if (name == f.name)
        {
            if (! doubleOk (f.name, v))
                return false;
            this->*(f.d) = v;
            return true;
        }
    for (const auto& f : kIntFields)
        if (name == f.name)
        {
            if (! intOk (f, v))                  // checked before the conversion (a NaN / huge value is UB there)
                return false;
            this->*(f.i) = (int64_t) v;
            return true;
        }
    return false;
}

std::vector<std::pair<std::string, double>> AlignConfig::fields() const
{
    // the double fields, then the integer ones (the dump writes them as cfg_<name>)
    std::vector<std::pair<std::string, double>> out;
    for (const auto& f : kDoubleFields)
        out.emplace_back (f.name, this->*(f.d));
    for (const auto& f : kIntFields)
        out.emplace_back (f.name, (double) (this->*(f.i)));
    return out;
}

bool AlignConfig::valid (std::string* why) const
{
    for (const auto& f : kDoubleFields)
        if (! doubleOk (f.name, this->*(f.d)))
        {
            if (why != nullptr)
                *why = std::string ("config field ") + f.name + " is not finite"
                       + (isSeconds (f.name) ? " or not in [0, 1e6] s" : "");
            return false;
        }
    for (const auto& f : kIntFields)
        if (this->*(f.i) < f.least || this->*(f.i) > kMaxCount)
        {
            if (why != nullptr)
                *why = std::string ("config field ") + f.name + (f.least == kAny ? " is beyond +-1e9" : " is not in [1, 1e9]");
            return false;
        }
    return true;
}

namespace
{
    using namespace detail;
    using Clock = std::chrono::steady_clock;
    using Span = std::pair<int64_t, int64_t>;

    double msSince (Clock::time_point t0) { return std::chrono::duration<double, std::milli> (Clock::now() - t0).count(); }

    std::string format (const char* fmt, ...)
    {
        char buf[512];
        va_list ap;
        va_start (ap, fmt);
        std::vsnprintf (buf, sizeof buf, fmt, ap);
        va_end (ap);
        return buf;
    }

    /** align._gap_flags: 1 inside silence runs of at least minFrames frames. */
    std::vector<int8_t> gapFlags (const std::vector<int8_t>& classes, int64_t minFrames)
    {
        std::vector<int8_t> out (classes.size(), 0);
        std::vector<uint8_t> sil (classes.size());
        for (size_t k = 0; k < classes.size(); ++k)
            sil[k] = classes[k] == dsp::kClsSilence;
        for (const auto& r : runs (sil))
            if (r.second - r.first >= minFrames)
                std::fill (out.begin() + r.first, out.begin() + r.second, (int8_t) 1);
        return out;
    }

    /** align._phrases: runs of non-silent frames, gaps shorter than mergeGap merged, runs shorter than minS dropped. */
    std::vector<Span> phrases (const std::vector<int8_t>& classes, double hop, double mergeGapS, double minS)
    {
        std::vector<uint8_t> ns (classes.size());
        for (size_t k = 0; k < classes.size(); ++k)
            ns[k] = classes[k] != dsp::kClsSilence;
        std::vector<Span> out;
        const int64_t gap = iround (mergeGapS / hop);
        for (const auto& r : runs (ns))
        {
            if (! out.empty() && r.first - out.back().second < gap)
                out.back().second = r.second;
            else
                out.push_back (r);
        }
        const int64_t mn = iround (minS / hop);
        out.erase (std::remove_if (out.begin(), out.end(), [mn] (const Span& p) { return p.second - p.first < mn; }),
                   out.end());
        return out;
    }

    /** align._pitch_offset's result: (offset in cents, number of pairs, share of the pairs near the mode). */
    struct PitchOffset
    {
        double cents = 0.0;
        int64_t pairs = 0;
        double share = 0.0;
    };

    /** align._pitch_offset of the differences d (st_t - st_r of the pairs that are both voiced): mode (triangular kernel
        +-0.5 st on a 0.1 st grid over +-36 st, first maximum), then the median of the differences within +-0.75 st. */
    PitchOffset pitchOffset (const std::vector<double>& d, int64_t minPairs)
    {
        PitchOffset r;
        r.pairs = (int64_t) d.size();
        if (r.pairs < minPairs)
            return r;
        constexpr int G = 721;
        double grid[G], dens[G];
        for (int k = 0; k < G; ++k)
        {
            grid[k] = (double) (k - 360) * 0.1;          // np.arange (-360, 361) * 0.1
            dens[k] = 0.0;
        }
        for (const double x : d)                         // align._triangular_density
        {
            // k0 = int (np.floor ((x - 0.5) / 0.1)) + 360; the range max (k0, 0) .. min (k0 + 12, G) is empty unless
            // -12 < k0 < G: decided in double first, so a huge difference (a wild F0 value) never reaches the integer
            // conversion
            const double k0d = std::floor ((x - 0.5) / 0.1) + 360.0;
            if (! (k0d > -12.0 && k0d < (double) G))
                continue;
            const int64_t k0 = (int64_t) k0d;
            for (int64_t k = std::max<int64_t> (k0, 0); k < std::min<int64_t> (k0 + 12, G); ++k)
                dens[k] += pyMax (0.0, 1.0 - std::abs (grid[k] - x) / 0.5);
        }
        const double mode = grid[dsp::npArgmax (dens, G)];
        std::vector<double> nearV;
        for (const double x : d)
            if (std::abs (x - mode) <= 0.75)
                nearV.push_back (x);
        r.cents = dsp::npMedianInPlace (nearV.data(), nearV.size()) * 100.0;
        r.share = (double) nearV.size() / (double) d.size();
        return r;
    }

    /** align._near_interval: the interval between the takes without a path, from all voiced frame pairs (i, centre[i] +
        lag), |lag| <= reach; share = the largest share of one lag's pairs near it. */
    PitchOffset nearInterval (const std::vector<double>& stT, const std::vector<double>& stR,
                              const std::vector<int64_t>& centre, int64_t reach, int64_t minPairs)
    {
        const int64_t M = (int64_t) stR.size();
        std::vector<double> d;                               // lag by lag; ends[l] = where lag l's differences end
        std::vector<size_t> ends;
        for (int64_t lag = -reach; lag <= reach; ++lag)
        {
            for (size_t i = 0; i < stT.size(); ++i)
            {
                const int64_t j = centre[i] + lag;
                if (j < 0 || j >= M)
                    continue;
                const double x = stT[i] - stR[(size_t) j];
                if (std::isfinite (x))
                    d.push_back (x);
            }
            ends.push_back (d.size());
        }
        PitchOffset r = pitchOffset (d, minPairs);
        if (r.pairs < minPairs)
        {
            r.cents = r.share = 0.0;
            return r;
        }
        r.share = 0.0;                                       // max (.., default=0.0)
        bool any = false;
        size_t from = 0;
        for (const size_t to : ends)
        {
            if ((int64_t) (to - from) >= minPairs)
            {
                int64_t nNear = 0;
                for (size_t q = from; q < to; ++q)
                    nNear += std::abs (d[q] - r.cents / 100.0) <= 0.75 ? 1 : 0;
                const double s = (double) nNear / (double) (to - from);
                r.share = any ? pyMax (r.share, s) : s;
                any = true;
            }
            from = to;
        }
        return r;
    }

    /** align._smooth_pitch: the contour (semitones, slope) that the pitch terms read. */
    void smoothPitch (analysis::Features& f, const AlignConfig& cfg)
    {
        std::vector<double> st, slope;
        smoothContour (f.semitones, std::max<int64_t> (1, iround (0.5 * cfg.pitchSmoothS / f.hopS)),
                       iround (cfg.pitchBridgeS / f.hopS), st, slope);
        f.semitones = std::move (st);
        f.slope = std::move (slope);
    }

    /** The length of a take in s, and align._grid_points: the number of points of the 1 ms grid over it. */
    double durationOf (const Take& t) noexcept
    {
        return t.durationS > 0.0 ? t.durationS : (double) t.numSamples / t.sampleRate;
    }
    int64_t gridPoints (const Take& t) noexcept
    {
        return (int64_t) std::floor (durationOf (t) / kMapStepS + 1e-9) + 1;
    }

    /** align._run_rows */
    std::vector<uint8_t> runRows (const std::vector<uint8_t>& matched, const std::vector<int64_t>& jlo,
                                  const std::vector<int64_t>& jhi, int64_t maxRun)
    {
        const size_t n = matched.size();
        std::vector<uint8_t> amb (n), single (n);
        for (size_t i = 0; i < n; ++i)
        {
            amb[i] = matched[i] && (jhi[i] - jlo[i] + 1 > maxRun);
            single[i] = matched[i] && jlo[i] == jhi[i];
        }
        size_t i = 0;
        while (i < n)
        {
            if (! single[i])
            {
                ++i;
                continue;
            }
            size_t k = i;
            while (k + 1 < n && single[k + 1] && jlo[k + 1] == jlo[i])
                ++k;
            if ((int64_t) (k - i + 1) > maxRun)
                std::fill (amb.begin() + (ptrdiff_t) i, amb.begin() + (ptrdiff_t) k + 1, (uint8_t) 1);
            i = k + 1;
        }
        return amb;
    }

    /** align._island_rows (modifies amb in place, in segment order, as the Python does) */
    void islandRows (std::vector<uint8_t>& amb, const std::vector<uint8_t>& matched, const std::vector<double>& dispFr,
                     int64_t maxLen, double maxJump)
    {
        const size_t n = amb.size();
        std::vector<uint8_t> ok (n);
        for (size_t i = 0; i < n; ++i)
            ok[i] = matched[i] && ! amb[i];
        const auto segs = runs (ok);
        if (segs.size() < 2)
            return;
        std::vector<double> med (segs.size());
        for (size_t q = 0; q < segs.size(); ++q)
            med[q] = dsp::npMedian (dispFr.data() + segs[q].first, (size_t) (segs[q].second - segs[q].first));
        for (size_t q = 0; q < segs.size(); ++q)
        {
            const int64_t a = segs[q].first, b = segs[q].second;
            if (b - a > maxLen)
                continue;
            const bool touches = (a > 0 && amb[(size_t) a - 1]) || (b < (int64_t) n && amb[(size_t) b]);
            if (! touches)
                continue;
            bool have = false;
            double mn = 0.0;
            for (int step : { -1, 1 })
            {
                int64_t r = (int64_t) q + step;
                while (0 <= r && r < (int64_t) segs.size() && segs[(size_t) r].second - segs[(size_t) r].first <= maxLen)
                    r += step;
                if (0 <= r && r < (int64_t) segs.size())
                {
                    const double v = std::abs (med[q] - med[(size_t) r]);
                    if (! have || v < mn)      // min (refs)
                        mn = v;
                    have = true;
                }
            }
            if (have && mn > maxJump)
                std::fill (amb.begin() + a, amb.begin() + b, (uint8_t) 1);
        }
    }

    /** align._pileup_unmatch (modifies matched; returns the number of rows unmatched) */
    int64_t pileupUnmatch (std::vector<uint8_t>& matched, const std::vector<int64_t>& jlo,
                           const std::vector<int64_t>& jhi, int64_t M, int64_t E, int64_t minRows)
    {
        int64_t n = 0;
        const size_t N = matched.size();
        for (int side = 0; side < 2; ++side)                 // start, end
        {
            std::vector<size_t> cand;
            std::map<int64_t, int64_t> counts;               // np.unique (jlo[single], return_counts=True)
            int64_t nSingle = 0;
            for (size_t i = 0; i < N; ++i)
                if (matched[i] && (side == 0 ? jhi[i] <= E : jlo[i] >= M - 1 - E))
                {
                    cand.push_back (i);
                    if (jlo[i] == jhi[i])
                    {
                        ++counts[jlo[i]];
                        ++nSingle;
                    }
                }
            if (nSingle < minRows)
                continue;
            bool anyPiled = false;
            size_t firstPiled = 0, lastPiled = 0;
            for (const size_t i : cand)
                if (jlo[i] == jhi[i] && counts[jlo[i]] >= minRows)
                {
                    if (! anyPiled)
                        firstPiled = i;
                    lastPiled = i;
                    anyPiled = true;
                }
            if (! anyPiled)
                continue;
            for (const size_t i : cand)                      // the transition row stays, all rows further out go
                if (side == 0 ? i < lastPiled : i > firstPiled)
                {
                    matched[i] = 0;
                    ++n;
                }
        }
        return n;
    }

    /** align._dead_columns: 1 per reference frame where no reference event plays. */
    std::vector<uint8_t> deadColumns (int64_t M, double hf, double offset, const EventSpans* refEvents)
    {
        std::vector<uint8_t> dead ((size_t) M, refEvents != nullptr ? (uint8_t) 1 : (uint8_t) 0);
        if (refEvents != nullptr)
            for (int64_t j = 0; j < M; ++j)
            {
                const double t = (double) j * hf - offset;
                for (const auto& e : *refEvents)
                    if (t >= e.first - hf && t <= e.second + hf)
                    {
                        dead[(size_t) j] = 0;
                        break;
                    }
            }
        return dead;
    }

    /** align._uncovered_rows: 1 per target frame where the reference has no event at the frame's place. */
    std::vector<uint8_t> uncoveredRows (const std::vector<uint8_t>& matched, const std::vector<uint8_t>& amb,
                                        const std::vector<double>& column, const std::vector<int64_t>& jlo,
                                        const std::vector<int64_t>& jhi, const std::vector<uint8_t>& dead)
    {
        const int64_t N = (int64_t) matched.size(), M = (int64_t) dead.size();
        std::vector<uint8_t> out ((size_t) N, 0);
        std::vector<int64_t> count ((size_t) M + 1, 0);
        for (int64_t j = 0; j < M; ++j)
            count[(size_t) j + 1] = count[(size_t) j] + dead[(size_t) j];
        if (count.back() == 0)
            return out;
        auto anyDead = [&] (int64_t a, int64_t b) {
            a = std::max<int64_t> (a, 0);
            b = std::min<int64_t> (b + 1, M);
            return b > a && count[(size_t) b] > count[(size_t) a];
        };
        int64_t i = 0;
        while (i < N)
        {
            if (matched[(size_t) i])
            {
                const int64_t j = iround (column[(size_t) i]);
                out[(size_t) i] = amb[(size_t) i] ? anyDead (j - 3, j + 3) : anyDead (j, j);
                ++i;
                continue;
            }
            int64_t e = i;
            while (e < N && ! matched[(size_t) e])
                ++e;
            const int64_t before = i > 0 ? jhi[(size_t) i - 1] : 0, after = e < N ? jlo[(size_t) e] : M - 1;
            const bool u = anyDead (std::min (before, after) - 2, std::max (before, after) + 2);
            std::fill (out.begin() + i, out.begin() + e, u ? (uint8_t) 1 : (uint8_t) 0);
            i = e;
        }
        return out;
    }

    /** align._rows_in_holes: 1 per target frame whose place, going by the path beside it, lies in a hole of the reference
        (a run of at least minLen dead frames). The displacement at either edge is the median over the nSide rows next to
        the hole that have a position and are covered so far; one side stands in for a side without any. */
    std::vector<uint8_t> rowsInHoles (const std::vector<uint8_t>& uncovered, const std::vector<double>& column,
                                      const std::vector<double>& path, const std::vector<uint8_t>& dead, double hf,
                                      int64_t minLen, int64_t nSide)
    {
        const int64_t N = (int64_t) path.size();
        std::vector<uint8_t> out ((size_t) N, 0);
        std::vector<size_t> rows;
        for (size_t i = 0; i < (size_t) N; ++i)
            if (std::isfinite (path[i]) && ! uncovered[i])
                rows.push_back (i);
        for (const auto& [u, v] : runs (dead))
        {
            if (v - u < minLen)
                continue;
            std::vector<double> before, after;               // path[before], path[after]
            for (const size_t i : rows)
                if (column[i] < (double) u)
                    before.push_back (path[i]);
                else if (column[i] >= (double) v && (int64_t) after.size() < nSide)
                    after.push_back (path[i]);
            if (before.empty() && after.empty())
                continue;
            const size_t nBefore = std::min (before.size(), (size_t) nSide);
            const double mBefore = dsp::npMedian (before.data() + (before.size() - nBefore), nBefore);      // NaN: none
            const double mAfter = dsp::npMedian (after.data(), after.size());
            const double dB = (before.empty() ? mAfter : mBefore) / hf, dA = (after.empty() ? mBefore : mAfter) / hf;
            const int64_t first = std::max<int64_t> ((int64_t) std::ceil ((double) u - dB), 0);
            const int64_t last = std::min<int64_t> (std::max<int64_t> ((int64_t) std::ceil ((double) v - dA), 0), N);
            for (int64_t i = first; i < last; ++i)
                out[(size_t) i] = 1;
        }
        return out;
    }

    bool fail (std::string* error, const std::string& msg)
    {
        if (error != nullptr)
            *error = msg;
        return false;
    }

    bool consistent (const analysis::Features& f)
    {
        return f.n >= 1 && f.envelope.size() % f.n == 0 && f.onset.size() % f.n == 0 && f.onset.size() / f.n >= 3
               && f.envelope.size() >= f.n && f.energy.size() == f.n && f.voiced.size() == f.n
               && f.semitones.size() == f.n && f.slope.size() == f.n && f.classes.size() == f.n;
    }

    //==========================================================================
    /** align._Match: the path between two takes, read per frame of the target features it was made from (steps 0 to 5).
        Its noise, warnings and debug entries go to AlignDebug. */
    struct Match
    {
        analysis::Features ft, fr;                  // the takes as the costs read them (pair view, smoothed pitch)
        Packed pt, pr;                              // ... in the kernels' form
        bool hasPitch = false;                      // enough voiced pairs for pitch terms in the evidence, relative to ...
        double intervalSt = 0.0;                    // ... this interval (coarse P, semitones)
        double priorDisp = 0.0;                     // displacement of the (re-centred) song-time prior, s
        std::vector<int64_t> pi, pj;                // fine path: target frames, reference frames
        std::vector<uint8_t> matched;               // the frame has a partner
        std::vector<uint8_t> defined;               // ... at a defined position (not on a run row)
        std::vector<uint8_t> uncovered;             // nothing of the reference at the frame's place (ref_events; its ends)
        std::vector<double> column;                 // mean reference frame of the frame's path points, NaN: not matched
        std::vector<double> path;                   // displacement of the path (reference minus target time, s), or NaN
        std::vector<double> kappa;                  // sharpness of the path (align._sharpness)
        std::vector<uint8_t> atEdge;                // the coarse path runs at the edge of its band
    };

    enum class Outcome { ok, noPath, cancelled, badViews };

    /** align._match: steps 0 to 5 for two takes' own features; offset: song time of the target's frame 0 minus that of
        the reference's. noPath: there is no path, 'reason' says why. */
    Outcome match (const analysis::Features& ftOwn, const analysis::Features& frOwn, double offset, const AlignConfig& cfg,
                   const EventSpans* refEvents, Match& m, AlignDebug& dbg, std::vector<std::string>& warn,
                   std::string& reason, const std::atomic<bool>* cancel, const analysis::Features* viewT,
                   const analysis::Features* viewR)
    {
        const double hf = ftOwn.hopS;
        // ------------------------------------------------------------------ 0. pair floor
        auto t0 = Clock::now();
        {
            const analysis::PairFloor floor = analysis::pairFloor (ftOwn, frOwn, cfg.noiseMask);
            if (viewT != nullptr && viewR != nullptr)
            {
                // parity only: the oracle's own views (ViewOverride)
                if (! consistent (*viewT) || ! consistent (*viewR) || viewT->n != ftOwn.n || viewR->n != frOwn.n
                    || ! (viewT->hopS == hf) || ! (viewR->hopS == hf))
                    return Outcome::badViews;
                m.ft = *viewT;
                m.fr = *viewR;
            }
            else if (! analysis::pairView (ftOwn, floor, m.ft) || ! analysis::pairView (frOwn, floor, m.fr))
                return Outcome::badViews;
            smoothPitch (m.ft, cfg);
            smoothPitch (m.fr, cfg);
            const analysis::PairFloorInfo& in = floor.info;
            NoiseInfo& nz = dbg.noise;
            nz.present = true;
            nz.mask = in.mask;
            nz.noiseFramesTgt = in.noiseFramesTgt;
            nz.noiseFramesRef = in.noiseFramesRef;
            nz.noiseDbTgt = in.noiseDbTgt;
            nz.noiseDbRef = in.noiseDbRef;
            nz.rangeDbTgt = in.rangeDbTgt;
            nz.rangeDbRef = in.rangeDbRef;
            nz.pairRangeDb = in.pairRangeDb;
            nz.bandFloorDb = in.bandFloorDb;
        }
        const analysis::Features &ft = m.ft, &fr = m.fr;
        const int64_t N = (int64_t) ft.n, M = (int64_t) fr.n;
        dbg.msPairView = msSince (t0);
        {
            // noise['target_sound_below_floor'] = np.mean (ft.classes[own_snd] == CLS_SILENCE), 0 without own sound
            int64_t nOwn = 0, nBelow = 0;
            for (int64_t k = 0; k < N; ++k)
                if (ftOwn.classes[(size_t) k] != dsp::kClsSilence)
                {
                    ++nOwn;
                    nBelow += ft.classes[(size_t) k] == dsp::kClsSilence ? 1 : 0;
                }
            dbg.noise.targetSoundBelowFloor = nOwn > 0 ? (double) nBelow / (double) nOwn : 0.0;
            if (dbg.noise.targetSoundBelowFloor > 0.25)
                warn.push_back (format ("noise: %.0f %% of the target's sound lies below the noise floor of the pair "
                                        "(reference range %.0f dB, target range %.0f dB) and cannot be matched",
                                        100.0 * dbg.noise.targetSoundBelowFloor, dbg.noise.rangeDbRef,
                                        dbg.noise.rangeDbTgt));
        }
        // An offset this far puts the whole coarse band outside any reference (kMaxDurationS < kMaxOffsetS - band): the
        // Python finds no overlap within the band. Returned here, before the band's int64 arithmetic could overflow
        // (never reached in practice: the reach test of alignTake already returns the prior for an offset this far).
        if (std::abs (offset) > kMaxOffsetS)
        {
            reason = "no overlap within the band";
            return Outcome::noPath;
        }

        // ------------------------------------------------------------------ 1. global lag scan (20 ms)
        const analysis::Features fct = analysis::coarsen (ft), fcr = analysis::coarsen (fr);
        const double hc = fct.hopS;
        const int64_t Nc = (int64_t) fct.n, Mc = (int64_t) fcr.n;
        const Packed pct = pack (fct), pcr = pack (fcr);
        const int64_t B = iround (cfg.coarseBandS / hc);
        const int64_t Be = iround (cfg.bandEdgeS / hc);
        std::vector<int64_t> centre ((size_t) Nc);
        for (int64_t k = 0; k < Nc; ++k)
            centre[(size_t) k] = iround (((double) k * hc + offset) / hc);       // _rint ((arange * hc + offset) / hc)
        t0 = Clock::now();
        std::vector<int64_t> sndC;
        for (int64_t k = 0; k < Nc; ++k)
            if (fct.classes[(size_t) k] != dsp::kClsSilence)
                sndC.push_back (k);
        int64_t lag = 0;
        const int64_t Ls = iround (cfg.lagScanS / hc);
        if ((double) sndC.size() * hc >= cfg.lagScanMinSoundS && Ls > B - Be)
        {
            const CostModel cm { &pct, &pcr, makeWeights (cfg, false), 0.0 };
            dbg.lagScan = lagScan (sndC, centre.data(), Ls, Mc, cm, cfg.lagScanCap, cancel);
            if (isCancelled (cancel))
                return Outcome::cancelled;
            const std::vector<double>& scan = dbg.lagScan;
            std::vector<double> inbandScan (scan.size());
            for (int64_t li = 0; li < 2 * Ls + 1; ++li)
                inbandScan[(size_t) li] = std::llabs (li - Ls) <= B - Be ? scan[(size_t) li]
                                                                        : std::numeric_limits<double>::infinity();
            const size_t kIn = dsp::npArgmin (inbandScan.data(), inbandScan.size());
            const size_t kAll = dsp::npArgmin (scan.data(), scan.size());
            const bool allInband = std::llabs ((int64_t) kAll - Ls) <= B - Be;
            if (! allInband && scan[kAll] < cfg.lagScanRatio * scan[kIn])
            {
                lag = (int64_t) kAll - Ls;
                warn.push_back (format ("re-centred: rigid lag scan found the target %+.2f s from its song-time position "
                                        "(mean cost %.2f there, %.2f at best inside the +-%.1f s band); band and prior "
                                        "moved there", (double) lag * hc, scan[kAll], scan[kIn], cfg.coarseBandS));
            }
        }
        dbg.msLagScan = msSince (t0);
        for (auto& c : centre)
            c += lag;
        m.priorDisp = offset + (double) lag * hc;            // displacement of the (re-centred) prior, s
        dbg.recentreLagS = (double) lag * hc;

        // ------------------------------------------------------------------ 2. coarse banded DTW (20 ms)
        std::vector<int64_t> loC ((size_t) Nc), hiC ((size_t) Nc);
        int64_t ci0 = -1, ci1 = -1;
        for (int64_t k = 0; k < Nc; ++k)
        {
            loC[(size_t) k] = centre[(size_t) k] - B;
            hiC[(size_t) k] = loC[(size_t) k] + 2 * B;
            if (hiC[(size_t) k] >= 0 && loC[(size_t) k] <= Mc - 1)
            {
                if (ci0 < 0)
                    ci0 = k;
                ci1 = k;
            }
        }
        if (ci0 < 0)
        {
            reason = "no overlap within the band";
            return Outcome::noPath;
        }
        const int64_t gminC = std::max<int64_t> (1, iround (cfg.gapMinS / hc));
        const PitchOffset nearP = nearInterval (fct.semitones, fcr.semitones, centre, iround (cfg.nearLagS / hc),
                                                cfg.minPitchPairs);
        const bool usesNear = nearP.pairs >= cfg.minPitchPairs && nearP.share >= cfg.nearMinShare;
        dbg.nearIntervalCents = nearP.cents;
        dbg.nearShare = nearP.share;
        dbg.coarsePitch = usesNear;
        t0 = Clock::now();
        {
            const CostModel cm { &pct, &pcr, makeWeights (cfg, usesNear), usesNear ? nearP.cents / 100.0 : 0.0 };
            const std::vector<int8_t> gT = gapFlags (fct.classes, gminC), gR = gapFlags (fcr.classes, gminC);
            dbg.coarseCost = dtwBand (loC.data(), hiC.data(), ci0, ci1, Mc, cm, cfg.wDiag, cfg.wSide, cfg.penVoiced,
                                      cfg.penOther, cfg.penSilence, cfg.skipCost, centre.data(), cfg.priorCostPerS * hc,
                                      gT.data(), gR.data(), cfg.gapCost, dbg.coarseI, dbg.coarseJ, cancel);
        }
        dbg.msCoarseDtw = msSince (t0);
        if (isCancelled (cancel))
            return Outcome::cancelled;
        if (dbg.coarseI.empty())
        {
            reason = "coarse DTW found no path";
            return Outcome::noPath;
        }
        const std::vector<int64_t>& cpi = dbg.coarseI;
        const std::vector<int64_t>& cpj = dbg.coarseJ;
        // band-edge test: path points near the band edge (where the band is not clipped by the reference's ends)
        std::vector<uint8_t> nearEdge (cpi.size()), edgeRowC ((size_t) Nc, 0);
        for (size_t q = 0; q < cpi.size(); ++q)
        {
            nearEdge[q] = std::llabs (cpj[q] - centre[(size_t) cpi[q]]) >= B - Be && cpj[q] > 0 && cpj[q] < Mc - 1;
            if (nearEdge[q])
            {
                edgeRowC[(size_t) cpi[q]] = 1;
                ++dbg.coarseEdgePoints;
            }
        }

        // ------------------------------------------------------------------ 3. pitch offset (coarse)
        PitchOffset P;
        {
            std::vector<double> d;
            for (size_t q = 0; q < cpi.size(); ++q)
            {
                const double a = fct.semitones[(size_t) cpi[q]], b = fcr.semitones[(size_t) cpj[q]];
                if (! nearEdge[q] && std::isfinite (a) && std::isfinite (b))
                    d.push_back (a - b);
            }
            P = pitchOffset (d, cfg.minPitchPairs);
        }
        m.hasPitch = P.pairs >= cfg.minPitchPairs;
        m.intervalSt = P.cents / 100.0;
        const bool usePitch = m.hasPitch && P.share >= cfg.pitchModeMinShare;
        const double poff = usePitch ? P.cents / 100.0 : 0.0;
        dbg.pitchOffsetCoarseCents = P.cents;
        dbg.pitchPairs = P.pairs;
        dbg.pitchModeShare = P.share;
        dbg.usePitch = usePitch;

        // ------------------------------------------------------------------ 4. fine banded DTW (10 ms)
        const int64_t Bf = iround (cfg.fineBandS / hf);
        std::vector<int64_t> jmin ((size_t) N, std::numeric_limits<int64_t>::max()), jmax ((size_t) N, -1);
        for (size_t q = 0; q < cpi.size(); ++q)
            for (int64_t di = -1; di <= 1; ++di)
            {
                const int64_t i = 2 * cpi[q] + di;
                if (0 <= i && i < N)
                {
                    jmin[(size_t) i] = std::min (jmin[(size_t) i], 2 * cpj[q] - 1);
                    jmax[(size_t) i] = std::max (jmax[(size_t) i], 2 * cpj[q] + 1);
                }
            }
        int64_t fi0 = -1, fi1 = -1;
        for (int64_t i = 0; i < N; ++i)
            if (jmax[(size_t) i] >= 0)
            {
                if (fi0 < 0)
                    fi0 = i;
                fi1 = i;
            }
        std::vector<int64_t> loF ((size_t) N, 0), hiF ((size_t) N, 0);
        {
            // both edges non-decreasing: np.minimum.accumulate from the end, np.maximum.accumulate from the start
            int64_t run = std::numeric_limits<int64_t>::max();
            for (int64_t i = fi1; i >= fi0; --i)
            {
                run = std::min (run, jmax[(size_t) i] >= 0 ? jmin[(size_t) i] - Bf : 0);
                loF[(size_t) i] = run;
            }
            run = std::numeric_limits<int64_t>::min();
            for (int64_t i = fi0; i <= fi1; ++i)
            {
                run = std::max (run, jmax[(size_t) i] >= 0 ? jmax[(size_t) i] + Bf : 0);
                hiF[(size_t) i] = run;
            }
        }
        for (int64_t i = 0; i < N; ++i)
        {
            loF[(size_t) i] = std::clamp<int64_t> (loF[(size_t) i], 0, M - 1);
            hiF[(size_t) i] = std::clamp<int64_t> (hiF[(size_t) i], 0, M - 1);
            if (i >= fi0 && i <= fi1)
                dbg.bandWidthFine = std::max (dbg.bandWidthFine, hiF[(size_t) i] - loF[(size_t) i] + 1);
        }
        m.pt = pack (ft);
        m.pr = pack (fr);
        const int64_t gminF = std::max<int64_t> (1, iround (cfg.gapMinS / hf));
        t0 = Clock::now();
        {
            const CostModel cm { &m.pt, &m.pr, makeWeights (cfg, usePitch), poff };
            const std::vector<int8_t> gT = gapFlags (ft.classes, gminF), gR = gapFlags (fr.classes, gminF);
            const std::vector<int64_t> zeros ((size_t) N, 0);
            dbg.fineCost = dtwBand (loF.data(), hiF.data(), fi0, fi1, M, cm, cfg.wDiag, cfg.wSide, cfg.penVoiced,
                                    cfg.penOther, cfg.penSilence, cfg.skipCost, zeros.data(), 0.0, gT.data(), gR.data(),
                                    cfg.gapCost, m.pi, m.pj, cancel);
        }
        dbg.msFineDtw = msSince (t0);
        if (isCancelled (cancel))
            return Outcome::cancelled;
        if (m.pi.empty())
        {
            reason = "fine DTW found no path";
            return Outcome::noPath;
        }

        // ------------------------------------------------------------------ 5. path -> per target frame, sub-frame
        std::vector<double> jsum ((size_t) N, 0.0), jcnt ((size_t) N, 0.0);
        std::vector<int64_t> jlo ((size_t) N, M), jhi ((size_t) N, -1);
        for (size_t q = 0; q < m.pi.size(); ++q)
        {
            const size_t i = (size_t) m.pi[q];
            jsum[i] += (double) m.pj[q];                  // np.add.at, in path order
            jcnt[i] += 1.0;
            jlo[i] = std::min (jlo[i], m.pj[q]);
            jhi[i] = std::max (jhi[i], m.pj[q]);
        }
        m.matched.resize ((size_t) N);
        for (size_t i = 0; i < (size_t) N; ++i)
            m.matched[i] = jcnt[i] > 0.0;
        dbg.pileupRows = pileupUnmatch (m.matched, jlo, jhi, M, iround (cfg.edgeS / hf), cfg.pileupMinRows);
        // rows on a long horizontal run (one target frame held over many reference frames) or a long vertical run (many
        // target frames on one reference frame) have no defined position: matched, but without displacement
        std::vector<uint8_t> amb = runRows (m.matched, jlo, jhi, std::max<int64_t> (1, iround (cfg.maxRunS / hf)));
        m.column.assign ((size_t) N, kNaN);
        {
            std::vector<double> disp ((size_t) N);
            for (size_t i = 0; i < (size_t) N; ++i)
            {
                if (m.matched[i])
                    m.column[i] = jsum[i] / jcnt[i];
                disp[i] = m.column[i] - (double) i;
            }
            islandRows (amb, m.matched, disp, std::max<int64_t> (1, iround (cfg.islandMaxS / hf)), cfg.islandJumpS / hf);
        }
        m.defined.resize ((size_t) N);
        std::vector<int64_t> rows, cols;
        for (size_t i = 0; i < (size_t) N; ++i)
        {
            dbg.runRows += amb[i];
            m.defined[i] = m.matched[i] && ! amb[i];
            if (m.defined[i])
            {
                rows.push_back ((int64_t) i);
                cols.push_back (iround (m.column[i]));
            }
        }
        const std::vector<double> delta = subframe (rows, cols, cfg.subframeHalfFrames,
                                                    CostModel { &m.pt, &m.pr, makeWeights (cfg, usePitch, false, false), poff });
        m.path.assign ((size_t) N, kNaN);
        for (size_t q = 0; q < rows.size(); ++q)
        {
            const size_t i = (size_t) rows[q];
            m.path[i] = (m.column[i] + delta[q]) * hf - (double) i * hf;
        }
        m.kappa = sharpness (rows, cols, CostModel { &m.pt, &m.pr, makeWeights (cfg, usePitch, true, false), poff });
        const std::vector<uint8_t> dead = deadColumns (M, hf, offset, refEvents);
        m.uncovered = uncoveredRows (m.matched, amb, m.column, jlo, jhi, dead);
        m.atEdge.resize ((size_t) N);
        for (int64_t i = 0; i < N; ++i)
        {
            const double place = (double) i + m.priorDisp / hf;              // song-time place on the reference, frames
            if (! m.matched[(size_t) i] && (place < 0.0 || place > (double) M - 1.0))
                m.uncovered[(size_t) i] = 1;
            m.atEdge[(size_t) i] = edgeRowC[(size_t) std::clamp<int64_t> ((i + 1) / 2, 0, Nc - 1)];     // round (i / 2)
        }
        const std::vector<uint8_t> inHoles = rowsInHoles (m.uncovered, m.column, m.path, dead, hf, gminF,
                                                          std::max<int64_t> (1, iround (cfg.neighbourShiftS / hf)));
        for (size_t i = 0; i < (size_t) N; ++i)
            m.uncovered[i] |= inHoles[i];
        return Outcome::ok;
    }

    //==========================================================================
    /** align._correlation: Pearson correlation of two series of 'rows' rows of 3 (np.mean / np.sum over all values); 0
        for fewer than 8 rows and where one of them is constant. */
    double correlation (std::vector<double>& x, std::vector<double>& y, size_t rows)
    {
        if (rows < 8)
            return 0.0;
        const size_t n = x.size();
        const double mx = dsp::npMean (x.data(), n), my = dsp::npMean (y.data(), n);
        std::vector<double> xy (n);
        for (size_t k = 0; k < n; ++k)
        {
            const double a = x[k] - mx, b = y[k] - my;
            xy[k] = a * b;
            x[k] = a * a;
            y[k] = b * b;
        }
        const double d = std::sqrt (dsp::npSum (x.data(), n) * dsp::npSum (y.data(), n));
        return d > 1e-9 ? dsp::npSum (xy.data(), n) / d : 0.0;
    }

    /** align._phrase_evidence: what the path of frames a .. b - 1 says for the phrase (step 6), before the band-edge and
        displacement tests. */
    PhraseInfo phraseEvidence (const Match& m, int64_t a, int64_t b, const AlignConfig& cfg)
    {
        const double hf = m.ft.hopS;
        const int64_t M = (int64_t) m.fr.n;
        std::vector<int64_t> snd;                            // matched sound of the frames that the reference covers
        std::vector<double> disp;                            // ... the displacement of those with a defined position
        int64_t nCover = 0, nMatched = 0, nEdge = 0;
        for (int64_t i = a; i < b; ++i)
        {
            const size_t k = (size_t) i;
            if (m.uncovered[k])
                continue;
            ++nCover;
            if (! m.matched[k])
                continue;
            ++nMatched;
            if (m.ft.classes[k] == dsp::kClsSilence)
                continue;
            snd.push_back (i);
            nEdge += m.atEdge[k];
            if (m.defined[k])
                disp.push_back (m.path[k]);
        }
        PhraseInfo out;
        out.a = a;
        out.b = b;
        out.matched = nCover > 0 ? (double) nMatched / (double) nCover : 0.0;
        out.uncovered = 1.0 - (double) nCover / (double) (b - a);
        if (! snd.empty())
            out.edgeShare = (double) nEdge / (double) snd.size();
        out.soundS = (double) disp.size() * hf;
        if (! disp.empty())
            out.disp = dsp::npMedianInPlace (disp.data(), disp.size());
        if (out.matched < 0.5 || snd.empty())
            return out;
        std::vector<int64_t> cols (snd.size());
        for (size_t q = 0; q < snd.size(); ++q)
            cols[q] = std::clamp<int64_t> (iround (m.column[(size_t) snd[q]]), 0, M - 1);
        auto pick = [] (const std::vector<int64_t>& v, int64_t atMost) {     // v[::max (1, len (v) // atMost)]
            const size_t step = (size_t) std::max<int64_t> (1, (int64_t) v.size() / atMost);
            std::vector<int64_t> p;
            for (size_t q = 0; q < v.size(); q += step)
                p.push_back (v[q]);
            return p;
        };
        const std::vector<int64_t> rowsC = pick (snd, cfg.confRows), colsC = pick (cols, cfg.confRows);
        const std::vector<int64_t> rowsM = pick (snd, cfg.confMovedRows), colsM = pick (cols, cfg.confMovedRows);
        const int64_t movedLo = iround (cfg.confMovedLoS / hf), movedHi = iround (cfg.confMovedHiS / hf);
        const double soundS = (double) snd.size() * hf;
        struct Part
        {
            double e, contrast, ratio;
        };
        // (evidence, contrast, ratio) of the path with / without the pitch terms
        auto compare = [&] (bool pitch) {
            const CostModel cm { &m.pt, &m.pr, makeWeights (cfg, pitch), m.intervalSt };
            const RowSums s = rowSums (rowsC, colsC, iround (cfg.confHalfS / hf), cfg.confStep, cfg.confMinFrames, cm);
            const double range = s.q50 - s.q05;
            const double contrast = range > 1e-6 ? pyMin (pyMax ((s.path - s.q05) / range, -0.4), 1.0) : 1.0;
            const double ratio = movedRatio (rowsM, colsM, movedLo, movedHi, cm);
            return Part { cfg.confRatio * std::sqrt (pyMin (soundS, 3.0)) * (1.0 - ratio) - cfg.confContrast * contrast,
                          contrast, ratio };
        };
        Part part = compare (false);
        if (m.hasPitch)                                      // a pitch that agrees helps, one that does not proves nothing
        {
            const Part withPitch = compare (true);
            if (withPitch.e > part.e)
                part = withPitch;
            std::vector<int64_t> heard (cols);               // the line's frames in the reference
            std::sort (heard.begin(), heard.end());
            heard.erase (std::unique (heard.begin(), heard.end()), heard.end());
            heard.erase (std::remove_if (heard.begin(), heard.end(),
                                         [&] (int64_t j) { return m.fr.classes[(size_t) j] == dsp::kClsSilence; }),
                         heard.end());
            const double change = pyMax (alike (m.pt, snd, movedLo, movedHi), alike (m.pr, heard, movedLo, movedHi));
            std::vector<double> steps;
            for (size_t q = 0; q < snd.size(); ++q)
            {
                const double d = m.ft.semitones[(size_t) snd[q]] - m.fr.semitones[(size_t) cols[q]];
                if (std::isfinite (d))
                    steps.push_back (d);
            }
            const double oneSound = cfg.confOneSoundLo, words = cfg.confOneSoundHi;
            if (change < words && ! steps.empty())
            {
                const auto fit = melodyFit (snd, cols, movedLo, movedHi, m.ft.semitones, m.fr.semitones,
                                            dsp::npMedianInPlace (steps.data(), steps.size()), cfg.pitchCapSt,
                                            cfg.minPitchPairs);
                out.melody = pyMin ((words - change) / (words - oneSound), 1.0) * pyMin (soundS, 3.0) / 3.0
                             * pyMin (pyMax (fit.second - cfg.confMelodyOwn * fit.first, 0.0) / cfg.confMelodySt, 1.0);
            }
        }
        std::vector<uint8_t> unheard (m.uncovered);
        for (size_t k = 0; k < unheard.size(); ++k)
            if (m.ft.classes[k] == dsp::kClsSilence)
                unheard[k] = 1;
        const size_t lo = (size_t) (std::lower_bound (m.pi.begin(), m.pi.end(), a) - m.pi.begin());
        const size_t hi = (size_t) (std::lower_bound (m.pi.begin(), m.pi.end(), b) - m.pi.begin());
        const double runShare = longRunShare (m.pi, m.pj, lo, hi, unheard, cfg.confRunMin);
        double onsets;
        {
            const size_t w = m.ft.onset.size() / m.ft.n;
            std::vector<double> x, y;
            for (size_t q = 0; q < snd.size(); ++q)
            {
                const auto rt = m.ft.onset.begin() + snd[q] * (int64_t) w, rr = m.fr.onset.begin() + cols[q] * (int64_t) w;
                x.insert (x.end(), rt, rt + (int64_t) w);
                y.insert (y.end(), rr, rr + (int64_t) w);
            }
            onsets = correlation (x, y, snd.size());
        }
        const double e = part.e
                         + (cfg.confBias + cfg.confSound * std::log (pyMin (pyMax (soundS, 0.05), 2.0))
                            - cfg.confRuns * runShare + cfg.confOnset * onsets + cfg.confMelody * out.melody);
        out.conf = pyMin (pyMax (cfg.confMid + e / cfg.confScale, 0.0), 1.0);
        out.evidence = e;
        out.ratio = part.ratio;
        out.contrast = part.contrast;
        out.runShare = runShare;
        out.onsetCorr = onsets;
        return out;
    }

    //==========================================================================
    /** align._align_take: align () for one take. mapClasses: the frame classes the time map is made with (null: the
        take's own). The arguments are checked (align below); false with a message when cancelled, for views that do not
        fit and for what timemap.fit_map raises on; out is cleared then. */
    bool alignTake (const Take& ref, const Take& tgt, double offset, Method method, double slopeLo, double slopeHi,
                    const AlignConfig& cfg, bool protect, const EventSpans* refEvents,
                    const std::vector<int8_t>* mapClasses, AlignResult& out, std::string* error,
                    const std::atomic<bool>* cancel, const analysis::Features* viewT, const analysis::Features* viewR)
    {
        const auto tStart = Clock::now();
        out = AlignResult();
        auto failed = [&] (const char* msg) {
            out = AlignResult();
            return fail (error, msg);
        };
        const char* const kCancelled = "align: cancelled";
        // each take on its own (features.compute): the silent-take tests, the phrases and the kinds of cells of the time
        // map; the costs read the pair views of step 0
        const analysis::Features& ftOwn = *tgt.features;
        const analysis::Features& frOwn = *ref.features;
        const double hf = ftOwn.hopS;
        const int64_t R = gridRatio (hf);
        AlignDebug& dbg = out.debug;
        std::vector<std::string> warn;
        for (const analysis::Features* f : { &ftOwn, &frOwn })
        {
            int64_t bad = 0;
            for (double v : f->envelope) bad += std::isfinite (v) ? 0 : 1;
            for (double v : f->onset) bad += std::isfinite (v) ? 0 : 1;
            for (double v : f->energy) bad += std::isfinite (v) ? 0 : 1;
            if (bad)
                warn.push_back (format ("non-finite features: %lld values in the %s features read as 0", (long long) bad,
                                        f == &ftOwn ? "target" : "reference"));
        }
        const int64_t nGrid = gridPoints (tgt);
        const int64_t N = (int64_t) ftOwn.n, M = (int64_t) frOwn.n;
        out.step = kMapStepS;

        auto prior = [&] (double off, const std::string& reason) {
            // align._prior_alignment: debug['reference_silent'] / ['target_silent'] from the reason; debug['noise'] is
            // whatever step 0 measured (none before it)
            out.tau.resize ((size_t) nGrid);
            for (int64_t g = 0; g < nGrid; ++g)
                out.tau[(size_t) g] = (double) g * kMapStepS + off;
            out.confidence.assign ((size_t) nGrid, 0.0);
            out.octaveOffsetCents = 0.0;
            dbg.reason = reason;
            dbg.phrases.clear();
            dbg.pitchOffsetCents = 0.0;
            dbg.referenceSilent = reason == kReasonReferenceSilent || reason == kReasonReferenceSilentHere;
            dbg.targetSilent = reason == kReasonTargetSilent;
            dbg.warnings = warn;
            dbg.warnings.push_back (reason);
            dbg.msTotal = msSince (tStart);
            return true;
        };

        int64_t sndFirst = -1, sndLast = -1;                 // snd_t[0], snd_t[-1]
        for (int64_t k = 0; k < N; ++k)
            if (ftOwn.classes[(size_t) k] != dsp::kClsSilence)
            {
                if (sndFirst < 0)
                    sndFirst = k;
                sndLast = k;
            }
        if (sndFirst < 0)
            return prior (offset, kReasonTargetSilent);
        if (std::all_of (frOwn.classes.begin(), frOwn.classes.end(), [] (int8_t c) { return c == dsp::kClsSilence; }))
            return prior (offset, kReasonReferenceSilent);
        // reference sound within reach of the target's sound (band and lag scan around the song-time position)? The
        // bounds are kept in double: for any finite offset the comparison with the frame indices is exact (an offset far
        // beyond the takes puts every reference frame outside, as in the Python)
        {
            const double reach = std::floor ((std::max (cfg.lagScanS, 0.0) + cfg.coarseBandS) / hf + 0.5);
            const double jLo = std::floor (((double) sndFirst * hf + offset) / hf + 0.5) - reach;
            const double jHi = std::floor (((double) sndLast * hf + offset) / hf + 0.5) + reach;
            bool any = false;
            for (int64_t k = 0; k < M && ! any; ++k)
                any = frOwn.classes[(size_t) k] != dsp::kClsSilence && (double) k >= jLo && (double) k <= jHi;
            if (! any)
                return prior (offset, kReasonReferenceSilentHere);
        }

        Match m;                                             // steps 0 to 5
        {
            std::string reason;
            switch (match (ftOwn, frOwn, offset, cfg, refEvents, m, dbg, warn, reason, cancel, viewT, viewR))
            {
                case Outcome::ok: break;
                case Outcome::noPath: return prior (offset, reason);
                case Outcome::cancelled: return failed (kCancelled);
                case Outcome::badViews: return failed ("align: the pair views could not be made or do not fit the takes");
            }
        }
        const analysis::Features& ft = m.ft;
        dbg.priorDispS = m.priorDisp;

        // ------------------------------------------------------------------ 6. phrase confidence
        auto t0 = Clock::now();
        std::vector<PhraseInfo>& ph = dbg.phrases;
        for (const auto& p : phrases (ftOwn.classes, hf, cfg.phraseMergeGapS, cfg.phraseMinS))       // = plan's phrases
        {
            if (isCancelled (cancel))
                return failed (kCancelled);
            ph.push_back (phraseEvidence (m, p.first, p.second, cfg));
        }
        // band edge: the true match may lie outside the band
        int64_t nEdge = 0;
        for (auto& p : ph)
            if (std::isfinite (p.edgeShare) && p.edgeShare > cfg.bandEdgeMaxShare && p.conf > 0.0)
            {
                p.conf = 0.0;
                ++nEdge;
            }
        if (nEdge)
            warn.push_back (format ("band edge: %lld phrase(s) matched at the edge of the +-%.1f s band (the match may "
                                    "lie outside it); their confidence was set to 0", (long long) nEdge, cfg.coarseBandS));
        // displacement test: deviation from the displacement of the nearest phrases trusted so far (at their facing edge)
        // or from the prior, whichever is nearer; the allowance grows with the phrase's sound
        std::vector<uint8_t> clear ((size_t) N);
        for (size_t i = 0; i < (size_t) N; ++i)
            clear[i] = m.defined[i] && ! m.uncovered[i]
                       && (ft.classes[i] == dsp::kClsVoiced || ft.classes[i] == dsp::kClsConsonant);
        const int64_t nsh = std::max<int64_t> (1, iround (cfg.neighbourShiftS / hf));
        // edge_disp (q, side): (time, median displacement) over the neighbour_shift_s of q's matched voiced / consonant
        // frames at its end (side < 0) or start (side > 0); false if q has none
        struct Edge
        {
            double t = 0.0, d = 0.0;
        };
        auto edgeDisp = [&] (const PhraseInfo& q, int side, Edge& e) {
            std::vector<double> v;
            int64_t at = -1;
            for (int64_t s = 0; s < q.b - q.a && (int64_t) v.size() < nsh; ++s)
            {
                const int64_t i = side < 0 ? q.b - 1 - s : q.a + s;
                if (! clear[(size_t) i])
                    continue;
                if (v.empty())
                    at = i;
                v.push_back (m.path[(size_t) i]);
            }
            if (v.empty())
                return false;
            e.t = (double) at * hf;
            e.d = dsp::npMedianInPlace (v.data(), v.size());
            return true;
        };
        std::vector<size_t> support;                         // trusted before this test
        for (size_t q = 0; q < ph.size(); ++q)
            if (ph[q].conf >= cfg.trustedConf && std::isfinite (ph[q].disp))
                support.push_back (q);
        for (auto& p : ph)
        {
            if (p.conf <= 0.0 || ! std::isfinite (p.disp))
                continue;
            const double tc = 0.5 * (double) (p.a + p.b - 1) * hf;
            const PhraseInfo *before = nullptr, *after = nullptr;
            for (const size_t qi : support)
            {
                const PhraseInfo& q = ph[qi];
                if (q.b <= p.a && tc - (double) (q.b - 1) * hf <= cfg.dispWindowS)
                    before = &q;                             // before[-1]
                if (after == nullptr && q.a >= p.b && (double) q.a * hf - tc <= cfg.dispWindowS)
                    after = &q;                              // after[0]
            }
            Edge pts[2];
            int n = 0;
            if (before != nullptr && edgeDisp (*before, -1, pts[n]))
                ++n;
            if (after != nullptr && edgeDisp (*after, 1, pts[n]))
                ++n;
            double eP = m.priorDisp;
            if (n == 2)
                eP = pts[1].t > pts[0].t ? pts[0].d + (pts[1].d - pts[0].d) * (tc - pts[0].t) / (pts[1].t - pts[0].t)
                                         : 0.5 * (pts[0].d + pts[1].d);
            else if (n == 1)
                eP = pts[0].d;
            p.dispExpected = eP;
            const double deviation = pyMin (std::abs (p.disp - eP), std::abs (p.disp - m.priorDisp));
            p.evidence -= cfg.confShift * deviation / std::sqrt (pyMax (p.soundS, 0.3));
            p.conf = pyMin (pyMax (cfg.confMid + p.evidence / cfg.confScale, 0.0), 1.0);
        }

        // pitch offset reported: from the fine path in trusted phrases; else in phrases with confidence >= 0.3; else 0 (an
        // untrusted path says nothing about the transposition). K = the whole octaves in it.
        double Pcents = 0.0;
        std::string pSrc = "none (no phrase with confidence >= 0.3 and enough voiced pairs)";
        {
            const double thrs[2] = { cfg.trustedConf, 0.3 };
            const char* labels[2] = { "fine path, trusted phrases", "fine path, phrases with conf >= 0.3" };
            for (int s = 0; s < 2; ++s)
            {
                std::vector<uint8_t> sel ((size_t) N, 0);
                for (const auto& p : ph)
                    if (p.conf >= thrs[s])
                        for (int64_t i = p.a; i < p.b; ++i)
                            sel[(size_t) i] = m.uncovered[(size_t) i] ? 0 : 1;
                std::vector<double> d;
                for (size_t q = 0; q < m.pi.size(); ++q)
                {
                    const double a = ft.semitones[(size_t) m.pi[q]], b = m.fr.semitones[(size_t) m.pj[q]];
                    if (sel[(size_t) m.pi[q]] && std::isfinite (a) && std::isfinite (b))
                        d.push_back (a - b);
                }
                const PitchOffset P = pitchOffset (d, cfg.minPitchPairs);
                if (P.pairs < cfg.minPitchPairs)
                    continue;
                // DEVIATION (Python finding, docs/port_align.md section 4): when every pair of the selection is more
                // than about 36.5 st apart, _pitch_offset's density grid stays empty, the median of no differences is
                // NaN, and the Python raises at math.floor (NaN) below. Here a NaN estimate counts as no estimate, like
                // too few pairs: the next selection is tried, and P = K = 0 if none gives one. Identical to the Python
                // wherever the Python returns.
                if (! std::isfinite (P.cents))
                {
                    pSrc = "none (no pitch difference within the +-36 st search range)";
                    continue;
                }
                Pcents = P.cents;
                pSrc = labels[s];
                break;
            }
        }
        // P is finite here and within +-3675 cents (median of differences within 0.75 st of a grid point in [-36, 36] st),
        // so floor in double is math.floor's integer, without a cast
        double K = 1200.0 * std::floor ((std::abs (Pcents) + 1200.0 - kOctaveFromC) / 1200.0);
        K = Pcents >= 0.0 ? K : 0.0 - K;

        // rigid shift of the phrases that do not follow their own path
        std::vector<const PhraseInfo*> trusted;
        double globalShift = m.priorDisp;
        {
            std::vector<double> v;
            for (const auto& p : ph)
                if (p.conf >= cfg.trustedConf)
                {
                    trusted.push_back (&p);
                    for (int64_t i = p.a; i < p.b; ++i)
                        if (std::isfinite (m.path[(size_t) i]) && ! m.uncovered[(size_t) i])
                            v.push_back (m.path[(size_t) i]);
                }
            if (! v.empty())
                globalShift = dsp::npMedianInPlace (v.data(), v.size());
        }
        auto neighbourShift = [&] (double tc) {
            // rigid shift for target time tc interpolated from the nearest trusted phrases
            const PhraseInfo *before = nullptr, *after = nullptr;
            for (const PhraseInfo* p : trusted)
            {
                if ((double) (p->b - 1) * hf <= tc)
                    before = p;
                if (after == nullptr && (double) p->a * hf >= tc)
                    after = p;
            }
            Edge vals[2];
            int n = 0;
            if (before != nullptr && edgeDisp (*before, -1, vals[n]))
                ++n;
            if (after != nullptr && edgeDisp (*after, 1, vals[n]))
                ++n;
            if (n == 0)
                return globalShift;
            if (n == 1)
                return vals[0].d;
            if (vals[1].t <= vals[0].t)
                return 0.5 * (vals[0].d + vals[1].d);
            return vals[0].d + (vals[1].d - vals[0].d) * (tc - vals[0].t) / (vals[1].t - vals[0].t);
        };

        // how far a phrase the match is not sure of may lie from the line of its neighbours: rows = its evidence, at[] = the
        // reference frame on the line at each of them. The mean cost without the pitch terms (its own intervals would draw a
        // harmony on one vowel anywhere), on the line at the best of a few small shifts
        auto strayLimit = [&] (const std::vector<int64_t>& rows, const std::vector<double>& at) {
            const CostModel cm { &m.pt, &m.pr, makeWeights (cfg, false), m.intervalSt };
            const int64_t M_ = (int64_t) m.fr.n;
            double there = 0.0, own = 0.0;
            bool found = false;
            for (int64_t shift = -6; shift <= 6; shift += 2)
            {
                double onLine = 0.0, onPath = 0.0;
                int64_t n = 0;
                for (size_t q = 0; q < rows.size(); ++q)
                {
                    const double j = std::floor (at[q] + (double) shift + 0.5);
                    if (! (j >= 0.0 && j < (double) M_))
                        continue;
                    onLine += cm.cost (rows[q], (int64_t) j);
                    onPath += cm.cost (rows[q], std::clamp<int64_t> (iround (m.column[(size_t) rows[q]]), 0, M_ - 1));
                    ++n;
                }
                if (n >= 5 && (! found || onLine / (double) n < there))
                {
                    found = true;
                    there = onLine / (double) n;
                    own = onPath / (double) n;
                }
            }
            return found && own > (1.0 - cfg.strayGain) * there ? cfg.strayS : cfg.strayMaxS;
        };

        // evidence rows of the map: a defined position, not silence (the path is free inside silence)
        std::vector<uint8_t> evid ((size_t) N);
        for (size_t i = 0; i < (size_t) N; ++i)
            evid[i] = std::isfinite (m.path[i]) && ft.classes[i] != dsp::kClsSilence && ! m.uncovered[i];
        for (auto& p : ph)
        {
            // no blend here: a phrase above rigid_conf keeps its own path in tau; how much of it is applied is the plan's
            // weight W (c) alone (plan.py: W = 0 at or below PlanConfig.conf_lo = rigid_conf)
            p.rigidMove = p.conf <= cfg.rigidConf
                          || std::none_of (evid.begin() + p.a, evid.begin() + p.b, [] (uint8_t e) { return e != 0; });
            if (! p.rigidMove && p.conf <= cfg.strayConf)
            {
                const double d0 = neighbourShift ((double) p.a * hf), d1 = neighbourShift ((double) (p.b - 1) * hf);
                const double per = p.b - p.a > 1 ? (d1 - d0) / (double) (p.b - 1 - p.a) : 0.0;
                std::vector<int64_t> rows;
                std::vector<double> at, off;                 // the frame on the line, the distance from it (s)
                for (int64_t i = p.a; i < p.b; ++i)
                    if (evid[(size_t) i])
                    {
                        const double line = d0 + per * (double) (i - p.a);
                        rows.push_back (i);
                        at.push_back ((double) i + line / hf);
                        off.push_back (std::abs (m.path[(size_t) i] - line));
                    }
                const double limit = strayLimit (rows, at);
                const auto far = std::count_if (off.begin(), off.end(), [&] (double d) { return d > limit; });
                p.rigidMove = 2 * (int64_t) far > (int64_t) rows.size();
                if (! p.rigidMove)
                    for (size_t q = 0; q < rows.size(); ++q)
                        if (off[q] > limit)
                            evid[(size_t) rows[q]] = 0;
            }
            p.shiftNb = p.rigidMove ? neighbourShift (0.5 * (double) (p.a + p.b - 1) * hf) : 0.0;
        }
        dbg.msConfidence = msSince (t0);

        // ------------------------------------------------------------------ 7. dense map
        if (isCancelled (cancel))
            return failed (kCancelled);
        t0 = Clock::now();
        std::vector<double> tau;
        std::vector<uint8_t> rigid ((size_t) std::max<int64_t> (nGrid - 1, 0), 0);
        bool haveMap;
        if (method == Method::elastic)
        {
            if (! (slopeLo < 1.0 && 1.0 < slopeHi))
                return failed ("align: the slope limits must lie on either side of 1");
            if (fitMapHop (hf) == 0)
                return failed ("align: feature hop must be an even multiple of MAP_STEP_S");
            MapStats st;
            haveMap = fitMap (mapClasses == nullptr ? ftOwn.classes : *mapClasses, hf, m.path, evid, m.kappa, ph, nGrid,
                              slopeLo, slopeHi, cfg, protect, tau, rigid, st, cancel);
            if (isCancelled (cancel))
                return failed (kCancelled);
            dbg.mapIterations = st.iterations;
            dbg.releasedRuns = st.releasedRuns;
            dbg.consonantRuns = st.consonantRuns;
        }
        else
        {
            haveMap = mapSoens (phraseDisplacement (m.path, evid, ph), ph, nGrid, hf, cfg, tau, dbg.guardFixes);
        }
        dbg.msMap = msSince (t0);
        if (! haveMap)       // no usable phrase
        {
            prior (globalShift, "no matched phrase");
            dbg.pitchOffsetCents = Pcents;
            return true;
        }

        // ------------------------------------------------------------------ confidence on the grid
        std::vector<double> conf ((size_t) nGrid, 0.0);
        {
            std::vector<double> ptsT, ptsC;
            for (const auto& p : ph)
            {
                ptsT.push_back ((double) p.a * hf - 0.5 * hf);
                ptsT.push_back ((double) (p.b - 1) * hf + 0.5 * hf);
                ptsC.push_back (p.conf);
                ptsC.push_back (p.conf);
            }
            for (int64_t g = 0; g < nGrid; ++g)
                if (! ptsT.empty() && m.matched[(size_t) std::clamp<int64_t> ((2 * g + R) / (2 * R), 0, N - 1)])
                    conf[(size_t) g] = dsp::npInterp ((double) g * kMapStepS, ptsT.data(), ptsC.data(), ptsT.size());
        }
        dbg.pitchOffsetCents = Pcents;
        dbg.pitchSource = pSrc;
        dbg.frameRefTime.resize ((size_t) N);
        for (size_t i = 0; i < (size_t) N; ++i)
            dbg.frameRefTime[i] = m.path[i] + (double) i * hf;
        dbg.rigidCells = std::move (rigid);
        dbg.warnings = warn;
        dbg.fineI = std::move (m.pi);
        dbg.fineJ = std::move (m.pj);
        dbg.matched = std::move (m.matched);
        dbg.defined = std::move (m.defined);
        dbg.uncovered = std::move (m.uncovered);
        dbg.atEdge = std::move (m.atEdge);
        dbg.evidenceRows = std::move (evid);
        dbg.column = std::move (m.column);
        dbg.path = std::move (m.path);
        dbg.kappa = std::move (m.kappa);
        dbg.pairViewT = std::move (m.ft);
        dbg.pairViewR = std::move (m.fr);
        out.tau = std::move (tau);
        out.confidence = std::move (conf);
        out.octaveOffsetCents = K;
        dbg.msTotal = msSince (tStart);
        return true;
    }

    /** align._cut: the part of a wide take's alignment that belongs to the event tgt, which starts at its feature frame
        first; times and frames counted from the event's start. */
    void cut (AlignResult& al, int64_t first, const Take& tgt)
    {
        const double hf = tgt.features->hopS;
        const int64_t R = gridRatio (hf), N = (int64_t) tgt.features->n, nGrid = gridPoints (tgt);
        auto slice = [] (auto& v, int64_t from, int64_t count) {
            v.erase (v.begin(), v.begin() + from);
            v.resize ((size_t) count);
            v.shrink_to_fit();
        };
        slice (al.tau, first * R, nGrid);
        slice (al.confidence, first * R, nGrid);
        AlignDebug& d = al.debug;
        if (! d.reason.empty())                              // the prior alignment has no phrases
            return;
        const double lead = (double) first * hf;
        std::vector<PhraseInfo> ph;
        for (PhraseInfo p : d.phrases)
        {
            if (! (p.b > first && p.a < first + N))
                continue;
            p.a = std::max<int64_t> (p.a - first, 0);
            p.b = std::min<int64_t> (p.b - first, N);
            p.disp = p.disp + lead;
            p.dispExpected = p.dispExpected + lead;
            p.shiftNb = p.rigidMove ? p.shiftNb + lead : 0.0;
            ph.push_back (p);
        }
        d.phrases = std::move (ph);
        d.priorDispS += lead;
        slice (d.rigidCells, first * R, nGrid - 1);
        slice (d.frameRefTime, first, N);
        std::vector<int64_t> pi, pj;
        for (size_t q = 0; q < d.fineI.size(); ++q)
            if (d.fineI[q] >= first && d.fineI[q] < first + N)
            {
                pi.push_back (d.fineI[q] - first);
                pj.push_back (d.fineJ[q]);
            }
        d.fineI = std::move (pi);
        d.fineJ = std::move (pj);
        // the coarse path's 20 ms frames need not start with the event; the parity arrays stay those of a whole take
        for (auto* v : { &d.coarseI, &d.coarseJ })
            v->clear();
        for (auto* v : { &d.matched, &d.defined, &d.uncovered, &d.atEdge, &d.evidenceRows })
            v->clear();
        for (auto* v : { &d.column, &d.path, &d.kappa })
            v->clear();
        d.pairViewT = d.pairViewR = analysis::Features();
    }

    /** align._support: how strongly an alignment of the event tgt (own or cut) speaks for a match inside it. */
    double supportOf (const AlignResult& al, const Take& tgt, const AlignConfig& cfg)
    {
        const std::vector<int8_t>& cls = tgt.features->classes;
        double s = 0.0;
        for (const auto& own : phrases (cls, tgt.features->hopS, cfg.phraseMergeGapS, cfg.phraseMinS))
        {
            const int64_t a = own.first, b = own.second;
            double e = cfg.supportLo;
            int64_t most = 0;
            for (const PhraseInfo& p : al.debug.phrases)
            {
                const int64_t n = std::min (b, p.b) - std::max (a, p.a);
                if (n > most)
                {
                    most = n;
                    e = p.conf > 0.0 ? pyMin (pyMax (p.evidence, cfg.supportLo), cfg.supportHi) : cfg.supportLo;
                }
            }
            const auto sound = std::count_if (cls.begin() + a, cls.begin() + b, [] (int8_t c) { return c != dsp::kClsSilence; });
            s += (double) sound * e;
        }
        return s;
    }
}

//==============================================================================
bool align (const Take& ref, const Take& tgt, double tgtOffsetInRefS, Method method, double slopeLo, double slopeHi,
            const AlignConfig& cfg, bool protect, const EventSpans* refEvents, const Context* context, AlignResult& out,
            std::string* error, const std::atomic<bool>* cancel, const ViewOverride* views)
{
    // mirrors align.align
    out = AlignResult();
    // arguments the Python would raise on (an assertion, a ValueError / OverflowError at an int conversion) or that would
    // make a float -> int conversion of the port undefined: rejected before anything is computed
    for (const Take* t : { &tgt, &ref, context != nullptr ? &context->wide : &tgt })
    {
        if (t->features == nullptr)
            return fail (error, "align: features missing");
        if (! consistent (*t->features))
            return fail (error, "align: inconsistent feature arrays");
        // the pair views need features.compute's envelope (40 relative mel band powers)
        if (t->features->envelopeWidth() != (size_t) analysis::kNMels)
            return fail (error, "align: the envelope must be features.compute's 40 relative mel band powers");
        if (! (std::abs (t->features->hopS - tgt.features->hopS) < 1e-12))
            return fail (error, "align: both feature sets must use the same hop");
        const double dur = durationOf (*t);
        if (! (dur >= 0.0 && dur <= kMaxDurationS))
            return fail (error, "align: invalid take duration (not finite, negative or beyond kMaxDurationS)");
    }
    const int64_t R = gridRatio (tgt.features->hopS);
    if (R < 1)
        return fail (error, "align: feature hop must be a multiple of MAP_STEP_S");
    std::string why;
    if (! cfg.valid (&why))
        return fail (error, "align: " + why);
    const double offset = tgtOffsetInRefS;
    if (! std::isfinite (offset))
        return fail (error, "align: the offset is not finite");
    if (! std::isfinite (slopeLo) || ! std::isfinite (slopeHi))
        return fail (error, "align: the slope limits are not finite");
    if (context != nullptr
        && (context->first < 0 || context->first + (int64_t) tgt.features->n > (int64_t) context->wide.features->n
            || context->first * R + gridPoints (tgt) > gridPoints (context->wide)))
        return fail (error, "align: the context does not hold the target");

    if (! alignTake (ref, tgt, offset, method, slopeLo, slopeHi, cfg, protect, refEvents, nullptr, out, error, cancel,
                     views != nullptr ? views->target : nullptr, views != nullptr ? views->reference : nullptr))
        return false;
    if (context == nullptr || (context->first == 0 && context->wide.numSamples == tgt.numSamples))
        return true;
    const double lead = (double) context->first * context->wide.features->hopS;
    EventSpans ev;
    if (refEvents != nullptr)
        for (const auto& e : *refEvents)
            ev.emplace_back (e.first + lead, e.second + lead);
    // the map inside the event: what may be stretched is said by the event's own classes, which the plan and the renderer
    // read too. On the level scale of the wide take, soft sound beside a louder neighbour can count as silence
    std::vector<int8_t> cls = context->wide.features->classes;
    std::copy (tgt.features->classes.begin(), tgt.features->classes.end(), cls.begin() + context->first);
    AlignResult al;
    if (! alignTake (ref, context->wide, offset - lead, method, slopeLo, slopeHi, cfg, protect,
                     refEvents != nullptr ? &ev : nullptr, &cls, al, error, cancel,
                     views != nullptr ? views->wide : nullptr, views != nullptr ? views->wideReference : nullptr))
    {
        out = AlignResult();
        return false;
    }
    cut (al, context->first, tgt);
    ContextInfo c;
    c.present = true;
    c.supportOwn = supportOf (out, tgt, cfg);
    c.supportWide = supportOf (al, tgt, cfg);
    c.used = c.supportWide > c.supportOwn;
    if (c.used)
        out = std::move (al);
    out.debug.context = c;
    return true;
}

} // namespace nazori::aligner
