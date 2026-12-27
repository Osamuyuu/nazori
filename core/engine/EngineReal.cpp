// The REAL engine (core/Engine.h): the free functions nazori::analyse / align / plan / render / makeCurves / correct.
//
//   analyse   = analysis.analyse of the Python reference (nazori/analysis.py): the mid mix of the channels
//               (common.mono, numpy's order), f0.track, marks.pitch_marks (+ the fractional marks and the period
//               fixes), marks.fold_period_fixes into the track, features.compute on the folded track, through the
//               C++ ports in core/analysis (docs/port_f0.md, docs/port_align.md); with AnalyseOptions::context
//               analysis.analyse_event: the same on the take with the recording beside it, the take's own part cut out
//   align     = align.align (core/align, docs/port_align.md) with Params' slope limits and protect, AlignConfig
//               defaults, method elastic (default) or soens, the ReferenceExtent as ref_events (empty = None) and the
//               analysis of the target's stretch as context
//   plan      = plan.build_plan (core/plan, docs/port_plan.md): the parameters validated as common.validate_params,
//               the ReferenceExtent as PlanOptions::refExtent (empty = plan.py's own interval), the held edges, K, the
//               take-level state, the shares and the edges from its debug; correct () passes the octave spans of both
//               takes
//   applyEdits= the seam for the user's manual edits (EngineEdits.cpp): edit::applyEdits on the plan's layers
//   render    = render.render (core/render, docs/port_render.md) through RenderBridge (Engine.h's function
//               nazori::render and the port's namespace nazori::render cannot meet in one file): the take, its
//               analysis' integer marks, F0 track and classes, the plan, the RenderContext, the take's frozen
//               references (RenderRefs, DESIGN_edit.md 9.1 step 7) when given; an identity plan is a bit-exact copy
//               (non-finite samples written as 0); the plan's gain curve applied after the render (edit::applyGain)
//   makeCurves: the editor's curves (Engine.h Curves); correct () chains everything as pipeline.correct does, with an
//               optional EngineCache (analyses, alignments, octave spans), the octave spans of both takes before the
//               plan (render.octave_spans, the target's with Job::context), the edits, Job::memory asked before every
//               octave check and the render (render::estimate*Bytes), and refines the plan's state (JobResult::state).
//               With edits or Job::keepLayers the plan keeps its layers and the notes / ghosts are made; with
//               Job::noReference the target alone (edit::referenceFreePlan, the identity alignment).
//   renderRegion (EngineRegion.cpp) and the note queries (EngineEdits.cpp) share the helpers of EngineInternal.h,
//               defined at the end of this file.
//
// Every entry point validates its arguments (invalidArgument), catches everything (Status), runs with denormals
// flushed to zero (engine::ScopedFlushDenormals; every thread started below inherits it) and honours Progress: the
// long module calls run on a thread of their own while the calling thread reports and polls for cancellation
// (engine::runWatched), and the module polls the flag that sets (F0, marks, align, features, plan, octave spans,
// render); the whole-take passes on the calling thread (hash, mid mix, the float output) poll between pieces.
// docs/engine.md 4 has the measured latencies.
#include "AnalysisData.h"
#include "EngineInternal.h"
#include "EngineSupport.h"
#include "LevelMatch.h"
#include "RenderBridge.h"

#include "../align/Align.h"
#include "../analysis/F0.h"
#include "../analysis/Features.h"
#include "../analysis/Marks.h"
#include "../dsp/Common.h"
#include "../dsp/Numeric.h"
#include "../edit/Compose.h"
#include "../edit/EditCodec.h"
#include "../plan/Planner.h"
#include "../plan/PlannerParts.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <string>
#include <thread>

namespace nazori
{

namespace
{
    using engine::guarded;
    using engine::step;
    using Clock = std::chrono::steady_clock;

    constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

    Status fromModule (analysis::AnalysisStatus s) noexcept
    {
        switch (s)
        {
            case analysis::AnalysisStatus::ok:              return Status::ok;
            case analysis::AnalysisStatus::cancelled:       return Status::cancelled;
            case analysis::AnalysisStatus::outOfMemory:     return Status::outOfMemory;
            case analysis::AnalysisStatus::badLayout:
            case analysis::AnalysisStatus::invalidArgument: return Status::invalidArgument;
        }
        return Status::internalError;
    }

    /** Progress::isCancelled as a function for the whole-take passes (engine::hashStretch, engine::midMix). */
    std::function<bool()> pollOf (Progress* progress)
    {
        if (progress == nullptr)
            return {};
        return [progress] { return progress->isCancelled(); };
    }

    const AnalysisData* realData (const Analysis& a) noexcept
    {
        return (a.data != nullptr && ! a.data->stub) ? a.data.get() : nullptr;
    }

    const AnalysisData* completeData (const Analysis& a) noexcept
    {
        const auto* d = realData (a);
        return (d != nullptr && d->complete()) ? d : nullptr;
    }

    /** Number of 1 ms grid points over the target (align.py: int (np.floor (dur_t / MAP_STEP_S + 1e-9)) + 1). */
    int64_t gridPoints (const AnalysisData& d) noexcept
    {
        return (int64_t) std::floor (d.durationS / dsp::kMapStepS + 1e-9) + 1;
    }

    // rough cost per second of audio of the long steps with one thread (5-minute take, this machine; only for the
    // progress estimate, which never relies on it to be right)
    double expectF0 (double seconds, double sr, int threads) noexcept
    {
        return seconds * (0.012 + 0.014 * sr / 48000.0) / (double) std::max (1, threads);
    }
    double expectMarks (double seconds, double sr, int threads) noexcept
    {
        return seconds * 0.006 * sr / 48000.0 / (double) std::max (1, threads);
    }

    /** Reports fractions of a stage made of parts (correct (): two analyses in one analyse stage). */
    class PartProgress final : public Progress
    {
    public:
        PartProgress (Progress* outerIn, double fromIn, double toIn) : outer (outerIn), from (fromIn), to (toIn) {}
        void report (Stage s, double f) noexcept override
        {
            if (outer != nullptr)
                outer->report (s, from + (to - from) * std::min (1.0, std::max (0.0, f)));
        }
        bool isCancelled() const noexcept override { return outer != nullptr && outer->isCancelled(); }

    private:
        Progress* outer;
        double from, to;
    };

    //==============================================================================
    // analyse

    /** The F0 track and marks of 'reuse' (what was analysed: a take, or the stretch of one) if they fit 'd'. */
    bool takeOver (const AnalysisData& reuse, AnalysisData& d)
    {
        if (reuse.sr != d.sr || reuse.numSamples != d.numSamples || reuse.numChannels != d.numChannels)
            return false;
        if ((int64_t) reuse.f0.size() != engine::f0FrameCount (d.numSamples, d.sr)
            || reuse.f0.voicingProb.size() != reuse.f0.size() || reuse.f0.periodicity.size() != reuse.f0.size()
            || ! (reuse.f0.hopS == dsp::kF0HopS))
            return false;
        double prev = -std::numeric_limits<double>::infinity();
        for (const double m : reuse.marksFrac)
        {
            if (! (m >= -1.0 && m <= (double) d.numSamples + 1.0) || ! (m > prev))   // inside the take, increasing
                return false;
            prev = m;
        }
        d.f0 = reuse.f0;
        d.marksFrac = reuse.marksFrac;
        d.marks = reuse.marks;
        d.fromArchive = reuse.fromArchive;
        return true;
    }

