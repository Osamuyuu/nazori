// NazoriDump subcommands of the features / alignment port (core/analysis/Features, core/align); driven by
// tools/parity/check_align.py. Contract (docs/port_align.md):
//
//   features <in.wav> <f0.nzd> <out.nzd>            mirrors features.compute (x, sr, f0track) + features.coarsen
//   features <in.nzd> <out.nzd>                     the same with the audio in the dump: x ((n,) or (channels, n)), sr
//            f0.nzd / in.nzd: f0_cents, voicing_prob (float64), hop_s (the Python F0 track: the features are tested
//            alone, independent of the F0 port); optional first, count: features.compute_part (x, sr, f0, first, count)
//            out: envelope (n, 40: relative mel band powers), onset (n, 3), energy (the frame level), voiced (bool),
//                 semitones, slope, classes (int8), floor, hop_s, the coarse copy under coarse_*, own_energy (the
//                 normalised energy the classes were made with), noise_bound (40), view_floor, non_finite_samples,
//                 silenced_frames, ms, ms_coarsen; with first / count these are the part's and wide_* is the whole's
//
//   pair_view <in.nzd> <out.nzd>                    mirrors features.pair_floor (ft, fr, mask) + pair_view of both
//            in: the two takes' features as t_feat_* / r_feat_* (as align's feat_*), optional mask (default 4.0)
//            out: band, has_energy, energy (the floor), the info fields info_<name> (NaN for None), and the two views
//                 under t_* / r_* (envelope (n, 12), onset, energy, voiced, semitones, slope, classes), ms
//
//   align <in.nzd> <out.nzd>                        mirrors align.align
//            in: offset_s, method (string), slope_lo / slope_hi (default 0.67 / 1.5), protect (default 1),
//            cfg_<python name> scalars (AlignConfig overrides), ref_events ((k, 2): the reference's events in target
//            time; absent: None), and per take (prefix ref_ / tgt_, with a context also wide_ and the scalar first)
//            its features (feat_envelope, feat_onset, feat_energy, feat_voiced, feat_semitones, feat_slope,
//            feat_classes, feat_hop_s, feat_floor), n_samples and sr.
//            Optional (parity): the pair views to use in step 0 as <take>_pv_feat_* (the Python's,
//            aligner::ViewOverride; both takes or neither), and wide_pv_feat_* / wide_ref_pv_feat_* for the second run
//            Options: --slope-lo x --slope-hi x --no-protect --cfg name=value (repeatable)
//            out: tau, confidence, octave_offset_cents, coarse_i/j, fine_i/j, frame_ref_time, ph_* (debug['phrases']),
//                 rigid_cells, matched, defined, uncovered, at_edge, evid, column, path, kappa (align._Match),
//                 reference_silent, target_silent, noise_present and noise_<name> (debug['noise'], NaN for None),
//                 context_present and context_<name> (debug['context']), the two views as the costs read them under
//                 pv_tgt_* / pv_ref_*, the scalar debug values under their Python names, warnings / reason (strings),
//                 the effective config cfg_<python name> (AlignConfig::fields), ms (align only) and the stages' ms_*
//
//   align_dtw, align_kernels, solve_chain, fit_map, sample_f0: single functions, see each command
//
// Exit codes: 0 ok, 1 usage, 2 not implemented (features without an F0 track: computing F0 is the F0 port's job), 3 error.
#include "DumpTool.h"
#include "WavFile.h"

#include "../core/align/Align.h"
#include "../core/align/AlignInternal.h"
#include "../core/align/TimeMap.h"
#include "../core/analysis/Features.h"
#include "../core/dsp/Common.h"
#include "../core/dsp/Numeric.h"

#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>

using namespace nazori;
using namespace nazori::dumptool;

namespace
{
    /** Audio of one take as float64 mono (common.mono for several channels) and its rate. */
    struct Audio
    {
        std::vector<double> x;
        double sr = 0.0;
        int64_t numSamples = 0;
    };

    bool readWav (const std::string& path, Audio& a)
    {
        wav::Audio w;
        std::string err;
        if (! wav::read (path, w, err))
        {
            std::fprintf (stderr, "%s\n", err.c_str());
            return false;
        }
        std::vector<const float*> ch;
        for (const auto& c : w.channels)
            ch.push_back (c.data());
        a.x = dsp::monoMix (ch.data(), (int) ch.size(), w.numSamples());
        a.sr = w.sampleRate;
        a.numSamples = w.numSamples();
        return true;
    }

    /** x ((n,) or (channels, n)) and sr from a dump, under an optional prefix. */
    bool audioFromDump (const io::ArrayDump& d, const std::string& prefix, Audio& a)
    {
        std::vector<double> x;
        std::vector<int64_t> shape;
        if (! d.getF64 (prefix + "x", x, &shape))
            return false;
        a.sr = d.scalarF64 (prefix + "sr", 0.0);
        if (shape.size() == 2)
        {
            const int numCh = (int) shape[0];
            const int64_t n = shape[1];
            std::vector<const double*> ch;
            for (int c = 0; c < numCh; ++c)
                ch.push_back (x.data() + (size_t) c * (size_t) n);
            a.x = dsp::monoMix (ch.data(), numCh, n);
            a.numSamples = n;
        }
        else
        {
            a.x = std::move (x);
            a.numSamples = (int64_t) a.x.size();
        }
        return true;
    }

