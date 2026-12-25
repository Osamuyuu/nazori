// NazoriDump subcommands of the F0 / pitch-mark port (core/analysis/F0, core/analysis/Marks); driven by
// tools/parity/check_f0.py.
//
//   f0     <in.nzd> <out.nzd> [--threads N] [--signals]     mirrors f0.track_debug (x, sr, fmin, fmax, config)
//          in : x (float64, (n,) or (channels, n)), sr (int64); optional fmin, fmax (float64); optional cfg_<name>
//               (an F0Config field under its Python name, e.g. cfg_sym_mode, cfg_chirp) and neighbour_frames (int64
//               array) to override the defaults; optional y16 (float64): the stage-1 16 kHz signal to use instead of
//               resampling (parity diagnosis: the oracle's own signal)
//          out: f0_cents, voicing_prob, periodicity, hop_s (the F0Track); the track_debug arrays under their Python
//               names (path_f, cand_f, cand_r, cand_n, level_db, hyp, T, TL, pL1, use_long, T_fin, p1, p2, p1c, p2c,
//               p1e, p2e, pl, s1, s2, above_r, in_best, above, depth, g_decay, g_floor, g_local, gate0, prob_raw,
//               n_gap, n_bridge, n_hold, rms_ref, sr, tonal_floor, floor_db, floor_hz); C++-only extras cand_d,
//               frame_rms, uv_d, score, cents_raw, parts_db (_lower_partials_db where step 5 asked for it, else NaN),
//               chain_fT / chain_fP / chain_bT / chain_bP, chain_p, the derived constants c_*,
//               the effective config cfg_*, the stage times ms_*; with --signals also y16 and xl; with probe_frames
//               (int64 input) also probe_r (the stage-1 NCCF rows of those frames); ms (computation only)
//   f0_rules  <in.nzd> <out.nzd>     mirrors f0._level_reference and f0._hold_tracked, many takes in one call
//          in : at (int64, takes + 1: take j is the elements at[j] .. at[j + 1] - 1 of the frame arrays); rms, pitched
//               and per take cfg (ref_over_db, ref_held_s, ref_pitch_s, ref_fall_db, ref_fall_s); voiced, cents, pl, open
//               and per take hold (max_gap, step_c, side_c, pl_mean, pl_min, min_run)
//          out: ref (per take), held (voiced after the rule, per frame), n_hold (per take), ms
//   marks  <in.nzd> <out.nzd> [--threads N] [--os-exp2]     mirrors marks.pitch_marks_frac / pitch_marks
//          --os-exp2 (parity only): 2 ^ x with the OS runtime's functions (Windows: ucrtbase.dll) the Python uses for its
//          `2.0 ** x`, instead of std::pow: exp2 in _period_at (numba), pow in _contour_corr (plain Python)
//          in : x, sr; the track f0_cents, voicing_prob, periodicity, hop_s (normally the Python's, so marks are tested
//               alone; without them the C++ track is computed first, with the same optional inputs as 'f0');
//               optional mk_<name> (a MarkConfig field under its Python name; mk_pc_ks an int64 array)
//          out: marks_frac (float64), marks (int64), per span span_k0 / span_k1 / anchor_k (anchor frame) / anchor_m
//               (anchor mark, samples) / span_count / span_bridged (stretches of the contour _continuous_contour
//               replaced) and the period check's pc_checked / pc_runs / pc_stretches / pc_kept, period_fixes ((n, 3) float64: info['period_fixes'] rows t0_s, t1_s, k), the effective config
//               mk_* (mk_pc_ks int64 array), ms (marks only); when the track was computed here also f0_cents,
//               voicing_prob, periodicity and ms_f0
//   options of f0 and marks:
//          --threads N        RunOptions::numThreads (default here 0 = all hardware threads; the library's default
//                             is 1)
//          --ftz              flush-to-zero and denormals-are-zero on the calling thread before the call, as
//                             juce::ScopedNoDenormals sets them in the plug-in's jobs (x86 only)
//          --cancel-after-ms T   sets RunOptions::cancel T ms after the call starts (from another thread); if the
//                             call returns cancelled, stderr says "cancelled, latency L ms" (L = flag set -> return)
//   exit codes: 0 ok, 1 usage, 3 error (input missing, layout rejected as f0.mono_checked rejects it, invalid argument
//          with the reason on stderr, out of memory, cancelled)
#include "DumpTool.h"