    /** analyse (); knownHash: the take's content hash if the caller has it (correct ()), else 0. */
    Status analyseImpl (const Take& take, Analysis& out, Progress* progress, const AnalyseOptions& optIn,
                        uint64_t knownHash = 0) noexcept
    {
        // 'reuse' may be 'out' itself: hold on to its data before 'out' is cleared
        const Analysis reuseCopy = optIn.reuse != nullptr ? *optIn.reuse : Analysis();
        AnalyseOptions opt = optIn;
        opt.reuse = optIn.reuse != nullptr ? &reuseCopy : nullptr;
        out = Analysis();
        if (checkTake (take, false) != nullptr || opt.numThreads < 0
            || (opt.context != nullptr && opt.context->check (take) != nullptr))
            return Status::invalidArgument;
        return guarded ([&]
        {
            engine::ScopedFlushDenormals ftz;
            if (step (progress, Stage::analyse, 0.0))
                return Status::cancelled;
            // analysis.event_stretch: what is analysed, the take or (whole != d) the take with the recording beside it
            const engine::Stretch stretch = engine::stretchOf (take, opt.context);
            auto describe = [&take] (AnalysisData& a, int64_t numSamples)
            {
                a.sampleRate = take.sampleRate;
                a.sr = dsp::iroundHalfEven (take.sampleRate);           // analysis.py: sr_i = int (round (sr))
                a.numSamples = numSamples;
                a.numChannels = take.numChannels;
                a.durationS = (double) numSamples / (double) a.sr;      // n / float (sr_i)
            };
            auto d = std::make_shared<AnalysisData>();
            describe (*d, take.numSamples);
            d->contentHash = knownHash != 0 ? knownHash : engine::hashStretch (stretch, pollOf (progress));
            if (d->contentHash == 0)
                return Status::cancelled;

            // a complete analysis of this very take: nothing to do
            if (opt.reuse != nullptr)
                if (const auto* r = completeData (*opt.reuse); r != nullptr && r->contentHash == d->contentHash
                                                                && r->sr == d->sr && r->numSamples == d->numSamples)
                {
                    out = *opt.reuse;
                    step (progress, Stage::analyse, 1.0);
                    return Status::ok;
                }

            auto whole = d;
            if (! stretch.alone())
            {
                whole = std::make_shared<AnalysisData>();
                describe (*whole, stretch.numSamples());
                d->wideStart = stretch.numPre;
                d->wideFirst = engine::framesBefore (stretch.numPre, d->sr);
            }

            // analysis.py: one float64 (channels, n) array; every module analyses its mid (common.mono). The mid is
            // made once here, in numpy's order, and passed as one channel (a 1-channel mono is the channel itself).
            // Non-finite samples stay in it as numpy's mean makes them; every module reads them as 0 (f0.mono_checked,
            // features.compute, which also silences the frames that touch them), as the Python does.
            std::unique_ptr<double[]> mid;
            if (! engine::midMix (stretch, mid, pollOf (progress)))
                return Status::cancelled;
            const double* chan[1] = { mid.get() };
            const int64_t n = whole->numSamples;
            const double sr = (double) d->sr;
            const int threads = analysis::f0detail::resolveThreads (opt.numThreads);
            if (step (progress, Stage::analyse, 0.01))
                return Status::cancelled;

            const auto* reuse = opt.reuse != nullptr ? realData (*opt.reuse) : nullptr;
            const bool fits = reuse != nullptr && reuse->contentHash == d->contentHash
                              && (reuse->wide != nullptr) == ! stretch.alone() && reuse->wideStart == stretch.numPre;
            const bool reused = fits && takeOver (reuse->wide != nullptr ? *reuse->wide : *reuse, *whole);
            if (! reused)
            {
                // f0.track (x, sr)
                Status s = engine::runWatched (progress, Stage::analyse, 0.01, 0.80, expectF0 (whole->durationS, sr, threads),
                                               [&] (const std::atomic<bool>& cancel)
                {
                    analysis::RunOptions run;
                    run.numThreads = threads;
                    run.cancel = &cancel;
                    return fromModule (analysis::trackF0 (chan, 1, n, sr, whole->f0, analysis::F0Config(), dsp::kF0MinHz,
                                                          dsp::kF0MaxHz, nullptr, run));
                });
                if (s != Status::ok)
                    return s;
                if (step (progress, Stage::analyse, 0.80))
                    return Status::cancelled;
                // marks.pitch_marks (x, sr, f0, info) if n > 0 (kept fractional too), then marks.fold_period_fixes: the
                // F0 of every stretch the marks' period check re-marked is lowered to the period it was marked with,
                // before the features, the archive (serialise), align, plan and the octave spans see the track. An
                // analysis restored from an archive carries the folded track already (takeOver above).
                if (n > 0)
                {
                    analysis::MarksInfo info;
                    s = engine::runWatched (progress, Stage::analyse, 0.80, 0.95, expectMarks (whole->durationS, sr, threads),
                                            [&] (const std::atomic<bool>& cancel)
                    {
                        analysis::RunOptions run;
                        run.numThreads = threads;
                        run.cancel = &cancel;
                        return fromModule (analysis::pitchMarksFrac (chan, 1, n, sr, whole->f0, whole->marksFrac,
                                                                     analysis::MarkConfig(), run, nullptr, &info));
                    });
                    if (s != Status::ok)
                        return s;
                    whole->marks = analysis::roundMarks (whole->marksFrac);
                    analysis::foldPeriodFixes (whole->f0, info.periodFixes);
                }
            }
            if (step (progress, Stage::analyse, 0.95))
                return Status::cancelled;

            // features.compute (x, sr, f0), or features.compute_part (.., first, n_frames_for (n, sr, FEAT_HOP_S))
            const Status s = engine::runWatched (progress, Stage::analyse, 0.95, 0.999, whole->durationS * 0.001,
                                                 [&] (const std::atomic<bool>& cancel)
            {
                // a cancelled computeFeatures returns false; runWatched then reports cancelled, not this status
                const analysis::F0View f0 = analysis::viewOf (whole->f0);
                const bool ok = stretch.alone()
                    ? analysis::computeFeatures (mid.get(), n, sr, f0, d->features, &d->featureInfo, dsp::kFeatHopS, &cancel)
                    : analysis::computeFeaturesPart (mid.get(), n, sr, f0, d->wideFirst,
                                                     analysis::numFramesFor (d->numSamples, d->sr, dsp::kFeatHopS),
                                                     whole->features, d->features, &d->featureInfo, dsp::kFeatHopS, &cancel);
                return ok ? Status::ok : Status::invalidArgument;
            });
            if (s != Status::ok)
                return s;
            d->hasFeatures = whole->hasFeatures = true;
            if (! stretch.alone())                          // analysis._analyse_part: the take's part of the stretch
            {
                d->fromArchive = whole->fromArchive;
                d->wide = std::move (whole);
                engine::cutFromWide (*d);
            }
            out.data = std::move (d);
            if (step (progress, Stage::analyse, 1.0))
            {
                out = Analysis();
                return Status::cancelled;
            }
            return Status::ok;
        });
    }

    //==============================================================================
    // align

    aligner::Take moduleTake (const AnalysisData& d) noexcept
    {
        aligner::Take t;
        t.features = &d.features;
        t.sampleRate = (double) d.sr;           // Analysis.sr
        t.numSamples = d.numSamples;
        t.durationS = d.durationS;              // Analysis.duration_s
        return t;
    }

    /** align (); the extent is validated by the callers (align (), correct ()) before this runs. */
    Status alignImpl (const Analysis& reference, const Analysis& target, double offsetSeconds, Alignment& out,
                      Progress* progress, const AlignOptions& opt, const ReferenceExtent& extent) noexcept
    {
        out = Alignment();
        const auto* R = completeData (reference);
        const auto* T = completeData (target);
        if (R == nullptr || T == nullptr || ! std::isfinite (offsetSeconds)
            || (opt.method != AlignMethod::elastic && opt.method != AlignMethod::soens)
            || ((int) opt.flexibility < 0 || (int) opt.flexibility > 2))
            return Status::invalidArgument;
        return guarded ([&]
        {
            engine::ScopedFlushDenormals ftz;
            if (step (progress, Stage::align, 0.0))
                return Status::cancelled;
            Params p;
            p.flexibility = opt.flexibility;
            double lo = 0.67, hi = 1.5;
            p.slopeLimits (lo, hi);                     // Params.slope_limits () (common.FLEX_LIMITS)
            const aligner::Take rt = moduleTake (*R), tt = moduleTake (*T);
            aligner::EventSpans events;                 // ref_events (None when the extent is empty)
            events.reserve (extent.spans.size());
            for (const auto& span : extent.spans)
                events.emplace_back (span.t0, span.t1);
            aligner::Context context;                   // context = (wide, first) of analysis.analyse_event
            if (T->wide != nullptr)
            {
                context.wide = moduleTake (*T->wide);
                context.first = T->wideFirst;
            }
            aligner::AlignResult res;
            const double expected = 0.001 * (R->durationS + T->durationS) * (T->wide != nullptr ? 2.0 : 1.0);
            const Status s = engine::runWatched (progress, Stage::align, 0.0, 0.99, expected,
                                                 [&] (const std::atomic<bool>& cancel)
            {
                // a cancelled align returns false; runWatched then reports cancelled, not this status
                return aligner::align (rt, tt, offsetSeconds, opt.method == AlignMethod::soens ? aligner::Method::soens
                                                                                            : aligner::Method::elastic,
                                     lo, hi, aligner::AlignConfig(), opt.protect, events.empty() ? nullptr : &events,
                                     T->wide != nullptr ? &context : nullptr, res, nullptr, &cancel)
                           ? Status::ok : Status::invalidArgument;
            });
            if (s != Status::ok)
                return s;

            Alignment a;
            a.step = res.step;
            a.tau = std::move (res.tau);
            a.confidence = std::move (res.confidence);
            a.octaveOffsetCents = res.octaveOffsetCents;
            a.offsetSeconds = offsetSeconds;
            a.options = opt;
            a.pitchOffsetCents = res.debug.pitchOffsetCents;
            a.reason = res.debug.reason;
            a.hasRigidCells = res.debug.reason.empty();     // a prior map has no debug['rigid_cells']
            if (a.hasRigidCells)
                a.rigidCells = std::move (res.debug.rigidCells);
            const double hf = T->features.hopS;
            for (const auto& ph : res.debug.phrases)
            {
                AlignPhrase q;
                q.t0 = (double) ph.a * hf;
                q.t1 = (double) ph.b * hf;
                q.confidence = ph.conf;
                q.soundSeconds = ph.soundS;
                q.displacement = ph.disp;
                a.phrases.push_back (q);
            }
            a.warnings = std::move (res.debug.warnings);
            // debug['reference_silent'], ['target_silent'], ['noise'] (correct ()'s take states)
            a.referenceSilent = res.debug.referenceSilent;
            a.targetSilent = res.debug.targetSilent;
            const aligner::NoiseInfo& nz = res.debug.noise;
            a.noise.present = nz.present;
            a.noise.mask = nz.mask;
            a.noise.noiseFramesTarget = nz.noiseFramesTgt;
            a.noise.noiseFramesReference = nz.noiseFramesRef;
            a.noise.noiseDbTarget = nz.noiseDbTgt;
            a.noise.noiseDbReference = nz.noiseDbRef;
            a.noise.rangeDbTarget = nz.rangeDbTgt;
            a.noise.rangeDbReference = nz.rangeDbRef;
            a.noise.pairRangeDb = nz.pairRangeDb;
            a.noise.bandFloorDb = nz.bandFloorDb;
            a.noise.targetSoundBelowFloor = nz.targetSoundBelowFloor;
            out = std::move (a);
            if (step (progress, Stage::align, 1.0))
            {
                out = Alignment();
                return Status::cancelled;
            }
            return Status::ok;
        });
    }

    //==============================================================================
    // plan (plan.build_plan, core/plan)

    /** plan._cents_at: F0Track.cents_at (linear between frames, NaN if either neighbour is NaN), NaN outside
        [0, last frame time] (the curves; the plan has its own, planner::detail). */
    double centsAt (const analysis::F0Track& f, double t) noexcept
    {
        const size_t n = f.f0Cents.size();
        if (n == 0 || ! std::isfinite (t))
            return kNaN;
        const double last = (double) (n - 1) * f.hopS;
        if (! (t >= 0.0 && t <= last + 1e-12))
            return kNaN;
        const double pos = t / f.hopS;
        const int64_t i0 = std::min<int64_t> (std::max<int64_t> ((int64_t) std::floor (pos), 0), (int64_t) n - 1);
        const int64_t i1 = std::min<int64_t> (i0 + 1, (int64_t) n - 1);
        const double w = std::min (1.0, std::max (0.0, pos - (double) i0));
        return (1.0 - w) * f.f0Cents[(size_t) i0] + w * f.f0Cents[(size_t) i1];
    }

    /** What plan.py checks of the alignment (it raises on the rest), and that it is the target's. */
    bool alignmentFits (const Alignment& al, const AnalysisData& tgt) noexcept
    {
        if (! (std::abs (al.step - dsp::kMapStepS) <= 1e-15) || al.tau.empty() || al.confidence.size() != al.tau.size())
            return false;
        if ((int64_t) al.tau.size() != gridPoints (tgt))
            return false;
        for (const double v : al.tau)
            if (! std::isfinite (v))
                return false;
        return true;
    }

    /** common.Analysis as the plan reads it (the F0 track; for the target also the frame classes). */
    planner::TakeInput takeInputOf (const AnalysisData& d) noexcept
    {
        planner::TakeInput t;
        t.f0.hopS = d.f0.hopS;
        t.f0.f0Cents = d.f0.f0Cents.data();
        t.f0.size = d.f0.f0Cents.size();
        t.durationS = d.durationS;                  // Analysis.duration_s
        t.numSamples = d.numSamples;
        t.sampleRate = (double) d.sr;               // Analysis.sr
        t.featureHopS = d.features.hopS;
        t.classes = d.features.classes.data();
        t.numFrames = d.features.classes.size();
        t.energy = d.features.energy.data();        // read only for PlanOptions::layers (the target's)
        return t;
    }