    struct F0Arrays
    {
        std::vector<double> cents, vp;
        double hop = 0.0025;
        analysis::F0View view() const
        {
            analysis::F0View v;
            v.hopS = hop;
            v.f0Cents = cents.data();
            v.voicingProb = vp.data();
            v.size = cents.size();
            return v;
        }
    };

    /** The F0 track (f0_cents, voicing_prob, hop_s) under a prefix; false if missing. */
    bool f0FromDump (const io::ArrayDump& d, const std::string& prefix, F0Arrays& f)
    {
        if (! d.getF64 (prefix + "f0_cents", f.cents) || ! d.getF64 (prefix + "voicing_prob", f.vp))
            return false;
        f.hop = d.scalarF64 (prefix + "hop_s", 0.0025);
        return f.cents.size() == f.vp.size();
    }

    void addFeatures (io::ArrayDump& out, const std::string& prefix, const analysis::Features& f)
    {
        if (f.n == 0)
            return;
        const int64_t n = (int64_t) f.n;
        const int64_t ce = n > 0 ? (int64_t) f.envelope.size() / n : analysis::kNCeps;
        const int64_t co = n > 0 ? (int64_t) f.onset.size() / n : analysis::kNOnsetBands;
        out.addF64 (prefix + "envelope", f.envelope.data(), { n, ce });
        out.addF64 (prefix + "onset", f.onset.data(), { n, co });
        out.add (prefix + "energy", f.energy);
        out.addBool (prefix + "voiced", f.voiced);
        out.add (prefix + "semitones", f.semitones);
        out.add (prefix + "slope", f.slope);
        out.add (prefix + "classes", f.classes);
        out.addScalar (prefix + "hop_s", f.hopS);
        out.addScalar (prefix + "floor", f.floor);
    }

    /** Python features of one take from the dump (prefix + "feat_..."); false if absent / inconsistent. */
    bool featuresFromDump (const io::ArrayDump& d, const std::string& p, analysis::Features& f)
    {
        std::vector<double> env, on, en, st, sl;
        std::vector<int64_t> vo, cl, shapeE, shapeO;
        if (! d.getF64 (p + "feat_envelope", env, &shapeE) || ! d.getF64 (p + "feat_onset", on, &shapeO)
            || ! d.getF64 (p + "feat_energy", en) || ! d.getI64 (p + "feat_voiced", vo)
            || ! d.getF64 (p + "feat_semitones", st) || ! d.getF64 (p + "feat_slope", sl)
            || ! d.getI64 (p + "feat_classes", cl))
            return false;
        const size_t n = en.size();
        if (shapeE.size() != 2 || shapeO.size() != 2 || (size_t) shapeE[0] != n || (size_t) shapeO[0] != n
            || vo.size() != n || st.size() != n || sl.size() != n || cl.size() != n)
            return false;
        f.hopS = d.scalarF64 (p + "feat_hop_s", 0.010);
        f.floor = d.scalarF64 (p + "feat_floor", std::numeric_limits<double>::quiet_NaN());
        f.n = n;
        f.envelope = std::move (env);
        f.onset = std::move (on);
        f.energy = std::move (en);
        f.voiced.resize (n);
        f.classes.resize (n);
        for (size_t i = 0; i < n; ++i)
        {
            f.voiced[i] = vo[i] != 0;
            f.classes[i] = (int8_t) cl[i];
        }
        f.semitones = std::move (st);
        f.slope = std::move (sl);
        return true;
    }

    int needF0 (const char* cmd)
    {
        std::printf ("%s: not implemented without an F0 track (pass f0_cents / voicing_prob / hop_s: computing F0 is "
                     "the F0 port's job)\n", cmd);
        return kNotImplemented;
    }
}

