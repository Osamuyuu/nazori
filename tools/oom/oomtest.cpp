// NazoriOomTest: allocation-failure and peak-memory probe of the render port (core/render). Not part of the plug-in.
// It replaces the global operator new, so it can
//   - fail the k-th heap allocation made during render::render / render::octaveSpans / the note editor's patch (once,
//     or the k-th and every later one) and report the status and a hash of the output: tools/oom/drive.py sweeps k and
//     checks that every run ends either in a clean outOfMemory or in ok with exactly the reference output (never a
//     crash, never ok with another output, never "cancelled" without the cancel flag);
//   - count the bytes the call has allocated at its peak, next to render::estimateRenderBytes /
//     estimateOctaveSpansBytes (tools/oom/memcheck.py validates the estimates with it);
//   - call the entry points with arguments no well-formed caller passes (null arrays with a count, negative counts).
//
//   NazoriOomTest <what> <mode> <k> <threads> [seconds] [--in file.nzd] [--channels C] [--sr RATE] [--context S]
//                 [--window START LEN] [--offset S] [--identity] [--formant] [--opt name=value ...]
//     what     render | octave                       the call
//              region                                an edit (80 cents on 5 % of the plan, in its middle) patched into the
//                                                    take's render: regionFor, cutSubTake, render, splice. A failure must
//                                                    leave the published samples alone (else status 99)
//              nullmarks | nullf0 | negvf | nullvf | nullclasses | negmarks | nullctx     render with that misuse
//     mode     0: fail the k-th allocation once; 1: fail the k-th allocation and every later one
//     k        the allocation to fail, counted from 1 over all threads; 0 = fail nothing (count, hash, peak)
//     threads  RunOptions::numThreads
//     seconds  length of the built-in take (default 12)
//     --in     a render input written by tools/parity (check_render.render_inputs, or a sub-take of NazoriDump
//              render_region --dump-sub) instead of the built-in take; 'region' needs its classes and energy
//     --channels / --sr / --context   the built-in take with C channels (default 1), at RATE Hz (default 44100), with
//              S seconds of context before and after (default 0)
//     --window START LEN   the output window in samples (default 0 and the take's length)
//     --offset S   the built-in plan moved by S seconds (content leaves the window: the lost-energy path)
//     --identity   the identity plan instead (out_time = t, no shift)
//     --formant    a formant curve (+-300 cents) in the built-in plan
//     --opt name=value   a RenderOptions field by its Python name (e.g. lf_split_hz=0)
// Output: one line  status=<RenderStatus as int> allocs=<count> hash=<fnv of the output> peak_bytes=<...>
//   est_bytes=<...> samples=<n> channels=<C> ... err=<message>.  Exit code 0 unless the arguments are unusable.
//
// The built-in take: silence, a voiced note (10 harmonics, gliding F0), a burst, noise, repeated; every 7th note has
// marks at half the period (an octave error for the mark check to repair); a plan with a time warp and a pitch curve.
#include "render/Render.h"
#include "render/RenderRegion.h"
#include "io/ArrayDump.h"

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <vector>

//==============================================================================
// the allocator: counts, fails on request, tracks the live bytes of the blocks made while armed
namespace
{
    std::atomic<long long> gCount { 0 };
    std::atomic<long long> gTarget { -1 };
    std::atomic<bool> gArmed { false };
    std::atomic<long long> gLive { 0 }, gPeak { 0 };
    int gMode = 0;            // 0: fail once (the k-th allocation), 1: fail the k-th and every later one

    struct Header
    {
        std::size_t size;
        std::size_t tracked;      // 1: made while armed (counted in gLive)
    };
    static_assert (sizeof (Header) == 16, "the header keeps malloc's 16-byte alignment");

    void* allocate (std::size_t n)
    {
        bool tracked = false;
        if (gArmed.load (std::memory_order_relaxed))
        {
            const long long c = gCount.fetch_add (1) + 1;
            const long long t = gTarget.load (std::memory_order_relaxed);
            if (t > 0 && (gMode == 0 ? c == t : c >= t))
                throw std::bad_alloc();
            tracked = true;
        }
        if (n > (std::size_t) -1 - sizeof (Header))
            throw std::bad_alloc();
        Header* h = static_cast<Header*> (std::malloc (n + sizeof (Header)));
        if (h == nullptr)
            throw std::bad_alloc();
        h->size = n;
        h->tracked = tracked ? 1 : 0;
        if (tracked)
        {
            const long long live = gLive.fetch_add ((long long) n) + (long long) n;
            long long peak = gPeak.load (std::memory_order_relaxed);
            while (live > peak && ! gPeak.compare_exchange_weak (peak, live))
            {
            }
        }
        return h + 1;
    }

