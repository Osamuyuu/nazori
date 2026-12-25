// NazoriDump commands of the render port (core/render, docs/port_render.md):
//
//   render        <in.nzd> <out.nzd> [--threads N] [--os-pow] [--debug] [--ftz]    mirrors render.render
//   octave_spans  <in.nzd> <out.nzd> [--threads N] [--os-pow]                      mirrors render.octave_spans
//   render_region <in.nzd> <out.nzd> [--threads N] [--old-full] [--new-full] [--repeat R] [--repeat-full R]
//                 [--os-pow] [--hm]     region rendering of an edit (core/render/RenderRegion.h, C++ only; the
//                 contract is above the command at the end of this file; tools/parity/check_region.py drives it)
//
// Input (written by tools/parity/check_render.py from the Python side, so both sides get identical inputs):
//   x            float64 (or int: converted exactly) (n,) or (channels, n); float32 is passed to the library as float
//                (AudioView::channelsF), the engine's sample type
//   sr           float64 scalar (the Python's float (sr))
//   marks        int64 pitch marks, or float64 fractional marks; marks_fractional (int64 0 / 1) says which the
//                Python passed (render refines int64 marks, takes float marks as given)
//   hop_s, f0_cents, voicing_prob      the F0 track (absent = None; present but empty = an empty track, which the
//                                      Python still treats as a track: TrackView::given)
//   voicing_frames (bool, optional)    voicing_frames (absent = None: F0Track.voiced (); present but empty = an empty
//                                      array: no voicing is used)
//   classes (int8, optional)           features.classes (absent = None; present but empty = an empty array, which
//                                      the Python's burst detector cannot index: refused)
//   step_s, out_time, shift_cents, edge_fade_s, formant_cents (optional)    the plan (render only)
//   out_start, out_len (int64, optional; out_len -1 or absent = None)
//   context_pre, context_post (optional, (m,) or (channels, m))
//   burst_level_ref_db, widest_frame_half_ref, bursts_given (optional)      render's take references
//   take_out_time, take_grid_start, take_sample_start, take_out_shift, take_samples, take_head_cut, take_tail_cut
//                (optional)            RenderInput::takeAxes of a region's sub-take (render_region --dump-sub writes them)
//   opt_<python name> (float64 scalar, optional)   RenderOptions overrides (grain_rule: 0 source, 1 min, 2 max)
// Options:
//   --threads N  RunOptions::numThreads (default here 0 = all hardware threads)
//   --os-pow     np.power / ** and atan2 with the OS runtime's functions (ucrtbase.dll), which numpy, numba and CPython
//                call; this build links others (<= 1 ulp apart, pow in ~0.15 %, atan2 in ~0.006 % of the arguments,
//                docs/port.md 2). Parity only.
//   --debug      also write the intermediate arrays (dbg_*)
//   --ftz        flush-to-zero / denormals-are-zero on the calling thread (the plug-in's job mode)
//   --cancel-after-ms T   sets RunOptions::cancel T ms after the call starts (from another thread); a cancelled call
//                exits 3 with "cancelled, latency L ms" (flag set -> return) on stderr
// Output (render): y ((M,) or (channels, M) like x), the RenderInfo fields under their Python names (lists as
//   parallel arrays: spans_i0 / spans_i1 / spans_processed, islands (k, 3), syn_marks + syn_counts, grain_idx,
//   mc_t_first / mc_t_last / mc_status (0 ok, 1 fixed, 2 suspect) / mc_reason (strings joined by '|'),
//   splice_t0 / splice_t1 / splice_kind (0 marks, 1 unmarked) / splice_processed, ef_head / ef_cut / ef_at_s /
//   ef_fade_s),
//   identity_path, paths (per span / interval: psola, copy, tolerant-marks, tolerant-unmarked, copy-tolerant;
//   '|'-joined), cfg_<name> (the effective options), ow_start / ow_len (render.output_window), ms (the computation
//   only), threads_used, est_bytes (render::estimateRenderBytes of this call); with --debug the intermediates dbg_*
//   and the stage times ms_<stage>.
// Output (octave_spans): os_t0, os_t1, os_half, os_fold_cents, os_period_s, os_status, os_reason ('|'-joined), ms,
//   est_bytes (render::estimateOctaveSpansBytes).
// The tool's own copies during the computation are the take's channels only (the loaded file is released first), so
// the process's peak memory is that plus the library's (docs/port_render.md 2 "Memory").
// Exit codes: 0 ok, 1 usage, 3 error (input missing or refused, invalid argument with the reason on stderr).
#include "DumpTool.h"