//==============================================================================
NAZORI_DUMP_COMMAND (dumpFeatures, "features",
                     "<in.wav> <f0.nzd> <out.nzd> | <in.nzd> <out.nzd>: features.compute (x, sr, f0track) + coarsen")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    Audio au;
    F0Arrays f0;
    std::string outPath;
    int64_t first = -1, count = 0;
    if (a.positional.size() >= 3)
    {
        io::ArrayDump fd;
        if (! readWav (a.positional[0], au) || ! loadInput (a.positional[1], fd))
            return kError;
        if (! f0FromDump (fd, "", f0))
            return needF0 ("features");
        outPath = a.positional[2];
    }
    else
    {
        io::ArrayDump in;
        if (! loadInput (a.positional[0], in))
            return kError;
        if (! audioFromDump (in, "", au))
        {
            std::fprintf (stderr, "features: input 'x' missing\n");
            return kError;
        }
        if (! f0FromDump (in, "", f0))
            return needF0 ("features");
        first = in.scalarI64 ("first", -1);
        count = in.scalarI64 ("count", 0);
        outPath = a.positional[1];
    }
    analysis::Features f, whole;
    analysis::FeatureInfo info;
    Stopwatch sw;
    if (first >= 0 ? ! analysis::computeFeaturesPart (au.x.data(), au.numSamples, au.sr, f0.view(), first, count, whole, f, &info)
                   : ! analysis::computeFeatures (au.x.data(), au.numSamples, au.sr, f0.view(), f, &info))
    {
        std::fprintf (stderr, "features: invalid input (sr %g, %lld samples)\n", au.sr, (long long) au.numSamples);
        return kError;
    }
    const double ms = sw.ms();
    Stopwatch sw2;
    const analysis::Features c = analysis::coarsen (f);
    const double msC = sw2.ms();
    io::ArrayDump out;
    addFeatures (out, "", f);
    addFeatures (out, "wide_", whole);
    addFeatures (out, "coarse_", c);
    out.add ("own_energy", analysis::ownEnergy (f));
    out.add ("noise_bound", analysis::noiseBound (f.envelope.data(), f.envelopeWidth(), f.energy.data(), f.n));
    out.addScalar ("view_floor", analysis::viewFloor (f));
    out.addScalarInt ("non_finite_samples", info.nonFiniteSamples);
    out.addScalarInt ("silenced_frames", info.silencedFrames);
    out.addScalar ("ms", ms);
    out.addScalar ("ms_coarsen", msC);
    return saveOutput (outPath, out) ? kOk : kError;
}

//==============================================================================
namespace
{
    /** One take of the 'align' command: its features and optional pair view. */
    struct TakeInput
    {
        analysis::Features features, view;
        bool haveView = false;
        aligner::Take take;
    };

    /** The take under 'prefix'; an exit code (kOk: fine). view: the prefix of its pair view. */
    int takeFromDump (const io::ArrayDump& in, const std::string& prefix, const std::string& view, TakeInput& t)
    {
        const double sr = in.scalarF64 (prefix + "sr", 0.0);
        if (! featuresFromDump (in, prefix, t.features) || ! (sr > 0.0 && sr <= analysis::kMaxFeatureSampleRate))
        {
            std::fprintf (stderr, "align: %sfeat_* missing or %ssr invalid\n", prefix.c_str(), prefix.c_str());
            return kError;
        }
        t.haveView = featuresFromDump (in, view, t.view);
        t.take.features = &t.features;
        t.take.sampleRate = (double) dsp::iroundHalfEven (sr);                       // Analysis.sr = int (sr)
        t.take.numSamples = in.scalarI64 (prefix + "n_samples", 0);
        t.take.durationS = (double) t.take.numSamples / t.take.sampleRate;           // len (x) / float (sr)
        return kOk;
    }
}