#include "../core/analysis/F0.h"
#include "../core/analysis/Marks.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>

#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
 #include <xmmintrin.h>
 #define NAZORI_DUMP_X86 1
#endif

#ifdef _WIN32
 #define WIN32_LEAN_AND_MEAN
 #define NOMINMAX
 #include <windows.h>
#endif

using namespace nazori;
using namespace nazori::dumptool;

namespace
{
    /** Reads x as channels: (n,) -> one channel, (channels, n) -> several. */
    bool readAudio (const io::ArrayDump& in, std::vector<std::vector<double>>& chans, int64_t& n)
    {
        std::vector<double> x;
        std::vector<int64_t> shape;
        if (! in.getF64 ("x", x, &shape))
        {
            std::fprintf (stderr, "input 'x' missing\n");
            return false;
        }
        if (shape.size() == 1)
        {
            n = shape[0];
            chans.assign (1, std::move (x));
            return true;
        }
        if (shape.size() == 2)
        {
            const int64_t c = shape[0];
            n = shape[1];
            chans.assign ((size_t) c, std::vector<double> ((size_t) n));
            for (int64_t i = 0; i < c; ++i)
                std::copy (x.begin() + (ptrdiff_t) (i * n), x.begin() + (ptrdiff_t) ((i + 1) * n), chans[(size_t) i].begin());
            return true;
        }
        std::fprintf (stderr, "audio must be (n,) or (channels, n)\n");
        return false;
    }

    /** Overrides config fields from scalars '<prefix><python name>' present in the input. */
    struct Overrider
    {
        const io::ArrayDump& in;
        const char* prefix;
        void operator() (const char* name, double& v) const { v = in.scalarF64 (std::string (prefix) + name, v); }
        void operator() (const char* name, int& v) const { v = (int) in.scalarI64 (std::string (prefix) + name, v); }
        void operator() (const char* name, bool& v) const
        {
            v = in.scalarI64 (std::string (prefix) + name, v ? 1 : 0) != 0;
        }
    };

    /** Writes every config field as '<prefix><python name>' (float64 / int64 scalars, bool as int64). */
    struct Writer
    {
        io::ArrayDump& out;
        const char* prefix;
        void operator() (const char* name, double& v) const { out.addScalar (std::string (prefix) + name, v); }
        void operator() (const char* name, int& v) const { out.addScalarInt (std::string (prefix) + name, v); }
        void operator() (const char* name, bool& v) const { out.addScalarInt (std::string (prefix) + name, v ? 1 : 0); }
    };

    void readF0Config (const io::ArrayDump& in, analysis::F0Config& cfg)
    {
        analysis::visitF0Config (cfg, Overrider { in, "cfg_" });
        std::vector<int64_t> nb;
        if (in.getI64 ("neighbour_frames", nb))
        {
            cfg.neighbourFrames.clear();
            for (const auto v : nb)
                cfg.neighbourFrames.push_back ((int) v);
        }
    }

    /** Sets RunOptions::cancel a given time after start() (--cancel-after-ms), from its own thread. */
    class CancelTimer
    {
    public:
        explicit CancelTimer (double afterMs) : afterMs_ (afterMs) {}
        ~CancelTimer() { stop(); }

        const std::atomic<bool>* flag() const { return &flag_; }

        void start()
        {
            thread_ = std::thread ([this]
            {
                std::unique_lock<std::mutex> lock (mutex_);
                const std::chrono::duration<double, std::milli> wait (afterMs_);
                if (! cv_.wait_for (lock, wait, [this] { return stop_; }))
                {
                    setAt_ = std::chrono::steady_clock::now();
                    flag_.store (true);
                    set_ = true;
                }
            });
        }