#include "../core/render/Render.h"
#include "../core/render/RenderRegion.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#if defined(_M_X64) || defined(_M_IX86) || defined(__x86_64__) || defined(__i386__)
 #include <xmmintrin.h>
 #define NAZORI_RENDER_DUMP_X86 1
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
    /** A (n,) or (channels, n) array as channels. */
    bool readChannels (const io::ArrayDump& in, const char* name, std::vector<std::vector<double>>& chans,
                       bool& oneD, bool required)
    {
        chans.clear();
        std::vector<double> v;
        std::vector<int64_t> shape;
        if (! in.getF64 (name, v, &shape))
        {
            if (required)
                std::fprintf (stderr, "input '%s' missing\n", name);
            return ! required;
        }
        if (shape.size() == 1)
        {
            oneD = true;
            chans.push_back (std::move (v));
            return true;
        }
        if (shape.size() != 2)
        {
            std::fprintf (stderr, "input '%s' must be (n,) or (channels, n)\n", name);
            return false;
        }
        oneD = false;
        const int64_t C = shape[0], n = shape[1];
        for (int64_t c = 0; c < C; ++c)
            chans.emplace_back (v.begin() + c * n, v.begin() + (c + 1) * n);
        return true;
    }

    /** The OS runtime's pow and atan2 (--os-pow); false where there is none. */
    bool osMath (render::RenderDebug& dbg)
    {
#ifdef _WIN32
        if (HMODULE h = LoadLibraryA ("ucrtbase.dll"))
        {
            using Fn = double (*) (double, double);
            dbg.powFn = reinterpret_cast<Fn> (reinterpret_cast<void*> (GetProcAddress (h, "pow")));
            dbg.atan2Fn = reinterpret_cast<Fn> (reinterpret_cast<void*> (GetProcAddress (h, "atan2")));
        }
#endif
        if (dbg.powFn != nullptr && dbg.atan2Fn != nullptr)
            return true;
        std::fprintf (stderr, "--os-pow: pow / atan2 of ucrtbase.dll not found\n");
        return false;
    }

    struct Loaded
    {
        std::vector<std::vector<double>> x, pre, post;
        std::vector<const double*> xp, prep, postp;
        std::vector<std::vector<float>> xf;          // x given as float32: passed as float (AudioView::channelsF)
        std::vector<const float*> xfp;
        bool oneD = true;
        std::vector<double> marks, f0, vp, outTime, shift, formant, takeOutTime;
        std::vector<uint8_t> vframes;
        std::vector<int8_t> classes;
        std::vector<int64_t> burstsGiven;
        render::RenderInput in;
        render::RenderOptions opts;
    };

    /** Reads the common inputs; false (after a message) if something required is missing or malformed. */
    bool load (const io::ArrayDump& d, Loaded& L, bool needPlan)
    {
        if (! readChannels (d, "x", L.x, L.oneD, true))
            return false;
        if (! d.has ("sr"))
        {
            std::fprintf (stderr, "input 'sr' missing\n");
            return false;
        }
        L.in.sampleRate = d.scalarF64 ("sr", 0.0);
        for (auto& c : L.x)
            L.xp.push_back (c.data());
        const io::Array* xa = d.find ("x");
        if (xa != nullptr && xa->dtype == io::DType::f32)
        {
            for (auto& c : L.x)
            {
                std::vector<float> f (c.size());
                for (size_t i = 0; i < c.size(); ++i)
                    f[i] = (float) c[i];                       // exact: the values came from float32
                L.xf.push_back (std::move (f));
            }
            for (auto& c : L.xf)
                L.xfp.push_back (c.data());
            L.in.x.channelsF = L.xfp.data();
        }
        else
            L.in.x.channels = L.xp.data();
        L.in.x.numChannels = (int) L.x.size();
        L.in.x.numSamples = L.x.empty() ? 0 : (int64_t) L.x[0].size();
        d.getF64 ("marks", L.marks);
        L.in.marks = L.marks.data();
        L.in.numMarks = (int64_t) L.marks.size();
        L.in.fractionalMarks = d.scalarI64 ("marks_fractional", 0) != 0;
        if (d.has ("f0_cents"))
        {
            d.getF64 ("f0_cents", L.f0);
            d.getF64 ("voicing_prob", L.vp);
            if (L.vp.size() != L.f0.size())
            {
                std::fprintf (stderr, "f0_cents and voicing_prob differ in length\n");
                return false;
            }
            L.in.f0.hopS = d.scalarF64 ("hop_s", 0.0025);
            L.in.f0.f0Cents = L.f0.data();
            L.in.f0.voicingProb = L.vp.data();
            L.in.f0.size = (int64_t) L.f0.size();
            L.in.f0.given = true;                              // a track object, even if it has no frames
        }
        // arrays that are present but empty stay "given" (a non-null pointer with a count of 0), as in the Python
        static const uint8_t noFrames[1] = { 0 };
        static const int8_t noClasses[1] = { 0 };
        if (d.has ("voicing_frames"))
        {
            std::vector<int64_t> v;
            d.getI64 ("voicing_frames", v);
            for (int64_t b : v)
                L.vframes.push_back (b != 0 ? 1 : 0);
            L.in.voicingFrames = L.vframes.empty() ? noFrames : L.vframes.data();
            L.in.numVoicingFrames = (int64_t) L.vframes.size();
        }
        if (d.has ("classes"))
        {
            std::vector<int64_t> v;
            d.getI64 ("classes", v);
            for (int64_t b : v)
                L.classes.push_back ((int8_t) b);
            L.in.classes = L.classes.empty() ? noClasses : L.classes.data();
            L.in.numClasses = (int64_t) L.classes.size();
        }
        if (needPlan)
        {
            if (! d.getF64 ("out_time", L.outTime) || ! d.getF64 ("shift_cents", L.shift))
            {
                std::fprintf (stderr, "input 'out_time' / 'shift_cents' missing\n");
                return false;
            }
            if (L.outTime.size() != L.shift.size())
            {
                std::fprintf (stderr, "invalid argument: plan.out_time and plan.shift_cents must be 1-D, equal length >= 1\n");
                return false;
            }
            L.in.plan.stepS = d.scalarF64 ("step_s", 0.001);
            L.in.plan.outTime = L.outTime.data();
            L.in.plan.shiftCents = L.shift.data();
            L.in.plan.size = (int64_t) L.outTime.size();
            L.in.plan.edgeFadeS = d.scalarF64 ("edge_fade_s", 0.0);
            // plan.formant_cents (P2): absent or empty = none; another length than out_time is what the Python
            // refuses (ValueError in render.formant_curve)
            if (d.getF64 ("formant_cents", L.formant) && ! L.formant.empty())
            {
                if (L.formant.size() != L.outTime.size())
                {
                    std::fprintf (stderr, "invalid argument: plan.formant_cents must have the length of out_time\n");
                    return false;
                }
                L.in.plan.formantCents = L.formant.data();
            }
        }
        L.in.outStart = d.scalarI64 ("out_start", 0);
        L.in.outLen = d.scalarI64 ("out_len", -1);
        L.in.burstLevelRefDb = d.scalarF64 ("burst_level_ref_db", std::numeric_limits<double>::quiet_NaN());
        L.in.widestFrameHalfRef = d.scalarI64 ("widest_frame_half_ref", 0);
        if (d.has ("bursts_given"))
        {
            static const int64_t noBursts[1] = { 0 };
            d.getI64 ("bursts_given", L.burstsGiven);
            L.in.bursts = L.burstsGiven.empty() ? noBursts : L.burstsGiven.data();
            L.in.numBursts = (int64_t) L.burstsGiven.size();
        }
        if (needPlan && d.getF64 ("take_out_time", L.takeOutTime))         // a sub-take (RenderInput::TakeAxes; --dump-sub)
        {
            if (L.takeOutTime.size() != L.outTime.size())
            {
                std::fprintf (stderr, "invalid argument: take_out_time must have the length of out_time\n");
                return false;
            }
            L.in.takeAxes = { L.takeOutTime.data(), d.scalarI64 ("take_grid_start", 0),
                              d.scalarI64 ("take_sample_start", 0), d.scalarI64 ("take_out_shift", 0),
                              d.scalarI64 ("take_samples", 0), d.scalarI64 ("take_head_cut", 1) != 0,
                              d.scalarI64 ("take_tail_cut", 1) != 0 };
        }
        bool od = true;
        if (! readChannels (d, "context_pre", L.pre, od, false) || ! readChannels (d, "context_post", L.post, od, false))
            return false;
        for (auto& c : L.pre)
            L.prep.push_back (c.data());
        for (auto& c : L.post)
            L.postp.push_back (c.data());
        if (! L.pre.empty())
            L.in.contextPre = { L.prep.data(), (int) L.pre.size(), (int64_t) L.pre[0].size() };
        if (! L.post.empty())
            L.in.contextPost = { L.postp.data(), (int) L.post.size(), (int64_t) L.post[0].size() };
        for (const auto& f : L.opts.fields())
        {
            const std::string key = "opt_" + f.first;
            if (d.has (key) && ! L.opts.set (f.first, d.scalarF64 (key, f.second)))
            {
                std::fprintf (stderr, "invalid argument: option %s\n", f.first.c_str());
                return false;
            }
        }
        return true;
    }

    std::string joinReasons (const std::vector<std::string>& v)
    {
        std::string s;
        for (size_t i = 0; i < v.size(); ++i)
            s += (i ? "|" : "") + v[i];
        return s;
    }

    void applyFtz (const Args& a)
    {
#ifdef NAZORI_RENDER_DUMP_X86
        if (a.has ("ftz"))
            _mm_setcsr (_mm_getcsr() | 0x8040u);
#else
        (void) a;
#endif
    }
} // namespace

