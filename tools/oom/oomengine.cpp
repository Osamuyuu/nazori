// NazoriOomEngine: the engine's entry points (core/Engine.h) with every heap allocation failing, one after the other, and
// with a cancel after every one of them. Not part of the plug-in; tools/parity/check_engine.py runs it (part oom).
// It replaces the global operator new, so it is a tool of its own (like NazoriOomTest, the render port's).
//
//   NazoriOomEngine [--points N] [--threads T] [--only TEXT]
//     --points   runs per sweep at most (default 150): all allocations of a call when it makes no more, else the first
//                third of them one by one and the rest evenly spaced
//     --threads  AnalyseOptions::numThreads / Job::numThreads (default 1)
//     --only     the sweeps whose name contains TEXT
//
// Three sweeps per call: "one fails" (the k-th allocation of the call throws std::bad_alloc), "all fail from there on",
// and "cancel" (the k-th allocation raises the flag that Progress::isCancelled returns; the module calls, aligner and
// features, whose polls see their flag at once, have this sweep only: the engine looks at its Progress every ~10 ms). A run is
//     clean   outOfMemory (cancelled) with an empty output,
//     same    ok with exactly the output of an undisturbed run (what failed was not needed; no poll came after the flag),
//     bad     everything else: another status, output beside an error, another output, a block of the call still
//             allocated after its output is gone.
// Output, one line per sweep: SWEEP <what> runs=.. points=.. clean=.. want=<status> same=.. bad=..; the first bad runs of a
// sweep on lines BAD. Exit code 0 when the sweeps ran to their end.
//
// The material: 1.4 s of a synthetic voice (three syllables, a burst and noise before each) with 0.5 s of its recording
// on either side, against a reference that sings the same earlier and later, 60 cents higher.
#include "../../core/Engine.h"
#include "../../core/align/Align.h"
#include "../../core/engine/AnalysisData.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <functional>
#include <new>
#include <string>
#include <vector>

//==============================================================================
// the allocator: counts, fails or cancels on request, tracks the blocks made while armed
namespace
{
    enum class Mode { none, failOnce, failFrom, cancel };

    std::atomic<bool> gArmed { false }, gCancel { false };
    std::atomic<long long> gCount { 0 }, gLive { 0 };
    long long gTarget = 0;          // the allocation of the call, counted from 1 over all threads
    Mode gMode = Mode::none;

    struct Header
    {
        std::size_t tracked;        // 1: made while armed (counted in gLive)
        std::size_t pad;
    };
    static_assert (sizeof (Header) == 16, "the header keeps malloc's 16-byte alignment");

    void* allocate (std::size_t n)
    {
        const bool armed = gArmed.load (std::memory_order_relaxed);
        if (armed)
        {
            const long long c = gCount.fetch_add (1) + 1;
            if (gMode == Mode::failOnce ? c == gTarget : gMode == Mode::failFrom && c >= gTarget)
                throw std::bad_alloc();
            if (gMode == Mode::cancel && c == gTarget)
                gCancel.store (true);
        }
        Header* h = n <= (std::size_t) -1 - sizeof (Header) ? static_cast<Header*> (std::malloc (n + sizeof (Header))) : nullptr;
        if (h == nullptr)
            throw std::bad_alloc();
        h->tracked = armed ? 1 : 0;
        if (armed)
            gLive.fetch_add (1);
        return h + 1;
    }

    void release (void* p) noexcept
    {
        if (p == nullptr)
            return;
        Header* h = static_cast<Header*> (p) - 1;
        if (h->tracked != 0)
            gLive.fetch_sub (1);
        std::free (h);
    }
} // namespace

void* operator new (std::size_t n) { return allocate (n); }
void* operator new[] (std::size_t n) { return allocate (n); }
void operator delete (void* p) noexcept { release (p); }
void operator delete[] (void* p) noexcept { release (p); }
void operator delete (void* p, std::size_t) noexcept { release (p); }
void operator delete[] (void* p, std::size_t) noexcept { release (p); }

using namespace nazori;

namespace
{
    const char *gCall = "", *gSweep = "";