    planner::AlignmentInput alignmentInputOf (const Alignment& al) noexcept
    {
        planner::AlignmentInput a;
        a.stepS = al.step;
        a.tau = al.tau.data();
        a.size = al.tau.size();
        a.confidence = al.confidence.data();
        a.confidenceSize = al.confidence.size();
        a.octaveOffsetCents = al.octaveOffsetCents;
        a.hasRigidCells = al.hasRigidCells;          // debug['rigid_cells'] (absent for a prior map)
        a.rigidCells = al.rigidCells.data();
        a.numRigidCells = al.rigidCells.size();
        a.referenceSilent = al.referenceSilent;
        return a;
    }

    /** The levels of both takes per frame, for followedConfidence. */
    struct TakeLevels
    {
        std::shared_ptr<const engine::LevelTrack> reference, target;
    };

    /** The confidence the planner gets. Every phrase of the target follows the reference, however sure the alignment is of it
        (PlanConfig::confLo), but one under which the reference has hardly any sound has nothing to follow: it stays as it
        was recorded, unless the alignment is sure of it. Those phrases get a value between -1 (weight 0) and 0 (weight 1).
        What is far below the reference's own singing is no sound of it (a voice or the backing from the singer's headphones, the
        room); where nothing in the take is sure, the reference may only be resting there, and then what is far below the
        target's level is none either. Without levels every frame that is not silent counts.
        silentHere: nothing in the whole take is sure and next to none of its sound has any of the reference under it. */
    std::vector<double> followedConfidence (const Alignment& al, const AnalysisData& ref, const AnalysisData& tgt,
                                            const ReferenceExtent& extent, bool& silentHere, const TakeLevels& levels)
    {
        constexpr double kSureLo = 0.4, kSureHi = 0.7;                  // sure of a phrase: not at all / entirely (1.0.0's weight)
        constexpr double kHeardLo = 0.25, kHeardHi = 0.5, kSilentShare = 0.05;
        std::vector<double> conf (al.confidence);
        silentHere = false;
        const auto& ct = tgt.features.classes;
        const auto& cr = ref.features.classes;
        const double hopT = tgt.features.hopS, hopR = ref.features.hopS;
        if (ct.empty() || cr.empty() || ! (hopT > 0.0) || ! (hopR > 0.0) || conf.size() != al.tau.size() || conf.empty())
            return conf;
        const planner::PlanConfig cfg;
        const auto perFrame = (int64_t) std::max (1.0, std::floor (hopT / al.step + 0.5));
        const auto N = (int64_t) conf.size();
        struct Phrase { int64_t a, b, g0, g1; double sure; };
        std::vector<Phrase> phrases;
        bool anySure = false;
        for (const auto& [a, b] : planner::detail::phrasesFromClasses (ct.data(), ct.size(), hopT, cfg.phraseMergeGapS, cfg.phraseMinS))
        {
            const int64_t g0 = std::max<int64_t> (0, a * perFrame - perFrame / 2), g1 = std::min<int64_t> (N, (b - 1) * perFrame + perFrame / 2 + 1);
            if (g1 <= g0)
                continue;
            const double sure = *std::max_element (conf.begin() + g0, conf.begin() + g1);
            phrases.push_back ({ a, b, g0, g1, sure });
            anySure = anySure || sure > kSureLo;
        }
        // how much of the reference's sound each of its frames is
        std::vector<double> sings (cr.size());
        const bool haveLevels = levels.reference != nullptr && levels.target != nullptr && levels.reference->power.size() >= cr.size();
        double level = haveLevels ? engine::soundLevel (*levels.reference, cr) : 0.0;
        if (haveLevels && ! anySure)
            level = std::max (level, engine::soundLevel (*levels.target, ct));
        for (size_t j = 0; j < cr.size(); ++j)
            sings[j] = cr[j] == dsp::kClsSilence ? 0.0 : ! haveLevels ? 1.0
                           : engine::heardWeight (10.0 * std::log10 (std::max (levels.reference->power[j], 1e-14)) - level);
        double sound = 0.0, heard = 0.0;
        for (size_t p = 0; p < phrases.size(); ++p)
        {
            const auto& [a, b, g0, g1, sure] = phrases[p];
            double snd = 0.0, has = 0.0;
            for (int64_t k = a; k < b; ++k)
            {
                if (ct[(size_t) k] == dsp::kClsSilence)
                    continue;
                snd += 1.0;
                if (! extent.empty() && ! extent.contains ((double) k * hopT))
                    continue;
                const double j = std::floor (al.tau[(size_t) std::min (N - 1, k * perFrame)] / hopR + 0.5);
                has += j >= 0.0 && j < (double) cr.size() ? sings[(size_t) j] : 0.0;
            }
            sound += snd;
            heard += has;
            const double share = snd > 0.0 ? has / snd : 0.0;
            const double follow = std::max ((sure - kSureLo) / (kSureHi - kSureLo), (share - kHeardLo) / (kHeardHi - kHeardLo));
            if (follow < 1.0)
            {
                // with half of the gap to the phrases beside it: voiced frames just outside the phrase are its own
                const int64_t from = p == 0 ? 0 : (phrases[p - 1].g1 + g0) / 2;
                const int64_t to = p + 1 == phrases.size() ? N : (g1 + phrases[p + 1].g0) / 2;
                std::fill (conf.begin() + std::min (from, g0), conf.begin() + std::max (to, g1), std::max (0.0, follow) - 1.0);
            }
        }
        silentHere = ! anySure && heard < kSilentShare * sound;
        return conf;
    }

    /** The Engine's Params as common.Params (build_plan validates them as common.validate_params does: NaN -> the
        default, +-inf -> the nearest end of the range, docs/port_plan.md 5; Params::clamped () maps inf to the
        default and is therefore not used here). */
    planner::Params plannerParams (const Params& p)
    {
        planner::Params q;
        q.timingAmount = p.timingAmount;
        q.pitchAmount = p.pitchAmount;
        q.detail = p.detail;
        q.octaveAuto = p.octave != OctaveMode::keep;
        q.transposeSemitones = (double) p.transpose;
        q.transposeGivenAsInt = true;
        q.matchUnisonOnly = p.matchMode == MatchMode::unisonOnly;
        q.maxShiftMs = p.maxShiftMs;
        q.timingToleranceMs = p.timingTolMs;
        q.pitchToleranceCents = p.pitchTolCents;
        q.flexibility = p.flexibility == Flexibility::narrow ? "narrow" : p.flexibility == Flexibility::wide ? "wide" : "normal";
        q.protect = p.protect;
        q.fineCents = p.fineCents;
        return q;
    }

    TakeState takeStateOf (planner::PlanState s) noexcept
    {
        switch (s)
        {
            case planner::PlanState::ok:                   return TakeState::ok;
            case planner::PlanState::referenceMismatch:    return TakeState::referenceMismatch;
            case planner::PlanState::referenceNotCovering: return TakeState::referenceNotCovering;
            case planner::PlanState::targetSilent:         return TakeState::targetSilent;
        }
        return TakeState::ok;
    }

    double expectPlan (double seconds) noexcept { return seconds * 0.0006; }    // ~0.13-0.18 s per 5 minutes