NAZORI_DUMP_COMMAND (dumpRender, "render",
                     "<in.nzd> <out.nzd> [--threads N] [--os-pow] [--debug] [--ftz] [--cancel-after-ms T]: render.render (x, sr, marks, "
                     "voicing_frames, f0track, plan, classes, out_start, out_len, context_pre, context_post)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
    {
        std::fprintf (stderr, "usage: NazoriDump render <in.nzd> <out.nzd> [--threads N] [--os-pow] [--debug] [--ftz]\n");
        return kUsage;
    }
    io::ArrayDump in, out;
    if (! loadInput (a.positional[0], in))
        return kError;
    Loaded L;
    if (! load (in, L, true))
        return kError;
    in = io::ArrayDump();                    // L holds what the call reads: the file's arrays are not kept meanwhile
    analysis::RunOptions run;
    run.numThreads = (int) a.getInt ("threads", 0);
    render::RenderDebug dbg;
    dbg.keep = a.has ("debug");
    if (a.has ("os-pow") && ! osMath (dbg))
        return kError;
    applyFtz (a);
    std::vector<std::vector<double>> y;
    render::RenderInfo info;
    std::string err;
    // --cancel-after-ms T: another thread sets RunOptions::cancel T ms after the call starts
    std::atomic<bool> cancel { false };
    std::chrono::steady_clock::time_point setAt {};
    std::atomic<bool> done { false };
    std::thread timer;
    const double cancelAfter = a.getDouble ("cancel-after-ms", -1.0);
    if (cancelAfter >= 0.0)
    {
        run.cancel = &cancel;
        timer = std::thread ([&]
        {
            const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds ((int64_t) (cancelAfter * 1000.0));
            while (! done.load() && std::chrono::steady_clock::now() < until)
                std::this_thread::sleep_for (std::chrono::microseconds (200));
            if (! done.load())
            {
                setAt = std::chrono::steady_clock::now();
                cancel = true;
            }
        });
    }
    Stopwatch sw;
    const render::RenderStatus st = render::render (L.in, y, &info, L.opts, run, &err, &dbg);
    const double ms = sw.ms();
    const auto returned = std::chrono::steady_clock::now();
    done = true;
    if (timer.joinable())
        timer.join();
    if (st != render::RenderStatus::ok)
    {
        if (st == render::RenderStatus::cancelled)
            std::fprintf (stderr, "render: cancelled, latency %.2f ms\n",
                          std::chrono::duration<double, std::milli> (returned - setAt).count());
        else
            std::fprintf (stderr, "render: %s: %s\n", render::toString (st), err.c_str());
        return kError;
    }
    out.addScalar ("ms", ms);
    out.addScalarInt ("threads_used", dbg.threadsUsed);
    out.addScalarInt ("est_bytes", render::estimateRenderBytes (render::shapeOf (L.in), L.opts, run.numThreads));
    const int64_t C = (int64_t) y.size();
    const int64_t M = C > 0 ? (int64_t) y[0].size() : 0;
    if (L.oneD && C == 1)
        out.addF64 ("y", y[0].data(), { M });
    else
    {
        std::vector<double> flat;
        flat.reserve ((size_t) (C * M));
        for (const auto& c : y)
            flat.insert (flat.end(), c.begin(), c.end());
        if (L.oneD)
            out.addF64 ("y", flat.data(), { M });
        else
            out.addF64 ("y", flat.data(), { C, M });
    }
    y = std::vector<std::vector<double>>();
    std::vector<int64_t> i0, i1, mcStatus, spKind;
    std::vector<uint8_t> proc, spProc, efHead, efCut;
    for (const auto& s : info.spans)
    {
        i0.push_back (s.i0);
        i1.push_back (s.i1);
        proc.push_back (s.processed ? 1 : 0);
    }
    out.add ("spans_i0", i0);
    out.add ("spans_i1", i1);
    out.addBool ("spans_processed", proc);
    out.add ("marks_f", info.marksF);
    out.addScalarInt ("n_marks_inserted", info.nMarksInserted);
    out.add ("bursts", info.bursts);
    std::vector<double> isl;
    for (const auto& s : info.islands)
    {
        isl.push_back (s.lo);
        isl.push_back (s.hi);
        isl.push_back (s.offset);
    }
    out.addF64 ("islands", isl.data(), { (int64_t) info.islands.size(), 3 });
    std::vector<double> syn;
    std::vector<int64_t> synCounts, gidx;
    for (const auto& s : info.synMarks)
    {
        syn.insert (syn.end(), s.begin(), s.end());
        synCounts.push_back ((int64_t) s.size());
    }
    for (const auto& g : info.grainIdx)
        gidx.insert (gidx.end(), g.begin(), g.end());
    out.add ("syn_marks", syn);
    out.add ("syn_counts", synCounts);
    out.add ("grain_idx", gidx);
    out.add ("end_offsets", info.endOffsets);
    out.addScalarInt ("n_wsola_frames", info.nWsolaFrames);
    out.addScalarInt ("n_searched_frames", info.nSearchedFrames);
    out.addScalarInt ("identity_samples", info.identitySamples);
    out.add ("eff_map_p", info.effMapP);
    out.add ("eff_map_q", info.effMapQ);
    out.addScalarInt ("n_monotone_fixes", info.nMonotoneFixes);
    out.addScalarInt ("n_plan_repairs", info.nPlanRepairs);
    out.addScalarInt ("n_nonfinite_input", info.nNonfiniteInput);
    out.addScalarInt ("out_start", info.outStart);
    out.addScalarInt ("out_len", info.outLen);
    out.addScalar ("lost_head_s", info.lostHeadS);
    out.addScalar ("lost_tail_s", info.lostTailS);
    out.addScalar ("lost_energy", info.lostEnergy);
    std::vector<double> mt0, mt1;
    std::vector<std::string> why;
    for (const auto& m : info.markCheck)
    {
        mt0.push_back (m.tFirst);
        mt1.push_back (m.tLast);
        mcStatus.push_back ((int64_t) m.status);
        why.push_back (m.reason);
    }
    out.add ("mc_t_first", mt0);
    out.add ("mc_t_last", mt1);
    out.add ("mc_status", mcStatus);
    out.addString ("mc_reason", joinReasons (why));
    out.addScalarInt ("n_marks_dropped", info.nMarksDropped);
    out.addScalarInt ("n_suspect_spans", info.nSuspectSpans);
    std::vector<double> st0, st1;
    for (const auto& s : info.splice)
    {
        st0.push_back (s.t0);
        st1.push_back (s.t1);
        spKind.push_back ((int64_t) s.kind);
        spProc.push_back (s.processed ? 1 : 0);
    }
    out.add ("splice_t0", st0);
    out.add ("splice_t1", st1);
    out.add ("splice_kind", spKind);
    out.addBool ("splice_processed", spProc);
    out.addScalar ("splice_s", info.spliceS);
    out.addScalar ("unmarked_voiced_s", info.unmarkedVoicedS);
    std::vector<double> efAt, efFade;
    for (const auto& e : info.edgeFades)
    {
        efHead.push_back (e.head ? 1 : 0);
        efCut.push_back (e.cut ? 1 : 0);
        efAt.push_back (e.atS);
        efFade.push_back (e.fadeS);
    }
    out.addBool ("ef_head", efHead);
    out.addBool ("ef_cut", efCut);
    out.add ("ef_at_s", efAt);
    out.add ("ef_fade_s", efFade);
    out.addScalarInt ("identity_path", info.identityPath ? 1 : 0);
    out.addScalar ("burst_level_db", info.burstLevelDb);
    out.addScalarInt ("widest_frame_half", info.widestFrameHalf);
    out.addScalarInt ("n_formant_grains", info.nFormantGrains);
    out.addScalarInt ("n_marks_extended", info.nMarksExtended);
    out.addScalarInt ("n_spans_joined", info.nSpansJoined);
    out.add ("shift_used", info.shiftUsed);
    // the path each voiced span / interval took: psola | copy (a mark span that needs no processing) |
    // tolerant-marks / tolerant-unmarked (the mark-tolerant path) | copy-tolerant (an interval that needs none)
    std::vector<std::string> paths;
    for (const auto& sp : info.spans)
        paths.push_back (sp.processed ? "psola" : "copy");
    for (const auto& sp : info.splice)
        paths.push_back (! sp.processed ? "copy-tolerant"
                                        : (sp.kind == render::SpliceKind::marks ? "tolerant-marks" : "tolerant-unmarked"));
    out.addString ("paths", joinReasons (paths));
    for (const auto& f : L.opts.fields())
        out.addScalar ("cfg_" + f.first, f.second);
    int64_t owStart = 0, owLen = 0;
    if (render::outputWindow (L.in.plan, L.in.sampleRate, L.in.x.numSamples, owStart, owLen))
    {
        out.addScalarInt ("ow_start", owStart);          // render.output_window (plan, sr, n)
        out.addScalarInt ("ow_len", owLen);
    }
    if (dbg.keep)
    {
        out.add ("dbg_qk", dbg.qk);
        out.add ("dbg_p_nom", dbg.pNom);
        out.add ("dbg_p_src", dbg.pSrc);
        out.add ("dbg_join_rho", dbg.joinRho);
        out.add ("dbg_lw", dbg.lw);
        out.add ("dbg_rw", dbg.rw);
        out.addBool ("dbg_searchable", dbg.searchable);
        out.addBool ("dbg_slow", dbg.slow);
        out.addBool ("dbg_nsel", dbg.nsel);
        out.addBool ("dbg_inwin", dbg.inwin);
        out.add ("dbg_g_src", dbg.gSrc);
        out.add ("dbg_g_dst", dbg.gDst);
        out.add ("dbg_g_L", dbg.gL);
        out.add ("dbg_g_R", dbg.gR);
        out.add ("dbg_g_G", dbg.gG);
        out.add ("dbg_g_rho", dbg.gRho);
        out.add ("dbg_g_ratio", dbg.gRatio);
        out.add ("dbg_g_cell", dbg.gCell);
        out.add ("dbg_fade_in", dbg.fadeIn);
        out.add ("dbg_fade_out", dbg.fadeOut);
        out.add ("dbg_span_harm", dbg.spanHarm);
        out.add ("dbg_h_K", dbg.hK);
        out.add ("dbg_h_rot", dbg.hRot);
        out.add ("dbg_h_noise", dbg.hNoise);
        out.add ("dbg_h_gate", dbg.hGate);
        out.add ("dbg_h_lev", dbg.hLev);
        out.add ("dbg_h_arc", dbg.hArc);
        out.add ("dbg_h_re", dbg.hHr);
        out.add ("dbg_h_im", dbg.hHi);
        out.add ("dbg_t_src", dbg.tSrc);
        out.add ("dbg_t_dst", dbg.tDst);
        out.add ("dbg_t_L", dbg.tL);
        out.add ("dbg_t_R", dbg.tR);
        out.add ("dbg_r_src", dbg.rSrc);
        out.add ("dbg_r_dst", dbg.rDst);
        out.add ("dbg_r_L", dbg.rL);
        out.add ("dbg_r_R", dbg.rR);
        out.add ("dbg_r_rate", dbg.rRate);
        out.add ("dbg_wN", dbg.wN);
        out.addBool ("dbg_copy_mask", dbg.copyMask);
        out.add ("dbg_firsts", dbg.firsts);
        out.add ("dbg_lead_out", dbg.leadOut);
        out.add ("dbg_splice_iv_a", dbg.spliceIvA);
        out.add ("dbg_splice_iv_b", dbg.spliceIvB);
        out.add ("dbg_splice_iv_kind", dbg.spliceIvKind);
        out.add ("dbg_splice_p", dbg.spliceP);
        for (const auto& stage : dbg.stageMs)
            out.addScalar ("ms_" + std::string (stage.first), stage.second);
    }
    return saveOutput (a.positional[1], out) ? kOk : kError;
}