        void stop()
        {
            if (! thread_.joinable())
                return;
            {
                std::lock_guard<std::mutex> lock (mutex_);
                stop_ = true;
            }
            cv_.notify_all();
            thread_.join();
        }

        /** ms from setting the flag to now (call after stop()), or -1 if it was never set. */
        double latencyMs() const
        {
            return set_ ? std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - setAt_).count()
                        : -1.0;
        }

    private:
        double afterMs_;
        std::atomic<bool> flag_ { false };
        std::thread thread_;
        std::mutex mutex_;
        std::condition_variable cv_;
        bool stop_ = false, set_ = false;
        std::chrono::steady_clock::time_point setAt_;
    };

    /** The run options of the command line (--threads, --cancel-after-ms via the timer). */
    analysis::RunOptions runOptions (const Args& a, const CancelTimer* timer)
    {
        analysis::RunOptions r;
        r.numThreads = (int) a.getInt ("threads", 0);
        r.cancel = timer != nullptr ? timer->flag() : nullptr;
        return r;
    }

    /** --ftz: FTZ and DAZ on the calling thread (what juce::ScopedNoDenormals does on x86). */
    bool applyFtzOption (const Args& a, const char* cmd)
    {
        if (! a.has ("ftz"))
            return true;
#ifdef NAZORI_DUMP_X86
        (void) cmd;
        _mm_setcsr (_mm_getcsr() | 0x8040u);
        return true;
#else
        std::fprintf (stderr, "%s: --ftz is implemented for x86 only\n", cmd);
        return false;
#endif
    }

    /** Prints why a call did not succeed (with the reason for an invalid argument, the latency for a cancel). */
    void reportFailure (const char* what, analysis::AnalysisStatus st, const char* why, CancelTimer* timer)
    {
        if (st == analysis::AnalysisStatus::invalidArgument)
        {
            std::fprintf (stderr, "%s: invalid argument: %s\n", what, why != nullptr ? why : "?");
        }
        else if (st == analysis::AnalysisStatus::cancelled && timer != nullptr)
        {
            const double lat = timer->latencyMs();
            std::fprintf (stderr, "%s: cancelled, latency %.2f ms\n", what, lat);
        }
        else
        {
            std::fprintf (stderr, "%s: %s\n", what, analysis::toString (st));
        }
    }

    /** A function of the OS runtime (ucrtbase.dll): exp2, which numba uses for the Python's `2.0 ** x`, or pow, which
        plain Python uses; nullptr elsewhere. */
    template <typename Fn>
    Fn osFunction (const char* name)
    {
#ifdef _WIN32
        if (HMODULE h = LoadLibraryA ("ucrtbase.dll"))
            return reinterpret_cast<Fn> (reinterpret_cast<void*> (GetProcAddress (h, name)));
#endif
        (void) name;
        return nullptr;
    }

    /** Runs trackF0 on the input; fills out with the track (and the debug arrays when dbg is set). why: the reason
        when the arguments are refused. */
    analysis::AnalysisStatus runTrack (const io::ArrayDump& in, const std::vector<std::vector<double>>& chans, int64_t n,
                                       const analysis::RunOptions& run, analysis::F0Track& trk, analysis::F0Debug* dbg,
                                       double& ms, const char*& why)
    {
        analysis::F0Config cfg;
        readF0Config (in, cfg);
        const double sr = in.scalarF64 ("sr", 0.0);
        const double fmin = in.scalarF64 ("fmin", dsp::kF0MinHz);
        const double fmax = in.scalarF64 ("fmax", dsp::kF0MaxHz);
        std::vector<const double*> ptrs;
        for (const auto& c : chans)
            ptrs.push_back (c.data());
        why = analysis::checkTrackArgs (ptrs.data(), (int) ptrs.size(), n, sr, fmin, fmax);
        Stopwatch sw;
        const auto st = analysis::trackF0 (ptrs.data(), (int) ptrs.size(), n, sr, trk, cfg, fmin, fmax, dbg, run);
        ms = sw.ms();
        return st;
    }

    void addU8AsBool (io::ArrayDump& out, const char* name, const std::vector<uint8_t>& v)
    {
        out.addBool (name, v.data(), { (int64_t) v.size() });
    }
}