    /** plan.build_plan (ref, tgt, alignment, params, tgt_offset_in_ref_s = the alignment's offset, PlanConfig (),
        refOctave, tgtOctave, ref_events, hold_edges) with PlanOptions::refExtent = the extent's spans (empty: plan.py's
        own interval), without the per-grid-point debug arrays. Progress: Stage::plan from 'from' to 'to'. The extent is
        validated by the
        callers (plan (), correct ()) before this runs. keepLayers: PlanOptions::layers (Plan::layers, the note
        editor's automatic layers; the plan itself is the same bit for bit, docs/edit.md 6). */
    Status planImpl (const Analysis& reference, const Analysis& target, const Alignment& alignment, const Params& params,
                     Plan& out, Progress* progress, const ReferenceExtent& extent, bool holdHead, bool holdTail,
                     const std::vector<OctaveSpan>* refOctave = nullptr, const std::vector<OctaveSpan>* tgtOctave = nullptr,
                     double from = 0.0, double to = 1.0, bool keepLayers = false,
                     const std::shared_ptr<const ReferenceMoves>& moves = nullptr, const TakeLevels& levels = {},
                     std::vector<double>* follow = nullptr, const engine::HarmonySource* harmony = nullptr,
                     bool noReference = false) noexcept
    {
        out = Plan();
        const auto* R = completeData (reference);
        const auto* T = completeData (target);
        noReference = noReference && harmony != nullptr;    // (without a harmony there is nothing to plan: referenceFreePlanOf)
        if ((R == nullptr && ! noReference) || T == nullptr || ! alignmentFits (alignment, *T))
            return Status::invalidArgument;
        return guarded ([&]
        {
            engine::ScopedFlushDenormals ftz;
            if (step (progress, Stage::plan, from))
                return Status::cancelled;
            auto spansOf = [] (const std::vector<OctaveSpan>* v)
            {
                std::vector<planner::OctaveSpan> s;
                if (v != nullptr)
                    for (const auto& x : *v)
                    {
                        planner::OctaveSpan o;
                        o.t0 = x.t0;
                        o.t1 = x.t1;
                        o.periodS = x.periodS;
                        o.foldCents = x.foldCents;
                        s.push_back (o);
                    }
                return s;
            };
            const std::vector<planner::OctaveSpan> ro = spansOf (refOctave), to_ = spansOf (tgtOctave);
            planner::PlanOptions opt;
            opt.debugArrays = false;
            opt.layers = keepLayers;
            opt.holdHead = holdHead;
            opt.holdTail = holdTail;
            opt.octavePerStretch = true;
            std::vector<double> moveS, shiftC;              // the reference's own edits at the target's grid points
            if (moves != nullptr && ! moves->empty())
            {
                const size_t n = alignment.tau.size();
                moveS.resize (n);
                shiftC.resize (n);
                for (size_t k = 0; k < n; ++k)
                {
                    moveS[k] = moves->moveAt (alignment.tau[k]);
                    shiftC[k] = moves->centsAt (alignment.tau[k]);
                }
                opt.refEdit.moveS = moveS.data();
                opt.refEdit.shiftCents = shiftC.data();
            }
            opt.refExtent.reserve (extent.spans.size());
            for (const auto& s : extent.spans)
                opt.refExtent.push_back ({ s.t0, s.t1 });
            planner::TakeInput rt;
            if (R != nullptr)
                rt = takeInputOf (*R);
            else                                            // a reference that is nowhere
            {
                rt.f0.hopS = T->f0.hopS;
                opt.refExtent = { { kNaN, kNaN } };
            }
            const planner::TakeInput tt = takeInputOf (*T);
            auto found = std::make_shared<harmony::Harmony>();
            if (harmony != nullptr)
                opt.harmony = [&] (const planner::HarmonyQuery& q, planner::HarmonyFollow& f)
                {
                    engine::followHarmony (*harmony, R, *T, moves.get(), alignment.step, q, f, *found);
                };
            planner::AlignmentInput ai = alignmentInputOf (alignment);
            bool silentHere = false;
            const std::vector<double> confidence = R != nullptr ? followedConfidence (alignment, *R, *T, extent, silentHere, levels)
                                                                : alignment.confidence;
            ai.confidence = confidence.data();
            // the pitch of a phrase that follows only partly follows or stays: half of it would end between two notes
            std::vector<double> pitchConfidence;
            if (std::any_of (confidence.begin(), confidence.end(), [] (double c) { return c < 0.0; }))
            {
                pitchConfidence = confidence;
                for (auto& c : pitchConfidence)
                    if (c < 0.0)
                        c = c >= -0.5 ? 0.0 : -1.0;
                ai.pitchConfidence = pitchConfidence.data();
            }
            if (follow != nullptr)
            {
                follow->resize (confidence.size());
                for (size_t k = 0; k < confidence.size(); ++k)
                    (*follow)[k] = std::min (1.0, 1.0 + confidence[k]);
            }
            ai.referenceSilent = ai.referenceSilent || silentHere;
            const planner::Params pp = plannerParams (params);
            planner::PlanResult res;
            std::string why;
            const Status s = engine::runWatched (progress, Stage::plan, from, to, expectPlan (T->durationS),
                                                 [&] (const std::atomic<bool>& cancel)
            {
                // a cancelled buildPlan returns false; runWatched then reports cancelled, not this status
                return planner::buildPlan (rt, tt, ai, pp, alignment.offsetSeconds, planner::PlanConfig(),
                                           refOctave != nullptr ? &ro : nullptr, tgtOctave != nullptr ? &to_ : nullptr,
                                           res, &why, opt, &cancel)
                           ? Status::ok : Status::invalidArgument;
            });
            if (s != Status::ok)
                return s;

            Plan pl;
            pl.step = res.stepS;
            pl.outTime = std::move (res.outTime);
            pl.shiftCents = std::move (res.shiftCents);
            pl.rigid = std::move (res.rigid);
            const auto& d = res.debug;
            pl.referenceOffsetCents = d.K;                  // K_cents (of the unfolded tracks)
            for (const auto& o : res.octaveStretches)
                pl.octaveShifts.push_back ({ (double) o.g0 * res.stepS, (double) o.g1 * res.stepS, o.cents });
            pl.targetFolds = engine::octaveShiftsOf (res.targetFolds, res.stepS);
            pl.referenceFolds = engine::octaveShiftsOf (res.referenceFolds, res.stepS);
            if (const double compared = d.octaveBelowS + d.octaveSameS + d.octaveAboveS; compared > 0.0)
            {
                pl.octaveBelowShare = d.octaveBelowS / compared;
                pl.octaveAboveShare = d.octaveAboveS / compared;
            }
            if (moves != nullptr && ! moves->empty())
                pl.referenceMoves = moves;
            pl.state = takeStateOf (d.state);
            pl.pitchOnly = d.pitchOnly;
            if (harmony != nullptr)
            {
                found->onTopCents = d.transposeOnTopCents;
                pl.harmony = std::move (found);
            }
            if (silentHere && pl.state == TakeState::referenceMismatch)
                pl.state = TakeState::referenceSilent;
            pl.matchedShare = d.agreement;
            pl.coveredShare = d.coveredShare;
            pl.soundSeconds = (double) d.nSoundFrames * T->features.hopS;
            pl.edgeFadeSeconds = res.edgeFadeS;
            if (d.edgesPresent)                             // debug['edges'] after s_T and the clamp
            {
                pl.headGapSeconds = d.head.gapS;
                pl.headLostSeconds = d.head.lostS;
                pl.tailGapSeconds = d.tail.gapS;
                pl.tailLostSeconds = d.tail.lostS;
                pl.headHeldSeconds = d.head.heldS;
                pl.tailHeldSeconds = d.tail.heldS;
            }
            pl.layers = std::move (res.layers);             // null unless keepLayers
            out = std::move (pl);
            if (step (progress, Stage::plan, to))
            {
                out = Plan();
                return Status::cancelled;
            }
            return Status::ok;
        });
    }

    //==============================================================================
    // render (render.render, core/render through RenderBridge)

    bool planFits (const Plan& pl, const AnalysisData& tgt) noexcept
    {
        const size_t n = pl.outTime.size();
        if (n == 0 || pl.shiftCents.size() != n || pl.rigid.size() != n || ! (pl.step > 0.0) || ! std::isfinite (pl.step))
            return false;
        if (std::abs (pl.step - dsp::kMapStepS) > 1e-15 || (int64_t) n != gridPoints (tgt))
            return false;
        for (size_t k = 0; k < n; ++k)                       // render.check_plan: finite, out_time increasing
            if (! std::isfinite (pl.outTime[k]) || ! std::isfinite (pl.shiftCents[k])
                || (k > 0 && ! (pl.outTime[k] > pl.outTime[k - 1])))
                return false;
        if (! pl.gainLin.empty())                            // the note gain curve: the grid's size, finite, >= 0
        {
            if (pl.gainLin.size() != n)
                return false;
            for (const double g : pl.gainLin)
                if (! (g >= 0.0 && g < std::numeric_limits<double>::infinity()))
                    return false;
        }
        if (! pl.formantCents.empty())                       // (P2) the formant curve: the grid's size, the render's
        {                                                    // bound (render.check_plan: finite, |f| <= 2400 c)
            if (pl.formantCents.size() != n)
                return false;
            for (const double f : pl.formantCents)
                if (! (f >= -2400.0 && f <= 2400.0))
                    return false;
        }
        return true;
    }

    /** Non-finite floats (exponent all ones) set to +0, looking at the bits only. */
    void zeroNonFinite (float* x, int64_t n) noexcept
    {
        for (int64_t i = 0; i < n; ++i)
        {
            uint32_t b;
            std::memcpy (&b, x + i, 4);
            if ((b & 0x7F800000u) == 0x7F800000u)
                x[i] = 0.0f;
        }
    }

    /** What render () needs besides the arguments it was given: the integer marks as doubles (render.py takes
        Analysis.marks, an int64 array, and refines them), and the take with its samples outside the keep range muted
        (only when that range is not the whole take; else the caller's samples are read in place). EngineInternal.h:
        renderRegion builds its take the same way. */
    using engine::RenderInputs;
    using engine::makeRenderInputs;

    bool keepIsWhole (int64_t keepStart, int64_t keepEnd, int64_t n) noexcept { return keepStart <= 0 && keepEnd >= n; }

    /** The keep range as render () normalises it: [keepStart, keepEnd) inside [0, n], keepEnd < 0 = n. */
    void normaliseKeep (int64_t n, int64_t& keepStart, int64_t& keepEnd) noexcept
    {
        if (keepEnd < 0 || keepEnd > n)
            keepEnd = n;
        keepStart = std::min (std::max<int64_t> (0, keepStart), keepEnd);
    }

    /** The peak bytes render () will hold for this take and plan beyond the caller's arrays (render::
        estimateRenderBytes of the very input and thread count, plus the marks array and the muted copy), and
        outputBytes on top (correct () allocates the float output after asking). An identity plan copies: 0. */
    int64_t renderNeed (const Take& take, const AnalysisData& d, const RenderContext& context, const Plan& plan,
                        int64_t keepStart, int64_t keepEnd, int numThreads)
    {
        if (plan.isIdentity())
            return 0;
        normaliseKeep (take.numSamples, keepStart, keepEnd);
        RenderInputs in;
        // the muted copy is only counted, not made here
        makeRenderInputs (take, d, &context, &plan, 0, take.numSamples, in);
        int64_t est = engine::estimateRenderBytes (in.take, in.plan, numThreads);
        if (est < 0)
            return 0;                                   // a shape the render refuses: it says so itself
        const int64_t extra = (int64_t) in.marks.size() * 8
                              + (keepIsWhole (keepStart, keepEnd, take.numSamples) ? 0 : (int64_t) take.numChannels * take.numSamples * 4);
        return est > std::numeric_limits<int64_t>::max() - extra ? std::numeric_limits<int64_t>::max() : est + extra;
    }

    using engine::fromBridge;       // EngineInternal.h (defined at the end of this file)

    // rough cost of the render per second of audio with one thread (5-minute take, 44.1 kHz: 3.05 s; only for the
    // progress estimate) and of the octave check (0.39 s)
    double expectRender (double seconds, double sr, int channels, int threads) noexcept
    {
        return seconds * 0.0098 * sr / 44100.0 * (0.6 + 0.4 * channels) / std::sqrt ((double) std::max (1, threads));
    }
    double expectOctave (double seconds, double sr, int channels, int threads) noexcept
    {
        return seconds * 0.0013 * sr / 44100.0 * (0.6 + 0.4 * channels) / std::sqrt ((double) std::max (1, threads));
    }

