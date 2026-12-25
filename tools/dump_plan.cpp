// NazoriDump subcommands of the plan port (core/plan); driven by tools/parity/check_plan.py. Contract
// (docs/port_plan.md):
//
//   plan <in.nzd> <out.nzd> [--cancel-after-ms T]
//                                    mirrors plan.build_plan (ref, tgt, alignment, params, tgt_offset_in_ref_s,
//                                    config, ref_octave, tgt_octave, ref_events, hold_edges) on the Python's own
//                                    analyses and alignment
//     in:  ref_f0_cents, ref_f0_hop_s, ref_duration_s, ref_n_samples, ref_sr          (the reference Analysis)
//          tgt_f0_cents, tgt_f0_hop_s, tgt_classes (int8), tgt_feat_hop_s, tgt_energy (for layers only)
//                                                                                   (the target Analysis)
//          al_step_s, al_tau, al_confidence, al_octave_offset_cents, al_rigid_cells (bool, optional: absent = no
//          debug['rigid_cells'])                                                    (the Alignment)
//          offset_s; p_<Params field> (p_flexibility a string, p_transpose_is_int 0 / 1: the Python value was an int);
//          cfg_<PlanConfig field> overrides (optional); ref_oct_* / tgt_oct_* (t0, t1, period_s, fold_cents arrays,
//          optional: absent = None); ref_events_t0 / ref_events_t1 (optional: absent or empty = None); hold_head,
//          hold_tail (default 0); debug_arrays (default 1); layers (default 0: PlanOptions::layers); repeat (default
//          1: best-of time in ms)
//     out: out_time, shift_cents, shift_slow, shift_fast, rigid, step_s, edge_fade_s; the scalar debug values under
//          their Python names (state and K_source, rigid_source, param_issues ('\n'-joined) as strings); phrases as
//          ph_*; edges as edges_present, edge_head_* / edge_tail_*; the debug arrays under their Python names plus the
//          Python locals (g_full, both, trusted, fold_t, fold_r, oct_err, gross, gross_median, valid0, valid1,
//          valid_rest, valid, far, other, on); params_used_*, cfg_* (the effective config); lay_* (the layers under
//          the names of edit.AutomaticLayers, lay_edges_present, lay_edge_head_* / lay_edge_tail_*); ms
//     exit 3 with the message when build_plan refuses the input (where the Python raises)
//     --cancel-after-ms T sets the cancel flag T ms after the call starts (from another thread); a cancelled call exits
//          3 with "plan: cancelled, latency L ms" (flag set -> return) on stderr
//
//   plan_kernel <in.nzd> <out.nzd>   one helper of plan.py on given arrays (kernel = its Python name); see the
//                                    dispatch below for each kernel's input / output names
//
// Exit codes: 0 ok, 1 usage, 3 error.
#include "DumpTool.h"

#include "../core/edit/EditTypes.h"
#include "../core/plan/Planner.h"
#include "../core/plan/PlannerParts.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <limits>
#include <string>
#include <thread>

using namespace nazori;
using namespace nazori::dumptool;
using namespace nazori::planner;

namespace
{
    std::vector<double> getVec (const io::ArrayDump& d, const std::string& name)
    {
        std::vector<double> v;
        d.getF64 (name, v);
        return v;
    }

    detail::Mask getMask (const io::ArrayDump& d, const std::string& name)
    {
        std::vector<int64_t> v;
        detail::Mask m;
        if (d.getI64 (name, v))
        {
            m.resize (v.size());
            for (size_t i = 0; i < v.size(); ++i)
                m[i] = v[i] != 0 ? 1 : 0;
        }
        return m;
    }

    std::vector<OctaveSpan> getSpans (const io::ArrayDump& d, const std::string& prefix, bool& present)
    {
        std::vector<OctaveSpan> s;
        present = d.has (prefix + "t0");
        if (! present)
            return s;
        const auto t0 = getVec (d, prefix + "t0"), t1 = getVec (d, prefix + "t1"), p = getVec (d, prefix + "period_s"),
                   f = getVec (d, prefix + "fold_cents");
        for (size_t i = 0; i < t0.size() && i < t1.size() && i < p.size() && i < f.size(); ++i)
            s.push_back ({ t0[i], t1[i], p[i], f[i] });
        return s;
    }

    std::vector<int8_t> getClasses (const io::ArrayDump& d, const std::string& name)
    {
        std::vector<int64_t> v;
        d.getI64 (name, v);
        std::vector<int8_t> c (v.size());
        for (size_t i = 0; i < v.size(); ++i)
            c[i] = (int8_t) v[i];
        return c;
    }