    void release (void* p) noexcept
    {
        if (p == nullptr)
            return;
        Header* h = static_cast<Header*> (p) - 1;
        if (h->tracked != 0)
            gLive.fetch_sub ((long long) h->size);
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
    unsigned long long fnv (const void* data, size_t n, unsigned long long h)
    {
        const unsigned char* p = (const unsigned char*) data;
        for (size_t i = 0; i < n; ++i)
        {
            h ^= p[i];
            h *= 1099511628211ull;
        }
        return h;
    }

    /** Everything a call reads, owned here. */
    struct Take
    {
        std::vector<std::vector<double>> x, pre, post;
        std::vector<const double*> xp, prep, postp;
        std::vector<double> marks, f0c, vp, outTime, shift, formant, takeOutTime, energy;
        std::vector<uint8_t> vframes;
        std::vector<int8_t> classes;
        std::vector<int64_t> bursts;
        render::RenderInput in;
        render::RenderOptions opts;

        void link()
        {
            xp.clear();
            prep.clear();
            postp.clear();
            for (auto& c : x)
                xp.push_back (c.data());
            for (auto& c : pre)
                prep.push_back (c.data());
            for (auto& c : post)
                postp.push_back (c.data());
            in.x.channels = xp.data();
            in.x.numChannels = (int) x.size();
            in.x.numSamples = x.empty() ? 0 : (int64_t) x[0].size();
            if (! pre.empty() && ! pre[0].empty())
                in.contextPre = { prep.data(), (int) pre.size(), (int64_t) pre[0].size() };
            if (! post.empty() && ! post[0].empty())
                in.contextPost = { postp.data(), (int) post.size(), (int64_t) post[0].size() };
            in.marks = marks.data();
            in.numMarks = (int64_t) marks.size();
            in.plan.outTime = outTime.data();
            in.plan.shiftCents = shift.data();
            in.plan.formantCents = formant.empty() ? nullptr : formant.data();
            in.plan.size = (int64_t) outTime.size();
        }
    };

    /** The built-in take (see the file header). withClasses: also its frame classes and energy ('region' reads them). */
    void synthTake (Take& t, double seconds, double sr, int channels, double contextS, bool withFormant, bool withClasses)
    {
        const int64_t n = (int64_t) (seconds * sr);
        std::vector<double> x ((size_t) n, 0.0);
        const double hop = 0.0025;
        const int64_t nf = (int64_t) ((double) n / sr / hop) + 1;
        t.f0c.assign ((size_t) nf, std::nan (""));
        t.vp.assign ((size_t) nf, 0.0);
        unsigned long long lcg = 12345;
        auto rnd = [&lcg]
        {
            lcg = lcg * 6364136223846793005ull + 1442695040888963407ull;
            return (double) ((lcg >> 33) & 0xFFFFFF) / (double) 0x1000000 - 0.5;
        };
        const double kPi = 3.141592653589793;
        double ph = 0.0;
        const double period = 1.17;        // s: 0.15 silence, 0.9 voiced, 0.02 burst, 0.1 noise
        for (int64_t i = 0; i < n; ++i)
        {
            const double ts = (double) i / sr;
            const double u = std::fmod (ts, period);
            double v = 1e-4 * rnd();
            if (u >= 0.15 && u < 1.05)
            {
                const double f = 180.0 + 40.0 * std::sin (2.0 * kPi * 0.7 * ts);
                const double before = std::floor (ph);
                ph += f / sr;
                if (std::floor (ph) > before)
                    t.marks.push_back ((double) i);
                double s = 0.0;
                for (int h = 1; h <= 10; ++h)
                    s += std::sin (2.0 * kPi * (double) h * ph) / (double) h;
                const double env = std::min (1.0, std::min ((u - 0.15) / 0.02, (1.05 - u) / 0.03));
                v += 0.25 * s * env;
                const int64_t k = (int64_t) std::floor (ts / hop + 0.5);
                if (k < nf)
                {
                    t.f0c[(size_t) k] = 6900.0 + 1200.0 * std::log2 (f / 440.0);
                    t.vp[(size_t) k] = 1.0;
                }
            }
            else if (u >= 1.05 && u < 1.07)
                v += 0.6 * rnd() * std::exp (-(u - 1.05) / 0.002);
            else if (u >= 1.07)
                v += 0.05 * rnd();
            x[(size_t) i] = v;
        }
        // every 7th note: marks at half the period (an octave error for the mark check to repair)
        {
            std::vector<double> extra;
            for (size_t i = 0; i + 1 < t.marks.size(); ++i)
            {
                const int note = (int) (t.marks[i] / sr / period);
                if (note % 7 == 3 && t.marks[i + 1] - t.marks[i] < 400.0 * sr / 44100.0)
                    extra.push_back (std::floor (0.5 * (t.marks[i] + t.marks[i + 1])));
            }
            t.marks.insert (t.marks.end(), extra.begin(), extra.end());
        }
        const int64_t N = (int64_t) ((double) n / sr / 0.001) + 1;
        t.outTime.resize ((size_t) N);
        t.shift.resize ((size_t) N);
        double acc = 0.0;
        for (int64_t k = 0; k < N; ++k)
        {
            const double ts = (double) k * 0.001;
            t.outTime[(size_t) k] = acc;
            acc += 0.001 * (1.0 + 0.2 * std::sin (2.0 * kPi * ts / 1.9));
            t.shift[(size_t) k] = 150.0 * std::sin (2.0 * kPi * ts / 3.1);
            if (withFormant)
                t.formant.push_back (300.0 * std::sin (2.0 * kPi * ts / 2.3));
        }
        for (int64_t j = 0; withClasses && (double) j * 0.010 < (double) n / sr; ++j)
        {
            const double u = std::fmod ((double) j * 0.010, period);
            t.classes.push_back (u < 0.145 ? dsp::kClsSilence : u < 1.055 ? dsp::kClsVoiced : dsp::kClsConsonant);
            t.energy.push_back (u < 0.145 ? 0.0 : 0.7);
        }
        t.in.classes = t.classes.data();
        t.in.numClasses = (int64_t) t.classes.size();
        for (int c = 0; c < channels; ++c)
        {
            std::vector<double> ch (x);
            const double gain = c == 0 ? 1.0 : 0.6 / (double) c;        // the other channels: scaled, one sample late
            if (c > 0)
                for (int64_t i = n - 1; i >= 0; --i)
                    ch[(size_t) i] = gain * (i >= c ? x[(size_t) (i - c)] : 0.0);
            t.x.push_back (std::move (ch));
        }
        const int64_t nc = (int64_t) (contextS * sr);
        if (nc > 0)
        {
            for (int c = 0; c < channels; ++c)
            {
                std::vector<double> a ((size_t) nc), b ((size_t) nc);
                for (int64_t i = 0; i < nc; ++i)
                {
                    a[(size_t) i] = 0.05 * rnd();
                    b[(size_t) i] = 0.05 * rnd();
                }
                t.pre.push_back (std::move (a));
                t.post.push_back (std::move (b));
            }
        }
        t.in.sampleRate = sr;
        t.in.f0.hopS = hop;
        t.in.f0.f0Cents = t.f0c.data();
        t.in.f0.voicingProb = t.vp.data();
        t.in.f0.size = nf;
        t.in.plan.edgeFadeS = 0.008;
        t.link();
    }

    /** A render input of tools/parity (the fields of tools/dump_render.cpp; float32 audio read as float64). */
    bool loadTake (const std::string& path, Take& t)
    {
        io::ArrayDump d;
        std::string err;
        if (! io::ArrayDump::load (path, d, err))
        {
            std::fprintf (stderr, "%s: %s\n", path.c_str(), err.c_str());
            return false;
        }
        auto channels = [&d] (const char* name, std::vector<std::vector<double>>& out)
        {
            std::vector<double> v;
            std::vector<int64_t> shape;
            if (! d.getF64 (name, v, &shape))
                return;
            if (shape.size() == 2)
            {
                for (int64_t c = 0; c < shape[0]; ++c)
                    out.emplace_back (v.begin() + c * shape[1], v.begin() + (c + 1) * shape[1]);
            }
            else
                out.push_back (std::move (v));
        };
        channels ("x", t.x);
        channels ("context_pre", t.pre);
        channels ("context_post", t.post);
        if (t.x.empty() || ! d.has ("sr") || ! d.getF64 ("out_time", t.outTime) || ! d.getF64 ("shift_cents", t.shift)
            || t.outTime.size() != t.shift.size())
        {
            std::fprintf (stderr, "%s: not a render input (x, sr, out_time, shift_cents)\n", path.c_str());
            return false;
        }
        t.in.sampleRate = d.scalarF64 ("sr", 0.0);
        d.getF64 ("marks", t.marks);
        t.in.fractionalMarks = d.scalarI64 ("marks_fractional", 0) != 0;
        if (d.has ("f0_cents"))
        {
            d.getF64 ("f0_cents", t.f0c);
            d.getF64 ("voicing_prob", t.vp);
            t.vp.resize (t.f0c.size(), 0.0);
            t.in.f0.hopS = d.scalarF64 ("hop_s", 0.0025);
            t.in.f0.f0Cents = t.f0c.data();
            t.in.f0.voicingProb = t.vp.data();
            t.in.f0.size = (int64_t) t.f0c.size();
            t.in.f0.given = true;
        }
        std::vector<int64_t> iv;
        if (d.getI64 ("voicing_frames", iv) && ! iv.empty())
        {
            for (int64_t b : iv)
                t.vframes.push_back (b != 0 ? 1 : 0);
            t.in.voicingFrames = t.vframes.data();
            t.in.numVoicingFrames = (int64_t) t.vframes.size();
        }
        if (d.getI64 ("classes", iv) && ! iv.empty())
        {
            for (int64_t b : iv)
                t.classes.push_back ((int8_t) b);
            t.in.classes = t.classes.data();
            t.in.numClasses = (int64_t) t.classes.size();
        }
        t.in.plan.stepS = d.scalarF64 ("step_s", 0.001);
        t.in.plan.edgeFadeS = d.scalarF64 ("edge_fade_s", 0.0);
        t.in.outStart = d.scalarI64 ("out_start", 0);
        t.in.outLen = d.scalarI64 ("out_len", -1);
        d.getF64 ("energy", t.energy);
        d.getF64 ("formant_cents", t.formant);
        t.in.burstLevelRefDb = d.scalarF64 ("burst_level_ref_db", std::nan (""));
        t.in.widestFrameHalfRef = d.scalarI64 ("widest_frame_half_ref", 0);
        if (d.getI64 ("bursts_given", t.bursts))
        {
            t.in.numBursts = (int64_t) t.bursts.size();
            t.bursts.push_back (0);                          // (an empty list is a list too: not null)
            t.in.bursts = t.bursts.data();
        }
        if (d.getF64 ("take_out_time", t.takeOutTime))
            t.in.takeAxes = { t.takeOutTime.data(), d.scalarI64 ("take_grid_start", 0),
                              d.scalarI64 ("take_sample_start", 0), d.scalarI64 ("take_out_shift", 0),
                              d.scalarI64 ("take_samples", 0), d.scalarI64 ("take_head_cut", 1) != 0,
                              d.scalarI64 ("take_tail_cut", 1) != 0 };
        if ((! t.formant.empty() && t.formant.size() != t.outTime.size())
            || (! t.takeOutTime.empty() && t.takeOutTime.size() != t.outTime.size()))
        {
            std::fprintf (stderr, "%s: formant_cents / take_out_time must have the length of out_time\n", path.c_str());
            return false;
        }
        for (const auto& f : t.opts.fields())
        {
            const std::string key = "opt_" + f.first;
            if (d.has (key) && ! t.opts.set (f.first, d.scalarF64 (key, f.second)))
            {
                std::fprintf (stderr, "%s: option %s cannot be set\n", path.c_str(), f.first.c_str());
                return false;
            }
        }
        t.link();
        return true;
    }

    /** What the note editor does with an edit: the regions, their sub-takes, their renders, the splices into y (the
        published render of oldPlan, whose references are refs). Every patch is made before the first splice. est: the
        largest estimate of a sub-take's render plus the patches. */
    render::RenderStatus renderRegions (const Take& t, const render::PlanArrays& oldPlan, const render::PlanArrays& newPlan,
                                        const render::TakeRefs& refs, const analysis::RunOptions& run,
                                        std::vector<std::vector<double>>& y, long long& est, size_t& count, std::string& err)
    {
        using render::RenderStatus;
        auto failed = [&err] { return err.find ("memory") != std::string::npos ? RenderStatus::outOfMemory : RenderStatus::invalidArgument; };
        const render::RegionTake rt { &t.in, t.energy.data(), (int64_t) t.energy.size(), &refs };
        render::RegionChoice rc;
        if (! render::regionFor (oldPlan, newPlan, rt, rc, t.opts, {}, &err))
            return failed();
        if (rc.fullRenderNeeded)
        {
            err = rc.reason;
            return RenderStatus::invalidArgument;
        }
        count = rc.regions.size();
        std::vector<std::vector<std::vector<double>>> patches (count);
        long long held = 0;
        for (size_t r = 0; r < count; ++r)
        {
            render::SubTake sub;
            if (! render::cutSubTake (rt, newPlan, rc.regions[r], sub, &err))
                return failed();
            est = std::max (est, held + (long long) render::estimateRenderBytes (render::shapeOf (sub.in), t.opts, run.numThreads));
            held += (long long) (rc.regions[r].outEnd - rc.regions[r].outStart) * 8 * t.in.x.numChannels;
            const RenderStatus s = render::render (sub.in, patches[r], nullptr, t.opts, run, &err);
            if (s != RenderStatus::ok)
                return s;
        }
        for (size_t r = 0; r < count; ++r)
            for (size_t c = 0; c < y.size(); ++c)
                render::splice (y[c].data(), 0, (int64_t) y[c].size(), patches[r][c].data(), rc.regions[r]);
        return RenderStatus::ok;
    }

    unsigned long long hashOf (const std::vector<std::vector<double>>& y)
    {
        unsigned long long h = 1469598103934665603ull;
        for (const auto& c : y)
            h = fnv (c.data(), c.size() * sizeof (double), h);
        return h;
    }
} // namespace

int main (int argc, char** argv)
{
    std::vector<std::string> pos;
    std::string inFile;
    int channels = 1;
    double sr = 44100.0, contextS = 0.0, offsetS = 0.0;
    bool identity = false, hasWindow = false, withFormant = false;
    long long winStart = 0, winLen = -1;
    std::vector<std::string> optArgs;
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        if (a == "--in" && i + 1 < argc)
            inFile = argv[++i];
        else if (a == "--window" && i + 2 < argc)
        {
            hasWindow = true;
            winStart = std::atoll (argv[++i]);
            winLen = std::atoll (argv[++i]);
        }
        else if (a == "--offset" && i + 1 < argc)
            offsetS = std::atof (argv[++i]);
        else if (a == "--identity")
            identity = true;
        else if (a == "--formant")
            withFormant = true;
        else if (a == "--opt" && i + 1 < argc)
            optArgs.push_back (argv[++i]);
        else if (a == "--channels" && i + 1 < argc)
            channels = std::atoi (argv[++i]);
        else if (a == "--sr" && i + 1 < argc)
            sr = std::atof (argv[++i]);
        else if (a == "--context" && i + 1 < argc)
            contextS = std::atof (argv[++i]);
        else
            pos.push_back (a);
    }
    if (pos.size() < 4 || channels < 1 || ! (sr > 0.0))
    {
        std::fprintf (stderr, "usage: NazoriOomTest <render|octave|region|nullmarks|nullf0|negvf|nullvf|nullclasses|negmarks|"
                              "nullctx> <mode 0|1> <k (0 = count only)> <threads> [seconds] [--in file.nzd] "
                              "[--channels C] [--sr RATE] [--context S] [--formant]\n");
        return 2;
    }
    const std::string what = pos[0];
    gMode = std::atoi (pos[1].c_str());
    const long long target = std::atoll (pos[2].c_str());
    const int threads = std::atoi (pos[3].c_str());
    const double seconds = pos.size() > 4 ? std::atof (pos[4].c_str()) : 12.0;