    /** render (): render.render of the take through the plan (the context read where the map points outside the
        take), or a bit-exact copy for an identity plan; validated by the callers (render (), correct ()) before:
        the context. numThreads: analysis::RunOptions::numThreads of the render. refsIn: the take's frozen references
        (used when they fit the take; null = none); refsOut (null = not wanted): the references of this render
        (RenderInfo; not valid for an identity copy). The plan's gain curve is applied to the float64 output.
        composed (null = the plan is rendered as it is): this very plan, as it was composed: the level match in its gain
        curve is held back first where it would lift this render above -1 dBFS (Plan::levelLimits). */
    Status renderImpl (const Take& target, const Analysis& targetAnalysis, const Plan& plan, float* const* out,
                       int64_t keepStart, int64_t keepEnd, Progress* progress, const RenderContext& context,
                       int numThreads = 1, const RenderRefs* refsIn = nullptr, RenderRefs* refsOut = nullptr,
                       Plan* composed = nullptr) noexcept
    {
        if (refsOut != nullptr)
            *refsOut = RenderRefs();
        const auto* T = completeData (targetAnalysis);
        if (checkTake (target, false) != nullptr || out == nullptr || T == nullptr || numThreads < 0)
            return Status::invalidArgument;
        if (T->numSamples != target.numSamples || T->sampleRate != target.sampleRate || T->numChannels != target.numChannels
            || ! planFits (plan, *T))
            return Status::invalidArgument;
        for (int c = 0; c < target.numChannels; ++c)
            if (out[c] == nullptr && target.numSamples > 0)
                return Status::invalidArgument;
        normaliseKeep (target.numSamples, keepStart, keepEnd);

        return guarded ([&]
        {
            engine::ScopedFlushDenormals ftz;
            if (step (progress, Stage::render, 0.0))
                return Status::cancelled;
            const int64_t chunk = std::max<int64_t> (1, (int64_t) std::llround (target.sampleRate * 0.5));
            if (plan.isIdentity())
            {
                // render.render returns the input itself for an identity plan: here bit for bit inside the keep
                // range, silence outside it, non-finite samples written as 0 (the oracle keeps them there,
                // docs/port_render.md 7 item 1; DESIGN.md 9: the output is finite). Copied as bits, never through
                // floating-point arithmetic (so denormals stay as they are under FTZ / DAZ).
                for (int64_t pos = 0; pos < target.numSamples; pos += chunk)
                {
                    const int64_t n = std::min (chunk, target.numSamples - pos);
                    for (int c = 0; c < target.numChannels; ++c)
                    {
                        const int64_t a = std::max (pos, keepStart), b = std::min (pos + n, keepEnd);
                        if (b > a)
                        {
                            std::memcpy (out[c] + a, target.channels[c] + a, sizeof (float) * (size_t) (b - a));
                            zeroNonFinite (out[c] + a, b - a);
                            if (a > pos)
                                std::memset (out[c] + pos, 0, sizeof (float) * (size_t) (a - pos));
                            if (pos + n > b)
                                std::memset (out[c] + b, 0, sizeof (float) * (size_t) (pos + n - b));
                        }
                        else
                            std::memset (out[c] + pos, 0, sizeof (float) * (size_t) n);
                    }
                    if (step (progress, Stage::render, (double) (pos + n) / (double) target.numSamples))
                        return Status::cancelled;
                }
                if (step (progress, Stage::render, 1.0))
                    return Status::cancelled;
                return Status::ok;
            }

            // render.render (the take's own window, default RenderOptions): float64 output y, written as float; with
            // the take's frozen references when they fit it (RenderInput::bursts / burstLevelRefDb /
            // widestFrameHalfRef, DESIGN_edit.md 9.1 step 7), else its own (today's render, bit for bit)
            RenderInputs in;
            makeRenderInputs (target, *T, &context, &plan, keepStart, keepEnd, in);
            std::vector<std::vector<double>> y;
            std::string why;
            const bool useRefs = refsIn != nullptr && refsIn->fits (T->contentHash);
            const engine::BridgeRefs bridgeIn = useRefs ? engine::bridgeRefsOf (*refsIn) : engine::BridgeRefs();
            engine::BridgeRefs bridgeOut;
            const Status s = engine::runWatched (progress, Stage::render, 0.0, 0.97,
                                                 expectRender (T->durationS, (double) T->sr, target.numChannels, numThreads),
                                                 [&] (const std::atomic<bool>& cancel)
            {
                return fromBridge (engine::renderTakeWithRefs (in.take, in.plan, y, numThreads, &cancel, &why,
                                                               useRefs ? &bridgeIn : nullptr,
                                                               refsOut != nullptr ? &bridgeOut : nullptr));
            });
            if (s != Status::ok)
                return s;
            if ((int) y.size() != target.numChannels)
                return Status::internalError;
            if (refsOut != nullptr)
                *refsOut = engine::renderRefsOf (bridgeOut, T->contentHash);
            in.masked.clear();
            for (const auto& v : y)
                if ((int64_t) v.size() != target.numSamples)
                    return Status::internalError;
            if (const auto* own = composed != nullptr ? engine::levelOf (*composed) : nullptr)
            {
                const std::vector<double> level = *own, plain = composed->gainLin;
                composed->levelLimits.clear();
                bool beside = false;
                if (const Status st = engine::limitStretch (y, 0, target.numSamples, (double) T->sr, *composed, level, plain,
                                                            beside, progress); st != Status::ok)
                    return st;
            }
            for (int c = 0; c < target.numChannels; ++c)
            {
                auto& v = y[(size_t) c];
                // the notes' gain and mute (DESIGN_edit.md 7.7: edit.apply_gain on the float64 output, no render change)
                engine::applyGainCurve (v.data(), v.size(), (double) T->sr, plan, 0);
                float* o = out[c];
                // (float) y: round to nearest, as numpy's astype (float32) of the oracle's float64 output; a value that
                // is not finite (never seen: the renderer zeroes non-finite input) is written as 0 (DESIGN.md 9).
                // In pieces of 2^20 samples with a poll between them (a 10-minute 96 kHz channel is ~60 ms of work).
                for (int64_t i0 = 0; i0 < target.numSamples; i0 += engine::kPollSamples)
                {
                    if (progress != nullptr && progress->isCancelled())
                        return Status::cancelled;
                    const int64_t i1 = std::min (target.numSamples, i0 + engine::kPollSamples);
                    for (int64_t i = i0; i < i1; ++i)
                    {
                        const double x = v[(size_t) i];
                        o[i] = std::isfinite (x) ? (float) x : 0.0f;
                    }
                }
                std::vector<double>().swap (v);         // this channel's float64 output is not needed any more
            }
            if (step (progress, Stage::render, 1.0))
                return Status::cancelled;
            return Status::ok;
        });
    }

    //==============================================================================
    // curves

    /** np.interp (t, k * step, v) for a value on the plan's grid (held at the ends); with 'minusGrid' the value
        interpolated is v[k] - k * step (the plan's displacement: exactly 0 for the identity). */
    template <typename T>
    double gridInterp (const std::vector<T>& v, double step, double t, bool minusGrid = false) noexcept
    {
        if (v.empty() || ! (step > 0.0))
            return 0.0;
        auto at = [&] (size_t k) { return (double) v[k] - (minusGrid ? (double) k * step : 0.0); };
        const double pos = t / step;
        if (pos <= 0.0)
            return at (0);
        const auto last = (double) (v.size() - 1);
        if (pos >= last)
            return at (v.size() - 1);
        const auto i = (size_t) pos;
        const double w = pos - (double) i;
        return at (i) * (1.0 - w) + at (i + 1) * w;
    }

    /** What a track's octave folds (Plan::targetFolds, referenceFolds) add at time t. */
    double foldAt (const std::vector<OctaveShift>& folds, double t) noexcept
    {
        for (const auto& f : folds)
            if (t < f.t1)
                return t >= f.t0 ? f.cents : 0.0;
        return 0.0;
    }

    constexpr double kMaxCurvePoints = 2.0e7;

    /** Points of a curve grid of 'step' over a take of 'durationS' (floor (d / step) + 1). */
    double curvePoints (double durationS, double step) noexcept { return std::floor (durationS / step) + 1.0; }

    /** makeCurves (); allowNoReference: a missing reference (Job::noReference) draws no reference (NaN), and the
        displacement and the confidence are 0. */
    Status makeCurvesImpl (const Analysis& reference, const Analysis& target, const Alignment& alignment,
                           const Plan& plan, double step, Curves& out, bool allowNoReference = false) noexcept
    {
        out = Curves();
        const auto* R = completeData (reference);
        const auto* T = completeData (target);
        const bool noRef = R == nullptr && allowNoReference;
        // the alignment must be this target's (grid size, consistent arrays); a plan, if given, too (an empty Plan
        // means none: the reference is then drawn with the aligner's octave offset)
        if ((R == nullptr && ! noRef) || T == nullptr || ! (step > 0.0) || ! std::isfinite (step)
            || ! alignmentFits (alignment, *T) || (! plan.outTime.empty() && ! planFits (plan, *T)))
            return Status::invalidArgument;
        const double points = curvePoints (T->durationS, step);
        if (! (points >= 1.0 && points <= kMaxCurvePoints))
            return Status::invalidArgument;
        return guarded ([&]
        {
            engine::ScopedFlushDenormals ftz;
            const auto n = (size_t) points;
            Curves c;
            c.step = step;
            c.start = 0.0;
            c.reference.resize (n);
            c.target.resize (n);
            c.corrected.resize (n);
            c.displacement.resize (n);
            c.confidence.resize (n);
            c.applied.resize (n);
            const bool havePlan = ! plan.outTime.empty();
            const ReferenceMoves* moves = havePlan ? plan.referenceMoves.get() : nullptr;
            if (moves != nullptr && ! noRef)
                c.followed.resize (n);
            for (size_t k = 0; k < n; ++k)
            {
                const double t = (double) k * step;
                const double tau = alignment.tauAt (t);
                const double tc = centsAt (T->f0, t) + foldAt (plan.targetFolds, t);
                const double K = (havePlan ? plan.referenceOffsetAt (t) : alignment.octaveOffsetCents) + foldAt (plan.referenceFolds, t);
                double rc = noRef ? kNaN : centsAt (R->f0, tau) + K + (moves != nullptr ? moves->centsAt (tau) : 0.0);
                if (havePlan && plan.harmony != nullptr && plan.harmony->any())      // a harmony voice: what it follows itself
                    if (const double own = engine::harmonyAt (*plan.harmony, t, noRef ? kNaN : centsAt (R->f0, tau)
                                                                                    + (moves != nullptr ? moves->centsAt (tau) : 0.0));
                        own != harmony::kAsEver)
                        rc = own;
                const double shift = havePlan ? gridInterp (plan.shiftCents, plan.step, t) : 0.0;
                const double applied = havePlan ? gridInterp (plan.outTime, plan.step, t, true) : 0.0;
                c.target[k] = (float) tc;
                c.reference[k] = (float) rc;
                c.corrected[k] = (float) (tc + shift);
                const double followed = moves != nullptr ? moves->moveAt (tau) : 0.0;
                c.displacement[k] = noRef ? 0.0f : (float) (tau + followed - t - alignment.offsetSeconds);
                if (! c.followed.empty())
                    c.followed[k] = (float) followed;
                c.confidence[k] = noRef ? 0.0f : (float) alignment.confidenceAt (t);
                c.applied[k] = (float) applied;
            }
            out = std::move (c);
            return Status::ok;
        });
    }

    //==============================================================================
    // correct

    /** A given analysis must be a complete analysis of this take's shape. */
    bool givenFits (const Analysis& a, const Take& take) noexcept
    {
        const auto* d = completeData (a);
        return d != nullptr && d->numSamples == take.numSamples && d->sampleRate == take.sampleRate
               && d->numChannels == take.numChannels;
    }