    void getConfig (const io::ArrayDump& d, PlanConfig& cfg)
    {
        for (const auto& f : cfg.fields())
            if (d.has ("cfg_" + f.first))
                cfg.set (f.first, d.scalarF64 ("cfg_" + f.first, f.second));
    }

    void addMask (io::ArrayDump& out, const std::string& name, const detail::Mask& m)
    {
        out.addBool (name, m);
    }

    void addEdge (io::ArrayDump& out, const std::string& p, const EdgeReport& e)
    {
        out.addScalar (p + "disp_before_ms", e.dispBeforeMs);
        out.addScalar (p + "silence_s", e.silenceS);
        out.addScalarInt (p + "in_sound", e.inSound ? 1 : 0);
        out.addScalar (p + "kappa", e.kappa);
        out.addScalar (p + "disp_after_ms", e.dispAfterMs);
        out.addScalar (p + "gap_s", e.gapS);
        out.addScalar (p + "lost_s", e.lostS);
        out.addScalar (p + "held_s", e.heldS);
    }

    void addParams (io::ArrayDump& out, const std::string& p, const Params& q)
    {
        out.addScalar (p + "timing_amount", q.timingAmount);
        out.addScalar (p + "pitch_amount", q.pitchAmount);
        out.addScalar (p + "detail", q.detail);
        out.addScalarInt (p + "octave_auto", q.octaveAuto ? 1 : 0);
        out.addScalar (p + "transpose_semitones", q.transposeSemitones);
        out.addScalarInt (p + "match_unison_only", q.matchUnisonOnly ? 1 : 0);
        out.addScalar (p + "max_shift_ms", q.maxShiftMs);
        out.addScalar (p + "timing_tolerance_ms", q.timingToleranceMs);
        out.addScalar (p + "pitch_tolerance_cents", q.pitchToleranceCents);
        out.addString (p + "flexibility", q.flexibility);
        out.addScalarInt (p + "protect", q.protect ? 1 : 0);
        out.addScalar (p + "fine_cents", q.fineCents);
    }
}