    /** An exception that got out of a noexcept function or a thread ends the program: says in which run. */
    void onTerminate()
    {
        gArmed = false;
        const char* why = "no exception";
        if (const std::exception_ptr e = std::current_exception())
        {
            try
            {
                std::rethrow_exception (e);
            }
            catch (const std::exception& x)
            {
                why = x.what();
            }
            catch (...)
            {
                why = "unknown exception";
            }
        }
        std::printf ("TERMINATED %s %s allocation=%lld (of %lld so far): %s\n", gCall, gSweep, gTarget, gCount.load(), why);
        std::fflush (stdout);
        std::_Exit (4);
    }

    //==============================================================================
    // one call and what came of it

    struct Outcome
    {
        Status status = Status::internalError;
        bool empty = true;
        uint64_t hash = 0;
    };

    struct Call
    {
        std::string name;
        bool fails, cancels;                    // the sweeps it has
        std::function<Outcome()> run;
    };

    /** f () with the allocator armed. A bad_alloc that leaves f counts as outOfMemory: only the functions that say so in
        the headers (serialise) may let one out, every other call here is noexcept. */
    template <typename F>
    Status armed (F&& f)
    {
        Status s = Status::outOfMemory;
        gCount = 0;
        gLive = 0;
        gCancel = false;
        gArmed = true;
        try
        {
            s = f();
        }
        catch (const std::bad_alloc&)
        {
        }
        gArmed = false;
        return s;
    }

    struct Watch : Progress
    {
        void report (Stage, double) noexcept override {}
        bool isCancelled() const noexcept override { return gCancel.load(); }
    };

    //==============================================================================
    // the output of a call as one number

    struct Hash
    {
        uint64_t h = 1469598103934665603ull;

        void bytes (const void* data, size_t n) noexcept
        {
            const auto* p = static_cast<const unsigned char*> (data);
            for (size_t i = 0; i < n; ++i)
                h = (h ^ p[i]) * 1099511628211ull;
        }
        template <typename T>
        void add (const std::vector<T>& v) noexcept
        {
            const uint64_t n = v.size();
            bytes (&n, sizeof (n));
            bytes (v.data(), n * sizeof (T));
        }
        void add (double v) noexcept { bytes (&v, sizeof (v)); }

        void add (const AnalysisData& d) noexcept
        {
            add (d.f0.f0Cents);
            add (d.f0.voicingProb);
            add (d.marksFrac);
            add (d.marks);
            add (d.features.envelope);
            add (d.features.onset);
            add (d.features.energy);
            add (d.features.slope);
            add (d.features.semitones);
            add (d.features.classes);
            add (d.features.floor);
            add ((double) d.wideStart + 1e-3 * (double) d.wideFirst);
            if (d.wide != nullptr)
                add (*d.wide);
        }
        void add (const Analysis& a) noexcept
        {
            if (a.data != nullptr)
                add (*a.data);
        }
        void add (const Alignment& a) noexcept
        {
            add (a.tau);
            add (a.confidence);
            add (a.rigidCells);
            add (a.pitchOffsetCents);
            add (a.octaveOffsetCents);
            bytes (a.reason.data(), a.reason.size());
            for (const auto& w : a.warnings)
                bytes (w.data(), w.size());
            for (const auto& p : a.phrases)
                add (p.t0 + p.t1 + p.confidence + p.displacement);
        }
        void add (const Plan& p) noexcept
        {
            add (p.outTime);
            add (p.shiftCents);
            add (p.rigid);
            add (p.referenceOffsetCents);
            add (p.headHeldSeconds + p.tailHeldSeconds);
        }
    };

    template <typename T>
    uint64_t hashOf (const T& v) noexcept
    {
        Hash h;
        h.add (v);
        return h.h;
    }

    //==============================================================================
    // the material

    constexpr double kRate = 44100.0;