NAZORI_DUMP_COMMAND (dumpOctaveSpans, "octave_spans",
                     "<in.nzd> <out.nzd> [--threads N] [--os-pow]: render.octave_spans (x, sr, marks, f0track, "
                     "voicing_frames, options, context_pre, context_post)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
    {
        std::fprintf (stderr, "usage: NazoriDump octave_spans <in.nzd> <out.nzd> [--threads N]\n");
        return kUsage;
    }
    io::ArrayDump in, out;
    if (! loadInput (a.positional[0], in))
        return kError;
    Loaded L;
    if (! load (in, L, false))
        return kError;
    in = io::ArrayDump();
    analysis::RunOptions run;
    run.numThreads = (int) a.getInt ("threads", 0);
    std::vector<render::OctaveSpan> spans;
    std::string err;
    Stopwatch sw;
    const render::RenderStatus st = render::octaveSpans (L.in, spans, L.opts, run, &err);
    const double ms = sw.ms();
    if (st != render::RenderStatus::ok)
    {
        std::fprintf (stderr, "octave_spans: %s: %s\n", render::toString (st), err.c_str());
        return kError;
    }
    std::vector<double> t0, t1, fold, per;
    std::vector<uint8_t> half;
    std::vector<int64_t> status;
    std::vector<std::string> why;
    for (const auto& s : spans)
    {
        t0.push_back (s.t0);
        t1.push_back (s.t1);
        half.push_back (s.half ? 1 : 0);
        fold.push_back (s.foldCents);
        per.push_back (s.periodS);
        status.push_back ((int64_t) s.status);
        why.push_back (s.reason);
    }
    out.addScalar ("ms", ms);
    out.addScalarInt ("est_bytes", render::estimateOctaveSpansBytes (render::shapeOf (L.in), L.opts, run.numThreads));
    out.add ("os_t0", t0);
    out.add ("os_t1", t1);
    out.addBool ("os_half", half);
    out.add ("os_fold_cents", fold);
    out.add ("os_period_s", per);
    out.add ("os_status", status);
    out.addString ("os_reason", joinReasons (why));
    return saveOutput (a.positional[1], out) ? kOk : kError;
}