    /** Job::noReference's alignment (edit.reference_free_plan): the identity on the target's grid, tau = k * step
        (np.arange (N) * step), confidence 0, no octave offset, offset 0, reason "no reference" (a prior map: no rigid
        cells). Allocates. */
    Alignment identityAlignment (const AnalysisData& tgt, const AlignOptions& options)
    {
        Alignment a;
        a.step = dsp::kMapStepS;
        const auto N = (size_t) std::max<int64_t> (1, gridPoints (tgt));
        a.tau.resize (N);
        for (size_t k = 0; k < N; ++k)
            a.tau[k] = (double) k * a.step;
        a.confidence.assign (N, 0.0);
        a.octaveOffsetCents = 0.0;
        a.offsetSeconds = 0.0;
        a.options = options;
        a.hasRigidCells = false;
        a.reason = "no reference";
        return a;
    }

    /** Job::noReference's plan (edit.reference_free_plan): the identity, rigid flags from the target's classes (or
        none with protect off), state referenceNotCovering, K 0, no shares, the planner's edge fade, and the zero
        layers. Validated parameters as build_plan validates them. */
    Status referenceFreePlanOf (const AnalysisData& tgt, const std::vector<OctaveSpan>& tgtOctave, const Params& params,
                                Plan& out)
    {
        const planner::PlanConfig cfg;
        auto layers = std::make_shared<edit::AutomaticLayers>();
        Plan pl;
        std::string why;
        if (! edit::referenceFreePlan (engine::segInputOf (tgt), engine::plannerSpans (tgtOctave), plannerParams (params),
                                       cfg, pl.outTime, pl.shiftCents, pl.rigid, *layers, &why))
            return Status::invalidArgument;
        pl.step = layers->step;
        pl.referenceOffsetCents = 0.0;                  // K_cents 0
        pl.state = TakeState::referenceNotCovering;     // nothing treats it as corrected automatically
        pl.soundSeconds = 0.0;
        pl.edgeFadeSeconds = cfg.edgeFadeS;             // Plan.edge_fade_s (debug['edges'] empty: no gap, nothing lost)
        if (! tgtOctave.empty())                        // the layers' pitch is the folded track's, as the notes' is
        {
            const size_t n = pl.outTime.size();
            const planner::F0Input f0 = takeInputOf (tgt).f0;
            std::vector<double> t (n), raw (n);
            for (size_t k = 0; k < n; ++k)
            {
                t[k] = (double) k * pl.step;
                raw[k] = planner::detail::centsAt (f0, t[k]);
            }
            std::vector<double> change = raw;
            planner::detail::foldOctaveSpans (change, t, engine::plannerSpans (tgtOctave));
            for (size_t k = 0; k < n; ++k)
                change[k] = std::isfinite (raw[k]) ? change[k] - raw[k] : 0.0;
            const std::vector<uint8_t> none (n, 0);
            pl.targetFolds = engine::octaveShiftsOf (planner::detail::foldStretches (change, none, none), pl.step);
        }
        pl.layers = std::move (layers);
        out = std::move (pl);
        return Status::ok;
    }