NAZORI_DUMP_COMMAND (dumpAlign, "align",
                     "<in.nzd> <out.nzd>: align.align (ref, tgt, offset, method, slope_limits, config, protect, "
                     "ref_events, context)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() != 2)
        return kUsage;
    io::ArrayDump in;
    if (! loadInput (a.positional[0], in))
        return kError;
    TakeInput ref, tgt, wide, wideRef;                       // wideRef: only the second run's view of the reference
    if (const int e = takeFromDump (in, "ref_", "ref_pv_", ref))
        return e;
    if (const int e = takeFromDump (in, "tgt_", "tgt_pv_", tgt))
        return e;
    aligner::Context context;
    const bool haveContext = in.scalarI64 ("first", -1) >= 0;
    if (haveContext)
    {
        if (const int e = takeFromDump (in, "wide_", "wide_pv_", wide))
            return e;
        wideRef.haveView = featuresFromDump (in, "wide_ref_pv_", wideRef.view);
        context.wide = wide.take;
        context.first = in.scalarI64 ("first", 0);
    }
    const double offset = in.scalarF64 ("offset_s", 0.0);
    const std::string method = in.getString ("method");
    const double slopeLo = a.getDouble ("slope-lo", in.scalarF64 ("slope_lo", 0.67));
    const double slopeHi = a.getDouble ("slope-hi", in.scalarF64 ("slope_hi", 1.5));
    const bool protect = in.scalarI64 ("protect", 1) != 0 && ! a.has ("no-protect");
    aligner::AlignConfig cfg;
    for (const auto& arr : in.arrays())
        if (arr.name.rfind ("cfg_", 0) == 0 && ! cfg.set (arr.name.substr (4), in.scalarF64 (arr.name, 0.0)))
        {
            std::fprintf (stderr, "align: unknown config field or invalid value %s\n", arr.name.c_str());
            return kError;
        }
    for (const auto& kv : a.options)
        if (kv.first == "cfg")
        {
            const auto eq = kv.second.find ('=');
            if (eq == std::string::npos || ! cfg.set (kv.second.substr (0, eq), std::atof (kv.second.c_str() + eq + 1)))
            {
                std::fprintf (stderr, "align: bad --cfg %s\n", kv.second.c_str());
                return kError;
            }
        }
    if (method != "elastic" && method != "soens")
    {
        std::fprintf (stderr, "align: method must be 'elastic' or 'soens'\n");
        return kError;
    }
    aligner::EventSpans events;
    bool haveEvents = false;
    {
        std::vector<double> ev;
        std::vector<int64_t> shape;
        haveEvents = in.getF64 ("ref_events", ev, &shape);
        for (size_t k = 0; k + 1 < ev.size(); k += 2)
            events.emplace_back (ev[k], ev[k + 1]);
    }
    aligner::ViewOverride vo;
    const bool haveViews = tgt.haveView && ref.haveView;
    if (haveViews)
    {
        vo.target = &tgt.view;
        vo.reference = &ref.view;
        if (wide.haveView && wideRef.haveView)
        {
            vo.wide = &wide.view;
            vo.wideReference = &wideRef.view;
        }
    }
    aligner::AlignResult res;
    std::string err;
    Stopwatch sw;
    if (! aligner::align (ref.take, tgt.take, offset, method == "elastic" ? aligner::Method::elastic : aligner::Method::soens,
                        slopeLo, slopeHi, cfg, protect, haveEvents ? &events : nullptr, haveContext ? &context : nullptr,
                        res, &err, nullptr, haveViews ? &vo : nullptr))
    {
        std::fprintf (stderr, "align: %s\n", err.c_str());
        return kError;
    }
    const double ms = sw.ms();
    const aligner::AlignDebug& d = res.debug;
    io::ArrayDump out;
    out.add ("tau", res.tau);
    out.add ("confidence", res.confidence);
    out.addScalar ("octave_offset_cents", res.octaveOffsetCents);
    out.add ("coarse_i", d.coarseI);
    out.add ("coarse_j", d.coarseJ);
    out.add ("fine_i", d.fineI);
    out.add ("fine_j", d.fineJ);
    out.add ("frame_ref_time", d.frameRefTime);
    {
        std::vector<int64_t> pa, pb, rm;
        const char* names[] = { "conf", "evidence", "ratio", "contrast", "run_share", "onset_corr", "matched", "uncovered",
                                "edge_share", "disp", "disp_expected", "melody", "sound_s", "shift_nb" };
        constexpr int F = (int) (sizeof (names) / sizeof (names[0]));
        std::vector<double> f[F];
        for (const auto& p : d.phrases)
        {
            pa.push_back (p.a);
            pb.push_back (p.b);
            rm.push_back (p.rigidMove ? 1 : 0);
            const double v[F] = { p.conf, p.evidence, p.ratio, p.contrast, p.runShare, p.onsetCorr, p.matched, p.uncovered,
                                  p.edgeShare, p.disp, p.dispExpected, p.melody, p.soundS, p.shiftNb };
            for (int k = 0; k < F; ++k)
                f[k].push_back (v[k]);
        }
        out.add ("ph_a", pa);
        out.add ("ph_b", pb);
        out.add ("ph_rigid_move", rm);
        for (int k = 0; k < F; ++k)
            out.add (std::string ("ph_") + names[k], f[k]);
    }
    out.addBool ("rigid_cells", d.rigidCells);
    out.addBool ("matched", d.matched);
    out.addBool ("defined", d.defined);
    out.addBool ("uncovered", d.uncovered);
    out.addBool ("at_edge", d.atEdge);
    out.addBool ("evid", d.evidenceRows);
    out.add ("column", d.column);
    out.add ("path", d.path);
    out.add ("kappa", d.kappa);
    out.addScalarInt ("reference_silent", d.referenceSilent ? 1 : 0);
    out.addScalarInt ("target_silent", d.targetSilent ? 1 : 0);
    out.addScalarInt ("noise_present", d.noise.present ? 1 : 0);
    out.addScalar ("noise_mask", d.noise.mask);
    out.addScalarInt ("noise_noise_frames_tgt", d.noise.noiseFramesTgt);
    out.addScalarInt ("noise_noise_frames_ref", d.noise.noiseFramesRef);
    out.addScalar ("noise_noise_db_tgt", d.noise.noiseDbTgt);
    out.addScalar ("noise_noise_db_ref", d.noise.noiseDbRef);
    out.addScalar ("noise_range_db_tgt", d.noise.rangeDbTgt);
    out.addScalar ("noise_range_db_ref", d.noise.rangeDbRef);
    out.addScalar ("noise_pair_range_db", d.noise.pairRangeDb);
    out.addScalar ("noise_band_floor_db", d.noise.bandFloorDb);
    out.addScalar ("noise_target_sound_below_floor", d.noise.targetSoundBelowFloor);
    out.addScalarInt ("context_present", d.context.present ? 1 : 0);
    out.addScalarInt ("context_used", d.context.used ? 1 : 0);
    out.addScalar ("context_support_own", d.context.supportOwn);
    out.addScalar ("context_support_wide", d.context.supportWide);
    addFeatures (out, "pv_tgt_", d.pairViewT);
    addFeatures (out, "pv_ref_", d.pairViewR);
    out.add ("lag_scan", d.lagScan);
    out.addScalar ("pitch_offset_cents", d.pitchOffsetCents);
    out.addScalar ("pitch_offset_coarse_cents", d.pitchOffsetCoarseCents);
    out.addScalarInt ("pitch_pairs", d.pitchPairs);
    out.addScalar ("pitch_mode_share", d.pitchModeShare);
    out.addScalarInt ("use_pitch", d.usePitch ? 1 : 0);
    out.addScalar ("near_interval_cents", d.nearIntervalCents);
    out.addScalar ("near_share", d.nearShare);
    out.addScalarInt ("coarse_pitch", d.coarsePitch ? 1 : 0);
    out.addString ("pitch_source", d.pitchSource);
    out.addScalar ("coarse_cost", d.coarseCost);
    out.addScalar ("fine_cost", d.fineCost);
    out.addScalarInt ("band_width_fine", d.bandWidthFine);
    out.addScalar ("recentre_lag_s", d.recentreLagS);
    out.addScalar ("prior_disp_s", d.priorDispS);
    out.addScalarInt ("coarse_edge_points", d.coarseEdgePoints);
    out.addScalarInt ("pileup_rows", d.pileupRows);
    out.addScalarInt ("run_rows", d.runRows);
    out.addScalarInt ("iterations", d.mapIterations);
    out.addScalarInt ("released_runs", d.releasedRuns);
    out.addScalarInt ("consonant_runs", d.consonantRuns);
    out.addScalarInt ("guard_fixes", d.guardFixes);
    std::string w;
    for (const auto& s : d.warnings)
        w += s + "\n";
    out.addString ("warnings", w);
    out.addString ("reason", d.reason);
    for (const auto& kv : cfg.fields())                 // the effective AlignConfig (defaults + overrides)
        out.addScalar ("cfg_" + kv.first, kv.second);
    out.addScalar ("ms", ms);
    out.addScalar ("ms_pair_view", d.msPairView);
    out.addScalar ("ms_lag_scan", d.msLagScan);
    out.addScalar ("ms_coarse_dtw", d.msCoarseDtw);
    out.addScalar ("ms_fine_dtw", d.msFineDtw);
    out.addScalar ("ms_confidence", d.msConfidence);
    out.addScalar ("ms_map", d.msMap);
    return saveOutput (a.positional[1], out) ? kOk : kError;
}