    /** Three syllables a second apart in time 'at' (s): a burst, noise, then 0.5 s of a voice gliding around 'cents'. */
    std::vector<float> sing (double seconds, const double (&at)[3], double cents, uint32_t seed)
    {
        const int64_t n = (int64_t) (seconds * kRate);
        std::vector<float> x ((size_t) n);
        uint32_t lcg = seed;
        double phase = 0.0;
        for (int64_t i = 0; i < n; ++i)
        {
            lcg = lcg * 1664525u + 1013904223u;
            const double noise = (double) lcg / 4294967296.0 - 0.5, t = (double) i / kRate;
            double v = 2e-4 * noise;
            for (int k = 0; k < 3; ++k)
            {
                const double u = t - at[k];
                if (u >= -0.06 && u < 0.0)
                    v += (u < -0.05 ? 0.5 : 0.06) * noise;
                else if (u >= 0.0 && u < 0.5)
                {
                    const double f = 220.0 * std::exp2 ((cents + 200.0 * k + 25.0 * std::sin (30.0 * u)) / 1200.0);
                    phase += f / kRate;
                    const double env = std::min (1.0, std::min (u / 0.03, (0.5 - u) / 0.06));
                    for (int h = 1; h <= 12; ++h)
                        v += 0.2 * env * std::sin (6.283185307179586 * h * phase)
                             / (h * (1.0 + 0.6 * std::cos (0.9 * h + 2.0 * k)) + 0.5);
                }
            }
            x[(size_t) i] = (float) v;
        }
        return x;
    }

    Take takeOf (const float* const* channel, int64_t n) noexcept { return { channel, 1, n, kRate }; }

    aligner::Take moduleTake (const AnalysisData& d) noexcept
    {
        aligner::Take t;
        t.features = &d.features;
        t.sampleRate = (double) d.sr;
        t.numSamples = d.numSamples;
        t.durationS = d.durationS;
        return t;
    }

    //==============================================================================
    std::vector<long long> pointsOf (long long count, long long most)
    {
        std::vector<long long> k;
        const long long dense = count <= most ? count : most / 3;
        for (long long i = 1; i <= dense; ++i)
            k.push_back (i);
        for (long long i = 1, rest = most - dense; dense < count && i <= rest; ++i)
            k.push_back (dense + (count - dense) * i / rest);
        return k;
    }

    void sweep (const Call& call, const char* what, Mode mode, const Outcome& undisturbed, long long count, long long most)
    {
        const Status want = mode == Mode::cancel ? Status::cancelled : Status::outOfMemory;
        long long clean = 0, same = 0, bad = 0, runs = 0;
        gSweep = what;
        for (const long long k : pointsOf (count, most))
        {
            gMode = mode;
            gTarget = k;
            const Outcome o = call.run();
            gMode = Mode::none;
            ++runs;
            const long long left = gLive.load();
            if (left == 0 && o.status == want && o.empty)
                ++clean;
            else if (left == 0 && o.status == Status::ok && o.hash == undisturbed.hash)
                ++same;
            else if (++bad <= 5)
                std::printf ("BAD %s_%s allocation=%lld status=%s empty=%d same_output=%d blocks_left=%lld\n", call.name.c_str(),
                             what, k, toString (o.status), (int) o.empty, (int) (o.hash == undisturbed.hash), left);
        }
        std::printf ("SWEEP %s_%s runs=%lld points=%lld clean=%lld want=%s same=%lld bad=%lld\n", call.name.c_str(), what,
                     runs, count, clean, toString (want), same, bad);
        std::fflush (stdout);
    }
} // namespace