    Status correctImpl (const Job& jobIn, JobResult& result, Progress* progress) noexcept
    {
        // the given analyses may live in 'result' itself: copy them before 'result' is cleared
        const Analysis givenRef = jobIn.referenceAnalysis != nullptr ? *jobIn.referenceAnalysis : Analysis();
        const Analysis givenTgt = jobIn.targetAnalysis != nullptr ? *jobIn.targetAnalysis : Analysis();
        result = JobResult();
        return guarded ([&]
        {
            Job job = jobIn;                                // allocates (the reference events, the edits)
            // Job::noReference: the target alone (reference, offset, extent, reference analysis are not read)
            const bool noRef = job.noReference;
            job.referenceAnalysis = jobIn.referenceAnalysis != nullptr && ! noRef ? &givenRef : nullptr;
            job.targetAnalysis = jobIn.targetAnalysis != nullptr ? &givenTgt : nullptr;
            if (checkTake (job.target, false) != nullptr || (! noRef && checkTake (job.reference, false) != nullptr)
                || (! noRef && ! std::isfinite (job.offsetSeconds)) || job.numThreads < 0
                || job.context.check (job.target) != nullptr || (! noRef && job.referenceExtent.check() != nullptr)
                || (! noRef && job.referenceMoves != nullptr && job.referenceMoves->check() != nullptr))
                return Status::invalidArgument;
            if (job.referenceAnalysis != nullptr && ! givenFits (*job.referenceAnalysis, job.reference))
                return Status::invalidArgument;
            if (job.targetAnalysis != nullptr && ! givenFits (*job.targetAnalysis, job.target))
                return Status::invalidArgument;
            // edits the composition would refuse (a value that is not finite, a property bit outside NoteProp::kAll) are
            // refused before any work
            if (! job.edits.empty() && edit::checkEdits (job.edits) != nullptr)
                return Status::invalidArgument;
            // the curve step is checked before any work (makeCurves would refuse it at the end)
            {
                const double dur = (double) job.target.numSamples / (double) dsp::iroundHalfEven (job.target.sampleRate);
                const double points = curvePoints (dur, job.curveStep);
                if (! (job.curveStep > 0.0) || ! std::isfinite (job.curveStep)
                    || ! (points >= 1.0 && points <= kMaxCurvePoints))
                    return Status::invalidArgument;
            }
            engine::ScopedFlushDenormals ftz;
            EngineCache* cache = job.cache;
            JobResult r;
            AnalyseOptions ao;
            ao.numThreads = job.numThreads;
            // pipeline.correct (analyse_context): the target with the recording beside it (analysis.analyse_event)
            AnalyseOptions tgtOptions = ao;
            tgtOptions.context = job.analyseContext ? &job.context : nullptr;
            const auto tStart = Clock::now();
            auto lap = Clock::now();
            auto msLap = [&lap]
            {
                const auto now = Clock::now();
                const double ms = std::chrono::duration<double, std::milli> (now - lap).count();
                lap = now;
                return ms;
            };
            if (step (progress, Stage::analyse, 0.0))
                return Status::cancelled;

            // content hashes, once per take (the cache lookup and the analysis both use them), polled
            uint64_t refHash = 0, tgtHash = 0;
            if (! noRef && job.referenceAnalysis == nullptr)
                if ((refHash = engine::hashStretch (engine::stretchOf (job.reference, nullptr), pollOf (progress))) == 0)
                    return Status::cancelled;
            if (job.targetAnalysis == nullptr)
                if ((tgtHash = engine::hashStretch (engine::stretchOf (job.target, tgtOptions.context), pollOf (progress))) == 0)
                    return Status::cancelled;

            // analyses: given, cached (content hash) or computed; both in one analyse stage weighted by length
            bool refDone = noRef, tgtDone = false;     // no reference: its analysis stays empty
            if (! noRef && job.referenceAnalysis != nullptr)
            {
                r.referenceAnalysis = *job.referenceAnalysis;
                r.reused.referenceAnalysis = refDone = true;
            }
            else if (! noRef && cache != nullptr && cache->findAnalysis (refHash, r.referenceAnalysis))
                r.reused.referenceAnalysis = refDone = true;
            if (job.targetAnalysis != nullptr)
            {
                r.targetAnalysis = *job.targetAnalysis;
                r.reused.targetAnalysis = tgtDone = true;
            }
            else if (cache != nullptr && cache->findAnalysis (tgtHash, r.targetAnalysis))
                r.reused.targetAnalysis = tgtDone = true;

            const double total = (double) std::max<int64_t> (1, (refDone ? 0 : job.reference.numSamples)
                                                                    + (tgtDone ? 0 : job.target.numSamples));
            // (refDone is true with noRef: job.reference is never read)
            const double refPart = refDone ? 0.0 : (double) job.reference.numSamples / total;
            if (! refDone)
            {
                PartProgress pp (progress, 0.0, refPart);
                if (const Status s = analyseImpl (job.reference, r.referenceAnalysis, &pp, ao, refHash); s != Status::ok)
                    return s;
                if (cache != nullptr)
                    cache->putAnalysis (r.referenceAnalysis);
            }
            if (! tgtDone)
            {
                PartProgress pp (progress, refPart, 1.0);
                if (const Status s = analyseImpl (job.target, r.targetAnalysis, &pp, tgtOptions, tgtHash); s != Status::ok)
                    return s;
                if (cache != nullptr)
                    cache->putAnalysis (r.targetAnalysis);
            }
            if (step (progress, Stage::analyse, 1.0))
                return Status::cancelled;
            r.ms.analyse = msLap();

            // alignment: cached by (both takes, offset, AlignOptions, reference events: pipeline._alignment_key) or
            // computed
            const AlignOptions alo = AlignOptions::fromParams (job.params.clamped(), job.method);
            // an alignment made from an analysis restored from an archive (quantised F0, so it can differ from the
            // fresh one: docs/engine.md 6) is cached under keys of its own, never mixed with the fresh result for the
            // same take: what correct () returns never depends on what passed through the cache before
            constexpr uint64_t kArchivedKey = 0x9E3779B97F4A7C15ull;
            const uint64_t rh = r.referenceAnalysis.contentHash() ^ (r.referenceAnalysis.isFromArchive() ? kArchivedKey : 0);
            const uint64_t th = r.targetAnalysis.contentHash() ^ (r.targetAnalysis.isFromArchive() ? kArchivedKey : 0);
            const bool cacheable = cache != nullptr;
            if (noRef)
            {
                // the identity on the target's grid (DESIGN_edit.md 7.9: tau = t, confidence 0), what the seam composes
                // with; not cached (nothing to compute)
                r.alignment = identityAlignment (*r.targetAnalysis.data, alo);
                if (step (progress, Stage::align, 1.0))
                    return Status::cancelled;
            }
            else if (cacheable && cache->findAlignment (rh, th, job.offsetSeconds, alo, job.referenceExtent, r.alignment))
            {
                r.reused.alignment = true;
                if (step (progress, Stage::align, 1.0))
                    return Status::cancelled;
            }
            else
            {
                if (const Status s = alignImpl (r.referenceAnalysis, r.targetAnalysis, job.offsetSeconds, r.alignment,
                                                progress, alo, job.referenceExtent);
                    s != Status::ok)
                    return s;
                if (cacheable)
                    cache->putAlignment (rh, th, job.offsetSeconds, job.referenceExtent, r.alignment);
            }
            r.ms.align = msLap();

            // Job::memory: asked before each octave check and before the render, given back after (a hold at most at
            // a time, so two jobs never wait for each other while holding)
            struct Hold
            {
                MemoryBudget* budget = nullptr;
                bool held = false;
                ~Hold() { release(); }
                void release() noexcept
                {
                    if (held && budget != nullptr)
                        budget->release();
                    held = false;
                }
            } hold { job.memory };
            auto ask = [&] (Stage stage, int64_t bytes) -> Status
            {
                hold.release();
                if (job.memory == nullptr)
                    return Status::ok;
                if (job.memory->acquire (stage, std::max<int64_t> (0, bytes)))
                {
                    hold.held = true;
                    return Status::ok;
                }
                if (progress != nullptr && progress->isCancelled())
                    return Status::cancelled;
                result.memoryNeededBytes = bytes;
                result.memoryStage = stage;
                return Status::memoryLimit;
            };
            const int threads = analysis::f0detail::resolveThreads (job.numThreads);

            // the octave spans of both takes (pipeline._octave_spans: render.octave_spans of the take with its
            // analysis' marks and track, the target's with the context), cached by the analysis and the context
            auto octaveSpansOf = [&] (const Take& take, const Analysis& an, const RenderContext* context,
                                      std::vector<OctaveSpan>& out, bool& reused, double from, double to) -> Status
            {
                const AnalysisData& d = *an.data;
                uint64_t key = 0;
                if (cacheable)
                {
                    uint64_t parts[4] = { an.contentHash() ^ (an.isFromArchive() ? kArchivedKey : 0),
                                          context != nullptr ? 1u : 0u, 0, 0 };
                    if (context != nullptr)
                    {
                        parts[2] = context->hasPre() ? engine::hashTake (context->pre) : 0;
                        parts[3] = context->hasPost() ? engine::hashTake (context->post) : 0;
                    }
                    key = engine::hashBytes (parts, sizeof (parts), 0x4F43544Bull);     // "OCTK"
                    if (key != 0 && cache->findOctaveSpans (key, out))
                    {
                        reused = true;
                        return step (progress, Stage::plan, to) ? Status::cancelled : Status::ok;
                    }
                }
                RenderInputs in;
                makeRenderInputs (take, d, context, nullptr, 0, take.numSamples, in);
                const int64_t est = engine::estimateOctaveSpansBytes (in.take, threads);
                const int64_t need = est < 0 ? 0 : est + (int64_t) in.marks.size() * 8;
                if (const Status s = ask (Stage::plan, need); s != Status::ok)
                    return s;
                std::vector<engine::OctaveRun> runs;
                std::string why;
                const Status s = engine::runWatched (progress, Stage::plan, from, to,
                                                     expectOctave (d.durationS, (double) d.sr, take.numChannels, threads),
                                                     [&] (const std::atomic<bool>& cancel)
                {
                    return fromBridge (engine::octaveSpans (in.take, runs, threads, &cancel, &why));
                });
                hold.release();
                if (s != Status::ok)
                    return s;
                out.clear();
                for (const auto& x : runs)
                    out.push_back ({ x.t0, x.t1, x.periodS, x.foldCents });
                if (cacheable && key != 0)
                    cache->putOctaveSpans (key, out);
                return step (progress, Stage::plan, to) ? Status::cancelled : Status::ok;
            };
            if (step (progress, Stage::plan, 0.0))
                return Status::cancelled;
            if (! noRef)
                if (const Status s = octaveSpansOf (job.reference, r.referenceAnalysis, nullptr, r.referenceOctaveSpans,
                                                    r.reused.referenceOctaveSpans, 0.0, 0.3);
                    s != Status::ok)
                    return s;
            if (const Status s = octaveSpansOf (job.target, r.targetAnalysis, &job.context, r.targetOctaveSpans,
                                                r.reused.targetOctaveSpans, 0.3, 0.6);
                s != Status::ok)
                return s;
            r.ms.octaveSpans = msLap();

            // the plan (plan.build_plan with the octave spans; the parameters as given: build_plan validates them),
            // with the automatic layers when the edits compose on it now or later (DESIGN_edit.md 7.2, 7.8 item 2);
            // without a reference edit.reference_free_plan's identity and zero layers
            const bool keepLayers = job.keepLayers || ! job.edits.empty();
            TakeLevels levels;                          // both takes' levels per frame: what is followed, and the level match
            std::vector<double> follow;
            if (! noRef)
            {
                auto levelsOf = [&] (const Take& take, const Analysis& an, std::shared_ptr<const engine::LevelTrack>& out) -> Status
                {
                    const AnalysisData& d = *an.data;
                    if (cacheable && (out = cache->findLevel (an.contentHash())) != nullptr
                        && out->power.size() == d.features.classes.size())
                        return Status::ok;
                    auto made = std::make_shared<engine::LevelTrack>();
                    const Status s = engine::runWatched (progress, Stage::plan, 0.6, 0.6, d.durationS * 0.0008,
                                                         [&] (const std::atomic<bool>& cancel)
                    {
                        return engine::levelTrack (take, d.features.hopS, d.features.classes.size(), *made, &cancel) ? Status::ok
                                                                                                                     : Status::cancelled;
                    });
                    if (s != Status::ok)
                        return s;
                    out = made;
                    if (cacheable)
                        cache->putLevel (an.contentHash(), out);
                    return Status::ok;
                };
                if (const Status s = levelsOf (job.reference, r.referenceAnalysis, levels.reference); s != Status::ok)
                    return s;
                if (const Status s = levelsOf (job.target, r.targetAnalysis, levels.target); s != Status::ok)
                    return s;
            }
            // the target as a harmony voice: both takes' notes and the keys, before the plan asks (docs/harmony.md)
            const bool wantHarmony = job.harmony.mode != harmony::Mode::off;
            engine::HarmonySource harmony;
            if (wantHarmony)
            {
                std::string why;
                if (const Status s = engine::prepareHarmony (job.harmony, noRef ? nullptr : r.referenceAnalysis.data.get(),
                                                             r.referenceOctaveSpans, *r.targetAnalysis.data, r.targetOctaveSpans,
                                                             job.offsetSeconds, harmony, &why);
                    s != Status::ok)
                    return s;
            }
            if (! noRef || wantHarmony)
                if (const Status s = planImpl (r.referenceAnalysis, r.targetAnalysis, r.alignment, job.params, r.plan,
                                               progress, job.referenceExtent, job.holdHead, job.holdTail,
                                               &r.referenceOctaveSpans, &r.targetOctaveSpans, 0.6, 0.95, keepLayers,
                                               job.referenceMoves, levels, &follow, wantHarmony ? &harmony : nullptr, noRef);
                    s != Status::ok)
                    return s;
            if (noRef && ! r.plan.pitchOnly)
            {
                const auto found = r.plan.harmony;
                if (const Status s = referenceFreePlanOf (*r.targetAnalysis.data, r.targetOctaveSpans, job.params, r.plan);
                    s != Status::ok)
                    return s;
                r.plan.harmony = found;
                if (step (progress, Stage::plan, 0.95))
                    return Status::cancelled;
            }
            // the automatic level match, part of the automatic plan (Params::levelAmount)
            if (! noRef && r.plan.state == TakeState::ok && ! r.plan.pitchOnly && job.params.clamped().levelAmount > 0.0)
            {
                const AnalysisData& rd = *r.referenceAnalysis.data;
                const AnalysisData& td = *r.targetAnalysis.data;
                // beyond an edge where another event goes on with the recording: both measure the same there
                constexpr size_t kBeside = 62;
                engine::LevelTrack before, after;
                if (! job.holdHead && job.context.hasPre())
                    before = engine::levelBefore (job.context.pre, td.features.hopS, kBeside);
                if (! job.holdTail && job.context.hasPost())
                    after = engine::levelAfter (job.target, job.context.post, td.features.hopS, td.features.classes.size(), kBeside);
                engine::LevelMatchInput in;
                in.reference = levels.reference.get();
                in.target = levels.target.get();
                in.before = before.power.empty() ? nullptr : &before;
                in.after = after.power.empty() ? nullptr : &after;
                in.follow = &follow;
                in.referenceClasses = &rd.features.classes;
                in.targetClasses = &td.features.classes;
                in.hopS = td.features.hopS;
                in.tau = &r.alignment.tau;
                in.step = r.alignment.step;
                in.extent = &job.referenceExtent;
                in.moves = r.plan.referenceMoves.get();
                in.amount = job.params.clamped().levelAmount;
                r.plan.gainLin = engine::levelMatch (in, &r.plan.levelDb);
                if (r.plan.layers != nullptr && ! r.plan.gainLin.empty())
                    std::const_pointer_cast<AutomaticLayers> (r.plan.layers)->level = r.plan.gainLin;   // not shared yet
            }
            r.ms.plan = msLap();

            // the note editor: the target's notes (with the edits' boundary edits), the reference's ghosts in the
            // target's output time, the workspace readied for this take (its region jobs compose warm), then the
            // manual edits composed onto the automatic plan (the seam: the plan's arrays ARE the automatic plan here)
            if (keepLayers)
            {
                std::string why;
                if (const Status s = engine::segment (*r.targetAnalysis.data, r.targetOctaveSpans, job.edits, r.notes,
                                                      &why);
                    s != Status::ok)
                    return s;
                if (! noRef)
                    if (const Status s = engine::ghosts (*r.referenceAnalysis.data, r.referenceOctaveSpans,
                                                         job.offsetSeconds, r.plan.referenceOffsetCents,
                                                         r.referenceNotes, &why);
                        s != Status::ok)
                        return s;
                if (! noRef)
                    engine::moveGhosts (r.plan, r.alignment, r.referenceNotes);
                engine::harmonyGhosts (r.plan, r.referenceNotes);
                if (job.workspace != nullptr)
                    engine::prepareWorkspace (r.plan, r.notes, *job.workspace);
                r.ms.notes = msLap();
            }
            if (const Status s = engine::compose (job.edits, r.notes, r.plan, &r.editReport, job.workspace, true, nullptr);
                s != Status::ok)
                return s;
            if (! keepLayers)
                r.plan.layers.reset();                  // (only a reference-free plan made them unasked)
            r.ms.edits = r.ms.notes + msLap();
            if (step (progress, Stage::plan, 1.0))
                return Status::cancelled;
            // pipeline.correct: the plan's take-level state, refined by the alignment (reference silent / too noisy)
            // and for this take (mid mix silent / too short)
            r.state = refineTakeState (r.plan.state, job.target, r.targetAnalysis, r.alignment);
            if (job.planOnly)
            {
                r.ms.total = std::chrono::duration<double, std::milli> (Clock::now() - tStart).count();
                result = std::move (r);
                return Status::ok;
            }

            // the take's frozen references (DESIGN_edit.md 9.1 step 7): used when they fit this target
            const RenderRefs* frozen = job.refs.fits (r.targetAnalysis.contentHash()) ? &job.refs : nullptr;
            RenderRefs ownRefs;
            // the caller holds the audio of another plan of this take: only where the two differ
            if (job.published != nullptr && frozen != nullptr && ! r.plan.isIdentity() && ! job.published->isIdentity()
                && job.keepStart == 0 && job.keepEnd < 0 && planFits (*job.published, *r.targetAnalysis.data))
            {
                engine::PatchInput pi;
                pi.take = &job.target;
                pi.analysis = r.targetAnalysis.data.get();
                pi.context = &job.context;
                pi.before = job.published;
                pi.now = &r.plan;
                pi.refs = frozen;
                pi.maxRegionSeconds = job.maxRegionSeconds;
                pi.maxShare = Job::kMaxPatchedShare;
                pi.threads = threads;
                pi.memory = job.memory;
                engine::PatchOutput po;
                const Status s = engine::makePatches (pi, po, progress, nullptr);
                if (s == Status::cancelled)
                    return s;
                // (whatever else went wrong there, the whole take does not depend on it)
                r.patched = s == Status::ok && ! po.full;
                if (r.patched)
                    r.patches = std::move (po.patches);
            }
            if (r.patched)
            {
                if (step (progress, Stage::render, 1.0))
                    return Status::cancelled;
            }
            else if (! job.renderIdentity && r.plan.isIdentity())
            {
                // the caller plays the original for an identity plan: no copy of the target
                if (step (progress, Stage::render, 1.0))
                    return Status::cancelled;
            }
            else
            {
                // the memory first (the render's peak and the float output), then the output, one channel at a time
                // with a poll in between (zero-filling a long channel cannot be polled: ~0.1 s for 10 minutes at
                // 96 kHz; Job::renderIdentity = false skips all of it for the identity plan)
                const int64_t outBytes = (int64_t) job.target.numChannels * job.target.numSamples * 4;
                const int64_t need = renderNeed (job.target, *r.targetAnalysis.data, job.context, r.plan, job.keepStart,
                                                 job.keepEnd, threads);
                if (const Status s = ask (Stage::render, need > std::numeric_limits<int64_t>::max() - outBytes
                                                          ? std::numeric_limits<int64_t>::max() : need + outBytes);
                    s != Status::ok)
                    return s;
                r.audio.resize ((size_t) job.target.numChannels);
                std::vector<float*> outPtrs;
                for (auto& ch : r.audio)
                {
                    // reserved, then zero-filled in pieces of 2^20 samples with a poll between them (no reallocation)
                    ch.reserve ((size_t) job.target.numSamples);
                    for (int64_t i0 = 0; i0 < job.target.numSamples; i0 += engine::kPollSamples)
                    {
                        if (progress != nullptr && progress->isCancelled())
                            return Status::cancelled;
                        ch.resize ((size_t) std::min (job.target.numSamples, i0 + engine::kPollSamples), 0.0f);
                    }
                    outPtrs.push_back (ch.data());
                }
                if (const Status s = renderImpl (job.target, r.targetAnalysis, r.plan, outPtrs.data(), job.keepStart,
                                                 job.keepEnd, progress, job.context, threads, frozen, &ownRefs, &r.plan);
                    s != Status::ok)
                    return s;
                hold.release();
            }
            // the references for the take's later renders: the frozen ones when they fit (kept frozen), else this
            // render's own (none for an identity copy)
            r.refsFrozen = frozen != nullptr;
            r.refs = frozen != nullptr ? *frozen : std::move (ownRefs);
            r.ms.render = msLap();
            if (const Status s = makeCurvesImpl (r.referenceAnalysis, r.targetAnalysis, r.alignment, r.plan,
                                                 job.curveStep, r.curves, noRef);
                s != Status::ok)
                return s;
            r.ms.curves = msLap();
            r.ms.total = std::chrono::duration<double, std::milli> (Clock::now() - tStart).count();
            result = std::move (r);
            return Status::ok;
        });
    }