//==============================================================================
// render_region: an edit from the old plan to the new one rendered as regions (core/render/RenderRegion.h).
// Input: everything 'render' reads (the take, its marks / F0 track / voicing frames / classes / context, the OLD plan
//   as out_time / shift_cents / step_s / edge_fade_s, the published window out_start / out_len, opt_* options), plus
//   energy (float64, features.energy: one value per 10 ms class frame), out_time_new / shift_cents_new (the new plan;
//   same step and edge fade), optional gain_db / gain_db_new and formant_cents / formant_cents_new (compared only),
//   the take-wide references when --old-full is not given (what an earlier call wrote: refs_bursts (int64; absent =
//   none), refs_voiced (float64 (k, 2)), refs_widest_frame_half, refs_burst_level_db), and region options reg_<name>
//   (float64 scalars, booleans 0 / 1): max_region_s, merge_gap_s, cut_max_energy, cut_identical_s, min_margin_s, fade_s,
//   max_grid_s, max_align_s, align_bursts, break_before_start, break_after_end, whole_units, require_refs; for
//   measurements use_level_ref / use_hm_ref / use_bursts_ref 0 (the sub-takes then use their own values; without the
//   bursts regionFor does not know the voiced intervals either), use_voiced_ref 0 (only the voiced intervals are not
//   known), use_take_context 0 (a sub-take at the take's edge gets none of the take's context). With
//   --old-full the references are TakeRefs::of (the old full render's RenderInfo), what the engine keeps; a missing
//   burst level (identity copy) comes from render::takeBurstLevelDb.
// Options: --threads N (RunOptions::numThreads of every render, default 1: the interactive lane's single worker),
//   --old-full (render the old plan in the published window: y_old, and y_splice = y_old with every patch spliced in),
//   --new-full (the new plan in the published window: y_new), --repeat R (each sub-take render R times, the best time
//   reported), --repeat-full R (the same for the full renders), --os-pow (np.power / ** of ucrtbase, as 'render'),
//   --hm (the N layer's frame half-width 'Hm' of every render, from RenderDebug: costs memory).
// Output: reach_s, output_reach_s, band_support (samples), changed_k0 / changed_k1, full_render_needed, reason, per
//   region reg_k_a, reg_k_b, reg_at_head, reg_at_tail, reg_out_start, reg_out_end, reg_fade_in, reg_fade_out,
//   reg_s0, reg_s1, reg_out_shift, reg_ctx_pre, reg_ctx_post, reg_aff_start_s, reg_aff_end_s, reg_ms (best render
//   time), reg_est_bytes (render::estimateRenderBytes of the sub-take), reg_samples (s1 - s0), reg_hm,
//   reg_own_level_db; patch (every region's window samples concatenated, (total,) or (channels, total) like x) with
//   patch_offsets; refs_* (the references the sub-takes used); with --old-full y_old, y_splice, ms_old_full,
//   burst_level_db_old, widest_frame_half_old, old_identity_path, est_bytes_full, hm_old; with --new-full y_new,
//   ms_new_full, burst_level_db_new, widest_frame_half_new, hm_new, and y_new_ref (the new plan rendered with the old
//   render's references) where its own widest frame half differs from the old render's. --dump-sub DIR writes each
//   sub-take's RenderInput as DIR/sub_<i>.nzd (a 'render' input). Exit codes as 'render'.
namespace
{
    double regionOpt (const io::ArrayDump& d, const char* name, double fallback)
    {
        return d.scalarF64 (std::string ("reg_") + name, fallback);
    }

    void addChannels (io::ArrayDump& out, const std::string& name, const std::vector<std::vector<double>>& y, bool oneD)
    {
        const int64_t C = (int64_t) y.size();
        const int64_t M = C > 0 ? (int64_t) y[0].size() : 0;
        if (oneD && C == 1)
        {
            out.addF64 (name, y[0].data(), { M });
            return;
        }
        std::vector<double> flat;
        flat.reserve ((size_t) (C * M));
        for (const auto& c : y)
            flat.insert (flat.end(), c.begin(), c.end());
        out.addF64 (name, flat.data(), { C, M });
    }

    /** render () timed best of 'repeat'; Hm from the debug arrays when asked. */
    render::RenderStatus timedRender (const render::RenderInput& in, std::vector<std::vector<double>>& y,
                                      render::RenderInfo& info, const render::RenderOptions& opts,
                                      const analysis::RunOptions& run, const render::RenderDebug& math, int repeat,
                                      bool hm, double& bestMs, int64_t& hmOut, std::string& err)
    {
        bestMs = std::numeric_limits<double>::infinity();
        hmOut = -1;
        render::RenderStatus st = render::RenderStatus::ok;
        for (int r = 0; r < std::max (1, repeat); ++r)
        {
            render::RenderDebug dbg = math;
            dbg.keep = hm && r == 0;
            Stopwatch sw;
            st = render::render (in, y, &info, opts, run, &err, &dbg);
            bestMs = std::min (bestMs, sw.ms());
            if (st != render::RenderStatus::ok)
                return st;
            if (dbg.keep)
            {
                double mx = 0.0;
                for (double v : dbg.lw)
                    mx = std::max (mx, v);
                for (double v : dbg.rw)
                    mx = std::max (mx, v);
                hmOut = (int64_t) std::ceil (mx);
            }
        }
        return st;
    }
} // namespace

