// STUB engine (namespace nazori::stub, core/Engine.h): analyse returns an analysis that holds only the take's rate and
// length, align and plan return the identity, render copies the input bit-exactly. It honours Progress (reports and
// cancellation) like the real engine, so the shell's job system, progress display and cancellation can be tested
// with predictable timing and an audible "correction" (the hooks below).
//
// The real engine is core/engine/*. The plug-in uses this stub only in a build with NAZORI_TEST_HOOKS, when one of
// the variables below (or NAZORI_ENGINE=stub) is set (Source/DocumentController.cpp, activeEngine()); NazoriCli with
// --engine stub.
//
// Test hooks (stub only, read from the environment):
//   NAZORI_STUB_DELAY_MS=N    every processed chunk (0.5 s of audio) sleeps N ms, so tests can see pending work
//   NAZORI_STUB_NO_IDENTITY=1 plan() marks its (still identity-sounding) plan as not the identity (a 1e-6 cent shift
//                             on the first grid point), so the shell's corrected-render path is exercised; render()
//                             still copies the input exactly
//   NAZORI_STUB_GAIN=G        an AUDIBLE correction: correct() scales its output by g = 1 - (1 - G) * timingAmount
//                             (float multiply, so tests can predict it bit for bit) and marks the plan non-identity;
//                             tests can then tell the corrected audio from the original and see parameter changes
//   NAZORI_STUB_FAIL=1        correct() fails with Status::internalError after the analysis (an engine error)
//   NAZORI_STUB_COUNT=1       counts analyse() and correct() calls and prints "STUB analyse_calls=N correct_calls=M"
//                             to stdout when the module is unloaded
//   NAZORI_STUB_STATE=S       the take-level state every plan reports (JobResult::state): ok, mismatch (reference does
//                             not match), nocover (does not cover), silent (target is silent), short (too short to
//                             match), midsilent (mid mix is silent), refsilent (reference is silent), noisy (reference
//                             too noisy). Anything but ok makes the plan the identity (output = input, no gain), as
//                             plan.build_plan's gate does
//   NAZORI_STUB_SHARE=X       Plan::matchedShare = X (coveredShare 1, soundSeconds = the take's length)
//   NAZORI_STUB_SHIFT_MS=D    a timing correction: the plan moves the whole take by D ms (D > 0 later, D < 0 earlier;
//                             outTime = t + D, so not the identity; edgeFadeSeconds 0.008 and the head / tail gap and
//                             lost seconds as plan.pin_edges reports them for an edge in sound) and render() moves the
//                             samples by d = round (D x rate) whole samples, reading Job::context (RenderContext)
//                             where the shifted take leaves the edge empty, writing 0 where the context has nothing
//                             either and fading in / out over edgeFadeSeconds there as render.py does (raised cosine
//                             from the first / to the last output position with source: render.render's
//                             "edges" step with fwd (p) = p + d); tests can check that the source audio beyond the
//                             event reached the engine (tests/check_shell.py H19)
//   NAZORI_STUB_COVERAGE=1    plan() counts the whole take as sound and reports Plan::coveredShare = the share of
//                             [0, duration] inside the ReferenceExtent it was given (Job::referenceExtent; the
//                             reference take's own extent (-offset, reference duration - offset) when that is empty),
//                             with the state referenceNotCovering (identity) when none of it is inside; tests can
//                             check that the extent reached the engine (H20)
#include "Engine.h"
#include "engine/AnalysisData.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <string>
#include <thread>

namespace nazori
{
namespace stub
{

namespace
{
    std::atomic<int> analyseCalls { 0 }, correctCalls { 0 };

    struct CallReport
    {
        ~CallReport()
        {
            if (std::getenv ("NAZORI_STUB_COUNT") != nullptr)
            {
                std::printf ("STUB analyse_calls=%d correct_calls=%d\n", analyseCalls.load(), correctCalls.load());
                std::fflush (stdout);
            }
        }
    };
    CallReport callReport;

    double stubGain() noexcept
    {
        static const double g = []
        {
            const char* v = std::getenv ("NAZORI_STUB_GAIN");
            return v != nullptr ? std::atof (v) : -1.0;
        }();
        return g;
    }