    Take t;
    if (! inFile.empty())
    {
        if (! loadTake (inFile, t))
            return 2;
    }
    else
        synthTake (t, seconds, sr, channels, contextS, withFormant, what == "region");
    render::RenderInput& in = t.in;
    for (size_t k = 0; k < t.outTime.size(); ++k)
    {
        if (identity)
        {
            t.outTime[k] = (double) k * in.plan.stepS;
            t.shift[k] = 0.0;
        }
        else
            t.outTime[k] += offsetS;
    }
    if (hasWindow)
    {
        in.outStart = winStart;
        in.outLen = winLen;
    }
    for (const std::string& o : optArgs)
    {
        const size_t eq = o.find ('=');
        if (eq == std::string::npos || ! t.opts.set (o.substr (0, eq), std::atof (o.c_str() + eq + 1)))
        {
            std::fprintf (stderr, "option %s cannot be set\n", o.c_str());
            return 2;
        }
    }
    analysis::RunOptions run;
    run.numThreads = threads;

    // arguments no well-formed caller passes: the entry points must refuse them (invalidArgument), not read them
    static const unsigned char vfOne[4] = { 1, 1, 1, 1 };
    if (what == "nullmarks") { in.marks = nullptr; }                                    // numMarks stays > 0
    if (what == "negmarks") { in.numMarks = -3; }
    if (what == "nullf0") { in.f0.f0Cents = nullptr; in.f0.voicingProb = nullptr; }     // size stays > 0
    if (what == "negvf") { in.voicingFrames = vfOne; in.numVoicingFrames = -5; }
    if (what == "nullvf") { in.voicingFrames = nullptr; in.numVoicingFrames = 100; }
    if (what == "nullclasses") { in.classes = nullptr; in.numClasses = 50; }
    if (what == "nullctx") { in.contextPre.numChannels = in.x.numChannels; in.contextPre.numSamples = 100; in.contextPre.channels = nullptr; }