NAZORI_DUMP_COMMAND (dumpPlan, "plan", "<in.nzd> <out.nzd>: plan.build_plan on the Python's analyses, alignment, "
                                       "octave spans and params (docs/port_plan.md)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    io::ArrayDump in, out;
    if (! loadInput (a.positional[0], in))
        return kError;
    const char* need[] = { "ref_f0_cents", "ref_f0_hop_s", "tgt_f0_cents", "tgt_f0_hop_s", "tgt_classes",
                           "tgt_feat_hop_s", "al_tau", "al_confidence" };
    for (const char* n : need)
    {
        if (! in.has (n))
        {
            std::fprintf (stderr, "plan: input '%s' missing\n", n);
            return kError;
        }
    }
    // the reference / target analyses (what the plan reads)
    const std::vector<double> refF0 = getVec (in, "ref_f0_cents"), tgtF0 = getVec (in, "tgt_f0_cents");
    const std::vector<int8_t> classes = getClasses (in, "tgt_classes");
    const std::vector<double> energy = getVec (in, "tgt_energy");
    TakeInput ref, tgt;
    ref.f0 = { in.scalarF64 ("ref_f0_hop_s", 0.0025), refF0.data(), refF0.size() };
    ref.durationS = in.scalarF64 ("ref_duration_s", 0.0);
    ref.numSamples = in.scalarI64 ("ref_n_samples", 0);
    ref.sampleRate = in.scalarF64 ("ref_sr", 0.0);
    tgt.f0 = { in.scalarF64 ("tgt_f0_hop_s", 0.0025), tgtF0.data(), tgtF0.size() };
    tgt.durationS = in.scalarF64 ("tgt_duration_s", 0.0);
    tgt.numSamples = in.scalarI64 ("tgt_n_samples", 0);
    tgt.sampleRate = in.scalarF64 ("tgt_sr", 0.0);
    tgt.featureHopS = in.scalarF64 ("tgt_feat_hop_s", 0.01);
    tgt.classes = classes.data();
    tgt.numFrames = classes.size();
    tgt.energy = energy.size() == classes.size() ? energy.data() : nullptr;
    // the alignment
    const std::vector<double> tau = getVec (in, "al_tau"), conf = getVec (in, "al_confidence");
    const detail::Mask cells = getMask (in, "al_rigid_cells");
    AlignmentInput al;
    al.stepS = in.scalarF64 ("al_step_s", 0.001);
    al.tau = tau.data();
    al.size = tau.size();
    al.confidence = conf.data();
    al.confidenceSize = conf.size();
    al.octaveOffsetCents = in.scalarF64 ("al_octave_offset_cents", 0.0);
    al.hasRigidCells = in.has ("al_rigid_cells");
    al.rigidCells = cells.data();
    al.numRigidCells = cells.size();
    // params (common.Params fields; defaults where absent)
    Params p;
    p.timingAmount = in.scalarF64 ("p_timing_amount", p.timingAmount);
    p.pitchAmount = in.scalarF64 ("p_pitch_amount", p.pitchAmount);
    p.detail = in.scalarF64 ("p_detail", p.detail);
    p.octaveAuto = in.scalarI64 ("p_octave_auto", 1) != 0;
    p.transposeSemitones = in.scalarF64 ("p_transpose_semitones", 0.0);
    p.transposeGivenAsInt = in.scalarI64 ("p_transpose_is_int", 1) != 0;
    p.matchUnisonOnly = in.scalarI64 ("p_match_unison_only", 0) != 0;
    p.maxShiftMs = in.scalarF64 ("p_max_shift_ms", p.maxShiftMs);
    p.timingToleranceMs = in.scalarF64 ("p_timing_tolerance_ms", p.timingToleranceMs);
    p.pitchToleranceCents = in.scalarF64 ("p_pitch_tolerance_cents", p.pitchToleranceCents);
    if (in.has ("p_flexibility"))
        p.flexibility = in.getString ("p_flexibility");
    p.protect = in.scalarI64 ("p_protect", 1) != 0;
    p.fineCents = in.scalarF64 ("p_fine_cents", 0.0);
    // config overrides
    PlanConfig cfg;
    for (const auto& f : cfg.fields())
    {
        const std::string key = "cfg_" + f.first;
        if (! in.has (key))
            continue;
        std::string err;
        if (! cfg.set (f.first, in.scalarF64 (key, f.second), &err))
        {
            std::fprintf (stderr, "plan: %s\n", err.c_str());
            return kError;
        }
    }
    bool hasRefOct = false, hasTgtOct = false;
    const std::vector<OctaveSpan> refOct = getSpans (in, "ref_oct_", hasRefOct);
    const std::vector<OctaveSpan> tgtOct = getSpans (in, "tgt_oct_", hasTgtOct);
    PlanOptions opt;
    opt.debugArrays = in.scalarI64 ("debug_arrays", 1) != 0;
    opt.holdHead = in.scalarI64 ("hold_head", 0) != 0;
    opt.holdTail = in.scalarI64 ("hold_tail", 0) != 0;
    opt.layers = in.scalarI64 ("layers", 0) != 0;
    {
        const std::vector<double> e0 = getVec (in, "ref_events_t0"), e1 = getVec (in, "ref_events_t1");
        if (e0.size() != e1.size())
        {
            std::fprintf (stderr, "plan: ref_events_t0 and ref_events_t1 differ in length\n");
            return kError;
        }
        for (size_t i = 0; i < e0.size(); ++i)
            opt.refExtent.push_back ({ e0[i], e1[i] });
    }
    const int64_t repeat = std::max<int64_t> (1, in.scalarI64 ("repeat", 1));

    PlanResult res;
    std::string err;
    bool ok = false;
    double best = std::numeric_limits<double>::infinity();
    using Clock = std::chrono::steady_clock;
    const double cancelAfter = a.getDouble ("cancel-after-ms", -1.0);
    std::atomic<bool> cancel { false }, done { false };
    Clock::time_point setAt {};
    std::thread timer;
    if (cancelAfter >= 0.0)
        timer = std::thread ([&]
        {
            const auto until = Clock::now() + std::chrono::microseconds ((int64_t) (cancelAfter * 1000.0));
            while (! done.load() && Clock::now() < until)
                std::this_thread::yield();                          // (a sleep lasts up to 16 ms: the whole plan 120)
            setAt = Clock::now();
            cancel = true;
        });
    for (int64_t rep = 0; rep < repeat; ++rep)
    {
        Stopwatch sw;
        ok = buildPlan (ref, tgt, al, p, in.scalarF64 ("offset_s", 0.0), cfg, hasRefOct ? &refOct : nullptr,
                        hasTgtOct ? &tgtOct : nullptr, res, &err, opt, &cancel);
        best = std::min (best, sw.ms());
        if (! ok)
            break;
    }
    const auto returned = Clock::now();
    done = true;
    if (timer.joinable())
        timer.join();
    if (! ok && err == "plan: cancelled")
    {
        std::fprintf (stderr, "%s, latency %.2f ms\n", err.c_str(),
                      std::chrono::duration<double, std::milli> (returned - setAt).count());
        return kError;
    }
    if (! ok)
    {
        std::fprintf (stderr, "%s\n", err.c_str());
        return kError;
    }
    const PlanDebug& d = res.debug;
    out.addScalar ("ms", best);
    out.add ("out_time", res.outTime);
    out.add ("shift_cents", res.shiftCents);
    out.add ("shift_slow", res.shiftSlow);
    out.add ("shift_fast", res.shiftFast);
    addMask (out, "rigid", res.rigid);
    out.addScalar ("step_s", res.stepS);
    out.addScalar ("edge_fade_s", res.edgeFadeS);
    out.addScalarInt ("is_identity", res.isIdentity() ? 1 : 0);
    // scalars
    out.addString ("state", toString (d.state));
    out.addScalar ("matched_share", d.matchedShare);
    out.addScalar ("covered_share", d.coveredShare);
    out.addScalarInt ("n_sound_frames", d.nSoundFrames);
    out.addScalarInt ("n_covered_frames", d.nCoveredFrames);
    out.addScalar ("offset_s", d.offsetS);
    out.addScalar ("ref_extent_lo", d.refExtentLo);
    out.addScalar ("ref_extent_hi", d.refExtentHi);
    out.addScalarInt ("n_ref_extent_spans", d.nRefExtentSpans);
    out.addScalarInt ("n_phrases", (int64_t) d.phrases.size());
    {
        std::vector<int64_t> g0, g1, snd, cov;
        std::vector<double> cp, wp, t0, t1, sndS, covS;
        for (const auto& ph : d.phrases)
        {
            g0.push_back (ph.g0);
            g1.push_back (ph.g1);
            snd.push_back (ph.soundFrames);
            cov.push_back (ph.coveredFrames);
            cp.push_back (ph.conf);
            wp.push_back (ph.weight);
            t0.push_back (ph.t0);
            t1.push_back (ph.t1);
            sndS.push_back (ph.soundS);
            covS.push_back (ph.coveredS);
        }
        out.add ("ph_g0", g0);
        out.add ("ph_g1", g1);
        out.add ("ph_sound_frames", snd);
        out.add ("ph_covered_frames", cov);
        out.add ("ph_conf", cp);
        out.add ("ph_weight", wp);
        out.add ("ph_t0", t0);
        out.add ("ph_t1", t1);
        out.add ("ph_sound_s", sndS);
        out.add ("ph_covered_s", covS);
    }
    out.addScalarInt ("n_monotone_repairs", d.nMonotoneRepairs);
    out.addScalarInt ("n_slope_clamped", d.nSlopeClamped);
    out.addScalarInt ("n_weight_flattened", d.nWeightFlattened);
    out.addScalarInt ("limited_points", d.limitedPoints);
    out.addScalarInt ("hold_head", d.holdHead ? 1 : 0);
    out.addScalarInt ("hold_tail", d.holdTail ? 1 : 0);
    out.addScalarInt ("edges_present", d.edgesPresent ? 1 : 0);
    addEdge (out, "edge_head_", d.head);
    addEdge (out, "edge_tail_", d.tail);
    out.addScalar ("K_cents", d.K);
    out.addScalar ("K_octave_cents", d.kOctave);
    out.addString ("K_source", d.kSource);
    out.addScalar ("transpose_on_top_cents", d.transposeOnTopCents);
    out.addScalarInt ("n_both", d.nBoth);
    out.addScalarInt ("n_trusted", d.nTrusted);
    out.addScalarInt ("n_octave_err", d.nOctaveErr);
    out.addScalarInt ("n_gross_gated", d.nGrossGated);
    out.addScalarInt ("n_valid", d.nValid);
    out.addScalarInt ("n_octave_folded_tgt", d.nOctaveFoldedTgt);
    out.addScalarInt ("n_octave_folded_ref", d.nOctaveFoldedRef);
    out.addScalarInt ("n_short_run_points", d.nShortRunPoints);
    out.addScalarInt ("n_rest_points", d.nRestPoints);
    out.addScalarInt ("n_fragment_points", d.nFragmentPoints);
    out.addScalarInt ("n_intentional", d.nIntentional);
    out.addScalarInt ("n_ok", d.nOk);
    out.addScalarInt ("n_onset_holds", d.nOnsetHolds);
    out.addString ("rigid_source", d.rigidSource);
    {
        std::string issues;
        for (size_t i = 0; i < d.paramIssues.size(); ++i)
            issues += (i ? "\n" : "") + d.paramIssues[i];
        out.addString ("param_issues", issues);
        out.addScalarInt ("n_param_issues", (int64_t) d.paramIssues.size());
    }
    addParams (out, "params_used_", d.paramsUsed);
    for (const auto& f : cfg.fields())
        out.addScalar ("cfg_" + f.first, f.second);
    if (opt.debugArrays)
    {
        out.add ("weight_timing", d.weightTiming);
        out.add ("d_wanted", d.dWanted);
        out.add ("d_weighted", d.dWeighted);
        out.add ("d_rigid", d.dRigid);
        out.add ("g_limited", d.gLimited);
        out.add ("c_tgt", d.cTgt);
        out.add ("r_ref", d.rRef);
        out.add ("ds", d.ds);
        out.add ("weight_pitch", d.weightPitch);
        addMask (out, "ok", d.ok);
        out.add ("g_full", d.gFull);
        addMask (out, "both", d.both);
        addMask (out, "trusted", d.trusted);
        addMask (out, "fold_t", d.foldT);
        addMask (out, "fold_r", d.foldR);
        addMask (out, "oct_err", d.octErr);
        addMask (out, "gross", d.gross);
        out.add ("gross_median", d.grossMedian);
        addMask (out, "valid0", d.valid0);
        addMask (out, "valid1", d.validShort);
        addMask (out, "valid_rest", d.validRest);
        addMask (out, "valid", d.valid);
        addMask (out, "far", d.far);
        addMask (out, "other", d.other);
        addMask (out, "on", d.on);
    }
    if (res.layers != nullptr)
    {
        const edit::AutomaticLayers& L = *res.layers;
        out.add ("lay_g_full", L.gFull);
        out.add ("lay_lo", L.lo);
        out.add ("lay_hi", L.hi);
        addMask (out, "lay_rigid", L.rigid);
        addMask (out, "lay_rigid_step", L.rigidStep);
        out.add ("lay_step_class", L.stepClass);
        out.add ("lay_slow", L.slow);
        out.add ("lay_fast", L.fast);
        out.add ("lay_wp", L.wp);
        addMask (out, "lay_ok", L.ok);
        addMask (out, "lay_voiced_t", L.voicedT);
        out.add ("lay_c", L.c);
        out.add ("lay_r", L.r);
        out.add ("lay_energy", L.energy);
        out.add ("lay_classes", L.classes);
        out.addScalar ("lay_step", L.step);
        out.addScalarInt ("lay_n", (int64_t) L.n);
        out.addScalar ("lay_feat_hop", L.featHop);
        out.addScalar ("lay_K", L.K);
        out.addScalarInt ("lay_gated", L.gated ? 1 : 0);
        out.addString ("lay_state", toString (L.state));
        out.addScalarInt ("lay_no_reference", L.noReference ? 1 : 0);
        out.addScalarInt ("lay_consistent", L.consistent() ? 1 : 0);
        out.addScalarInt ("lay_edges_present", L.edgesPresent ? 1 : 0);
        addEdge (out, "lay_edge_head_", L.edgeHead);
        addEdge (out, "lay_edge_tail_", L.edgeTail);
    }
    return saveOutput (a.positional[1], out) ? kOk : kError;
}