//==============================================================================
NAZORI_DUMP_COMMAND (dumpF0, "f0",
                     "<in.nzd> <out.nzd> [--threads N] [--signals] [--ftz] [--cancel-after-ms T]: "
                     "f0.track_debug (x, sr, fmin, fmax)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
    {
        std::fprintf (stderr, "usage: NazoriDump f0 <in.nzd> <out.nzd> [--threads N] [--signals] [--ftz] "
                              "[--cancel-after-ms T]\n");
        return kUsage;
    }
    io::ArrayDump in, out;
    if (! loadInput (a.positional[0], in))
        return kError;
    std::vector<std::vector<double>> chans;
    int64_t n = 0;
    if (! readAudio (in, chans, n) || ! in.has ("sr"))
    {
        if (! in.has ("sr"))
            std::fprintf (stderr, "input 'sr' missing\n");
        return kError;
    }
    std::vector<double> y16;
    analysis::F0Debug dbg;
    if (in.getF64 ("y16", y16))
        dbg.overrideY16 = &y16;
    dbg.keepSignals = a.has ("signals");
    in.getI64 ("probe_frames", dbg.probeFrames);
    if (! applyFtzOption (a, "f0"))
        return kError;
    std::unique_ptr<CancelTimer> timer;
    if (a.has ("cancel-after-ms"))
        timer = std::make_unique<CancelTimer> (a.getDouble ("cancel-after-ms", 0.0));
    analysis::F0Track trk;
    double ms = 0.0;
    const char* why = nullptr;
    if (timer)
        timer->start();
    const auto st = runTrack (in, chans, n, runOptions (a, timer.get()), trk, &dbg, ms, why);
    if (timer)
        timer->stop();
    if (st != analysis::AnalysisStatus::ok)
    {
        reportFailure ("f0", st, why, timer.get());
        return kError;
    }
    const int64_t nF = (int64_t) trk.size();
    out.addScalar ("ms", ms);
    out.add ("f0_cents", trk.f0Cents);
    out.add ("voicing_prob", trk.voicingProb);
    out.add ("periodicity", trk.periodicity);
    out.addScalar ("hop_s", trk.hopS);
    out.add ("path_f", dbg.pathF);
    out.addF64 ("cand_f", dbg.candF.data(), { nF, dbg.maxCandidates });
    out.addF64 ("cand_r", dbg.candR.data(), { nF, dbg.maxCandidates });
    out.addF64 ("cand_d", dbg.candD.data(), { nF, dbg.maxCandidates });
    out.add ("cand_n", dbg.candN);
    out.add ("frame_rms", dbg.frameRms);
    out.add ("uv_d", dbg.uvD);
    out.add ("level_db", dbg.levelDb);
    out.addF64 ("hyp", dbg.hyp.data(), { nF, dbg.maxHypotheses });
    out.add ("T", dbg.T);
    out.add ("TL", dbg.TL);
    out.add ("pL1", dbg.pL1);
    addU8AsBool (out, "use_long", dbg.useLong);
    out.add ("T_fin", dbg.Tfin);
    out.add ("p1", dbg.p1);
    out.add ("p2", dbg.p2);
    out.add ("p1c", dbg.p1c);
    out.add ("p2c", dbg.p2c);
    out.add ("p1e", dbg.p1e);
    out.add ("p2e", dbg.p2e);
    out.add ("pl", dbg.pl);
    out.add ("s1", dbg.s1);
    out.add ("s2", dbg.s2);
    out.add ("chain_fT", dbg.fT);
    out.add ("chain_fP", dbg.fP);
    out.add ("chain_bT", dbg.bT);
    out.add ("chain_bP", dbg.bP);
    out.add ("chain_p", dbg.chainP);
    out.add ("cents_raw", dbg.centsRaw);
    out.add ("score", dbg.score);
    out.add ("above_r", dbg.aboveR);
    out.add ("in_best", dbg.inBest);
    addU8AsBool (out, "above", dbg.above);
    out.add ("parts_db", dbg.partsDb);
    out.add ("depth", dbg.depth);
    out.add ("g_decay", dbg.gDecay);
    out.add ("g_floor", dbg.gFloor);
    out.add ("g_local", dbg.gLocal);
    out.add ("gate0", dbg.gate0);
    out.add ("prob_raw", dbg.probRaw);
    out.addScalarInt ("n_gap", dbg.nGap);
    out.addScalarInt ("n_bridge", dbg.nBridge);
    out.addScalarInt ("n_hold", dbg.nHold);
    out.addScalar ("rms_ref", dbg.rmsRef);
    out.addScalarInt ("sr", dbg.sr);
    {
        const uint8_t tf = dbg.tonalFloor ? 1 : 0;
        out.addBool ("tonal_floor", &tf, {});
    }
    out.addScalar ("floor_db", dbg.floorDb);
    out.addScalar ("floor_hz", dbg.floorHz);
    out.addScalar ("c_tol", dbg.cTol);
    out.addScalar ("c_ratio", dbg.cRatio);
    out.addScalar ("c_ratio2", dbg.cRatio2);
    out.addScalar ("c_gap_ratio", dbg.cGapRatio);
    out.addScalar ("c_alpha", dbg.cAlpha);
    out.addScalar ("c_sil", dbg.cSil);
    out.addScalar ("c_max_T", dbg.cMaxT);
    out.addScalarInt ("c_W1", dbg.cW1);
    out.addScalarInt ("c_tlo", dbg.cTlo);
    out.addScalarInt ("c_tdet", dbg.cTdet);
    out.addScalarInt ("c_thi", dbg.cThi);
    out.addScalarInt ("c_padA", dbg.cPadA);
    out.addScalarInt ("c_pad", dbg.cPad);
    out.addScalarInt ("c_fir_taps", dbg.cFirTaps);
    out.addScalar ("ms_prepare", dbg.msPrepare);
    out.addScalar ("ms_resample", dbg.msResample);
    out.addScalar ("ms_stage1", dbg.msStage1);
    out.addScalar ("ms_viterbi", dbg.msViterbi);
    out.addScalar ("ms_fir", dbg.msFir);
    out.addScalar ("ms_stage2", dbg.msStage2);
    out.addScalar ("ms_gap", dbg.msGap);
    out.addScalar ("ms_chirp", dbg.msChirp);
    out.addScalar ("ms_voicing", dbg.msVoicing);
    {
        analysis::F0Config cfg;
        readF0Config (in, cfg);
        analysis::visitF0Config (cfg, Writer { out, "cfg_" });
        std::vector<int64_t> nb (cfg.neighbourFrames.begin(), cfg.neighbourFrames.end());
        out.add ("cfg_neighbour_frames", nb);
    }
    if (dbg.keepSignals)
    {
        out.add ("y16", dbg.y16);
        out.add ("xl", dbg.xl);
    }
    if (! dbg.probeFrames.empty())
        out.addF64 ("probe_r", dbg.probeR.data(),
                    { (int64_t) dbg.probeFrames.size(), dbg.cThi - dbg.cTdet + 1 });
    return saveOutput (a.positional[1], out) ? kOk : kError;
}