//==============================================================================
NAZORI_DUMP_COMMAND (dumpPairView, "pair_view",
                     "<in.nzd> <out.nzd>: features.pair_floor (ft, fr, mask) and pair_view of both takes (t_feat_*, "
                     "r_feat_*, optional mask)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    io::ArrayDump in;
    if (! loadInput (a.positional[0], in))
        return kError;
    analysis::Features ft, fr;
    if (! featuresFromDump (in, "t_", ft) || ! featuresFromDump (in, "r_", fr))
    {
        std::fprintf (stderr, "pair_view: t_feat_* / r_feat_* missing\n");
        return kError;
    }
    const double mask = in.scalarF64 ("mask", analysis::kNoiseMask);
    Stopwatch sw;
    const analysis::PairFloor fl = analysis::pairFloor (ft, fr, mask);
    analysis::Features vt, vr;
    if (! analysis::pairView (ft, fl, vt) || ! analysis::pairView (fr, fl, vr))
    {
        std::fprintf (stderr, "pair_view: the envelopes must be 40 relative mel band powers\n");
        return kError;
    }
    const double ms = sw.ms();
    io::ArrayDump out;
    out.add ("band", fl.band);
    out.addScalarInt ("has_energy", fl.hasEnergy ? 1 : 0);
    out.addScalar ("energy", fl.energy);
    const auto& i = fl.info;
    out.addScalar ("info_mask", i.mask);
    out.addScalarInt ("info_noise_frames_tgt", i.noiseFramesTgt);
    out.addScalarInt ("info_noise_frames_ref", i.noiseFramesRef);
    out.addScalar ("info_noise_db_tgt", i.noiseDbTgt);
    out.addScalar ("info_noise_db_ref", i.noiseDbRef);
    out.addScalar ("info_range_db_tgt", i.rangeDbTgt);
    out.addScalar ("info_range_db_ref", i.rangeDbRef);
    out.addScalar ("info_pair_range_db", i.pairRangeDb);
    out.addScalar ("info_band_floor_db", i.bandFloorDb);
    addFeatures (out, "t_", vt);
    addFeatures (out, "r_", vr);
    out.addScalar ("ms", ms);
    return saveOutput (a.positional[1], out) ? kOk : kError;
}