    /** NAZORI_STUB_STATE as the correct()-level state (ok when not set or unknown). */
    TakeState stubState() noexcept
    {
        static const TakeState s = []
        {
            const char* v = std::getenv ("NAZORI_STUB_STATE");
            if (v == nullptr)
                return TakeState::ok;
            const std::string x (v);
            if (x == "mismatch")  return TakeState::referenceMismatch;
            if (x == "nocover")   return TakeState::referenceNotCovering;
            if (x == "silent")    return TakeState::targetSilent;
            if (x == "short")     return TakeState::targetTooShort;
            if (x == "midsilent") return TakeState::midMixSilent;
            if (x == "refsilent") return TakeState::referenceSilent;
            if (x == "noisy")     return TakeState::referenceTooNoisy;
            return TakeState::ok;
        }();
        return s;
    }

    /** The plan-level state behind a correct()-level one (plan.build_plan never reports the refinements). */
    TakeState planStateOf (TakeState s) noexcept
    {
        return (s == TakeState::targetTooShort || s == TakeState::referenceSilent || s == TakeState::referenceTooNoisy)
                   ? TakeState::referenceMismatch
             : s == TakeState::midMixSilent ? TakeState::targetSilent : s;
    }

    double stubShare() noexcept
    {
        static const double v = []
        {
            const char* e = std::getenv ("NAZORI_STUB_SHARE");
            return e != nullptr ? std::atof (e) : std::numeric_limits<double>::quiet_NaN();
        }();
        return v;
    }

    double stubShiftSeconds() noexcept
    {
        static const double v = []
        {
            const char* e = std::getenv ("NAZORI_STUB_SHIFT_MS");
            const double ms = e != nullptr ? std::atof (e) : 0.0;
            return std::isfinite (ms) ? std::min (500.0, std::max (-500.0, ms)) * 0.001 : 0.0;
        }();
        return v;
    }

    int stubDelayMs() noexcept
    {
        static const int ms = []
        {
            const char* v = std::getenv ("NAZORI_STUB_DELAY_MS");
            if (v == nullptr)
                return 0;
            const long n = std::strtol (v, nullptr, 10);
            return (int) std::min (10000L, std::max (0L, n));
        }();
        return ms;
    }

    /** Walks a take in chunks of half a second: reports progress, checks for cancellation, applies the test delay. */
    template <typename Fn>
    Status forEachChunk (int64_t numSamples, double sampleRate, Stage stage, Progress* progress, Fn&& fn)
    {
        const int64_t chunk = std::max<int64_t> (1, (int64_t) std::llround (sampleRate * 0.5));
        if (progress != nullptr)
            progress->report (stage, 0.0);
        for (int64_t pos = 0; pos < numSamples; pos += chunk)
        {
            if (progress != nullptr && progress->isCancelled())
                return Status::cancelled;
            const int64_t n = std::min (chunk, numSamples - pos);
            fn (pos, n);
            if (const int d = stubDelayMs(); d > 0)
                std::this_thread::sleep_for (std::chrono::milliseconds (d));
            if (progress != nullptr)
                progress->report (stage, (double) (pos + n) / (double) numSamples);
        }
        if (progress != nullptr && progress->isCancelled())
            return Status::cancelled;
        if (progress != nullptr)
            progress->report (stage, 1.0);
        return Status::ok;
    }

    template <typename Fn>
    Status guarded (Fn&& fn) noexcept
    {
        try
        {
            return fn();
        }
        catch (const std::bad_alloc&)
        {
            return Status::outOfMemory;
        }
        catch (...)
        {
            return Status::internalError;
        }
    }