int main (int argc, char** argv)
{
    std::set_terminate (onTerminate);
    long long most = 150;
    int threads = 1;
    std::string only;
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "--points" && i + 1 < argc)
            most = std::max (3, std::atoi (argv[++i]));
        else if (a == "--threads" && i + 1 < argc)
            threads = std::atoi (argv[++i]);
        else if (a == "--only" && i + 1 < argc)
            only = argv[++i];
        else
        {
            std::fprintf (stderr, "usage: NazoriOomEngine [--points N] [--threads T] [--only TEXT]\n");
            return 2;
        }
    }

    const std::vector<float> recording = sing (2.4, { 0.15, 0.82, 1.5 }, 0.0, 7), other = sing (2.2, { 0.1, 0.7, 1.46 }, 60.0, 11);
    const int64_t before = (int64_t) (0.5 * kRate), length = (int64_t) (1.4 * kRate);
    const float* ref = other.data();
    const float *tgt = recording.data() + before, *pre = recording.data(), *post = tgt + length;
    const Take reference = takeOf (&ref, (int64_t) other.size()), target = takeOf (&tgt, length);
    RenderContext context;
    context.pre = takeOf (&pre, before);
    context.post = takeOf (&post, (int64_t) recording.size() - before - length);
    const double offset = 0.5;
    ReferenceExtent events;
    events.spans = { { -0.5, 0.4 }, { 0.41, 1.7 } };

    Watch watch;
    AnalyseOptions alone, beside;
    alone.numThreads = beside.numThreads = threads;
    beside.context = &context;
    Analysis r, t, restored;
    if (analyse (reference, r, nullptr, alone) != Status::ok || analyse (target, t, nullptr, beside) != Status::ok
        || t.data->wide == nullptr)
    {
        std::fprintf (stderr, "the material cannot be analysed\n");
        return 3;
    }
    const std::vector<uint8_t> archive = t.serialise();
    if (Analysis::deserialise (archive.data(), archive.size(), restored) != Status::ok)
    {
        std::fprintf (stderr, "the archive cannot be read\n");
        return 3;
    }
    AnalyseOptions again = beside;
    again.reuse = &restored;
    const Alignment aligned = [&]
    {
        Alignment a;
        align (r, t, offset, a, nullptr, {}, events);
        return a;
    }();

    std::vector<Call> calls;
    auto analysing = [&] (const char* name, const AnalyseOptions& opt)
    {
        calls.push_back ({ name, true, true, [&target, &watch, &opt]
        {
            Analysis a;
            const Status s = armed ([&] { return analyse (target, a, &watch, opt); });
            return Outcome { s, a.isEmpty(), hashOf (a) };
        } });
    };
    analysing ("analyse_alone", alone);
    analysing ("analyse_with_context", beside);
    analysing ("analyse_restored", again);
    calls.push_back ({ "content_hash", true, false, [&]
    {
        uint64_t h = 0;
        const Status s = armed ([&]
        {
            // (it allocates nothing: a take with its context is hashed where it lies)
            h = contentHash (target, &context);
            return Status::ok;
        });
        return Outcome { s, h == 0, h };
    } });
    calls.push_back ({ "serialise", true, false, [&]
    {
        std::vector<uint8_t> b;
        const Status s = armed ([&]
        {
            b = t.serialise();
            return Status::ok;
        });
        return Outcome { s, b.empty(), hashOf (b) };
    } });
    calls.push_back ({ "deserialise", true, false, [&]
    {
        Analysis a;
        const Status s = armed ([&] { return Analysis::deserialise (archive.data(), archive.size(), a); });
        return Outcome { s, a.isEmpty(), hashOf (a) };
    } });
    for (const AlignMethod m : { AlignMethod::elastic, AlignMethod::soens })
    {
        AlignOptions opt;
        opt.method = m;
        calls.push_back ({ std::string ("align_") + toString (m), true, true, [&, opt]
        {
            Alignment a;
            const Status s = armed ([&] { return align (r, t, offset, a, &watch, opt, events); });
            return Outcome { s, a.tau.empty() && a.confidence.empty() && a.phrases.empty(), hashOf (a) };
        } });
        calls.push_back ({ std::string ("aligner_") + toString (m), false, true, [&, m]
        {
            aligner::Context wide;
            wide.wide = moduleTake (*t.data->wide);
            wide.first = t.data->wideFirst;
            aligner::EventSpans spans;
            for (const auto& s : events.spans)
                spans.emplace_back (s.t0, s.t1);
            const aligner::Take rt = moduleTake (*r.data), tt = moduleTake (*t.data);
            aligner::AlignResult a;
            const Status s = armed ([&]
            {
                return aligner::align (rt, tt, offset, m == AlignMethod::soens ? aligner::Method::soens : aligner::Method::elastic,
                                       0.67, 1.5, aligner::AlignConfig(), true, &spans, &wide, a, nullptr, &gCancel)
                           ? Status::ok : Status::cancelled;
            });
            Hash h;
            h.add (a.tau);
            h.add (a.confidence);
            return Outcome { s, a.tau.empty() && a.confidence.empty(), h.h };
        } });
    }
    calls.push_back ({ "features", false, true, [&]
    {
        std::vector<double> x (recording.begin(), recording.end());
        const analysis::F0View f0 = analysis::viewOf (t.data->wide->f0);
        analysis::Features whole, part;
        const Status s = armed ([&]
        {
            return analysis::computeFeaturesPart (x.data(), (int64_t) x.size(), kRate, f0, 50, 141, whole, part, nullptr,
                                                  dsp::kFeatHopS, &gCancel) ? Status::ok : Status::cancelled;
        });
        Hash h;
        h.add (whole.envelope);
        h.add (part.energy);
        h.add (part.classes);
        return Outcome { s, whole.envelope.empty() && part.envelope.empty(), h.h };
    } });
    calls.push_back ({ "plan", true, true, [&]
    {
        Plan p;
        const Status s = armed ([&] { return plan (r, t, aligned, Params(), p, &watch, events, true, true); });
        return Outcome { s, p.outTime.empty(), hashOf (p) };
    } });
    const Plan planned = [&]
    {
        Plan p;
        plan (r, t, aligned, Params(), p, nullptr, events, true, true);
        return p;
    }();
    calls.push_back ({ "render", true, true, [&]
    {
        std::vector<float> y ((size_t) length);                 // the caller's: nothing may be written into it
        float* const out[1] = { y.data() };
        const Status s = armed ([&] { return render (target, t, planned, out, 0, -1, &watch, context); });
        return Outcome { s, std::all_of (y.begin(), y.end(), [] (float v) { return v == 0.0f; }), hashOf (y) };
    } });
    calls.push_back ({ "curves", true, false, [&]
    {
        Curves c;
        const Status s = armed ([&] { return makeCurves (r, t, aligned, planned, 0.01, c); });
        return Outcome { s, c.empty(), hashOf (c.corrected) };
    } });
    auto correcting = [&] (const char* name, bool cached)
    {
        calls.push_back ({ name, true, true, [&, cached]
        {
            Job job;
            job.reference = reference;
            job.target = target;
            job.context = context;
            job.analyseContext = true;
            job.referenceExtent = events;
            job.holdHead = job.holdTail = true;
            job.offsetSeconds = offset;
            job.keepLayers = true;
            job.numThreads = threads;
            EngineCache cache;
            if (cached)
            {
                cache.putAnalysis (r);
                cache.putAnalysis (t);
            }
            job.cache = &cache;
            Hash h;
            bool empty = false;
            Status s = Status::ok;
            {
                JobResult result;
                s = armed ([&] { return correct (job, result, &watch); });
                empty = result.audio.empty() && result.plan.outTime.empty() && result.alignment.tau.empty()
                        && result.targetAnalysis.isEmpty() && result.referenceAnalysis.isEmpty() && result.curves.target.empty();
                h.add (result.targetAnalysis);
                h.add (result.alignment);
                h.add (result.plan);
                for (const auto& c : result.audio)
                    h.add (c);
            }
            return Outcome { s, empty, h.h };
        } });
    };
    correcting ("correct", false);
    correcting ("correct_with_known_analyses", true);

    for (const Call& call : calls)
    {
        if (call.name.find (only) == std::string::npos)
            continue;
        gCall = call.name.c_str();
        gSweep = "undisturbed";
        call.run();                                             // what the runtime sets up once
        const Outcome undisturbed = call.run();
        const long long count = gCount.load(), left = gLive.load();
        const auto t0 = std::chrono::steady_clock::now();
        const Outcome second = call.run();
        std::printf ("CALL %s status=%s allocations=%lld ms=%.1f repeatable=%d blocks_left=%lld\n", call.name.c_str(),
                     toString (undisturbed.status), count,
                     std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t0).count(),
                     (int) (second.hash == undisturbed.hash), left);
        if (undisturbed.status != Status::ok || second.hash != undisturbed.hash || left != 0)
            return 1;
        if (count == 0)
            continue;
        if (call.fails)
        {
            sweep (call, "one_fails", Mode::failOnce, undisturbed, count, most);
            sweep (call, "all_fail_from_there_on", Mode::failFrom, undisturbed, count, most);
        }
        if (call.cancels)
            sweep (call, "cancel", Mode::cancel, undisturbed, count, most);
    }
    return 0;
}