    std::vector<std::vector<double>> y;
    std::vector<render::OctaveSpan> spans;
    render::RenderInfo info;
    std::string err;
    err.reserve (256);
    long long est = what == "octave" ? render::estimateOctaveSpansBytes (render::shapeOf (in), t.opts, threads)
                                     : render::estimateRenderBytes (render::shapeOf (in), t.opts, threads);
    // 'region': the published render, its references and the edited plan
    const bool region = what == "region";
    std::vector<double> shiftNew (t.shift);
    render::PlanArrays oldPlan, newPlan;
    render::TakeRefs refs;
    size_t regions = 0;
    if (region)
    {
        const render::RenderStatus s = render::render (in, y, &info, t.opts, run, &err);
        if (s != render::RenderStatus::ok)
        {
            std::fprintf (stderr, "the published render: %s\n", err.c_str());
            return 2;
        }
        refs = render::TakeRefs::of (info);
        for (size_t k = 45 * shiftNew.size() / 100; k < shiftNew.size() / 2; ++k)
            shiftNew[k] += 80.0;
        oldPlan.stepS = in.plan.stepS;
        oldPlan.outTime = in.plan.outTime;
        oldPlan.shiftCents = in.plan.shiftCents;
        oldPlan.formantCents = in.plan.formantCents;
        oldPlan.size = in.plan.size;
        oldPlan.edgeFadeS = in.plan.edgeFadeS;
        newPlan = oldPlan;
        newPlan.shiftCents = shiftNew.data();
        est = 0;
    }
    const unsigned long long published = hashOf (y);
    int status = -99;
    gTarget = target > 0 ? target : -1;
    gCount = 0;
    gLive = 0;
    gPeak = 0;
    gArmed = true;
    if (what == "octave")
        status = (int) render::octaveSpans (in, spans, t.opts, run, &err);
    else if (region)
    {
        try
        {
            status = (int) renderRegions (t, oldPlan, newPlan, refs, run, y, est, regions, err);
        }
        catch (const std::bad_alloc&)                        // (of this function's own arrays)
        {
            status = (int) render::RenderStatus::outOfMemory;
        }
    }
    else
        status = (int) render::render (in, y, &info, t.opts, run, &err);
    gArmed = false;
    const long long count = gCount.load();
    const long long peak = gPeak.load();
    unsigned long long h = hashOf (y);
    if (region && status != (int) render::RenderStatus::ok && h != published)
        status = 99;                                         // a failed patch has touched the published samples
    for (const auto& s : spans)
    {
        h = fnv (&s.t0, sizeof (double), h);
        h = fnv (&s.t1, sizeof (double), h);
        h = fnv (&s.periodS, sizeof (double), h);
    }
    std::printf ("status=%d allocs=%lld hash=%016llx peak_bytes=%lld est_bytes=%lld samples=%lld channels=%d "
                 "ysize=%lld spans=%lld psola=%lld dropped=%lld suspect=%lld octspans=%lld regions=%lld err=%s\n",
                 status, count, h, peak, est, (long long) in.x.numSamples, in.x.numChannels,
                 (long long) (y.empty() ? 0 : y[0].size()), (long long) info.spans.size(),
                 (long long) info.synMarks.size(), (long long) info.nMarksDropped, (long long) info.nSuspectSpans,
                 (long long) spans.size(), (long long) regions, err.c_str());
    return 0;
}