    /** Reports fractions of one stage that is made of several parts of known weight. */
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
}

//==============================================================================
Status analyse (const Take& take, Analysis& out, Progress* progress, const AnalyseOptions& options) noexcept
{
    ++analyseCalls;
    out = Analysis();
    if (! take.isValid() || (options.context != nullptr && options.context->check (take) != nullptr))
        return Status::invalidArgument;
    return guarded ([&]
    {
        if (const auto s = forEachChunk (take.numSamples, take.sampleRate, Stage::analyse, progress, [] (int64_t, int64_t) {});
            s != Status::ok)
            return s;
        auto d = std::make_shared<AnalysisData>();
        d->stub = true;
        d->sampleRate = take.sampleRate;
        d->numSamples = take.numSamples;
        d->numChannels = take.numChannels;
        out.data = std::move (d);
        return Status::ok;
    });
}

Status align (const Analysis& reference, const Analysis& target, double offsetSeconds, Alignment& out,
              Progress* progress, const AlignOptions& options, const ReferenceExtent& extent) noexcept
{
    out = Alignment();
    if (target.isEmpty() || reference.isEmpty() || ! std::isfinite (offsetSeconds) || extent.check() != nullptr)
        return Status::invalidArgument;
    return guarded ([&]
    {
        if (progress != nullptr)
        {
            progress->report (Stage::align, 0.0);
            if (progress->isCancelled())
                return Status::cancelled;
        }
        const double duration = (double) target.numSamples() / target.sampleRate();
        const auto n = (size_t) std::floor (duration / out.step) + 1;
        out.tau.resize (n);
        out.confidence.assign (n, 0.0f);
        for (size_t k = 0; k < n; ++k)
            out.tau[k] = (double) k * out.step + offsetSeconds;
        out.offsetSeconds = offsetSeconds;
        out.options = options;
        out.reason = "stub engine";
        if (progress != nullptr)
            progress->report (Stage::align, 1.0);
        return Status::ok;
    });
}

Status plan (const Analysis& reference, const Analysis& target, const Alignment& alignment, const Params& params,
             Plan& out, Progress* progress, const ReferenceExtent& extent, bool, bool) noexcept
{
    (void) params;
    out = Plan();
    if (target.isEmpty() || ! (alignment.step > 0.0) || extent.check() != nullptr)
        return Status::invalidArgument;
    return guarded ([&]
    {
        if (progress != nullptr)
        {
            progress->report (Stage::plan, 0.0);
            if (progress->isCancelled())
                return Status::cancelled;
        }
        out.step = alignment.step;
        const size_t n = alignment.tau.size();
        out.outTime.resize (n);
        out.shiftCents.assign (n, 0.0);
        out.rigid.assign (n, 0);
        for (size_t k = 0; k < n; ++k)
            out.outTime[k] = (double) k * out.step;
        out.state = planStateOf (stubState());
        const double dur = (double) target.numSamples() / target.sampleRate();
        if (const double share = stubShare(); std::isfinite (share))
        {
            out.matchedShare = share;
            out.coveredShare = 1.0;
            out.soundSeconds = dur;
        }
        if (std::getenv ("NAZORI_STUB_COVERAGE") != nullptr && dur > 0.0)
        {
            // the whole take counts as sound; the share of it on the reference's extent
            double covered = 0.0;
            if (extent.empty())
            {
                const double refDur = reference.isEmpty() ? 0.0 : (double) reference.numSamples() / reference.sampleRate();
                const double lo = -alignment.offsetSeconds, hi = refDur - alignment.offsetSeconds;
                covered = std::max (0.0, std::min (dur, hi) - std::max (0.0, lo));
            }
            else
                covered = extent.overlap (0.0, dur);
            out.coveredShare = std::min (1.0, covered / dur);
            out.soundSeconds = dur;
            if (out.state == TakeState::ok && ! (covered > 0.0))
                out.state = TakeState::referenceNotCovering;
        }
        if (out.state != TakeState::ok)
        {
            // the take-level gate: the identity, whatever else is asked for
        }
        else if (const double shift = stubShiftSeconds(); shift != 0.0 && n > 0)
        {
            for (size_t k = 0; k < n; ++k)
                out.outTime[k] += shift;
            out.edgeFadeSeconds = 0.008;
            out.headGapSeconds = std::min (dur, std::max (0.0, shift));
            out.tailLostSeconds = std::min (dur, std::max (0.0, shift));
            out.headLostSeconds = std::min (dur, std::max (0.0, -shift));
            out.tailGapSeconds = std::min (dur, std::max (0.0, -shift));
        }
        else if (n > 0 && (std::getenv ("NAZORI_STUB_NO_IDENTITY") != nullptr || stubGain() >= 0.0))
            out.shiftCents[0] = 1.0e-6;
        if (progress != nullptr)
            progress->report (Stage::plan, 1.0);
        return Status::ok;
    });
}

Status render (const Take& target, const Analysis& targetAnalysis, const Plan& plan, float* const* out,
               int64_t keepStart, int64_t keepEnd, Progress* progress, const RenderContext& context) noexcept
{
    (void) targetAnalysis;
    if (! target.isValid() || out == nullptr || context.check (target) != nullptr)
        return Status::invalidArgument;
    for (int c = 0; c < target.numChannels; ++c)
        if (out[c] == nullptr && target.numSamples > 0)
            return Status::invalidArgument;
    if (keepEnd < 0 || keepEnd > target.numSamples)
        keepEnd = target.numSamples;
    keepStart = std::min (std::max<int64_t> (0, keepStart), keepEnd);
    // a constant time shift (NAZORI_STUB_SHIFT_MS): every output sample i is input sample i - d, read from the
    // context beyond the take where i - d falls outside it (0 where the context has nothing either)
    const int64_t d = ! plan.outTime.empty() && plan.state == TakeState::ok
                          ? (int64_t) std::llround (plan.outTime[0] * target.sampleRate) : 0;
    const int64_t nPre = context.hasPre() ? context.pre.numSamples : 0;
    const int64_t nPost = context.hasPost() ? context.post.numSamples : 0;
    // render.render's edges (Plan.edge_fade_s contract) for the map fwd (p) = p + d: where the source (take + context)
    // runs out inside [0, n), the content fades in from the first output position with source (qHead) / out to the
    // last one (qTail) over F samples, raised cosine, in double, the float output multiplied by it (numpy's y *= g)
    const double fadeF = d != 0 ? plan.edgeFadeSeconds * target.sampleRate : 0.0;
    const double qHead = (double) (d - nPre), qTail = (double) (target.numSamples + nPost + d);
    const bool fadeHead = fadeF > 0.0 && qHead > 0.5;
    const bool fadeTail = fadeF > 0.0 && qTail < (double) target.numSamples - 0.5;
    const auto ramp = [] (double x)
    {
        x = std::min (1.0, std::max (0.0, x));
        return 0.5 * (1.0 + std::cos (3.14159265358979323846 * x));
    };
    const auto edgeGain = [&] (int64_t i)
    {
        double g = 1.0;
        const double q = (double) i;
        if (fadeHead)
            g *= q < qHead ? 0.0 : ramp (1.0 - (q - qHead) / fadeF);
        if (fadeTail)
            g *= q > qTail ? 0.0 : ramp (1.0 - (qTail - q) / fadeF);
        return g;
    };

    return guarded ([&]
    {
        return forEachChunk (target.numSamples, target.sampleRate, Stage::render, progress, [&] (int64_t pos, int64_t n)
        {
            for (int c = 0; c < target.numChannels; ++c)
            {
                if (d != 0)
                {
                    for (int64_t i = pos; i < pos + n; ++i)
                    {
                        const int64_t j = i - d;
                        float v = 0.0f;
                        if (j >= keepStart && j < keepEnd)
                            v = target.channels[c][j];
                        else if (j < 0 && j >= -nPre)
                            v = context.pre.channels[c][nPre + j];
                        else if (j >= target.numSamples && j - target.numSamples < nPost)
                            v = context.post.channels[c][j - target.numSamples];
                        if (fadeHead || fadeTail)
                            v = (float) ((double) v * edgeGain (i));
                        out[c][i] = v;
                    }
                    continue;
                }
                // inside [keepStart, keepEnd): an exact copy; outside: silence
                const int64_t a = std::max (pos, keepStart), b = std::min (pos + n, keepEnd);
                if (b > a)
                {
                    std::memcpy (out[c] + a, target.channels[c] + a, sizeof (float) * (size_t) (b - a));
                    if (a > pos)
                        std::memset (out[c] + pos, 0, sizeof (float) * (size_t) (a - pos));
                    if (pos + n > b)
                        std::memset (out[c] + b, 0, sizeof (float) * (size_t) (pos + n - b));
                }
                else
                {
                    std::memset (out[c] + pos, 0, sizeof (float) * (size_t) n);
                }
            }
        });
    });
}

Status makeCurves (const Analysis& reference, const Analysis& target, const Alignment& alignment, const Plan& plan,
                   double step, Curves& out) noexcept
{
    (void) reference;
    out = Curves();
    if (target.isEmpty() || ! (step > 0.0) || ! std::isfinite (step))
        return Status::invalidArgument;
    return guarded ([&]
    {
        const double duration = (double) target.numSamples() / target.sampleRate();
        const auto n = (size_t) std::floor (duration / step) + 1;
        const float nan = std::numeric_limits<float>::quiet_NaN();
        out.step = step;
        out.start = 0.0;
        out.reference.assign (n, nan);     // the stub analyses nothing: no pitch anywhere
        out.target.assign (n, nan);
        out.corrected.assign (n, nan);
        out.displacement.assign (n, 0.0f);
        out.confidence.assign (n, 0.0f);
        out.applied.assign (n, 0.0f);
        for (size_t k = 0; k < n; ++k)
        {
            const double t = (double) k * step;
            if (! plan.outTime.empty() && plan.step > 0.0)
            {
                const double pos = std::min ((double) plan.outTime.size() - 1.0, t / plan.step);
                const auto i = (size_t) pos;
                const size_t j = std::min (i + 1, plan.outTime.size() - 1);
                const double w = pos - (double) i;
                out.applied[k] = (float) (plan.outTime[i] * (1.0 - w) + plan.outTime[j] * w - t);
            }
            if (! alignment.confidence.empty() && alignment.step > 0.0)
            {
                const auto i = std::min (alignment.confidence.size() - 1, (size_t) (t / alignment.step));
                out.confidence[k] = (float) alignment.confidence[i];
            }
        }
        return Status::ok;
    });
}

Status correct (const Job& job, JobResult& result, Progress* progress) noexcept
{
    ++correctCalls;
    result = JobResult();
    if (job.noReference)
    {
        // Job::noReference (Engine.h): the target alone, the identity plan with state referenceNotCovering; the stub
        // has no notes, so the edits change nothing (the real engine composes them)
        if (! job.target.isValid() || job.context.check (job.target) != nullptr)
            return Status::invalidArgument;
        return guarded ([&]
        {
            if (job.targetAnalysis != nullptr)
                result.targetAnalysis = *job.targetAnalysis;
            else if (const auto s = stub::analyse (job.target, result.targetAnalysis, progress); s != Status::ok)
                return s;
            if (std::getenv ("NAZORI_STUB_FAIL") != nullptr)
                return Status::internalError;
            if (const auto s = stub::align (result.targetAnalysis, result.targetAnalysis, 0.0, result.alignment, progress,
                                            AlignOptions::fromParams (job.params, job.method));
                s != Status::ok)
                return s;
            result.alignment.reason = "no reference";
            if (const auto s = stub::plan (Analysis(), result.targetAnalysis, result.alignment, job.params.clamped(),
                                           result.plan, progress, {});
                s != Status::ok)
                return s;
            std::fill (result.plan.shiftCents.begin(), result.plan.shiftCents.end(), 0.0);
            for (size_t k = 0; k < result.plan.outTime.size(); ++k)
                result.plan.outTime[k] = (double) k * result.plan.step;
            result.plan.state = result.state = TakeState::referenceNotCovering;
            result.plan.matchedShare = result.plan.coveredShare = std::numeric_limits<double>::quiet_NaN();
            result.plan.headGapSeconds = result.plan.headLostSeconds = 0.0;
            result.plan.tailGapSeconds = result.plan.tailLostSeconds = 0.0;
            if (job.renderIdentity)
            {
                result.audio.assign ((size_t) job.target.numChannels, std::vector<float> ((size_t) job.target.numSamples));
                std::vector<float*> outPtrs;
                for (auto& ch : result.audio)
                    outPtrs.push_back (ch.data());
                if (const auto s = stub::render (job.target, result.targetAnalysis, result.plan, outPtrs.data(),
                                                 job.keepStart, job.keepEnd, progress, job.context);
                    s != Status::ok)
                {
                    result.audio.clear();
                    return s;
                }
            }
            return stub::makeCurves (Analysis(), result.targetAnalysis, result.alignment, result.plan,
                                     job.curveStep > 0.0 ? job.curveStep : 0.01, result.curves);
        });
    }
    if (! job.target.isValid() || ! job.reference.isValid() || job.context.check (job.target) != nullptr
        || job.referenceExtent.check() != nullptr)
        return Status::invalidArgument;
    return guarded ([&]
    {
        // analyse: both takes as one stage, weighted by length
        const double total = (double) std::max<int64_t> (1, (job.referenceAnalysis ? 0 : job.reference.numSamples)
                                                                + (job.targetAnalysis ? 0 : job.target.numSamples));
        const double refPart = job.referenceAnalysis ? 0.0 : (double) job.reference.numSamples / total;
        if (job.referenceAnalysis != nullptr)
            result.referenceAnalysis = *job.referenceAnalysis;
        else
        {
            PartProgress pp (progress, 0.0, refPart);
            if (const auto s = stub::analyse (job.reference, result.referenceAnalysis, &pp); s != Status::ok)
                return s;
        }
        if (job.targetAnalysis != nullptr)
            result.targetAnalysis = *job.targetAnalysis;
        else
        {
            PartProgress pp (progress, refPart, 1.0);
            if (const auto s = stub::analyse (job.target, result.targetAnalysis, &pp); s != Status::ok)
                return s;
        }
        if (std::getenv ("NAZORI_STUB_FAIL") != nullptr)
            return Status::internalError;
        if (const auto s = stub::align (result.referenceAnalysis, result.targetAnalysis, job.offsetSeconds, result.alignment, progress,
                                  AlignOptions::fromParams (job.params, job.method), job.referenceExtent);
            s != Status::ok)
            return s;
        if (const auto s = stub::plan (result.referenceAnalysis, result.targetAnalysis, result.alignment, job.params.clamped(),
                                 result.plan, progress, job.referenceExtent, job.holdHead, job.holdTail);
            s != Status::ok)
            return s;
        // forced (NAZORI_STUB_STATE; the stub has no frame classes to refine with), else what plan () found
        // (NAZORI_STUB_COVERAGE)
        result.state = stubState() != TakeState::ok ? stubState() : result.plan.state;

        if (! job.renderIdentity && result.plan.isIdentity())       // the caller plays the original (Engine.h Job)
            return stub::makeCurves (result.referenceAnalysis, result.targetAnalysis, result.alignment, result.plan,
                                     job.curveStep > 0.0 ? job.curveStep : 0.01, result.curves);
        result.audio.assign ((size_t) job.target.numChannels, std::vector<float> ((size_t) job.target.numSamples));
        std::vector<float*> outPtrs;
        for (auto& ch : result.audio)
            outPtrs.push_back (ch.data());
        if (const auto s = stub::render (job.target, result.targetAnalysis, result.plan, outPtrs.data(), job.keepStart,
                                   job.keepEnd, progress, job.context);
            s != Status::ok)
        {
            result.audio.clear();
            return s;
        }
        if (const double G = stubGain(); G >= 0.0 && result.state == TakeState::ok)
        {
            const auto g = (float) (1.0 - (1.0 - G) * job.params.clamped().timingAmount);
            for (auto& ch : result.audio)
                for (auto& x : ch)
                    x *= g;
        }
        return stub::makeCurves (result.referenceAnalysis, result.targetAnalysis, result.alignment, result.plan,
                           job.curveStep > 0.0 ? job.curveStep : 0.01, result.curves);
    });
}

const char* engineVersion() noexcept { return "stub-1"; }

// the note editor: a stub analysis has no F0 track, so no notes; every edit renders in full through correct (), which
// ignores the edits (identity plans, the hooks above)
Status segmentNotes (const Analysis&, const std::vector<OctaveSpan>&, const TakeEdits&, NoteList& out) noexcept
{
    out = NoteList();
    return Status::ok;
}

Status describeNotes (const Plan&, const NoteList&, const TakeEdits&, std::vector<NoteState>& out) noexcept
{
    out.clear();
    return Status::notSupported;
}

Status noteFreeRoom (const Plan&, const NoteList&, const TakeEdits&, int64_t, NoteRoom& out) noexcept
{
    out = NoteRoom();
    return Status::notSupported;
}

Status renderRegion (const RegionJob&, RegionResult& result, Progress*) noexcept
{
    return guarded ([&]
    {
        result = RegionResult();
        result.fullRenderNeeded = true;
        result.reason = "stub engine";
        return Status::ok;
    });
}

// (P2) no notes and no layers: nothing to compute
Status correctPitch (const Plan&, const NoteList&, const TakeEdits&, const PitchMacro&, const std::vector<int64_t>*,
                     const std::vector<GhostNote>*, TakeEdits&) noexcept
{
    return Status::notSupported;
}

Status attackRange (const Plan&, const NoteList&, const TakeEdits&, int64_t, AttackRange& out) noexcept
{
    out = AttackRange();
    return Status::notSupported;
}

Status addTimeHandle (const Plan&, const NoteList&, const TakeEdits&, int64_t, double, double, TakeEdits&) noexcept
{
    return Status::notSupported;
}

Status suggestKey (const Analysis&, const std::vector<OctaveSpan>&, const std::vector<GhostNote>&,
                   KeySuggestion& out) noexcept
{
    out = KeySuggestion();
    return Status::notSupported;
}

Status keyNotes (const Analysis&, const std::vector<OctaveSpan>&, std::vector<harmony::KeyNote>& out) noexcept
{
    out.clear();
    return Status::notSupported;
}

} // namespace stub

const EngineImpl& stubEngine() noexcept
{
    static const EngineImpl e { "stub", true, false, &stub::analyse, &stub::align, &stub::plan, &stub::render,
                                &stub::makeCurves, &stub::correct, &stub::engineVersion, &stub::segmentNotes,
                                &stub::describeNotes, &stub::noteFreeRoom, &stub::renderRegion, &stub::correctPitch,
                                &stub::attackRange, &stub::addTimeHandle, &stub::suggestKey, &stub::keyNotes };
    return e;
}

} // namespace nazori