//==============================================================================
NAZORI_DUMP_COMMAND (dumpF0Rules, "f0_rules",
                     "<in.nzd> <out.nzd>: f0._level_reference and f0._hold_tracked on many takes at once")
{
    if (args.size() != 2)
        return kUsage;
    io::ArrayDump in, out;
    std::string err;
    if (! io::ArrayDump::load (args[0], in, err))
    {
        std::fprintf (stderr, "f0_rules: %s\n", err.c_str());
        return kError;
    }
    std::vector<int64_t> at;
    std::vector<double> rms, pitched, cfg, voiced, cents, pl, open, hold;
    bool ok = in.getI64 ("at", at) && ! at.empty() && at.front() == 0;
    for (size_t j = 1; ok && j < at.size(); ++j)
        ok = at[j] >= at[j - 1];
    const size_t takes = ok ? at.size() - 1 : 0, frames = ok ? (size_t) at.back() : 0;
    auto get = [&] (const char* name, std::vector<double>& v, size_t size)
    { ok = ok && in.getF64 (name, v) && v.size() == size; };
    get ("rms", rms, frames);
    get ("pitched", pitched, frames);
    get ("cfg", cfg, 5 * takes);
    get ("voiced", voiced, frames);
    get ("cents", cents, frames);
    get ("pl", pl, frames);
    get ("open", open, frames);
    get ("hold", hold, 6 * takes);
    if (! ok)
    {
        std::fprintf (stderr, "f0_rules: an input is missing or has the wrong size\n");
        return kError;
    }
    std::vector<double> ref;
    std::vector<uint8_t> held;
    std::vector<int64_t> nHold;
    const Stopwatch sw;
    for (size_t j = 0; j < takes; ++j)
    {
        const auto a = (ptrdiff_t) at[j], b = (ptrdiff_t) at[j + 1];
        auto part = [&] (const std::vector<double>& v) { return std::vector<double> (v.begin() + a, v.begin() + b); };
        auto mask = [&] (const std::vector<double>& v)
        {
            std::vector<uint8_t> m;
            for (auto i = a; i < b; ++i)
                m.push_back (v[(size_t) i] != 0.0 ? 1 : 0);
            return m;
        };
        analysis::F0Config c;
        c.refOverDb = cfg[5 * j];
        c.refHeldS = cfg[5 * j + 1];
        c.refPitchS = cfg[5 * j + 2];
        c.refFallDb = cfg[5 * j + 3];
        c.refFallS = cfg[5 * j + 4];
        ref.push_back (analysis::f0detail::levelReference (part (rms), mask (pitched), c));
        const double* h = hold.data() + 6 * j;
        std::vector<uint8_t> v = mask (voiced);
        nHold.push_back (analysis::f0detail::holdTracked (v, part (cents), part (pl), mask (open), (int64_t) h[0], h[1],
                                                          h[2], h[3], h[4], (int64_t) h[5]));
        held.insert (held.end(), v.begin(), v.end());
    }
    out.addScalar ("ms", sw.ms());
    out.add ("ref", ref);
    out.addBool ("held", held);
    out.add ("n_hold", nHold);
    if (! out.save (args[1], err))
    {
        std::fprintf (stderr, "f0_rules: %s\n", err.c_str());
        return kError;
    }
    return kOk;
}

