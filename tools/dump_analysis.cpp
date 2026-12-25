// NazoriDump subcommand of the analysis composition: the modules of core/analysis chained as analysis.analyse chains
// them, with the F0 track optionally given (the Python test test_pipeline.py::test_analysis_folds_mark_period_fixes
// replaces f0.track by a constructed track); driven by tools/parity/check_f0.py (part 'fold'). A take with the
// recording beside it (analysis.analyse_event) goes through the engine: NazoriCli analyse --analyse-context.
//
//   analysis <in.nzd> <out.nzd> [--threads N] [--os-exp2]     mirrors analysis.analyse (x, sr)
//          in : x (float64, (n,) or (channels, n)), sr; optional f0_cents / voicing_prob / periodicity / hop_s (the
//               track to use instead of f0.track: the Python's own, or a constructed one)
//          out: f0_cents, voicing_prob, periodicity (the track after marks.fold_period_fixes), period_fixes ((n, 3)
//               float64: t0_s, t1_s, k), marks (int64, marks.pitch_marks), marks_frac, the features of the folded
//               track (envelope (n, 40), onset (n, 3), energy, voiced, semitones, slope, classes, floor), ms
//          The order is the engine's (core/engine/EngineReal.cpp analyseImpl): F0, marks with their info, the fold,
//          then the features from the folded track.
//          --os-exp2 (parity only): numba's exp2 in the marks' _period_at (see dump_f0.cpp)
//   exit codes: 0 ok, 1 usage, 3 error (input missing, invalid argument, out of memory)
#include "DumpTool.h"

#include "../core/analysis/F0.h"
#include "../core/analysis/Features.h"
#include "../core/analysis/Marks.h"
#include "../core/dsp/Common.h"
#include "../core/dsp/Numeric.h"

#include <cstdio>
#include <string>
#include <vector>

#ifdef _WIN32
 #define WIN32_LEAN_AND_MEAN
 #define NOMINMAX
 #include <windows.h>
#endif

using namespace nazori;
using namespace nazori::dumptool;

namespace
{
    /** The OS runtime's exp2 (ucrtbase.dll), which numba uses for the Python's `2.0 ** x`; nullptr elsewhere. */
    double (*osExp2Fn())(double)
    {
#ifdef _WIN32
        if (HMODULE h = LoadLibraryA ("ucrtbase.dll"))
            return reinterpret_cast<double (*) (double)> (reinterpret_cast<void*> (GetProcAddress (h, "exp2")));
#endif
        return nullptr;
    }
}

NAZORI_DUMP_COMMAND (dumpAnalysis, "analysis",
                     "<in.nzd> <out.nzd> [--threads N] [--os-exp2]: analysis.analyse (x, sr) (F0 track optionally "
                     "given): F0, marks + period fixes, fold, features")
{
    const Args a = parseArgs (args);
    if (a.positional.size() < 2)
        return kUsage;
    io::ArrayDump in;
    if (! loadInput (a.positional[0], in))
        return kError;
    std::vector<double> x;
    std::vector<int64_t> shape;
    if (! in.getF64 ("x", x, &shape) || ! in.has ("sr") || (shape.size() != 1 && shape.size() != 2))
    {
        std::fprintf (stderr, "analysis: inputs x ((n,) or (channels, n)) and sr needed\n");
        return kError;
    }
    const double sr = in.scalarF64 ("sr", 0.0);
    const int numCh = shape.size() == 2 ? (int) shape[0] : 1;
    const int64_t n = shape.size() == 2 ? shape[1] : shape[0];
    std::vector<const double*> ch;
    for (int c = 0; c < numCh; ++c)
        ch.push_back (x.data() + (size_t) c * (size_t) n);
    analysis::RunOptions run;
    run.numThreads = (int) a.getInt ("threads", 0);
    Stopwatch sw;
    analysis::F0Track trk;
    if (in.has ("f0_cents"))
    {
        if (! in.getF64 ("f0_cents", trk.f0Cents) || ! in.getF64 ("voicing_prob", trk.voicingProb)
            || ! in.getF64 ("periodicity", trk.periodicity))
        {
            std::fprintf (stderr, "analysis: the track needs f0_cents, voicing_prob, periodicity\n");
            return kError;
        }
        trk.hopS = in.scalarF64 ("hop_s", dsp::kF0HopS);
    }
    else
    {
        const auto st = analysis::trackF0 (ch.data(), numCh, n, sr, trk, analysis::F0Config(), dsp::kF0MinHz,
                                           dsp::kF0MaxHz, nullptr, run);
        if (st != analysis::AnalysisStatus::ok)
        {
            std::fprintf (stderr, "analysis: f0: %s\n", analysis::toString (st));
            return kError;
        }
    }
    std::vector<double> frac;
    std::vector<int64_t> marks;
    analysis::MarksInfo info;
    if (n > 0)
    {
        analysis::MarksDebug md;
        if (a.has ("os-exp2"))
        {
            md.exp2Override = osExp2Fn();
            if (md.exp2Override == nullptr)
            {
                std::fprintf (stderr, "analysis: --os-exp2: ucrtbase.dll exp2 not found\n");
                return kError;
            }
        }
        const auto st = analysis::pitchMarksFrac (ch.data(), numCh, n, sr, trk, frac, analysis::MarkConfig(), run, &md,
                                                  &info);
        if (st != analysis::AnalysisStatus::ok)
        {
            const char* why = analysis::checkMarksArgs (ch.data(), numCh, n, sr, trk);
            std::fprintf (stderr, "analysis: marks: %s%s%s\n", analysis::toString (st), why != nullptr ? ": " : "",
                          why != nullptr ? why : "");
            return kError;
        }
        marks = analysis::roundMarks (frac);
    }
    analysis::foldPeriodFixes (trk, info.periodFixes);       // marks.fold_period_fixes (f0t, inf['period_fixes'])
    std::vector<double> mono = numCh == 1 ? x : dsp::monoMix (ch.data(), numCh, n);
    analysis::Features f;
    if (! analysis::computeFeatures (mono.data(), n, sr, analysis::viewOf (trk), f))
    {
        std::fprintf (stderr, "analysis: features: invalid input\n");
        return kError;
    }
    const double ms = sw.ms();
    io::ArrayDump out;
    out.add ("f0_cents", trk.f0Cents);
    out.add ("voicing_prob", trk.voicingProb);
    out.add ("periodicity", trk.periodicity);
    out.addScalar ("hop_s", trk.hopS);
    {
        std::vector<double> fx;
        for (const auto& p : info.periodFixes)
        {
            fx.push_back (p.t0);
            fx.push_back (p.t1);
            fx.push_back ((double) p.k);
        }
        out.addF64 ("period_fixes", fx.data(), { (int64_t) info.periodFixes.size(), 3 });
    }
    out.add ("marks", marks);
    out.add ("marks_frac", frac);
    const auto nf = (int64_t) f.n;
    out.addF64 ("envelope", f.envelope.data(), { nf, nf > 0 ? (int64_t) (f.envelope.size() / f.n) : 0 });
    out.addF64 ("onset", f.onset.data(), { nf, (int64_t) analysis::kNOnsetBands });
    out.add ("energy", f.energy);
    out.addBool ("voiced", f.voiced);
    out.add ("semitones", f.semitones);
    out.add ("slope", f.slope);
    out.add ("classes", f.classes);
    out.addScalar ("floor", f.floor);
    out.addScalar ("ms", ms);
    return saveOutput (a.positional[1], out) ? kOk : kError;
}