NAZORI_DUMP_COMMAND (dumpPlanKernel, "plan_kernel", "<in.nzd> <out.nzd>: one helper of plan.py (kernel = its Python "
                                                     "name; tools/dump_plan.cpp lists the inputs)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    io::ArrayDump in, out;
    if (! loadInput (a.positional[0], in))
        return kError;
    const std::string k = in.getString ("kernel");
    Stopwatch sw;
    if (k == "median_per_run")                     // x, valid, n -> y
    {
        const auto x = getVec (in, "x");
        const auto v = getMask (in, "valid");
        out.add ("y", detail::medianPerRun (x.data(), v, in.scalarI64 ("n", 1)));
    }
    else if (k == "_octave_err_flags")             // e, ok, half, stride, thr -> y
    {
        const auto e = getVec (in, "e");
        out.addBool ("y", detail::octaveErrFlags (e, getMask (in, "ok"), in.scalarI64 ("half", 0),
                                                  in.scalarI64 ("stride", 1), in.scalarF64 ("thr", 0.0)));
    }
    else if (k == "monotone_repair")               // u, step, min_slope -> y, changed
    {
        auto u = getVec (in, "u");
        const int64_t ch = detail::monotoneRepair (u, in.scalarF64 ("step", 0.001), in.scalarF64 ("min_slope", 0.02));
        out.add ("y", u);
        out.addScalarInt ("changed", ch);
    }
    else if (k == "slope_clamp")                   // u, lo, hi, step -> y, changed
    {
        auto u = getVec (in, "u");
        const int64_t ch = detail::slopeClamp (u, getVec (in, "lo"), getVec (in, "hi"), in.scalarF64 ("step", 0.001));
        out.add ("y", u);
        out.addScalarInt ("changed", ch);
    }
    else if (k == "fill_gaps")                     // shift, valid, hold_gap_s, ramp_s, step -> y
    {
        out.add ("y", detail::fillGaps (getVec (in, "shift"), getMask (in, "valid"), in.scalarF64 ("hold_gap_s", 0.08),
                                        in.scalarF64 ("ramp_s", 0.06), in.scalarF64 ("step", 0.001)));
    }
    else if (k == "hann_per_run" || k == "box_per_run")   // x, valid, n -> y
    {
        const auto x = getVec (in, "x");
        const auto v = getMask (in, "valid");
        const int64_t n = in.scalarI64 ("n", 1);
        out.add ("y", k == "hann_per_run" ? detail::hannPerRun (x.data(), v, n) : detail::boxPerRun (x.data(), v, n));
    }
    else if (k == "deadzone_knee" || k == "soft_limit")  // x, p, knee -> y
    {
        const auto x = getVec (in, "x");
        std::vector<double> y (x.size());
        if (k == "deadzone_knee")
            detail::deadzoneKnee (x.data(), x.size(), in.scalarF64 ("p", 0.0), in.scalarF64 ("knee", 0.5), y.data());
        else
            detail::softLimit (x.data(), x.size(), in.scalarF64 ("p", 0.0), in.scalarF64 ("knee", 0.6), y.data());
        out.add ("y", y);
    }
    else if (k == "drop_short_runs")               // mask, n_min, container (optional) -> y
    {
        const auto m = getMask (in, "mask");
        const auto c = getMask (in, "container");
        out.addBool ("y", detail::dropShortRuns (m, in.scalarI64 ("n_min", 0), in.has ("container") ? &c : nullptr));
    }
    else if (k == "drop_inconsistent_fragments")   // valid, container, ds, c, margin -> y, n
    {
        int64_t nd = 0;
        out.addBool ("y", detail::dropInconsistentFragments (getMask (in, "valid"), getMask (in, "container"),
                                                             getVec (in, "ds"), getVec (in, "c"),
                                                             in.scalarF64 ("margin", 200.0), nd));
        out.addScalarInt ("n", nd);
    }
    else if (k == "onset_hold")                    // shift, voiced, n_hold -> y, n
    {
        auto s = getVec (in, "shift");
        const int64_t n = detail::onsetHold (s, getMask (in, "voiced"), in.scalarI64 ("n_hold", 0));
        out.add ("y", s);
        out.addScalarInt ("n", n);
    }
    else if (k == "pitch_level")                   // r, c, valid, voiced, max_c -> ds, far
    {
        std::vector<double> ds;
        detail::Mask far;
        detail::pitchLevel (getVec (in, "r"), getVec (in, "c"), getMask (in, "valid"), getMask (in, "voiced"),
                            in.scalarF64 ("max_c", 400.0), ds, far);
        out.add ("ds", ds);
        out.addBool ("far", far);
    }
    else if (k == "octave_offset")                 // x, border_c -> y
    {
        auto x = getVec (in, "x");
        for (double& v : x)
            v = detail::octaveOffset (v, in.scalarF64 ("border_c", 900.0));
        out.add ("y", x);
    }
    else if (k == "drop_isolated")                 // f0_cents, hop_s -> y, changed
    {
        const auto cents = getVec (in, "f0_cents");
        std::vector<double> y;
        const bool changed = detail::dropIsolated ({ in.scalarF64 ("hop_s", 0.0025), cents.data(), cents.size() }, y);
        out.add ("y", changed ? y : cents);
        out.addScalarInt ("changed", changed ? 1 : 0);
    }
    else if (k == "drop_rejected_rests")           // valid, rejected, voiced, n_min -> y
    {
        out.addBool ("y", detail::dropRejectedRests (getMask (in, "valid"), getMask (in, "rejected"),
                                                     getMask (in, "voiced"), in.scalarI64 ("n_min", 0)));
    }
    else if (k == "other_notes")                   // ok, far, voiced, step -> y
    {
        out.addBool ("y", detail::otherNotes (getMask (in, "ok"), getMask (in, "far"), getMask (in, "voiced"),
                                              in.scalarF64 ("step", 0.001)));
    }
    else if (k == "hold_voiced")                   // y, ok, voiced, hold_gap_s, step -> y, on
    {
        detail::Mask on;
        out.add ("y", detail::holdVoiced (getVec (in, "y"), getMask (in, "ok"), getMask (in, "voiced"),
                                          in.scalarF64 ("hold_gap_s", 0.08), in.scalarF64 ("step", 0.001), on));
        out.addBool ("on", on);
    }
    else if (k == "compose_shift")                 // slow, fast, s_P, D (arrays), snap_cents -> y
    {
        const auto slow = getVec (in, "slow"), fast = getVec (in, "fast"), sP = getVec (in, "s_P"), D = getVec (in, "D");
        std::vector<double> y (slow.size());
        for (size_t i = 0; i < y.size(); ++i)
            y[i] = composeShift (slow[i], fast[i], sP[i], D[i], in.scalarF64 ("snap_cents", 0.01));
        out.add ("y", y);
    }
    else if (k == "timing_weights")                // conf, classes, feat_hop_s, cfg_*, extent (2 values, optional),
    {                                              //   ref_events_t0 / _t1 (optional) -> W, ph_*, share, sound, covered
        const auto conf = getVec (in, "conf"), ext = getVec (in, "extent");
        const auto e0 = getVec (in, "ref_events_t0"), e1 = getVec (in, "ref_events_t1");
        const auto cls = getClasses (in, "classes");
        PlanConfig cfg;
        getConfig (in, cfg);
        std::vector<ExtentSpan> ev;
        for (size_t i = 0; i < e0.size() && i < e1.size(); ++i)
            ev.push_back ({ e0[i], e1[i] });
        const detail::ExtentUnion u = detail::ExtentUnion::make (ev);
        std::vector<double> W;
        std::vector<PlanPhrase> ph;
        double share = 0.0;
        int64_t sound = 0, covered = 0;
        detail::timingWeights (conf, cls.data(), cls.size(), in.scalarF64 ("feat_hop_s", 0.01), cfg, ext.size() == 2,
                               ext.size() == 2 ? ext[0] : 0.0, ext.size() == 2 ? ext[1] : 0.0, 0.001, W, ph, share,
                               sound, covered, in.has ("ref_events_t0") ? &u : nullptr);
        std::vector<int64_t> g0, g1, snd, cov;
        std::vector<double> cp, wp;
        for (const auto& p : ph)
        {
            g0.push_back (p.g0);
            g1.push_back (p.g1);
            snd.push_back (p.soundFrames);
            cov.push_back (p.coveredFrames);
            cp.push_back (p.conf);
            wp.push_back (p.weight);
        }
        out.add ("W", W);
        out.add ("ph_g0", g0);
        out.add ("ph_g1", g1);
        out.add ("ph_sound_frames", snd);
        out.add ("ph_covered_frames", cov);
        out.add ("ph_conf", cp);
        out.add ("ph_weight", wp);
        out.addScalar ("share", share);
        out.addScalarInt ("sound", sound);
        out.addScalarInt ("covered", covered);
    }
    else if (k == "weighted_displacement")         // d, W, step, min_slope, ph_g0, ph_g1, fade_s -> d_w, d_rig, n
    {
        std::vector<int64_t> g0, g1;
        in.getI64 ("ph_g0", g0);
        in.getI64 ("ph_g1", g1);
        std::vector<PlanPhrase> ph (std::min (g0.size(), g1.size()));
        for (size_t i = 0; i < ph.size(); ++i)
        {
            ph[i].g0 = g0[i];
            ph[i].g1 = g1[i];
        }
        std::vector<double> dW, dRig;
        int64_t n = 0;
        detail::weightedDisplacement (getVec (in, "d"), getVec (in, "W"), in.scalarF64 ("step", 0.001),
                                      in.scalarF64 ("min_slope", 0.02), ph, in.scalarF64 ("fade_s", 1.5), dW, dRig, n);
        out.add ("d_w", dW);
        out.add ("d_rig", dRig);
        out.addScalarInt ("n", n);
    }
    else if (k == "silent_steps")                  // classes, feat_hop_s, n -> y
    {
        const auto cls = getClasses (in, "classes");
        out.addBool ("y", detail::silentSteps (cls.data(), cls.size(), in.scalarF64 ("feat_hop_s", 0.01),
                                               (size_t) in.scalarI64 ("n", 0)));
    }
    else if (k == "slope_bounds")                  // tau, rigid, classes, feat_hop_s, step, limits (4 values) -> lo, hi
    {
        const auto tau = getVec (in, "tau"), lim = getVec (in, "limits");
        const auto cls = getClasses (in, "classes");
        std::vector<double> lo, hi;
        detail::slopeBounds (tau.data(), tau.size(), getMask (in, "rigid"), cls.data(), cls.size(),
                             in.scalarF64 ("feat_hop_s", 0.01), in.scalarF64 ("step", 0.001), lim.at (0), lim.at (1),
                             lim.at (2), lim.at (3), lo, hi);
        out.add ("lo", lo);
        out.add ("hi", hi);
    }
    else if (k == "hold_sound")                    // u, lo, silent, step, hold_head, hold_tail, sound_slope -> y, head, tail
    {
        auto u = getVec (in, "u");
        double head = 0.0, tail = 0.0;
        detail::holdSound (u, getVec (in, "lo"), getMask (in, "silent"), in.scalarF64 ("step", 0.001),
                           in.scalarI64 ("hold_head", 0) != 0, in.scalarI64 ("hold_tail", 0) != 0,
                           in.scalarF64 ("sound_slope", 0.8), head, tail);
        out.add ("y", u);
        out.addScalar ("head", head);
        out.addScalar ("tail", tail);
    }
    else if (k == "pin_edges")                     // disp, classes, feat_hop_s, step, cfg_* -> y, edge_*
    {
        auto disp = getVec (in, "disp");
        const auto cls = getClasses (in, "classes");
        PlanConfig cfg;
        getConfig (in, cfg);
        EdgeReport h, t;
        if (! detail::pinEdges (disp, cls.data(), cls.size(), in.scalarF64 ("feat_hop_s", 0.01),
                                in.scalarF64 ("step", 0.001), cfg, h, t))
        {
            std::fprintf (stderr, "pin_edges: IndexError\n");
            return kError;
        }
        out.add ("y", disp);
        addEdge (out, "edge_head_", h);
        addEdge (out, "edge_tail_", t);
    }
    else if (k == "fold_octave_spans")             // cents, times, oct_* -> y, n
    {
        auto cents = getVec (in, "cents");
        bool present = false;
        const auto spans = getSpans (in, "oct_", present);
        const int64_t n = detail::foldOctaveSpans (cents, getVec (in, "times"), spans);
        out.add ("y", cents);
        out.addScalarInt ("n", n);
    }
    else if (k == "validate_params")               // p_* -> params_used_*, param_issues
    {
        Params p;
        p.timingAmount = in.scalarF64 ("p_timing_amount", p.timingAmount);
        p.pitchAmount = in.scalarF64 ("p_pitch_amount", p.pitchAmount);
        p.detail = in.scalarF64 ("p_detail", p.detail);
        p.octaveAuto = in.scalarI64 ("p_octave_auto", 1) != 0;
        p.transposeSemitones = in.scalarF64 ("p_transpose_semitones", 0.0);
        p.transposeGivenAsInt = in.scalarI64 ("p_transpose_is_int", 1) != 0;
        p.matchUnisonOnly = in.scalarI64 ("p_match_unison_only", 0) != 0;
        p.maxShiftMs = in.scalarF64 ("p_max_shift_ms", p.maxShiftMs);
        p.timingToleranceMs = in.scalarF64 ("p_timing_tolerance_ms", p.timingToleranceMs);
        p.pitchToleranceCents = in.scalarF64 ("p_pitch_tolerance_cents", p.pitchToleranceCents);
        if (in.has ("p_flexibility"))
            p.flexibility = in.getString ("p_flexibility");
        p.protect = in.scalarI64 ("p_protect", 1) != 0;
        p.fineCents = in.scalarF64 ("p_fine_cents", 0.0);
        std::vector<std::string> issues;
        const Params q = validateParams (p, &issues);
        addParams (out, "params_used_", q);
        std::string s;
        for (size_t i = 0; i < issues.size(); ++i)
            s += (i ? "\n" : "") + issues[i];
        out.addString ("param_issues", s);
    }
    else if (k == "float_repr")                    // x -> repr ('\n'-joined)
    {
        std::string s;
        const auto x = getVec (in, "x");
        for (size_t i = 0; i < x.size(); ++i)
            s += (i ? "\n" : "") + pythonFloatRepr (x[i]);
        out.addString ("repr", s);
    }
    else
    {
        std::fprintf (stderr, "plan_kernel: unknown kernel '%s'\n", k.c_str());
        return kError;
    }
    out.addScalar ("ms", sw.ms());
    return saveOutput (a.positional[1], out) ? kOk : kError;
}