//==============================================================================
// Kernel-level commands: single functions on inputs that whole takes do not give (random and degenerate ones).

namespace
{
    using namespace aligner::detail;

    std::vector<uint8_t> maskFromDump (const io::ArrayDump& in, const std::string& name)
    {
        std::vector<int64_t> v;
        in.getI64 (name, v);
        std::vector<uint8_t> out (v.size());
        for (size_t i = 0; i < v.size(); ++i)
            out[i] = v[i] != 0;
        return out;
    }

    std::vector<int8_t> int8FromDump (const io::ArrayDump& in, const std::string& name)
    {
        std::vector<int64_t> v;
        in.getI64 (name, v);
        std::vector<int8_t> out (v.size());
        for (size_t i = 0; i < v.size(); ++i)
            out[i] = (int8_t) v[i];
        return out;
    }

    bool inRange (const std::vector<int64_t>& v, size_t n) noexcept
    {
        for (const int64_t x : v)
            if (x < 0 || x >= (int64_t) n)
                return false;
        return true;
    }
}

NAZORI_DUMP_COMMAND (dumpAlignDtw, "align_dtw",
                     "<in.nzd> <out.nzd>: align._dtw_band on two feature sets (t_feat_*, r_feat_*), lo, hi, i0, i1, "
                     "centre, prior_w, gap_t, gap_r, poff, use_pitch (default AlignConfig weights and steps)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    io::ArrayDump in;
    if (! loadInput (a.positional[0], in))
        return kError;
    analysis::Features ft, fr;
    if (! featuresFromDump (in, "t_", ft) || ! featuresFromDump (in, "r_", fr))
    {
        std::fprintf (stderr, "align_dtw: t_feat_* / r_feat_* missing\n");
        return kError;
    }
    std::vector<int64_t> lo, hi, centre;
    const std::vector<int8_t> gt = int8FromDump (in, "gap_t"), gr = int8FromDump (in, "gap_r");
    const int64_t i0 = in.scalarI64 ("i0", 0), i1 = in.scalarI64 ("i1", (int64_t) ft.n - 1);
    if (! in.getI64 ("lo", lo) || ! in.getI64 ("hi", hi) || ! in.getI64 ("centre", centre) || lo.size() != ft.n
        || hi.size() != ft.n || centre.size() != ft.n || gt.size() != ft.n || gr.size() != fr.n || i0 < 0
        || i1 >= (int64_t) ft.n)
    {
        std::fprintf (stderr, "align_dtw: lo / hi / centre / gap_t / gap_r missing or of the wrong size\n");
        return kError;
    }
    const aligner::AlignConfig cfg;
    const Packed pt = pack (ft), pr = pack (fr);
    const CostModel cm { &pt, &pr, makeWeights (cfg, in.scalarI64 ("use_pitch", 1) != 0), in.scalarF64 ("poff", 0.0) };
    std::vector<int64_t> pi, pj;
    const double cost = dtwBand (lo.data(), hi.data(), i0, i1, (int64_t) fr.n, cm, cfg.wDiag, cfg.wSide, cfg.penVoiced,
                                 cfg.penOther, cfg.penSilence, cfg.skipCost, centre.data(), in.scalarF64 ("prior_w", 0.0),
                                 gt.data(), gr.data(), cfg.gapCost, pi, pj);
    io::ArrayDump out;
    out.add ("pi", pi);
    out.add ("pj", pj);
    out.addScalar ("cost", cost);
    return saveOutput (a.positional[1], out) ? kOk : kError;
}