    // 0.7: the note editor's P2. 0.8: another pitch tracker, alignment, plan and renderer (every correction changes),
    // the target analysed with the recording beside it, reference events in the alignment, held edges
    // 0.9: every phrase corrected whatever the confidence, the octave stretch by stretch, the reference's own edits, the
    // level match
    const char* realVersion() noexcept { return "real-0.9"; }
} // namespace

//==============================================================================
Status analyse (const Take& take, Analysis& out, Progress* progress, const AnalyseOptions& options) noexcept
{
    return analyseImpl (take, out, progress, options);
}

Status align (const Analysis& reference, const Analysis& target, double offsetSeconds, Alignment& out,
              Progress* progress, const AlignOptions& options, const ReferenceExtent& extent) noexcept
{
    if (extent.check() != nullptr)
    {
        out = Alignment();
        return Status::invalidArgument;
    }
    return alignImpl (reference, target, offsetSeconds, out, progress, options, extent);
}

Status plan (const Analysis& reference, const Analysis& target, const Alignment& alignment, const Params& params,
             Plan& out, Progress* progress, const ReferenceExtent& extent, bool holdHead, bool holdTail) noexcept
{
    if (extent.check() != nullptr)
    {
        out = Plan();
        return Status::invalidArgument;
    }
    return planImpl (reference, target, alignment, params, out, progress, extent, holdHead, holdTail);
}

Status render (const Take& target, const Analysis& targetAnalysis, const Plan& plan, float* const* out,
               int64_t keepStart, int64_t keepEnd, Progress* progress, const RenderContext& context) noexcept
{
    if (context.check (target) != nullptr)
        return Status::invalidArgument;
    return renderImpl (target, targetAnalysis, plan, out, keepStart, keepEnd, progress, context);
}

Status makeCurves (const Analysis& reference, const Analysis& target, const Alignment& alignment, const Plan& plan,
                   double step, Curves& out) noexcept
{
    // a reference-free plan (Job::noReference) draws without a reference
    return makeCurvesImpl (reference, target, alignment, plan, step, out,
                           plan.layers != nullptr && plan.layers->noReference);
}

Status correct (const Job& job, JobResult& result, Progress* progress) noexcept
{
    return correctImpl (job, result, progress);
}

uint64_t contentHash (const Take& take, const RenderContext* context) noexcept
{
    if (checkTake (take, false) != nullptr || (context != nullptr && context->check (take) != nullptr))
        return 0;
    const engine::Stretch stretch = engine::stretchOf (take, context);
    return stretch.alone() ? engine::hashTake (take) : engine::hashStretch (stretch);
}

const char* engineVersion() noexcept { return realVersion(); }
bool engineIsStub() noexcept { return false; }

const EngineImpl& realEngine() noexcept
{
    // rendersCorrections: plan () / render () are plan.py / render.py (core/plan, core/render)
    static const EngineImpl e { "real", false, true, &analyse, &align, &plan, &render, &makeCurves, &correct,
                                &engineVersion, &segmentNotes, &describeNotes, &noteFreeRoom, &renderRegion,
                                &correctPitch, &attackRange, &addTimeHandle, &suggestKey, &keyNotes };
    return e;
}

//==============================================================================
// The helpers EngineEdits.cpp and EngineRegion.cpp share with this file (EngineInternal.h)

namespace engine
{

void makeRenderInputs (const Take& take, const AnalysisData& d, const RenderContext* context, const Plan* plan,
                       int64_t keepStart, int64_t keepEnd, RenderInputs& in)
{
    // a take (and, for the target, its context) as render.py reads it: pipeline.correct passes the take, Analysis.sr
    // (the rounded rate), Analysis.marks, Analysis.f0 and features.classes. 'masked' only for render (): a copy of the
    // take with the samples outside the keep range set to 0
    in.marks.resize (d.marks.size());                                // int64 -> double: exact below 2^53
    for (size_t i = 0; i < d.marks.size(); ++i)
        in.marks[i] = (double) d.marks[i];
    const int64_t n = take.numSamples;
    in.channels.assign (take.channels, take.channels + take.numChannels);
    if (! (keepStart <= 0 && keepEnd >= n))
    {
        in.masked.resize ((size_t) take.numChannels);
        for (int c = 0; c < take.numChannels; ++c)
        {
            auto& m = in.masked[(size_t) c];
            m.assign ((size_t) n, 0.0f);
            if (keepEnd > keepStart)
                std::memcpy (m.data() + keepStart, take.channels[c] + keepStart, sizeof (float) * (size_t) (keepEnd - keepStart));
            in.channels[(size_t) c] = m.data();
        }
    }
    auto& t = in.take;
    t.channels = in.channels.data();
    t.numChannels = take.numChannels;
    t.numSamples = n;
    t.sampleRate = (double) d.sr;
    t.marks = in.marks.data();
    t.numMarks = (int64_t) in.marks.size();
    t.f0HopS = d.f0.hopS;
    t.f0Cents = d.f0.f0Cents.data();
    t.voicingProb = d.f0.voicingProb.data();
    t.numF0Frames = (int64_t) d.f0.f0Cents.size();
    t.classes = d.features.classes.data();
    t.numClasses = (int64_t) d.features.classes.size();
    if (context != nullptr && context->hasPre())
    {
        in.pre.assign (context->pre.channels, context->pre.channels + context->pre.numChannels);
        t.contextPre = in.pre.data();
        t.numContextPre = context->pre.numSamples;
    }
    if (context != nullptr && context->hasPost())
    {
        in.post.assign (context->post.channels, context->post.channels + context->post.numChannels);
        t.contextPost = in.post.data();
        t.numContextPost = context->post.numSamples;
    }
    if (plan != nullptr)
    {
        in.plan.stepS = plan->step;
        in.plan.outTime = plan->outTime.data();
        in.plan.shiftCents = plan->shiftCents.data();
        in.plan.size = (int64_t) plan->outTime.size();
        in.plan.edgeFadeS = plan->edgeFadeSeconds;
        in.plan.formantCents = plan->formantCents.empty() ? nullptr : plan->formantCents.data();   // (P2) null = none
    }
}

Status fromBridge (BridgeStatus s) noexcept
{
    switch (s)
    {
        case BridgeStatus::ok:              return Status::ok;
        case BridgeStatus::invalidArgument: return Status::invalidArgument;
        case BridgeStatus::outOfMemory:     return Status::outOfMemory;
        case BridgeStatus::cancelled:       return Status::cancelled;
    }
    return Status::internalError;
}

// the anonymous namespace's functions above, for the other engine files (qualified: nazori::x names the anonymous
// namespace's x, not engine::x)
const AnalysisData* completeData (const Analysis& a) noexcept { return nazori::completeData (a); }
int64_t gridPoints (const AnalysisData& d) noexcept { return nazori::gridPoints (d); }
bool alignmentFits (const Alignment& al, const AnalysisData& tgt) noexcept { return nazori::alignmentFits (al, tgt); }
bool planFits (const Plan& pl, const AnalysisData& tgt) noexcept { return nazori::planFits (pl, tgt); }

Status makeCurvesImpl (const Analysis& reference, const Analysis& target, const Alignment& alignment, const Plan& plan,
                       double step, Curves& out, bool allowNoReference) noexcept
{
    return nazori::makeCurvesImpl (reference, target, alignment, plan, step, out, allowNoReference);
}

double expectRender (double seconds, double sr, int channels, int threads) noexcept
{
    return nazori::expectRender (seconds, sr, channels, threads);
}

} // namespace engine

} // namespace nazori