NAZORI_DUMP_COMMAND (dumpMarks, "marks",
                     "<in.nzd> <out.nzd> [--threads N] [--os-exp2] [--ftz] [--cancel-after-ms T]: "
                     "marks.pitch_marks_frac / pitch_marks")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
    {
        std::fprintf (stderr, "usage: NazoriDump marks <in.nzd> <out.nzd> [--threads N] [--os-exp2] [--ftz] "
                              "[--cancel-after-ms T]\n");
        return kUsage;
    }
    io::ArrayDump in, out;
    if (! loadInput (a.positional[0], in))
        return kError;
    std::vector<std::vector<double>> chans;
    int64_t n = 0;
    if (! readAudio (in, chans, n) || ! in.has ("sr"))
    {
        if (! in.has ("sr"))
            std::fprintf (stderr, "input 'sr' missing\n");
        return kError;
    }
    const double sr = in.scalarF64 ("sr", 0.0);
    if (! applyFtzOption (a, "marks"))
        return kError;
    std::unique_ptr<CancelTimer> timer;
    if (a.has ("cancel-after-ms"))
        timer = std::make_unique<CancelTimer> (a.getDouble ("cancel-after-ms", 0.0));
    analysis::F0Track trk;
    if (in.has ("f0_cents"))
    {
        // arrays of different lengths are passed on as they are: pitchMarksFrac refuses them (invalid argument)
        if (! in.getF64 ("f0_cents", trk.f0Cents) || ! in.getF64 ("voicing_prob", trk.voicingProb)
            || ! in.getF64 ("periodicity", trk.periodicity))
        {
            std::fprintf (stderr, "marks: the track needs f0_cents, voicing_prob, periodicity\n");
            return kError;
        }
        trk.hopS = in.scalarF64 ("hop_s", dsp::kF0HopS);
    }
    else
    {
        double msF0 = 0.0;
        const char* why = nullptr;
        const auto st = runTrack (in, chans, n, runOptions (a, nullptr), trk, nullptr, msF0, why);
        if (st != analysis::AnalysisStatus::ok)
        {
            reportFailure ("marks (track)", st, why, nullptr);
            return kError;
        }
        out.addScalar ("ms_f0", msF0);
        out.add ("f0_cents", trk.f0Cents);
        out.add ("voicing_prob", trk.voicingProb);
        out.add ("periodicity", trk.periodicity);
    }
    analysis::MarkConfig mc;
    analysis::visitMarkConfig (mc, Overrider { in, "mk_" });
    {
        std::vector<int64_t> ks;
        if (in.getI64 ("mk_pc_ks", ks))
        {
            mc.pcKs.clear();
            for (const auto v : ks)
                mc.pcKs.push_back ((int) v);
        }
    }
    std::vector<const double*> ptrs;
    for (const auto& c : chans)
        ptrs.push_back (c.data());
    std::vector<double> frac;
    analysis::MarksDebug md;
    if (a.has ("os-exp2"))
    {
        md.exp2Override = osFunction<double (*) (double)> ("exp2");
        md.powOverride = osFunction<double (*) (double, double)> ("pow");
        if (md.exp2Override == nullptr || md.powOverride == nullptr)
        {
            std::fprintf (stderr, "marks: --os-exp2: ucrtbase.dll exp2 / pow not found\n");
            return kError;
        }
    }
    const char* why = analysis::checkMarksArgs (ptrs.data(), (int) ptrs.size(), n, sr, trk);
    if (timer)
        timer->start();
    analysis::MarksInfo info;
    Stopwatch sw;
    const auto st = analysis::pitchMarksFrac (ptrs.data(), (int) ptrs.size(), n, sr, trk, frac, mc,
                                              runOptions (a, timer.get()), &md, &info);
    const double ms = sw.ms();
    if (timer)
        timer->stop();
    if (st != analysis::AnalysisStatus::ok)
    {
        reportFailure ("marks", st, why, timer.get());
        return kError;
    }
    out.addScalar ("ms", ms);
    out.add ("marks_frac", frac);
    out.add ("marks", analysis::roundMarks (frac));
    out.add ("span_k0", md.spanK0);
    out.add ("span_k1", md.spanK1);
    out.add ("anchor_k", md.anchorK);
    out.add ("anchor_m", md.anchorM);
    out.add ("span_count", md.spanCount);
    out.add ("span_bridged", md.bridged);
    out.add ("pc_checked", md.pcChecked);
    out.add ("pc_runs", md.pcRuns);
    out.add ("pc_stretches", md.pcStretches);
    out.add ("pc_kept", md.pcKept);
    {
        // info['period_fixes'] as (n, 3) float64 rows (t0_s, t1_s, k)
        std::vector<double> fx;
        for (const auto& f : info.periodFixes)
        {
            fx.push_back (f.t0);
            fx.push_back (f.t1);
            fx.push_back ((double) f.k);
        }
        out.addF64 ("period_fixes", fx.data(), { (int64_t) info.periodFixes.size(), 3 });
    }
    analysis::visitMarkConfig (mc, Writer { out, "mk_" });
    {
        std::vector<int64_t> ks (mc.pcKs.begin(), mc.pcKs.end());
        out.add ("mk_pc_ks", ks);
    }
    return saveOutput (a.positional[1], out) ? kOk : kError;
}