NAZORI_DUMP_COMMAND (dumpAlignKernels, "align_kernels",
                     "<in.nzd> <out.nzd>: the evidence kernels on two feature sets (t_feat_*, r_feat_*) and a path (rows, "
                     "cols, defined points): _row_sums (half, step, min_frames), _moved_ratio, _melody_fit (interval, cap, "
                     "min_pairs), _alike of both takes (rows / frames_r), all with lo, hi; _sharpness; _smooth_contour of "
                     "contour (sm_half, bridge); _long_run_share of pi, pj (skip, run_min); poff, use_pitch")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    io::ArrayDump in;
    if (! loadInput (a.positional[0], in))
        return kError;
    io::ArrayDump out;
    analysis::Features ft, fr;
    if (featuresFromDump (in, "t_", ft) && featuresFromDump (in, "r_", fr))
    {
        std::vector<int64_t> rows, cols, framesR;
        in.getI64 ("rows", rows);
        in.getI64 ("cols", cols);
        in.getI64 ("frames_r", framesR);
        const int64_t lo = in.scalarI64 ("lo", 0), hi = in.scalarI64 ("hi", 0), half = in.scalarI64 ("half", 0);
        if (rows.empty() || rows.size() != cols.size() || ! inRange (rows, ft.n) || ! inRange (cols, fr.n)
            || ! inRange (framesR, fr.n) || lo < 0 || hi < 0 || half < 0)
        {
            std::fprintf (stderr, "align_kernels: rows / cols / frames_r / lo / hi / half out of range\n");
            return kError;
        }
        const Packed pt = pack (ft), pr = pack (fr);
        const CostModel cm { &pt, &pr, makeWeights (aligner::AlignConfig(), in.scalarI64 ("use_pitch", 1) != 0),
                             in.scalarF64 ("poff", 0.0) };
        const RowSums rs = rowSums (rows, cols, half, std::max<int64_t> (1, in.scalarI64 ("step", 4)),
                                    std::max<int64_t> (1, in.scalarI64 ("min_frames", 10)), cm);
        out.add ("row_sums", std::vector<double> { rs.path, rs.q05, rs.q50 });
        out.addScalar ("moved_ratio", movedRatio (rows, cols, lo, hi, cm));
        const auto fit = melodyFit (rows, cols, lo, hi, ft.semitones, fr.semitones, in.scalarF64 ("interval", 0.0),
                                    in.scalarF64 ("cap", 2.0), in.scalarI64 ("min_pairs", 20));
        out.add ("melody_fit", std::vector<double> { fit.first, fit.second });
        out.addScalar ("alike_t", alike (pt, rows, lo, hi));
        out.addScalar ("alike_r", alike (pr, framesR, lo, hi));
        out.add ("sharpness", sharpness (rows, cols, cm));
    }
    std::vector<double> contour;
    if (in.getF64 ("contour", contour))
    {
        std::vector<double> sm, sl;
        smoothContour (contour, in.scalarI64 ("sm_half", 6), in.scalarI64 ("bridge", 3), sm, sl);
        out.add ("contour_smooth", sm);
        out.add ("contour_slope", sl);
    }
    std::vector<int64_t> pi, pj;
    if (in.getI64 ("pi", pi) && in.getI64 ("pj", pj) && pi.size() == pj.size())
    {
        const std::vector<uint8_t> skip = maskFromDump (in, "skip");
        if (! inRange (pi, skip.size()))
            return kError;
        out.addScalar ("long_run_share", longRunShare (pi, pj, 0, pi.size(), skip, in.scalarI64 ("run_min", 4)));
    }
    return saveOutput (a.positional[1], out) ? kOk : kError;
}

NAZORI_DUMP_COMMAND (dumpSolveChain, "solve_chain",
                     "<in.nzd> <out.nzd>: timemap.solve_chain on a list of problems (nd, k per problem; node, a, w and lam, "
                     "lo, hi of all of them one after the other; delta, tol, max_iter) and timemap._smooth_runs of x (kind, "
                     "half)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    io::ArrayDump in;
    if (! loadInput (a.positional[0], in))
        return kError;
    io::ArrayDump out;
    std::vector<int64_t> nd, K, node;
    std::vector<double> va, vw, lam, lo, hi, delta;
    if (in.getI64 ("nd", nd) && in.getI64 ("k", K) && in.getI64 ("node", node) && in.getF64 ("a", va) && in.getF64 ("w", vw)
        && in.getF64 ("lam", lam) && in.getF64 ("lo", lo) && in.getF64 ("hi", hi) && in.getF64 ("delta", delta))
    {
        size_t p = 0, c = 0;
        std::vector<double> D, mu, res;
        std::vector<int64_t> it;
        double ms = 0.0;
        for (size_t q = 0; q < nd.size(); ++q)
        {
            const size_t n = (size_t) nd[q], m = (size_t) K[q] - 1;
            if (n < 1 || K[q] < 1 || p + n > node.size() || p + n > va.size() || p + n > vw.size() || c + m > lam.size()
                || c + m > lo.size() || c + m > hi.size() || q >= delta.size())
                return kError;
            auto cut = [] (const auto& v, size_t from, size_t len) {
                return std::decay_t<decltype (v)> (v.begin() + (int64_t) from, v.begin() + (int64_t) (from + len));
            };
            ChainSolution s;
            const auto nodes = cut (node, p, n);
            if (! inRange (nodes, (size_t) K[q]))
                return kError;
            Stopwatch sw;
            solveChain (nodes, cut (va, p, n), cut (vw, p, n), cut (lam, c, m), cut (lo, c, m), cut (hi, c, m), (size_t) K[q],
                        delta[q], in.scalarF64 ("tol", kSolverTol), (int) in.scalarI64 ("max_iter", kSolverMaxIter), s);
            ms += sw.ms();
            D.insert (D.end(), s.D.begin(), s.D.end());
            it.push_back (s.iterations);
            mu.push_back (s.mu);
            res.push_back (s.residual);
            p += n;
            c += m;
        }
        out.add ("D", D);
        out.add ("iterations", it);
        out.add ("mu", mu);
        out.add ("residual", res);
        out.addScalar ("ms", ms);
    }
    std::vector<double> x;
    if (in.getF64 ("x", x))
    {
        const std::vector<int8_t> kind = int8FromDump (in, "kind");
        const int64_t half = in.scalarI64 ("half", 75);
        std::vector<double> sm;
        if (kind.size() != x.size() || half < 0)
            return kError;
        Stopwatch sw;
        smoothRuns (x, kind, half, sm);
        out.addScalar ("ms_smooth", sw.ms());
        out.add ("smooth", sm);
    }
    return saveOutput (a.positional[1], out) ? kOk : kError;
}