NAZORI_DUMP_COMMAND (dumpRenderRegion, "render_region",
                     "<in.nzd> <out.nzd> [--threads N] [--old-full] [--new-full] [--repeat R] [--repeat-full R] "
                     "[--os-pow] [--hm]: region rendering of an edit from out_time / shift_cents to out_time_new / "
                     "shift_cents_new (RenderRegion.h, C++ only)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
    {
        std::fprintf (stderr, "usage: NazoriDump render_region <in.nzd> <out.nzd> [--threads N] [--old-full] "
                              "[--new-full] [--repeat R] [--repeat-full R] [--os-pow] [--hm]\n");
        return kUsage;
    }
    io::ArrayDump in, out;
    if (! loadInput (a.positional[0], in))
        return kError;
    Loaded L;
    if (! load (in, L, true))
        return kError;
    std::vector<double> energy, outNew, shiftNew, gainOld, gainNew, formOld, formNew;
    if (! in.getF64 ("energy", energy) || ! in.getF64 ("out_time_new", outNew) || ! in.getF64 ("shift_cents_new", shiftNew))
    {
        std::fprintf (stderr, "input 'energy' / 'out_time_new' / 'shift_cents_new' missing\n");
        return kError;
    }
    if (outNew.size() != shiftNew.size())
    {
        std::fprintf (stderr, "invalid argument: out_time_new and shift_cents_new differ in length\n");
        return kError;
    }
    // optional curves, each plan on its own (absent = none; the old plan's formant_cents was read by load ())
    const bool hasGainOld = in.getF64 ("gain_db", gainOld) && ! gainOld.empty();
    const bool hasGainNew = in.getF64 ("gain_db_new", gainNew) && ! gainNew.empty();
    const bool hasFormNew = in.getF64 ("formant_cents_new", formNew) && ! formNew.empty();
    if ((hasGainOld && gainOld.size() != L.outTime.size()) || (hasGainNew && gainNew.size() != outNew.size())
        || (hasFormNew && formNew.size() != outNew.size()))
    {
        std::fprintf (stderr, "invalid argument: gain / formant curves must have the plans' lengths\n");
        return kError;
    }
    (void) formOld;
    render::RegionOptions ro;
    ro.maxRegionSeconds = regionOpt (in, "max_region_s", ro.maxRegionSeconds);
    ro.mergeGapSeconds = regionOpt (in, "merge_gap_s", ro.mergeGapSeconds);
    ro.cutMaxEnergy = regionOpt (in, "cut_max_energy", ro.cutMaxEnergy);
    ro.cutIdenticalSeconds = regionOpt (in, "cut_identical_s", ro.cutIdenticalSeconds);
    ro.minMarginSeconds = regionOpt (in, "min_margin_s", ro.minMarginSeconds);
    ro.fadeSeconds = regionOpt (in, "fade_s", ro.fadeSeconds);
    ro.maxGridSeconds = regionOpt (in, "max_grid_s", ro.maxGridSeconds);
    ro.maxAlignSeconds = regionOpt (in, "max_align_s", ro.maxAlignSeconds);
    ro.alignBursts = regionOpt (in, "align_bursts", ro.alignBursts ? 1.0 : 0.0) != 0.0;
    ro.breakBeforeStart = regionOpt (in, "break_before_start", ro.breakBeforeStart ? 1.0 : 0.0) != 0.0;
    ro.breakAfterEnd = regionOpt (in, "break_after_end", ro.breakAfterEnd ? 1.0 : 0.0) != 0.0;
    ro.wholeUnits = regionOpt (in, "whole_units", ro.wholeUnits ? 1.0 : 0.0) != 0.0;
    ro.requireRefs = regionOpt (in, "require_refs", ro.requireRefs ? 1.0 : 0.0) != 0.0;
    // the take-wide references: from the old full render (--old-full), else from the inputs refs_burst_level_db,
    // refs_widest_frame_half, refs_bursts (what a previous call wrote as refs_*)
    const double levelIn = in.scalarF64 ("refs_burst_level_db", std::numeric_limits<double>::quiet_NaN());
    const int64_t hmIn = in.scalarI64 ("refs_widest_frame_half", 0);
    std::vector<int64_t> burstsIn;
    const bool burstsGiven = in.getI64 ("refs_bursts", burstsIn);
    std::vector<double> voicedIn;
    (void) in.getF64 ("refs_voiced", voicedIn);
    // experiments: reg_use_level_ref / reg_use_hm_ref / reg_use_bursts_ref 0 render the sub-takes with their own
    // values instead of the published (old) full render's
    const bool useLevel = regionOpt (in, "use_level_ref", 1.0) != 0.0;
    const bool useHm = regionOpt (in, "use_hm_ref", 1.0) != 0.0;
    const bool useBursts = regionOpt (in, "use_bursts_ref", 1.0) != 0.0;
    const bool useVoiced = regionOpt (in, "use_voiced_ref", 1.0) != 0.0;
    const bool useContext = regionOpt (in, "use_take_context", 1.0) != 0.0;
    in = io::ArrayDump();

    analysis::RunOptions run;
    run.numThreads = (int) a.getInt ("threads", 1);
    render::RenderDebug math;
    if (a.has ("os-pow") && ! osMath (math))
        return kError;
    const int repeat = (int) a.getInt ("repeat", 1);
    const int repeatFull = (int) a.getInt ("repeat-full", 1);
    const bool hm = a.has ("hm");

    render::PlanArrays oldP, newP;
    oldP.stepS = newP.stepS = L.in.plan.stepS;
    oldP.edgeFadeS = newP.edgeFadeS = L.in.plan.edgeFadeS;
    oldP.size = (int64_t) L.outTime.size();
    oldP.outTime = L.outTime.data();
    oldP.shiftCents = L.shift.data();
    newP.size = (int64_t) outNew.size();
    newP.outTime = outNew.data();
    newP.shiftCents = shiftNew.data();
    oldP.gainDb = hasGainOld ? gainOld.data() : nullptr;
    newP.gainDb = hasGainNew ? gainNew.data() : nullptr;
    oldP.formantCents = L.in.plan.formantCents;
    newP.formantCents = hasFormNew ? formNew.data() : nullptr;
    std::string err;
    // the old plan's full render: the published audio
    const int64_t pubStart = L.in.outStart;
    const int64_t pubLen = L.in.outLen < 0 ? L.in.x.numSamples : L.in.outLen;
    std::vector<std::vector<double>> yOld;
    render::RenderInfo infoOld;
    if (a.has ("old-full"))
    {
        double ms = 0.0;
        int64_t hmv = -1;
        const auto st = timedRender (L.in, yOld, infoOld, L.opts, run, math, repeatFull, hm, ms, hmv, err);
        if (st != render::RenderStatus::ok)
        {
            std::fprintf (stderr, "render_region: old full render: %s: %s\n", render::toString (st), err.c_str());
            return kError;
        }
        out.addScalar ("ms_old_full", ms);
        out.addScalar ("burst_level_db_old", infoOld.burstLevelDb);
        out.addScalarInt ("hm_old", hmv);
        out.addScalarInt ("old_identity_path", infoOld.identityPath ? 1 : 0);
        out.addScalarInt ("est_bytes_full", render::estimateRenderBytes (render::shapeOf (L.in), L.opts, run.numThreads));
        out.addScalarInt ("widest_frame_half_old", infoOld.widestFrameHalf);
    }
    // the references the engine keeps of the published render (TakeRefs::of its RenderInfo), or given
    render::TakeRefs refs;
    if (a.has ("old-full"))
        refs = render::TakeRefs::of (infoOld);
    else
    {
        refs.burstLevelDb = levelIn;
        refs.widestFrameHalf = hmIn;
        refs.haveBursts = burstsGiven;
        refs.bursts = burstsIn;
        for (size_t i = 0; i + 1 < voicedIn.size(); i += 2)
            refs.voiced.emplace_back (voicedIn[i], voicedIn[i + 1]);
    }
    if (std::isnan (refs.burstLevelDb) && useLevel)
    {
        // the published render ran no burst detector (the identity copy): the level from the take itself
        const auto st = render::takeBurstLevelDb (L.in, refs.burstLevelDb, L.opts, run, &err);
        if (st != render::RenderStatus::ok)
        {
            std::fprintf (stderr, "render_region: takeBurstLevelDb: %s: %s\n", render::toString (st), err.c_str());
            return kError;
        }
    }
    if (! useLevel)
        refs.burstLevelDb = std::numeric_limits<double>::quiet_NaN();
    if (! useHm)
        refs.widestFrameHalf = 0;
    if (! useBursts)
    {
        refs.haveBursts = false;
        refs.bursts.clear();
    }
    if (! useBursts || ! useVoiced)
        refs.voiced.clear();
    out.addScalar ("refs_burst_level_db", refs.burstLevelDb);
    out.addScalarInt ("refs_widest_frame_half", refs.widestFrameHalf);
    out.addScalarInt ("refs_have_bursts", refs.haveBursts ? 1 : 0);
    out.add ("refs_bursts", refs.bursts);
    std::vector<double> voicedOut;
    for (const auto& v : refs.voiced)
    {
        voicedOut.push_back (v.first);
        voicedOut.push_back (v.second);
    }
    out.addF64 ("refs_voiced", voicedOut.data(), { (int64_t) refs.voiced.size(), 2 });

    render::RegionTake rt;
    rt.take = &L.in;
    rt.energy = energy.data();
    rt.numEnergy = (int64_t) energy.size();
    rt.refs = &refs;
    Stopwatch swChoice;
    render::RegionChoice rc;
    if (! render::regionFor (oldP, newP, rt, rc, L.opts, ro, &err))
    {
        std::fprintf (stderr, "render_region: regionFor: %s\n", err.c_str());
        return kError;
    }
    out.addScalar ("ms_region_for", swChoice.ms());
    out.addScalar ("reach_s", render::reachSeconds (L.opts));
    out.addScalar ("output_reach_s", render::outputReachSeconds (L.opts));
    out.addScalarInt ("band_support", render::bandSupportSamples (L.opts, L.in.sampleRate));
    {
        std::vector<int64_t> k0, k1;
        for (const auto& g : rc.changed)
        {
            k0.push_back (g.k0);
            k1.push_back (g.k1);
        }
        out.add ("changed_k0", k0);
        out.add ("changed_k1", k1);
    }
    out.addScalarInt ("full_render_needed", rc.fullRenderNeeded ? 1 : 0);
    out.addString ("reason", rc.reason);

    // the regions
    const int C = L.in.x.numChannels;
    std::vector<int64_t> kA, kB, outS, outE, fIn, fOut, s0, s1, shift, cPre, cPost, est, nsmp, hmv, offs;
    std::vector<uint8_t> atH, atT;
    std::vector<double> affS, affE, ms, lvl;
    std::vector<std::vector<double>> patch ((size_t) C);
    std::vector<std::vector<std::vector<double>>> patches;
    for (render::Region r : rc.regions)
    {
        if (! useContext)
        {
            r.contextPre = std::max<int64_t> (0, r.contextPre);
            r.contextPost = std::max<int64_t> (0, r.contextPost);
        }
        render::SubTake sub;
        if (! render::cutSubTake (rt, newP, r, sub, &err))
        {
            std::fprintf (stderr, "render_region: cutSubTake: %s\n", err.c_str());
            return kError;
        }
        if (a.has ("dump-sub"))
        {
            // the sub-take's RenderInput as a 'render' input file (debugging): <dir>/sub_<i>.nzd
            io::ArrayDump sd;
            const render::RenderInput& si = sub.in;
            const int64_t ns = si.x.numSamples;
            auto chans = [&] (const render::AudioView& v, const char* name)
            {
                if (v.numSamples <= 0)
                    return;
                std::vector<float> f;
                std::vector<double> d;
                for (int c = 0; c < v.numChannels; ++c)
                    for (int64_t i = 0; i < v.numSamples; ++i)
                    {
                        if (v.channelsF != nullptr && v.channels == nullptr)
                            f.push_back (v.channelsF[c][i]);
                        else
                            d.push_back (v.at (c, i));
                    }
                const std::vector<int64_t> shape = L.oneD ? std::vector<int64_t> { v.numSamples }
                                                          : std::vector<int64_t> { v.numChannels, v.numSamples };
                if (! f.empty())
                    sd.addF32 (name, f.data(), shape);
                else
                    sd.addF64 (name, d.data(), shape);
            };
            chans (si.x, "x");
            (void) ns;
            sd.addScalar ("sr", si.sampleRate);
            std::vector<int64_t> mk;
            for (int64_t i = 0; i < si.numMarks; ++i)
                mk.push_back ((int64_t) si.marks[i]);
            if (si.fractionalMarks)
                sd.addF64 ("marks", si.marks, { si.numMarks });
            else
                sd.add ("marks", mk);
            sd.addScalarInt ("marks_fractional", si.fractionalMarks ? 1 : 0);
            if (si.f0.present())
            {
                sd.addScalar ("hop_s", si.f0.hopS);
                sd.addF64 ("f0_cents", si.f0.f0Cents, { si.f0.size });
                sd.addF64 ("voicing_prob", si.f0.voicingProb, { si.f0.size });
            }
            if (si.classes != nullptr)
                sd.addI8 ("classes", si.classes, { si.numClasses });
            sd.addScalar ("step_s", si.plan.stepS);
            sd.addF64 ("out_time", si.plan.outTime, { si.plan.size });
            sd.addF64 ("shift_cents", si.plan.shiftCents, { si.plan.size });
            if (si.plan.formantCents != nullptr)
                sd.addF64 ("formant_cents", si.plan.formantCents, { si.plan.size });
            sd.addScalar ("edge_fade_s", si.plan.edgeFadeS);
            sd.addScalarInt ("out_start", si.outStart);
            sd.addScalarInt ("out_len", si.outLen);
            chans (si.contextPre, "context_pre");
            chans (si.contextPost, "context_post");
            sd.addScalar ("burst_level_ref_db", si.burstLevelRefDb);
            sd.addScalarInt ("widest_frame_half_ref", si.widestFrameHalfRef);
            if (si.bursts != nullptr)
                sd.addI64 ("bursts_given", si.bursts, { si.numBursts });
            if (si.takeAxes.outTime != nullptr)
            {
                sd.addF64 ("take_out_time", si.takeAxes.outTime, { si.plan.size });
                sd.addScalarInt ("take_grid_start", si.takeAxes.gridStart);
                sd.addScalarInt ("take_sample_start", si.takeAxes.sampleStart);
                sd.addScalarInt ("take_out_shift", si.takeAxes.outShift);
                sd.addScalarInt ("take_samples", si.takeAxes.takeSamples);
                sd.addScalarInt ("take_head_cut", si.takeAxes.headCut ? 1 : 0);
                sd.addScalarInt ("take_tail_cut", si.takeAxes.tailCut ? 1 : 0);
            }
            sd.addScalarInt ("sub_s0", sub.s0);
            sd.addScalarInt ("sub_out_shift", sub.outShift);
            saveOutput (a.get ("dump-sub") + "/sub_" + std::to_string (kA.size()) + ".nzd", sd);
        }
        std::vector<std::vector<double>> y;
        render::RenderInfo info;
        double best = 0.0;
        int64_t h = -1;
        const auto st = timedRender (sub.in, y, info, L.opts, run, math, repeat, hm, best, h, err);
        if (st != render::RenderStatus::ok)
        {
            std::fprintf (stderr, "render_region: sub-take render: %s: %s\n", render::toString (st), err.c_str());
            return kError;
        }
        kA.push_back (r.kA);
        kB.push_back (r.kB);
        atH.push_back (r.atHead ? 1 : 0);
        atT.push_back (r.atTail ? 1 : 0);
        outS.push_back (r.outStart);
        outE.push_back (r.outEnd);
        fIn.push_back (r.fadeIn);
        fOut.push_back (r.fadeOut);
        s0.push_back (r.s0);
        s1.push_back (r.s1);
        shift.push_back (r.outShift);
        cPre.push_back (r.contextPre);
        cPost.push_back (r.contextPost);
        affS.push_back (r.affectedStartS);
        affE.push_back (r.affectedEndS);
        ms.push_back (best);
        est.push_back (render::estimateRenderBytes (render::shapeOf (sub.in), L.opts, run.numThreads));
        nsmp.push_back (r.s1 - r.s0);
        hmv.push_back (h);
        lvl.push_back (info.burstLevelDb);
        offs.push_back (patch[0].size() > 0 ? (int64_t) patch[0].size() : 0);
        for (int c = 0; c < C; ++c)
            patch[(size_t) c].insert (patch[(size_t) c].end(), y[(size_t) c].begin(), y[(size_t) c].end());
        patches.push_back (std::move (y));
    }
    out.add ("reg_k_a", kA);
    out.add ("reg_k_b", kB);
    out.addBool ("reg_at_head", atH);
    out.addBool ("reg_at_tail", atT);
    out.add ("reg_out_start", outS);
    out.add ("reg_out_end", outE);
    out.add ("reg_fade_in", fIn);
    out.add ("reg_fade_out", fOut);
    out.add ("reg_s0", s0);
    out.add ("reg_s1", s1);
    out.add ("reg_out_shift", shift);
    out.add ("reg_ctx_pre", cPre);
    out.add ("reg_ctx_post", cPost);
    out.add ("reg_aff_start_s", affS);
    out.add ("reg_aff_end_s", affE);
    out.add ("reg_ms", ms);
    out.add ("reg_est_bytes", est);
    out.add ("reg_samples", nsmp);
    out.add ("reg_hm", hmv);
    out.add ("reg_own_level_db", lvl);
    out.add ("patch_offsets", offs);
    addChannels (out, "patch", patch, L.oneD);
    patch = std::vector<std::vector<double>>();

    if (a.has ("old-full"))
    {
        std::vector<std::vector<double>> ys = yOld;
        for (size_t i = 0; i < rc.regions.size(); ++i)
            for (int c = 0; c < C; ++c)
                render::splice (ys[(size_t) c].data(), pubStart, pubLen, patches[i][(size_t) c].data(), rc.regions[i]);
        addChannels (out, "y_old", yOld, L.oneD);
        yOld = std::vector<std::vector<double>>();
        addChannels (out, "y_splice", ys, L.oneD);
    }
    if (a.has ("new-full"))
    {
        render::RenderInput inNew = L.in;
        inNew.plan.outTime = outNew.data();
        inNew.plan.shiftCents = shiftNew.data();
        inNew.plan.size = (int64_t) outNew.size();
        inNew.plan.formantCents = newP.formantCents;
        std::vector<std::vector<double>> yNew;
        render::RenderInfo infoNew;
        double msNew = 0.0;
        int64_t hmNew = -1;
        const auto st = timedRender (inNew, yNew, infoNew, L.opts, run, math, repeatFull, hm, msNew, hmNew, err);
        if (st != render::RenderStatus::ok)
        {
            std::fprintf (stderr, "render_region: new full render: %s: %s\n", render::toString (st), err.c_str());
            return kError;
        }
        out.addScalar ("ms_new_full", msNew);
        out.addScalar ("burst_level_db_new", infoNew.burstLevelDb);
        out.addScalarInt ("hm_new", hmNew);
        out.addScalarInt ("widest_frame_half_new", infoNew.widestFrameHalf);
        addChannels (out, "y_new", yNew, L.oneD);
        // the new plan's full render with the old render's take-wide references, where those changed: what the
        // region choice alone is checked against (the change of a take-wide maximum moves the whole take)
        if (a.has ("old-full") && (infoNew.widestFrameHalf != infoOld.widestFrameHalf
                                   || ! (infoNew.burstLevelDb == infoOld.burstLevelDb)))
        {
            inNew.widestFrameHalfRef = infoOld.widestFrameHalf;
            inNew.burstLevelRefDb = infoOld.burstLevelDb;
            yNew = std::vector<std::vector<double>>();
            const auto st2 = timedRender (inNew, yNew, infoNew, L.opts, run, math, 1, false, msNew, hmNew, err);
            if (st2 != render::RenderStatus::ok)
            {
                std::fprintf (stderr, "render_region: new full render (old refs): %s: %s\n", render::toString (st2),
                              err.c_str());
                return kError;
            }
            addChannels (out, "y_new_ref", yNew, L.oneD);
        }
    }
    return saveOutput (a.positional[1], out) ? kOk : kError;
}