NAZORI_DUMP_COMMAND (dumpFitMap, "fit_map",
                     "<in.nzd> <out.nzd>: timemap.fit_map (classes, hop_s, path, evidence, kappa, phrases as ph_a, ph_b, "
                     "ph_rigid_move, ph_shift_nb, n_grid, slope_lo, slope_hi, cfg_*, protect)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    io::ArrayDump in;
    if (! loadInput (a.positional[0], in))
        return kError;
    const std::vector<int8_t> classes = int8FromDump (in, "classes");
    const std::vector<uint8_t> evidence = maskFromDump (in, "evidence");
    std::vector<double> path, kappa, shift;
    std::vector<int64_t> pa, pb, rm;
    if (! in.getF64 ("path", path) || ! in.getF64 ("kappa", kappa) || ! in.getI64 ("ph_a", pa) || ! in.getI64 ("ph_b", pb)
        || ! in.getI64 ("ph_rigid_move", rm) || ! in.getF64 ("ph_shift_nb", shift) || classes.empty()
        || path.size() != classes.size() || kappa.size() != classes.size() || evidence.size() != classes.size()
        || pb.size() != pa.size() || rm.size() != pa.size() || shift.size() != pa.size())
    {
        std::fprintf (stderr, "fit_map: inputs missing or of different sizes\n");
        return kError;
    }
    std::vector<aligner::PhraseInfo> phrases (pa.size());
    for (size_t q = 0; q < pa.size(); ++q)
    {
        phrases[q].a = pa[q];
        phrases[q].b = pb[q];
        phrases[q].rigidMove = rm[q] != 0;
        phrases[q].shiftNb = shift[q];
        if (pa[q] < 0 || pb[q] <= pa[q] || pb[q] > (int64_t) classes.size())
            return kError;
    }
    aligner::AlignConfig cfg;
    for (const auto& arr : in.arrays())
        if (arr.name.rfind ("cfg_", 0) == 0 && ! cfg.set (arr.name.substr (4), in.scalarF64 (arr.name, 0.0)))
            return kError;
    const double hop = in.scalarF64 ("hop_s", 0.01), slopeLo = in.scalarF64 ("slope_lo", 0.67);
    const double slopeHi = in.scalarF64 ("slope_hi", 1.5);
    if (! (slopeLo < 1.0 && 1.0 < slopeHi) || fitMapHop (hop) == 0)
        return kError;
    std::vector<double> tau;
    std::vector<uint8_t> kept;
    MapStats st;
    Stopwatch sw;
    const bool ok = fitMap (classes, hop, path, evidence, kappa, phrases, in.scalarI64 ("n_grid", 0), slopeLo, slopeHi, cfg,
                            in.scalarI64 ("protect", 1) != 0, tau, kept, st);
    const double ms = sw.ms();
    io::ArrayDump out;
    out.addScalarInt ("found", ok ? 1 : 0);
    out.add ("tau", tau);
    out.addBool ("kept", kept);
    out.addScalarInt ("iterations", st.iterations);
    out.addScalarInt ("released_runs", st.releasedRuns);
    out.addScalarInt ("consonant_runs", st.consonantRuns);
    out.addScalar ("ms", ms);
    return saveOutput (a.positional[1], out) ? kOk : kError;
}

NAZORI_DUMP_COMMAND (dumpSampleF0, "sample_f0",
                     "<in.nzd> <out.nzd>: features._sample_f0 (f0track, n_frames, hop_s) (f0_cents, voicing_prob, "
                     "hop_s, n_frames, feat_hop_s)")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    io::ArrayDump in;
    if (! loadInput (a.positional[0], in))
        return kError;
    F0Arrays f0;
    if (! f0FromDump (in, "", f0))
        return needF0 ("sample_f0");
    std::vector<uint8_t> voiced;
    std::vector<double> st, sl;
    const int64_t nFrames = in.scalarI64 ("n_frames", 0);
    if (nFrames < 0 || nFrames > (int64_t) 1e9)
    {
        std::fprintf (stderr, "sample_f0: n_frames out of range\n");
        return kError;
    }
    analysis::sampleF0 (f0.view(), (size_t) nFrames, in.scalarF64 ("feat_hop_s", 0.01), voiced, st, sl);
    io::ArrayDump out;
    out.addBool ("voiced", voiced);
    out.add ("semitones", st);
    out.add ("slope", sl);
    return saveOutput (a.positional[1], out) ? kOk : kError;
}
